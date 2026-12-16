#ifndef MTK_LEASE_H
#define MTK_LEASE_H
#include "mtk_review.h"
/* 仅为本机开放网络关联后的单次地址分配验证，不配置系统接口。 */
enum stage { IDLE, DISCOVERING, OFFERED, REQUESTING, CONFIRMED, REFUSED };
struct transaction {
    enum stage stage;
    uint8_t xid[4], local[6], ap[6], address[4], server[4], mask[4], router[4], dns[4];
    uint32_t seconds;
    unsigned prefer_unicast,reply_broadcast;
    unsigned extra_offers,wrong_server,wrong_address,no_duration;
    uint8_t wrong_server_ip[4];
    unsigned rx_candidates,rx_matched; /* 每次发送后通过 UDP 校验、再匹配事务的报文数 */
};
static unsigned net16(const uint8_t *v){return ((unsigned)v[0]<<8)|v[1];}
static uint32_t net32(const uint8_t *v){return ((uint32_t)net16(v)<<16)|net16(v+2);}
static void put16(uint8_t *p,unsigned n){p[0]=(uint8_t)(n>>8);p[1]=(uint8_t)n;}
static uint32_t sum16(const uint8_t *p,size_t n){
    uint32_t sum=0;
    while(n>=2){sum+=net16(p);p+=2;n-=2;}
    if(n) sum+=(unsigned)*p<<8;
    return sum;
}
static uint16_t fold16(uint32_t sum){
    while(sum>65535) sum=(sum&65535)+(sum>>16);
    return (uint16_t)~sum;
}
static uint16_t udp_check(const uint8_t *ip,const uint8_t *u,unsigned n){
    return fold16(sum16(ip+12,8)+17+n+sum16(u,n));
}
static const uint8_t snap[8]={0xaa,0xaa,3,0,0,0,8,0};
static const uint8_t cookie[4]={99,130,83,99};
static const uint8_t broadcast[6]={255,255,255,255,255,255};
static int same_ap(const struct network *a,const uint8_t *f,size_t n,const char *name){
    if(!a->valid || n<24) return 0;
    if(f[0]==0x80 || f[0]==0x50){
        struct network v={0};
        return choose_network(&v,f,n,name) && v.channel==a->channel && !memcmp(v.addr,a->addr,6);
    }
    /* 普通数据只用于复核已锁定的发射端，禁止用其他地址改写目标。 */
    return (f[0]&15)==8 && (f[1]&3)==2 && !memcmp(f+10,a->addr,6);
}
static size_t make_packet(struct transaction *t,uint8_t *f,size_t cap){
    if(cap<360 || (t->stage!=DISCOVERING && t->stage!=REQUESTING)) return 0;
    memset(f,0,360);
    f[0]=8; f[1]=1;
    memcpy(f+4,t->ap,6);memcpy(f+10,t->local,6);memcpy(f+16,broadcast,6);
    memcpy(f+24,snap,8);
    uint8_t *ip=f+32,*u=ip+20,*b=u+8;
    ip[0]=0x45;ip[8]=64;ip[9]=17;memset(ip+16,255,4);
    put16(u,68);put16(u+2,67);
    b[0]=1;b[1]=1;b[2]=6;memcpy(b+4,t->xid,4);
    /* Only change the BOOTP reply preference. DISCOVER and REQUEST still broadcast. */
    b[10]=t->prefer_unicast?0:0x80;
    memcpy(b+28,t->local,6);memcpy(b+236,cookie,4);
    size_t i=240;
    b[i++]=53;b[i++]=1;b[i++]=t->stage==DISCOVERING?1:3;
    if(t->stage==REQUESTING){
        b[i++]=50;b[i++]=4;memcpy(b+i,t->address,4);i+=4;
        b[i++]=54;b[i++]=4;memcpy(b+i,t->server,4);i+=4;
    }
    const uint8_t params[]={55,5,1,3,6,51,54,255};
    memcpy(b+i,params,sizeof params);i+=sizeof params;
    if(i<300)i=300;
    unsigned size=(unsigned)i+8;
    put16(u+4,size);put16(ip+2,size+20);
    put16(ip+10,fold16(sum16(ip,20)));
    uint16_t check=udp_check(ip,u,size);
    put16(u+6,check?check:65535);
    return 32+20+size;
}
/* 只有本次发现、请求和确认严格对应时，才发布租约。 */
static void accept_reply(struct transaction *t,const uint8_t *f,size_t n){
    if(t->stage!=DISCOVERING && t->stage!=REQUESTING)return;
    if(n<24 || (f[0]!=8 && f[0]!=0x88) || (f[1]&0xc7)!=2 ||
       memcmp(f+10,t->ap,6) || (memcmp(f+4,t->local,6) && memcmp(f+4,broadcast,6)))return;
    size_t off=f[0]==8?24:26;
    if(n<off+28 || memcmp(f+off,snap,8))return;
    const uint8_t *ip=f+off+8;
    unsigned h=(ip[0]&15)*4, total=net16(ip+2);
    if(ip[0]>>4!=4 || h<20 || total>n-off-8 || total<h+8+241 || ip[9]!=17 ||
       (net16(ip+6)&0x3fff) || fold16(sum16(ip,h)))return;
    const uint8_t *u=ip+h;
    unsigned ul=net16(u+4);
    if(net16(u)!=67 || net16(u+2)!=68 || ul!=total-h || (net16(u+6)&&udp_check(ip,u,ul)))return;
    t->rx_candidates++;
    const uint8_t *b=u+8;
    if(b[0]!=2 || b[1]!=1 || b[2]!=6 || memcmp(b+4,t->xid,4) ||
       memcmp(b+28,t->local,6) || memcmp(b+236,cookie,4))return;
    t->rx_matched++;
    const uint8_t *sid=NULL,*mask=NULL,*gw=NULL,*dns=NULL;
    unsigned msg=0,end=0; uint32_t duration=0;
    for(size_t i=240;i<ul-8;){
        unsigned id=b[i++];
        if(id==255){end=1;break;}
        if(!id)continue;
        if(i>=ul-8)return;
        unsigned l=b[i++];
        if(l>ul-8-i)return;
        const uint8_t *v=b+i;
        if(id==53){if(l!=1 || msg || !*v)return;msg=*v;}
        if(id==54){if(l!=4 || sid)return;sid=v;}
        if(id==51){if(l!=4 || duration)return;duration=net32(v);}
        if(id==1 && l==4)mask=v;
        if(id==3 && l>=4 && !(l%4))gw=v;
        if(id==6 && l>=4 && !(l%4))dns=v;
        i+=l;
    }
    if(!end || !sid || !sid[0] || sid[0]>=224)return;
    unsigned group=!memcmp(f+4,broadcast,6);
    if(t->stage==REQUESTING && !memcmp(sid,t->server,4) && msg==6){
        t->reply_broadcast=group;t->stage=REFUSED;return;
    }
    if(t->stage==REQUESTING && msg==2){t->extra_offers++;return;}
    if(t->stage==REQUESTING && msg==5){
        if(memcmp(sid,t->server,4)){memcpy(t->wrong_server_ip,sid,4);t->wrong_server++;return;}
        if(memcmp(b+16,t->address,4)){t->wrong_address++;return;}
        if(!duration){t->no_duration++;return;}
    }
    if(!b[16] || b[16]>=224)return;
    if(t->stage==DISCOVERING && msg==2){
        t->reply_broadcast=group;
        memcpy(t->address,b+16,4);memcpy(t->server,sid,4);t->stage=OFFERED;
    }else if(t->stage==REQUESTING && msg==5){
        if(mask)memcpy(t->mask,mask,4);
        if(gw)memcpy(t->router,gw,4);
        if(dns)memcpy(t->dns,dns,4);
        t->reply_broadcast=group;t->seconds=duration;t->stage=CONFIRMED;
    }
}
static int lease_result(enum stage state){
    if(state==CONFIRMED)return 0;
    if(state==REFUSED)return 20;
    return state==DISCOVERING?18:19;
}
enum lease_send_status { LEASE_SEND_OK, LEASE_SEND_CANCELLED, LEASE_SEND_IO_ERROR, LEASE_SEND_LINK_DOWN };
enum lease_wait_status { LEASE_WAIT_READY, LEASE_WAIT_TIMEOUT, LEASE_WAIT_CANCELLED, LEASE_WAIT_IO_ERROR, LEASE_WAIT_LINK_DOWN };
struct lease_wait_result { enum lease_wait_status status; unsigned elapsed_ms; };
enum lease_event {
    LEASE_EVENT_START, LEASE_EVENT_SEND, LEASE_EVENT_OFFER, LEASE_EVENT_PHASE_TIMEOUT,
    LEASE_EVENT_RESTART, LEASE_EVENT_LIMIT, LEASE_EVENT_CONFIRMED, LEASE_EVENT_REFUSED,
    LEASE_EVENT_TIMEOUT, LEASE_EVENT_CANCELLED, LEASE_EVENT_IO_ERROR, LEASE_EVENT_LINK_DOWN
};
struct lease_run_ops {
    enum lease_wait_status (*guard)(void *context);
    void (*prepare)(struct transaction *t,unsigned transaction,void *context);
    enum lease_send_status (*send)(struct transaction *t,enum stage waiting,unsigned attempt,void *context);
    struct lease_wait_result (*wait)(struct transaction *t,enum stage waiting,unsigned attempt,
                                     unsigned limit_ms,void *context);
    void (*event)(enum lease_event event,const struct transaction *t,unsigned transaction,
                  unsigned attempt,int result,void *context);
    void *context;
};
static const unsigned lease_send_attempts=3;
static const unsigned lease_phase_wait_ms=3000;
static const unsigned lease_total_wait_ms=18000;
static int lease_failure_result(enum lease_wait_status status){
    return status==LEASE_WAIT_CANCELLED?34:status==LEASE_WAIT_LINK_DOWN?27:21;
}
static enum lease_event lease_failure_event(enum lease_wait_status status){
    return status==LEASE_WAIT_CANCELLED?LEASE_EVENT_CANCELLED:
           status==LEASE_WAIT_LINK_DOWN?LEASE_EVENT_LINK_DOWN:LEASE_EVENT_IO_ERROR;
}
static int lease_fail(const struct lease_run_ops *ops,const struct transaction *t,
                      unsigned transaction,unsigned attempt,enum lease_wait_status status){
    int result=lease_failure_result(status);
    if(ops->event)ops->event(lease_failure_event(status),t,transaction,attempt,result,ops->context);
    return result;
}
static int lease_run_controller(struct transaction *t,const struct lease_run_ops *ops,
                                int recover_timeouts,unsigned total_budget_ms){
    if(!t || !ops || !ops->prepare || !ops->send || !ops->wait) return 21;
    unsigned transaction=0, waited=0;
    for(;;){
        enum lease_wait_status guard=ops->guard?ops->guard(ops->context):LEASE_WAIT_READY;
        if(guard!=LEASE_WAIT_READY)return lease_fail(ops,t,transaction,0,guard);
        memset(t,0,sizeof *t);
        ops->prepare(t,transaction,ops->context);
        t->prefer_unicast=0;
        t->stage=DISCOVERING;
        if(ops->event)ops->event(LEASE_EVENT_START,t,transaction,0,0,ops->context);
        for(unsigned phase=0;phase<2;phase++){
            enum stage waiting=phase?REQUESTING:DISCOVERING;
            if(phase && t->stage!=OFFERED)break;
            t->stage=waiting;
            for(unsigned attempt=1;attempt<=lease_send_attempts;attempt++){
                if(t->stage!=waiting)break;
                if(waited>=total_budget_ms){
                    if(ops->event)ops->event(LEASE_EVENT_LIMIT,t,transaction,attempt,lease_result(t->stage),ops->context);
                    break;
                }
                t->rx_candidates=t->rx_matched=0;
                t->extra_offers=t->wrong_server=t->wrong_address=t->no_duration=0;
                memset(t->wrong_server_ip,0,sizeof t->wrong_server_ip);
                enum lease_send_status sent=ops->send(t,waiting,attempt,ops->context);
                if(sent!=LEASE_SEND_OK){
                    enum lease_wait_status status=sent==LEASE_SEND_CANCELLED?LEASE_WAIT_CANCELLED:
                                                  sent==LEASE_SEND_LINK_DOWN?LEASE_WAIT_LINK_DOWN:LEASE_WAIT_IO_ERROR;
                    return lease_fail(ops,t,transaction,attempt,status);
                }
                if(ops->event)ops->event(LEASE_EVENT_SEND,t,transaction,attempt,0,ops->context);
                unsigned limit=total_budget_ms-waited;
                if(limit>lease_phase_wait_ms)limit=lease_phase_wait_ms;
                struct lease_wait_result waited_for=ops->wait(t,waiting,attempt,limit,ops->context);
                waited+=waited_for.elapsed_ms;
                if(waited>total_budget_ms)waited=total_budget_ms;
                if(waited_for.status==LEASE_WAIT_READY)break;
                if(waited_for.status!=LEASE_WAIT_TIMEOUT){
                    return lease_fail(ops,t,transaction,attempt,waited_for.status);
                }
                if(ops->event)ops->event(LEASE_EVENT_PHASE_TIMEOUT,t,transaction,attempt,
                                         waiting==DISCOVERING?18:19,ops->context);
                if(waited>=total_budget_ms){
                    if(ops->event)ops->event(LEASE_EVENT_LIMIT,t,transaction,attempt,lease_result(t->stage),ops->context);
                    break;
                }
            }
            if(t->stage!=OFFERED)break;
            if(ops->event)ops->event(LEASE_EVENT_OFFER,t,transaction,0,0,ops->context);
        }
        int result=lease_result(t->stage);
        if(!result){
            if(ops->event)ops->event(LEASE_EVENT_CONFIRMED,t,transaction,0,0,ops->context);
            return 0;
        }
        if(result==20){
            if(ops->event)ops->event(LEASE_EVENT_REFUSED,t,transaction,0,result,ops->context);
            return result;
        }
        if(recover_timeouts && (result==18 || result==19) && transaction==0 && waited<total_budget_ms){
            enum lease_wait_status next=ops->guard?ops->guard(ops->context):LEASE_WAIT_READY;
            if(next!=LEASE_WAIT_READY)return lease_fail(ops,t,transaction,0,next);
            if(ops->event)ops->event(LEASE_EVENT_RESTART,t,transaction,0,result,ops->context);
            transaction=1;
            continue;
        }
        if(ops->event)ops->event(LEASE_EVENT_TIMEOUT,t,transaction,0,result,ops->context);
        return result;
    }
}
static int lease_disconnect_frame(const struct network *a,const uint8_t *local,
                                  const uint8_t *f,size_t n){
    if(!a->valid || n<26 || (f[0]&3) || (f[0]&0x0c) ||
       ((f[0]&0xf0)!=0xa0 && (f[0]&0xf0)!=0xc0) || (f[1]&3)) return 0;
    return !memcmp(f+4,local,6) && !memcmp(f+10,a->addr,6) && !memcmp(f+16,a->addr,6);
}
/* RFC 2131 T1/T2 后台自动续租状态机（不中断当前连接与 utun 接口）。 */
enum renew_state { RENEW_IDLE, RENEW_RENEWING, RENEW_REBINDING, RENEW_ACKED, RENEW_NAK, RENEW_CHANGED };
enum renew_action { RENEW_WAIT, RENEW_SEND_UNICAST, RENEW_SEND_BROADCAST, RENEW_OK, RENEW_REVOKE, RENEW_RECONFIGURE };
struct lease_renew {
    enum renew_state state;
    uint8_t xid[4], new_server[4];
    uint32_t duration, new_duration;
    uint64_t origin, next_send;
    unsigned attempts, renewals;
};
static void renew_init(struct lease_renew *r,uint64_t now,uint32_t duration){
    memset(r,0,sizeof *r);
    r->origin=now;
    r->duration=duration;
}
static uint64_t renew_t1(uint32_t duration){
    uint64_t t=(uint64_t)duration/2u;
    return t?t:1u;
}
static uint64_t renew_t2(uint32_t duration){
    uint64_t t=((uint64_t)duration*7u)/8u;
    uint64_t t1=renew_t1(duration);
    return t>t1?t:(t1+1u<duration?t1+1u:duration);
}
static uint64_t renew_backoff(uint64_t remaining,uint32_t duration,int rebinding){
    uint64_t step=remaining/2u;
    uint64_t floor_s=duration<300u?(rebinding?10u:15u):(rebinding?30u:60u);
    uint64_t cap_s=rebinding?300u:600u;
    if(step<floor_s)step=floor_s;
    if(step>cap_s)step=cap_s;
    return step;
}
static void renew_next_xid(struct lease_renew *r,uint32_t salt){
    uint32_t v=net32(r->xid);
    v=(v?v:0x524e5731u)^salt^((r->renewals+1u)*0x9e3779b1u)^((r->attempts+1u)*0x85ebca6bu);
    r->xid[0]=(uint8_t)(v>>24); r->xid[1]=(uint8_t)(v>>16);
    r->xid[2]=(uint8_t)(v>>8);  r->xid[3]=(uint8_t)v;
}
static enum renew_action renew_tick(struct lease_renew *r,struct transaction *lease,uint64_t now){
    if(r->state==RENEW_ACKED){
        r->origin=now;
        r->duration=r->new_duration;
        lease->seconds=r->new_duration;
        memcpy(lease->server,r->new_server,4);
        r->state=RENEW_IDLE;
        r->attempts=0;
        r->next_send=0;
        r->renewals++;
        return RENEW_OK;
    }
    if(r->state==RENEW_NAK)return RENEW_REVOKE;
    if(r->state==RENEW_CHANGED)return RENEW_RECONFIGURE;
    if(!r->duration || now<r->origin)return RENEW_WAIT;
    uint64_t age=now-r->origin;
    if(age>=r->duration)return RENEW_WAIT;
    uint64_t t1=renew_t1(r->duration), t2=renew_t2(r->duration);
    if(age<t1)return RENEW_WAIT;
    if(age<t2){
        if(r->state==RENEW_IDLE){
            r->state=RENEW_RENEWING;
            r->attempts=1;
            renew_next_xid(r,(uint32_t)now);
            r->next_send=now+renew_backoff(t2-age,r->duration,0);
            return RENEW_SEND_UNICAST;
        }
        if(r->state==RENEW_RENEWING && now>=r->next_send){
            r->attempts++;
            r->next_send=now+renew_backoff(t2-age,r->duration,0);
            return RENEW_SEND_UNICAST;
        }
        return RENEW_WAIT;
    }
    if(r->state!=RENEW_REBINDING){
        r->state=RENEW_REBINDING;
        r->attempts=1;
        renew_next_xid(r,(uint32_t)now^0x52424e44u);
        r->next_send=now+renew_backoff(r->duration-age,r->duration,1);
        return RENEW_SEND_BROADCAST;
    }
    if(now>=r->next_send){
        r->attempts++;
        r->next_send=now+renew_backoff(r->duration-age,r->duration,1);
        return RENEW_SEND_BROADCAST;
    }
    return RENEW_WAIT;
}
static size_t make_renew_packet(const struct lease_renew *r,const struct transaction *lease,
                                const uint8_t *gateway_mac,uint8_t *f,size_t cap){
    if(cap<360 || (r->state!=RENEW_RENEWING && r->state!=RENEW_REBINDING))return 0;
    int rebind=(r->state==RENEW_REBINDING);
    memset(f,0,360);
    f[0]=8; f[1]=1;
    memcpy(f+4,lease->ap,6);
    memcpy(f+10,lease->local,6);
    memcpy(f+16,rebind?broadcast:gateway_mac,6);
    memcpy(f+24,snap,8);
    uint8_t *ip=f+32,*u=ip+20,*b=u+8;
    ip[0]=0x45;ip[8]=64;ip[9]=17;
    memcpy(ip+12,lease->address,4);
    if(rebind)memset(ip+16,255,4); else memcpy(ip+16,lease->server,4);
    put16(u,68);put16(u+2,67);
    b[0]=1;b[1]=1;b[2]=6;memcpy(b+4,r->xid,4);
    b[10]=rebind?0x80:0x00;
    memcpy(b+12,lease->address,4); /* ciaddr */
    memcpy(b+28,lease->local,6);memcpy(b+236,cookie,4);
    size_t i=240;
    b[i++]=53;b[i++]=1;b[i++]=3; /* DHCPREQUEST (no option 50/54 per RFC 2131 §4.3.6) */
    const uint8_t params[]={55,5,1,3,6,51,54,255};
    memcpy(b+i,params,sizeof params);i+=sizeof params;
    if(i<300)i=300;
    unsigned size=(unsigned)i+8;
    put16(u+4,size);put16(ip+2,size+20);
    put16(ip+10,fold16(sum16(ip,20)));
    uint16_t check=udp_check(ip,u,size);
    put16(u+6,check?check:65535);
    return 32+20+size;
}
static void accept_renew_reply(struct lease_renew *r,const struct transaction *lease,
                               const uint8_t *f,size_t n){
    if(r->state!=RENEW_RENEWING && r->state!=RENEW_REBINDING)return;
    if(n<24 || (f[0]!=8 && f[0]!=0x88) || (f[1]&0xc7)!=2 ||
       memcmp(f+10,lease->ap,6) || (memcmp(f+4,lease->local,6) && memcmp(f+4,broadcast,6)))return;
    size_t off=f[0]==8?24:26;
    if(n<off+28 || memcmp(f+off,snap,8))return;
    const uint8_t *ip=f+off+8;
    unsigned h=(ip[0]&15)*4, total=net16(ip+2);
    if(ip[0]>>4!=4 || h<20 || total>n-off-8 || total<h+8+241 || ip[9]!=17 ||
       (net16(ip+6)&0x3fff) || fold16(sum16(ip,h)))return;
    const uint8_t *u=ip+h;
    unsigned ul=net16(u+4);
    if(net16(u)!=67 || net16(u+2)!=68 || ul!=total-h || (net16(u+6)&&udp_check(ip,u,ul)))return;
    const uint8_t *b=u+8;
    if(b[0]!=2 || b[1]!=1 || b[2]!=6 || memcmp(b+4,r->xid,4) ||
       memcmp(b+28,lease->local,6) || memcmp(b+236,cookie,4))return;
    const uint8_t *sid=NULL,*mask=NULL,*gw=NULL,*dns=NULL;
    unsigned msg=0,end=0; uint32_t duration=0;
    for(size_t i=240;i<ul-8;){
        unsigned id=b[i++];
        if(id==255){end=1;break;}
        if(!id)continue;
        if(i>=ul-8)return;
        unsigned l=b[i++];
        if(l>ul-8-i)return;
        const uint8_t *v=b+i;
        if(id==53){if(l!=1 || msg || !*v)return;msg=*v;}
        if(id==54){if(l!=4 || sid)return;sid=v;}
        if(id==51){if(l!=4 || duration)return;duration=net32(v);}
        if(id==1 && l==4)mask=v;
        if(id==3 && l>=4 && !(l%4))gw=v;
        if(id==6 && l>=4 && !(l%4))dns=v;
        i+=l;
    }
    if(!end || !sid || !sid[0] || sid[0]>=224)return;
    if(r->state==RENEW_RENEWING && memcmp(sid,lease->server,4))return;
    if(msg==6){r->state=RENEW_NAK;return;}
    if(msg!=5 || !duration || !b[16] || b[16]>=224)return;
    if(memcmp(b+16,lease->address,4) ||
       (mask && memcmp(mask,lease->mask,4)) ||
       (gw && memcmp(gw,lease->router,4)) ||
       (dns && memcmp(dns,lease->dns,4))){
        r->state=RENEW_CHANGED;
        return;
    }
    memcpy(r->new_server,sid,4);
    r->new_duration=duration;
    r->state=RENEW_ACKED;
}
#endif
