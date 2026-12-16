#include <stdio.h>
#include "src/lease.h"
#define TEST(x) do{if(!(x)){fprintf(stderr,"租约测试失败，行号 %d\n",__LINE__);return 1;}}while(0)
static void response(uint8_t *f,const struct transaction *t,unsigned kind){
    memset(f,0,360);f[0]=8;f[1]=2;memcpy(f+4,t->local,6);memcpy(f+10,t->ap,6);
    memcpy(f+24,snap,8);
    uint8_t *ip=f+32,*u=ip+20,*b=u+8;
    ip[0]=0x45;put16(ip+2,328);ip[8]=64;ip[9]=17;put16(ip+10,fold16(sum16(ip,20)));
    put16(u,67);put16(u+2,68);put16(u+4,308);
    b[0]=2;b[1]=1;b[2]=6;memcpy(b+4,t->xid,4);memcpy(b+28,t->local,6);
    memcpy(b+16,(uint8_t[]){192,0,2,7},4);memcpy(b+236,cookie,4);
    const uint8_t opts[]={53,1,(uint8_t)kind,54,4,192,0,2,1,51,4,0,0,14,16,255};
    memcpy(b+240,opts,sizeof opts);
}
#include "tests/dhcp_cases.h"
int main(void){
    struct transaction t={.stage=DISCOVERING,.xid={1,2,3,4},.ap={0,1,2,3,4,5},.local={2,7,8,9,10,11}};
    uint8_t p[360];
    TEST(make_packet(&t,p,359)==0);
    TEST(make_packet(&t,p,sizeof p)==360 && net16(p+34)==328 && net16(p+56)==308);
    TEST(!udp_check(p+32,p+52,308) && !fold16(sum16(p+32,20)));
    TEST(p[310]==255 && p[300]==53 && p[302]==1);
    TEST(net16(p+70)==0x8000);
    struct transaction mixed=t;
    mixed.prefer_unicast=1;
    response(p,&mixed,2);memcpy(p+4,broadcast,6);
    accept_reply(&mixed,p,360);TEST(mixed.stage==OFFERED && mixed.reply_broadcast);
    mixed.stage=REQUESTING;
    TEST(make_packet(&mixed,p,sizeof p)==360 && !net16(p+70) && !udp_check(p+32,p+52,308));
    response(p,&mixed,2);accept_reply(&mixed,p,360);
    response(p,&mixed,5);p[308]^=1;accept_reply(&mixed,p,360);
    TEST(mixed.wrong_server==1 && !memcmp(mixed.wrong_server_ip,(uint8_t[]){192,0,2,0},4));
    response(p,&mixed,5);p[79]^=1;accept_reply(&mixed,p,360);
    response(p,&mixed,5);memset(p+311,0,4);accept_reply(&mixed,p,360);
    TEST(mixed.stage==REQUESTING && mixed.extra_offers==1 && mixed.wrong_server==1 &&
         mixed.wrong_address==1 && mixed.no_duration==1);
    response(p,&mixed,5);accept_reply(&mixed,p,360);
    TEST(mixed.stage==CONFIRMED && !mixed.reply_broadcast);
    response(p,&t,5);
    accept_reply(&t,p,360);accept_reply(&t,p,360);
    TEST(t.stage==DISCOVERING && lease_result(t.stage)==18);
    response(p,&t,2);
    for(unsigned i=0;i<360;i++){accept_reply(&t,p,i);TEST(t.stage==DISCOVERING);}
    unsigned pos[]={4,10,32,34,42,52,56,64,88,296,301,303,315};
    for(size_t i=0;i<sizeof pos/sizeof pos[0];i++){
        p[pos[i]]^=1;accept_reply(&t,p,360);TEST(t.stage==DISCOVERING);p[pos[i]]^=1;
    }
    accept_reply(&t,p,360);TEST(t.stage==OFFERED);
    response(p,&t,5);accept_reply(&t,p,360);TEST(t.stage==OFFERED);
    t.stage=REQUESTING;
    TEST(make_packet(&t,p,sizeof p)==360 && p[302]==3 && p[303]==50 && p[309]==54 && p[322]==255);
    TEST(!memcmp(p+305,t.address,4) && !memcmp(p+311,t.server,4) && !udp_check(p+32,p+52,308));
    response(p,&t,5);
    unsigned bad[]={10,64,76,88,305,310,313,314};
    for(size_t i=0;i<sizeof bad/sizeof bad[0];i++){
        unsigned k=bad[i];uint8_t old=p[k];p[k]=k==310?255:0;
        if(k==313 || k==314){p[313]=0;p[314]=0;}else if(old==p[k])p[k]=1;
        accept_reply(&t,p,360);TEST(t.stage==REQUESTING);response(p,&t,5);
    }
    TEST(lease_result(t.stage)==19);
    struct transaction refused=t;
    response(p,&refused,6);accept_reply(&refused,p,360);TEST(lease_result(refused.stage)==20);
    response(p,&t,5);put16(p+58,udp_check(p+32,p+52,308));accept_reply(&t,p,360);
    TEST(t.stage==CONFIRMED && !lease_result(t.stage) && t.seconds==3600);
    response(p,&t,6);accept_reply(&t,p,360);TEST(t.stage==CONFIRMED);
    struct network a={.valid=1,.channel=1};memcpy(a.addr,t.ap,6);
    TEST(same_ap(&a,p,360,"A"));p[10]^=2;TEST(!same_ap(&a,p,360,"A"));
    TEST(!memcmp(a.addr,t.ap,6));
    TEST(!dhcp_fault_cases());
    /* RFC 2131 T1/T2 后台自动续租测试：单播续租、错配拒绝、T2 广播重绑、NAK 撤销、地址变更触发重配 */
    struct lease_renew rn;
    renew_init(&rn,0,3600);
    uint8_t gw_mac[6]={0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    TEST(renew_tick(&rn,&t,0)==RENEW_WAIT && renew_tick(&rn,&t,1799)==RENEW_WAIT);
    TEST(renew_tick(&rn,&t,1800)==RENEW_SEND_UNICAST && rn.state==RENEW_RENEWING && rn.attempts==1);
    TEST(make_renew_packet(&rn,&t,gw_mac,p,sizeof p)==360);
    TEST(!memcmp(p+16,gw_mac,6) && !memcmp(p+44,t.address,4) && !memcmp(p+48,t.server,4));
    TEST(!memcmp(p+72,t.address,4) && p[70]==0x00 && p[302]==3 && p[303]==55 && !udp_check(p+32,p+52,308));
    /* 构造续租 ACK（错 xid 与错 server 均应被忽略） */
    struct transaction rt=t; memcpy(rt.xid,rn.xid,4);
    response(p,&rt,5); p[64]^=1; accept_renew_reply(&rn,&t,p,360); TEST(rn.state==RENEW_RENEWING);
    response(p,&rt,5); p[305]^=1; put16(p+58,0); accept_renew_reply(&rn,&t,p,360); TEST(rn.state==RENEW_RENEWING);
    /* 正确单播 ACK -> 续租成功，基准重置为 1805 */
    response(p,&rt,5); p[313]=0x1c; p[314]=0x20; put16(p+58,0); /* 7200s */
    accept_renew_reply(&rn,&t,p,360); TEST(rn.state==RENEW_ACKED);
    TEST(renew_tick(&rn,&t,1805)==RENEW_OK && rn.renewals==1 && rn.origin==1805 && rn.duration==7200 && t.seconds==7200);
    TEST(renew_tick(&rn,&t,1805+3599)==RENEW_WAIT);
    /* T1 未应答进入 T2 Rebind（广播，允许新服务器应答） */
    TEST(renew_tick(&rn,&t,1805+3600)==RENEW_SEND_UNICAST);
    TEST(renew_tick(&rn,&t,1805+6300)==RENEW_SEND_BROADCAST && rn.state==RENEW_REBINDING);
    TEST(make_renew_packet(&rn,&t,gw_mac,p,sizeof p)==360);
    TEST(!memcmp(p+16,broadcast,6) && p[48]==255 && p[49]==255 && p[50]==255 && p[51]==255 && p[70]==0x80);
    memcpy(rt.xid,rn.xid,4);
    response(p,&rt,5); p[305]=10; p[306]=0; p[307]=0; p[308]=99; put16(p+58,0);
    accept_renew_reply(&rn,&t,p,360);
    TEST(renew_tick(&rn,&t,1805+6310)==RENEW_OK && rn.renewals==2 && t.server[3]==99);
    /* DHCPNAK 立即触发撤销 */
    TEST(renew_tick(&rn,&t,1805+6310+1800)==RENEW_SEND_UNICAST);
    memcpy(rt.xid,rn.xid,4); memcpy(rt.server,t.server,4);
    response(p,&rt,6); p[305]=10; p[306]=0; p[307]=0; p[308]=99; put16(p+58,0);
    accept_renew_reply(&rn,&t,p,360);
    TEST(renew_tick(&rn,&t,1805+6310+1801)==RENEW_REVOKE);
    /* IP 变更触发重配 */
    renew_init(&rn,0,3600);
    TEST(renew_tick(&rn,&t,1800)==RENEW_SEND_UNICAST);
    memcpy(rt.xid,rn.xid,4);
    response(p,&rt,5); p[305]=10; p[306]=0; p[307]=0; p[308]=99; p[79]=200; put16(p+58,0);
    accept_renew_reply(&rn,&t,p,360);
    TEST(renew_tick(&rn,&t,1801)==RENEW_RECONFIGURE);
    puts("PASS DHCP T1/T2 auto-renew, rebind, NAK revoke and IP change detection");
    puts("地址分配状态、报文长度、校验和、目标锁定、截断及错配测试通过");
    return 0;
}
