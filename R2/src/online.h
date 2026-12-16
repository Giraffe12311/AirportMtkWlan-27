#include "link.h"
#include "delivery.h"
#include "gateway_time.h"
#include "adaptive_rate.h"
#include "link_watch.h"
#include "online_accounting.h"
#include <poll.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/if_utun.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <sys/kern_control.h>
#include <sys/stat.h>
#include <sys/sys_domain.h>
#include <sys/wait.h>
#include <time.h>

static volatile sig_atomic_t stopping;
static int tunnel=-1, connected, disconnected, ap_disconnect;
static struct link_state wifi;
static uint8_t arp_pending[60];
static int arp_ready;
static unsigned long long sent_ip;
static struct online_accounting io_stats;
static unsigned long long direct_delivery, queued_delivery, fast_backpressure;
static struct delivery_queue delivery;
static struct gateway_probe probes[PROBE_SLOTS];
static unsigned pid_slot[PROBE_END],next_pid=PROBE_FIRST;
static int measure_gateway;
static void trace_gateway(const char *stage,const struct gateway_probe *probe){
    if(!probe->pid)return;
    printf("MTK_PROBE %s id=%u seq=%u pid=%u errors=%u\n",stage,
           probe->key>>16,probe->key&65535,probe->pid,probe->errors);
}
static struct adaptive_rate adaptive;
static struct link_watch watchdog;
static struct idle_keepalive keepalive;
static uint64_t link_now;
static void watch_activity(void){
    if(watchdog.errors)puts("MTK_WATCH_RESET");
    watch_reset(&watchdog);
}
_Static_assert((unsigned)WATCH_END<=(unsigned)PROBE_FIRST,"overlapping watchdog IDs");
_Static_assert((unsigned)PROBE_END<=(unsigned)RATE_PID_FIRST,"overlapping status IDs");

static uint64_t probe_time(void){
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000;
}

enum { SCOPED_RATE_PATH_SIZE=160 };

struct scoped_rate_control {
    int enabled,conflict;
    unsigned target;
    uint32_t applied;
    char marker_6[SCOPED_RATE_PATH_SIZE];
    char marker_18[SCOPED_RATE_PATH_SIZE];
};

static int scoped_rate_marker(const char *path){
    struct stat info;
    return lstat(path,&info)==0 && S_ISDIR(info.st_mode);
}

static unsigned scoped_rate_target(const struct scoped_rate_control *control){
    int rate_6=scoped_rate_marker(control->marker_6);
    int rate_18=scoped_rate_marker(control->marker_18);
    if(rate_6 && rate_18)return 0;
    if(rate_6)return 6;
    if(rate_18)return 18;
    return 12;
}

static unsigned scoped_rate_configured(uint32_t code){
    switch(code){
        case 0x4b:return 6;
        case 0x4a:return 12;
        case 0x4e:return 18;
        default:return 0;
    }
}

static void scoped_rate_report(const struct scoped_rate_control *control){
    printf("MTK_RATE target=%u configured=%u code=0x%04x source=driver\n",
           control->target,scoped_rate_configured(control->applied),control->applied);
}

static int scoped_rate_control_init(struct scoped_rate_control *control,int scoped,
                                    const char *diagnostic,const char *marker_base){
    memset(control,0,sizeof *control);
    if(!scoped || !diagnostic || strcmp(diagnostic,"rates"))return 0;
    if(!marker_base || !marker_base[0])return -1;
    int six=snprintf(control->marker_6,sizeof control->marker_6,"%s.rate.6",marker_base);
    int eighteen=snprintf(control->marker_18,sizeof control->marker_18,"%s.rate.18",marker_base);
    if(six<0 || eighteen<0 || (size_t)six>=sizeof control->marker_6 ||
       (size_t)eighteen>=sizeof control->marker_18)return -1;
    if(set_data_rate("12"))return -1;
    control->enabled=1;
    control->target=12;
    control->applied=g_data_rate;
    scoped_rate_report(control);
    return 0;
}

static void scoped_rate_control_poll(struct scoped_rate_control *control){
    if(!control->enabled)return;
    unsigned target=scoped_rate_target(control);
    if(!target){
        if(!control->conflict)
            printf("MTK_RATE_ERROR conflict=1 configured=%u code=0x%04x source=driver\n",
                   scoped_rate_configured(control->applied),control->applied);
        control->conflict=1;
        return;
    }
    control->conflict=0;
    if(target==control->target)return;
    const char *value=target==6?"6":target==18?"18":"12";
    if(set_data_rate(value))return;
    control->target=target;
    control->applied=g_data_rate;
    scoped_rate_report(control);
}

static void online_status(const uint8_t *record){
    if(!connected)return;
    uint64_t now=probe_time();
    uint32_t word=le32r(record);
    unsigned pid=le32r(record+12)>>24;
    if(pid>=WATCH_FIRST && pid<WATCH_END){
        if(watch_feedback(&watchdog,pid,le32r(record)))
            printf("MTK_WATCH status=%u errors=%u streak=%u\n",pid,(le32r(record)>>16)&7,watchdog.errors);
        return;
    }
    if(pid>=RATE_PID_FIRST){
        unsigned matched=adaptive.matched, accepted=adaptive.accepted, errors=adaptive.errors;
        unsigned expired=adaptive.expired, mismatched=adaptive.mismatched;
        uint32_t before=adaptive.code;
        int changed=rate_feedback(&adaptive,pid,word,now);
        if(changed){
            g_data_rate=adaptive.code;
            printf("MTK_RATE_CHANGE from=%u to=%u code=0x%04x reason=%s matched=%u accepted=%u errors=%u\n",
                   rate_mbps(before),rate_mbps(g_data_rate),g_data_rate,
                   rate_reason_name(adaptive.reason),adaptive.matched,adaptive.accepted,adaptive.errors);
        }else if(adaptive.errors!=errors){
            printf("MTK_RATE_SAMPLE pid=%u mbps=%u code=0x%04x status=tx_error tx_errors=%u matched=%u accepted=%u failures=%u\n",
                   pid,rate_mbps(adaptive.code),adaptive.code,(word>>16)&7,
                   adaptive.matched,adaptive.accepted,adaptive.failures);
        }else if(adaptive.expired!=expired){
            printf("MTK_RATE_SAMPLE pid=%u mbps=%u code=0x%04x status=late expired=%u streak=%u\n",
                   pid,rate_mbps(adaptive.code),adaptive.code,adaptive.expired,
                   adaptive.timeout_streak);
        }else if(adaptive.mismatched!=mismatched){
            printf("MTK_RATE_SAMPLE pid=%u mbps=%u code=0x%04x status=mismatch reported=0x%04x mismatch=%u\n",
                   pid,rate_mbps(adaptive.code),adaptive.code,word&0x3fff,
                   adaptive.mismatched);
        }else if((adaptive.matched!=matched || adaptive.accepted!=accepted) &&
                 (adaptive.accepted==1 || adaptive.accepted%32==0)){
            printf("MTK_RATE_SAMPLE pid=%u mbps=%u code=0x%04x status=ok matched=%u accepted=%u\n",
                   pid,rate_mbps(adaptive.code),adaptive.code,adaptive.matched,adaptive.accepted);
        }
        if(watchdog.enabled && adaptive.accepted!=accepted && !(word&0x70000))
            watch_activity();
        return;
    }
    if(!measure_gateway)return;
    if(pid>=PROBE_FIRST && pid<next_pid){
        struct gateway_probe *probe=&probes[pid_slot[pid]];
        int matched=gateway_status(probe,pid,le32r(record),now);
        if(matched)trace_gateway("status",probe);
        if(matched==2)
            printf("MTK_TXS_LATE pid=%u lag_us=%llu errors=%u\n",pid,
                   (unsigned long long)(now-probe->reply_us),probe->errors);
        if(matched)return;
    }
    printf("MTK_TXS_UNMATCHED w2=%08x w3=%08x\n",le32r(record+8),le32r(record+12));
}

static ssize_t deliver_packet(int fd,const void *packet,size_t size){
    ssize_t written=write(fd,packet,size);
    online_account_utun_write(&io_stats,written,size);
    if(written!=(ssize_t)size || !measure_gateway || size<4)return written;
    uint32_t key;
    if(!gateway_echo((const uint8_t *)packet+4,size-4,lease.router,0,&key))return written;
    struct gateway_probe *probe=&probes[key%PROBE_SLOTS];
    uint64_t now=probe_time(),local,after;
    if(probe->key==key)trace_gateway("write",probe);
    if(now<probe->reply_us || !gateway_elapsed(probe,key,probe->reply_us,&local,&after))return written;
    int ordered=probe->status_us>=probe->fetched_us && probe->status_us<=probe->reply_us;
    printf("MTK_RTT seq=%u local_us=%llu after_us=%llu pid=%u txs_us=%lld reply_us=%lld write_us=%llu errors=%u rate=0x%04x\n",
        key&65535,(unsigned long long)local,(unsigned long long)after,probe->pid,
        ordered?(long long)(probe->status_us-probe->fetched_us):-1LL,
        ordered?(long long)(probe->reply_us-probe->status_us):-1LL,
        (unsigned long long)(now-probe->reply_us),probe->errors,probe->rate);
    return written;
}

/* The normal path writes the already assembled utun datagram exactly once.
 * Enqueue a full copy only when the socket applies backpressure. */
static int deliver_input(int fd,const uint8_t *packet,size_t size){
    if(!delivery.count){
        ssize_t written=deliver_packet(fd,packet,size);
        if(written==(ssize_t)size){
            delivery.delivered++;
            direct_delivery++;
            return 0;
        }
        if(written>=0 || !link_write_would_block(errno))return -1;
        fast_backpressure++;
    }
    if(!delivery_push(&delivery,packet,size))return 0;
    queued_delivery++;
    return delivery_flush(&delivery,fd,deliver_packet)?-1:0;
}

static void report_delivery(void){
    if(adaptive.code)
        printf("MTK_ADAPT mbps=%u code=0x%04x max_mbps=%u samples=%u matched=%u accepted=%u errors=%u expired=%u mismatch=%u changes=%u up=%u down=%u pending=%u\n",
               rate_mbps(adaptive.code),adaptive.code,rate_mbps(adaptive.max_code),
               adaptive.samples,adaptive.matched,adaptive.accepted,adaptive.errors,adaptive.expired,
               adaptive.mismatched,adaptive.changes,adaptive.upshifts,adaptive.downshifts,
               adaptive.pending!=0);
    printf("转发统计 排队=%u 峰值=%u 写入受阻=%llu 丢弃=%llu TX等待=%llu TX轮询=%llu TX最长轮询=%u\n",
        delivery.count,delivery.peak,delivery.blocked,delivery.dropped,
        tx_waits,tx_polls,tx_peak);
    printf("MTK_IO tx_bytes=%llu rx_bytes=%llu delivered_bytes=%llu direct=%llu queued=%llu fast_blocked=%llu tx_spins=%llu\n",
        io_stats.tx_bytes,io_stats.rx_bytes,io_stats.delivered_bytes,direct_delivery,queued_delivery,
        fast_backpressure,tx_spins);
}
static SCDynamicStoreRef store;
static int service_lock=-1;
static char stop_path[80];
static const char *menu_stop;

static int stop_requested(int tick){
    if(!stopping && tick%100==0 &&
       (access(stop_path,F_OK)==0 || (menu_stop && access(menu_stop,F_OK)==0)))
        stopping=1;
    return stopping;
}

static int bridge_lock=-1;

static void release_service(void){
    unlink(stop_path);
    unlink("/var/run/mt7922-online.pid");
    if(service_lock>=0){close(service_lock);service_lock=-1;}
    /* 永不 unlink /var/run/mt7922-bridge.lock，避免 flock inode 竞态导致双进程并发进入 RTW89Bridge。 */
    if(bridge_lock>=0){close(bridge_lock);bridge_lock=-1;}
}

static int claim_service(void){
    const char *lock_path="/var/run/mt7922-bridge.lock";
    for(int tries=0;tries<4;tries++){
        int fd=open(lock_path,O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
        if(fd<0)return -1;
        if(flock(fd,LOCK_EX|LOCK_NB)<0){close(fd);return -1;}
        struct stat st_fd,st_path;
        if(fstat(fd,&st_fd)==0 && lstat(lock_path,&st_path)==0 &&
           st_fd.st_dev==st_path.st_dev && st_fd.st_ino==st_path.st_ino){
            bridge_lock=fd;
            break;
        }
        close(fd);
    }
    if(bridge_lock<0)return -1;
    service_lock=open("/var/run/mt7922-online.pid",O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
    if(service_lock<0){close(bridge_lock);bridge_lock=-1;return -1;}
    snprintf(stop_path,sizeof stop_path,"/var/run/mt7922-stop-%d",getpid());
    unlink(stop_path);
    menu_stop=getenv("MTK_CANCEL_PATH");
    if(atexit(release_service) || ftruncate(service_lock,0) ||
       dprintf(service_lock,"%d\n",getpid())<0)return -1;
    return 0;
}

static void stop_link(int signal_number){
    (void)signal_number;
    stopping=1;
}

static void online_receive(const uint8_t *frame,size_t size){
    if(!connected || disconnected)return;
    uint8_t packet[LINK_MTU+4];
    size_t length;
    enum link_event event=link_receive(&wifi,&lease,frame,size,packet+4,&length);
    if(event==LINK_INPUT || event==LINK_GATEWAY || event==LINK_REPLY){
        if(watchdog.enabled)watch_activity();
        keepalive_activity(&keepalive,link_now);
        if(event==LINK_GATEWAY && keepalive.sent)keepalive.replies++;
    }
    if(event==LINK_DOWN){
        disconnected=1;
        ap_disconnect=1;
    }
    if(event==LINK_REPLY){
        memcpy(arp_pending,packet+4,length);
        arp_ready=1;
    }
    if(event==LINK_INPUT && tunnel>=0){
        uint32_t key;
        if(measure_gateway && gateway_echo(packet+4,length,lease.router,0,&key)){
            struct gateway_probe *probe=&probes[key%PROBE_SLOTS];
            if(probe->key==key && !probe->reply_us){
                probe->reply_us=probe_time();
                trace_gateway("rx",probe);
            }
        }
        uint32_t family=htonl(AF_INET);
        memcpy(packet,&family,4);
        online_account_nic_rx(&io_stats,length);
        if(deliver_input(tunnel,packet,length+4))disconnected=1;
    }
}

static int run_network_command(char *const argv[]){
    pid_t child=fork();
    if(child<0)return -1;
    if(!child){
        execv(argv[0],argv);
        _exit(127);
    }
    int status;
    while(waitpid(child,&status,0)<0)if(errno!=EINTR)return -1;
    return WIFEXITED(status) && !WEXITSTATUS(status)?0:-1;
}

static int publish_network(char *name,char *address,char *gateway,char *dns){
    store=SCDynamicStoreCreate(NULL,CFSTR("MT7922"),NULL,NULL);
    if(!store)return -1;
    CFStringRef xml=CFStringCreateWithFormat(NULL,NULL,CFSTR(
        "<plist version=\"1.0\"><dict><key>InterfaceName</key><string>%s</string>"
        "<key>Addresses</key><array><string>%s</string></array>"
        "<key>DestAddresses</key><array><string>%s</string></array>"
        "<key>Router</key><string>%s</string><key>OverridePrimary</key><integer>1</integer>"
        "</dict></plist>"),name,address,gateway,gateway);
    if(!xml)return -1;
    CFDataRef bytes=CFStringCreateExternalRepresentation(NULL,xml,kCFStringEncodingUTF8,0);
    CFRelease(xml);
    if(!bytes)return -1;
    CFPropertyListRef ipv4=CFPropertyListCreateWithData(NULL,bytes,0,NULL,NULL);
    CFRelease(bytes);
    if(!ipv4)return -1;
    int ok=SCDynamicStoreAddTemporaryValue(store,CFSTR("State:/Network/Service/MT7922/IPv4"),ipv4);
    CFRelease(ipv4);
    if(!ok)return -1;
    CFStringRef server=CFStringCreateWithCString(NULL,dns,kCFStringEncodingASCII);
    if(!server)return -1;
    const void *servers[]={server};
    CFArrayRef list=CFArrayCreate(NULL,servers,1,&kCFTypeArrayCallBacks);
    CFRelease(server);
    if(!list)return -1;
    const void *keys[]={CFSTR("ServerAddresses")}, *values[]={list};
    CFDictionaryRef settings=CFDictionaryCreate(NULL,keys,values,1,
        &kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    CFRelease(list);
    if(!settings)return -1;
    ok=SCDynamicStoreAddTemporaryValue(store,CFSTR("State:/Network/Service/MT7922/DNS"),settings);
    CFRelease(settings);
    return ok?0:-1;
}

static int open_link(int primary){
    tunnel=socket(PF_SYSTEM,SOCK_DGRAM,SYSPROTO_CONTROL);
    if(tunnel<0 || fcntl(tunnel,F_SETFD,FD_CLOEXEC)<0)return -1;
    struct ctl_info control={0};
    strlcpy(control.ctl_name,UTUN_CONTROL_NAME,sizeof control.ctl_name);
    if(ioctl(tunnel,CTLIOCGINFO,&control)<0)return -1;
    struct sockaddr_ctl endpoint={.sc_len=sizeof endpoint,.sc_family=AF_SYSTEM,
        .ss_sysaddr=AF_SYS_CONTROL,.sc_id=control.ctl_id};
    if(connect(tunnel,(struct sockaddr *)&endpoint,sizeof endpoint)<0 ||
       fcntl(tunnel,F_SETFL,O_NONBLOCK)<0)return -1;
    char name[IFNAMSIZ]={0},address[INET_ADDRSTRLEN],gateway[INET_ADDRSTRLEN],dns[INET_ADDRSTRLEN];
    socklen_t length=sizeof name;
    if(getsockopt(tunnel,SYSPROTO_CONTROL,UTUN_OPT_IFNAME,name,&length)<0 ||
       !inet_ntop(AF_INET,lease.address,address,sizeof address) ||
       !inet_ntop(AF_INET,lease.router,gateway,sizeof gateway) ||
       !inet_ntop(AF_INET,lease.dns,dns,sizeof dns))return -1;
    char *setup[]={"/sbin/ifconfig",name,"inet",address,gateway,"netmask","255.255.255.255","mtu","1500","up",NULL};
    if(run_network_command(setup))return -1;
    if(primary){
        if(!lease.dns[0] || lease.dns[0]>=224 || lease.dns[0]==127 ||
           publish_network(name,address,gateway,dns))return -1;
    }else{
        char *route[]={"/sbin/route","-n","add","-inet","default","-ifscope",name,"-interface",name,NULL};
        if(run_network_command(route))return -1;
    }
    printf("接口 %s 地址 %s 网关 %s DNS %s 模式 %s，等待实际流量，Ctrl+C 退出\n",
        name,address,gateway,dns,primary?"系统 IPv4":"限定接口");
    return 0;
}

static uint64_t now_seconds(void){
    struct timespec stamp;
    if(clock_gettime(CLOCK_MONOTONIC,&stamp) || stamp.tv_sec<0)return UINT64_MAX;
    return (uint64_t)stamp.tv_sec;
}

static int forward_link(int primary){
    if(!lease_ready(&lease)){puts("租约缺少有效网关或子网");return 25;}
    uint64_t start=now_seconds(), report=0, checked=0;
    struct lease_clock lease_time={0};
    unsigned stop_tick=0, clock_jumps=0;
    keepalive=(struct idle_keepalive){0};
    link_now=0;
    time_t wall_start=time(NULL);
    renew_init(&renew,0,lease.seconds);
    if(start==UINT64_MAX || wall_start<0)return 32;
    uint8_t frame[LINK_HEADER+LINK_MTU],packet[LINK_MTU+5];
    struct sniffer_req mode={.tag=0,.len=8,.enable=0};
    if(mcu_uni2(0x00020024u,7,&mode,sizeof mode,"station_rx"))return 26;
    for(int attempt=0;attempt<7 && !wifi.resolved && !stopping;attempt++){
        if(attempt==3){
            puts("普通接收模式未收到网关回复，恢复关联阶段接收模式");
            mode.enable=1;
            if(mcu_uni2(0x00020024u,7,&mode,sizeof mode,"restore_rx"))return 26;
        }
        link_arp(frame,&lease,NULL,lease.router);
        if(tx_send_frame(frame,60,0,"arp"))return 26;
        for(int tick=0;tick<800 && !wifi.resolved && !stop_requested(tick);tick++){
            pump(NULL);
            if(io_error || disconnected)return 27;
            usleep(1000);
        }
    }
    if(stop_requested(0))return 0;
    if(!wifi.resolved){puts("未收到网关 ARP 应答，未发布网络");return menu_stop?37:26;}
    if(open_link(primary)){perror("接口或网络配置失败");return 28;}
    struct scoped_rate_control rate_control;
    if(scoped_rate_control_init(&rate_control,!primary,getenv("MTK_SCOPED_RATE_TEST"),menu_stop)){
        puts("限定速率诊断缺少安全的标记基准路径");
        return 32;
    }
    measure_gateway=!primary;
    const char *recover=getenv("MTK_RECONNECT");
    int watch_enabled=primary && menu_stop && recover && !strcmp(recover,"1");
    const char *queue_test=primary?NULL:getenv("MTK_QUEUE_TEST");
    if(!rate_control.enabled && !queue_test && !getenv("MTK_DATA_RATE") && g_data_rate==RATE_NORMAL)
        rate_init(&adaptive,RATE_NORMAL,RATE_MAX_AUTO,probe_time());
    printf("MTK_DATA_MODE adaptive=%u code=0x%04x\n",adaptive.code!=0,g_data_rate);
    if(adaptive.code)
        printf("MTK_RATE_STATE mbps=%u code=0x%04x max_mbps=%u mode=legacy-ofdm source=adaptive\n",
               rate_mbps(adaptive.code),adaptive.code,rate_mbps(adaptive.max_code));
    struct pollfd wait_input={.fd=tunnel,.events=POLLIN};
    while(!stopping){
        uint64_t stamp=now_seconds();
        time_t wall=time(NULL);
        if(stamp==UINT64_MAX || wall<0)return 32;
        if(stop_requested((int)(stop_tick++%100)))break;
        uint64_t now=lease_elapsed(&lease_time,stamp>=start?stamp-start:UINT64_MAX,
            wall>=wall_start?(uint64_t)(wall-wall_start):UINT64_MAX);
        if(lease_time.pending){
            printf("MTK_CLOCK_RECHECK elapsed=%llu candidate=%llu\n",
                (unsigned long long)now,(unsigned long long)lease_time.pending);
            usleep(10000);
            continue;
        }
        if(lease_time.jumps!=clock_jumps){
            clock_jumps=lease_time.jumps;
            printf("MTK_CLOCK_REBASE elapsed=%llu raw=%llu jumps=%u\n",
                (unsigned long long)now,(unsigned long long)lease_time.last_raw,clock_jumps);
        }
        if(now!=checked){
            checked=now;
            link_now=now;
            if(queue_test){
                unsigned queue=access(queue_test,F_OK)==0?1:3;
                if(g_qidx!=queue){
                    g_qidx=queue;
                    printf("MTK_QUEUE %u\n",queue);
                }
            }
            scoped_rate_control_poll(&rate_control);
            if(!watchdog.enabled && keepalive_due(&keepalive,now)){
                link_arp(frame,&lease,NULL,lease.router);
                memcpy(frame+16,wifi.gateway,6);
                printf("MTK_KEEPALIVE sent=%u replies=%u idle=%llu\n",
                    keepalive.sent,keepalive.replies,(unsigned long long)(now-keepalive.last_rx));
                if(tx_send_frame(frame,60,0,"keepalive"))return 30;
            }
        }
        if(interval_passed(now,renew.origin,renew.duration)){
            printf("租约到期，已过 %llu 秒，租期 %u 秒\n",
                (unsigned long long)(now-renew.origin),renew.duration);
            return 29;
        }
        {
            enum renew_action ra=renew_tick(&renew,&lease,now);
            if(ra==RENEW_SEND_UNICAST || ra==RENEW_SEND_BROADCAST){
                size_t rlen=make_renew_packet(&renew,&lease,wifi.gateway,frame,sizeof frame);
                if(rlen){
                    printf("MTK_DHCP_RENEW send mode=%s attempt=%u age=%llu duration=%u\n",
                        ra==RENEW_SEND_UNICAST?"unicast":"broadcast",
                        renew.attempts,(unsigned long long)(now-renew.origin),renew.duration);
                    fflush(stdout);
                    if(tx_send_frame(frame,(uint32_t)rlen,0,"dhcp_renew"))return 30;
                }
            }else if(ra==RENEW_OK){
                printf("MTK_DHCP_RENEW ok count=%u duration=%u\n",renew.renewals,renew.duration);
                fflush(stdout);
            }else if(ra==RENEW_REVOKE){
                puts("MTK_DHCP_RENEW nak");
                return watch_enabled?40:29;
            }else if(ra==RENEW_RECONFIGURE){
                puts("MTK_DHCP_RENEW changed");
                return watch_enabled?40:29;
            }
        }
        if(delivery.count && delivery_flush(&delivery,tunnel,deliver_packet))return 31;
        unsigned processed=pump(NULL);
        if(disconnected || io_error){
            if(primary && ap_disconnect && !io_error && menu_stop && !stop_requested(0)){
                puts("MTK_LINK_LOST ap_disconnect");
                return 40;
            }
            return 27;
        }
        if(watch_enabled && !watchdog.enabled)watch_start(&watchdog,now);
        if(watchdog.enabled && now!=watchdog.now){
            unsigned previous=watchdog.errors;
            enum watch_action action=watch_tick(&watchdog,now,RATE_ROBUST);
            if(previous!=watchdog.errors)printf("MTK_WATCH_RESET\n");
            if(action!=WATCH_WAIT && stop_requested(0))break;
            if(action==WATCH_LOST){
                puts("MTK_LINK_LOST silent");
                return 40;
            }
            if(action==WATCH_SEND){
                link_arp(frame,&lease,NULL,lease.router);
                memcpy(frame+16,wifi.gateway,6);
                unsigned pid=watchdog.pending;
                printf("MTK_WATCH probe=%u streak=%u\n",pid,watchdog.errors);
                if(tx_send_tagged(frame,60,0,"watch",(uint8_t)pid))return 30;
                if(io_error || disconnected)continue;
            }
        }
        if(arp_ready){
            arp_ready=0;
            if(tx_send_frame(arp_pending,60,0,"arp"))return 30;
        }
        if(eapol_tx_len){
            size_t en=eapol_tx_len; eapol_tx_len=0;
            if(tx_send_frame(eapol_tx,(uint32_t)en,0,"eapol"))return 30;
        }
        ssize_t count=read(tunnel,packet,sizeof packet);
        if(count<0){
            if(errno!=EAGAIN && errno!=EINTR)return 31;
            if(!processed){
                int ready=poll(&wait_input,1,1);
                if(ready<0 && errno!=EINTR)return 31;
                if(ready>0 && (wait_input.revents&(POLLERR|POLLHUP|POLLNVAL)))return 31;
            }
        }else if(count==0)return 31;
        else if(count>=24 && net32(packet)==AF_INET && !memcmp(packet+16,lease.address,4)){
            uint64_t read_us=measure_gateway?probe_time():0;
            size_t size=link_ip_size(packet+4,count-4);
            if(size && size==(size_t)count-4){
                link_header(frame,&lease,wifi.gateway,0x800);
                memcpy(frame+LINK_HEADER,packet+4,size);
                uint32_t key=0;
                struct gateway_probe *probe=NULL;
                uint8_t pid=0;
                if(adaptive.code){
                    uint32_t before=adaptive.code;
                    unsigned changes=adaptive.changes, expired=adaptive.expired;
                    pid=rate_sample(&adaptive,probe_time());
                    if(adaptive.changes!=changes){
                        g_data_rate=adaptive.code;
                        printf("MTK_RATE_CHANGE from=%u to=%u code=0x%04x reason=%s matched=%u accepted=%u errors=%u\n",
                               rate_mbps(before),rate_mbps(g_data_rate),g_data_rate,
                               rate_reason_name(adaptive.reason),adaptive.matched,adaptive.accepted,adaptive.errors);
                    }else if(adaptive.expired!=expired){
                        printf("MTK_RATE_SAMPLE mbps=%u code=0x%04x status=lost expired=%u streak=%u\n",
                               rate_mbps(adaptive.code),adaptive.code,adaptive.expired,
                               adaptive.timeout_streak);
                    }
                }
                if(!pid && measure_gateway && gateway_echo(packet+4,size,lease.router,1,&key)){
                    unsigned slot=key%PROBE_SLOTS;
                    probe=&probes[slot];
                    *probe=(struct gateway_probe){.key=key,.read_us=read_us};
                    if(next_pid<PROBE_END){
                        probe->pid=next_pid++;
                        pid_slot[probe->pid]=slot;
                    }
                    pid=(uint8_t)probe->pid;
                }
                int sent=tx_send_tagged(frame,LINK_HEADER+size,0,"ipv4",pid);
                if(sent)return 30;
                online_account_nic_tx(&io_stats,sent,size);
                if(probe){
                    probe->fetched_us=probe_time();
                    trace_gateway("sent",probe);
                }
                sent_ip++;
            }
        }
        if(interval_passed(now,report,10)){
            printf("IPv4 累计发送 %llu 收到 %llu 去重 %u\n",sent_ip,delivery.delivered,wifi.duplicates);
            report_delivery();
            report=now;
        }
    }
    return 0;
}

static int run_online(int primary){
    connected=1;
    g_txstatus=0;
    int result=forward_link(primary);
    connected=0;
    memset(&renew,0,sizeof renew);
    if(store){CFRelease(store);store=NULL;}
    if(tunnel>=0){
        if(close(tunnel) && result==40)result=31;
        tunnel=-1;
    }
    printf("接口已关闭，IPv4 发送 %llu 收到 %llu\n",sent_ip,delivery.delivered);
    report_delivery();
    return result;
}
