#ifndef MTK_LINK_H
#define MTK_LINK_H
#include <errno.h>
#include "lease.h"

enum { LINK_MTU = 1500, LINK_HEADER = 32 };
static int interval_passed(uint64_t now,uint64_t start,uint32_t seconds){
    return now>=start && now-start>=seconds;
}
#ifndef MTK_LINK_TX_TIMING
#define MTK_LINK_TX_TIMING
enum { LINK_TX_POLL_LIMIT = 200, LINK_TX_SPIN_LIMIT = 128 };
static int link_write_would_block(int error){
    return error==EAGAIN || error==ENOBUFS || error==EINTR;
}
/* Preserve the former roughly 400 ms bounded wait while reducing timer wakeups. */
static unsigned link_tx_wait_us(unsigned idle){
    static const unsigned short early[]={25,50,100,200,400,800,1000};
    return idle<sizeof early/sizeof early[0]?early[idle]:2000;
}
#endif
struct lease_clock {
    uint64_t elapsed, last_raw, pending;
    unsigned initialized, jumps;
};
static uint64_t lease_elapsed(struct lease_clock *clock,uint64_t monotonic,uint64_t wall){
    uint64_t raw=monotonic<wall?monotonic:wall;
    if(raw==UINT64_MAX){
        clock->pending=0;
        return clock->elapsed;
    }
    if(!clock->initialized){
        clock->initialized=1;
        clock->last_raw=raw;
        if(raw<=5)clock->elapsed+=raw;
        return clock->elapsed;
    }
    if(raw<=clock->last_raw){
        if(raw<clock->last_raw)clock->last_raw=raw;
        clock->pending=0;
        return clock->elapsed;
    }
    uint64_t delta=raw-clock->last_raw;
    if(delta>5){
        if(!clock->pending || raw<clock->pending || raw-clock->pending>2){
            clock->pending=raw;
            return clock->elapsed;
        }
        clock->last_raw=raw;
        clock->pending=0;
        clock->jumps++;
        return clock->elapsed;
    }
    clock->pending=0;
    clock->last_raw=raw;
    clock->elapsed+=delta;
    return clock->elapsed;
}
enum { KEEPALIVE_IDLE = 45 };
struct idle_keepalive {
    uint64_t last_rx, last_sent;
    unsigned sent, replies;
};
static void keepalive_activity(struct idle_keepalive *ka,uint64_t now){
    ka->last_rx=now;
}
static int keepalive_due(struct idle_keepalive *ka,uint64_t now){
    if(now<ka->last_rx || now-ka->last_rx<KEEPALIVE_IDLE)return 0;
    if(ka->sent && (now<ka->last_sent || now-ka->last_sent<KEEPALIVE_IDLE))return 0;
    ka->last_sent=now;
    ka->sent++;
    return 1;
}
struct link_state {
    uint8_t gateway[6];
    int resolved;
    uint16_t recent[17][32];
    unsigned duplicates;
};

static int lease_ready(const struct transaction *lease){
    uint32_t local=net32(lease->address), router=net32(lease->router);
    uint32_t mask=net32(lease->mask), hosts=~mask;
    return lease->stage==CONFIRMED && lease->seconds && mask && !(hosts&(hosts+1)) &&
           lease->router[0] && lease->router[0]<224 && lease->router[0]!=127 &&
           local!=router && !((local^router)&mask) && (router&hosts) &&
           (router&hosts)!=hosts && (local&hosts) && (local&hosts)!=hosts;
}

static void link_header(uint8_t *frame,const struct transaction *lease,
                        const uint8_t *dest,unsigned type){
    memset(frame,0,LINK_HEADER);
    frame[0]=8;
    frame[1]=1;
    memcpy(frame+4,lease->ap,6);
    memcpy(frame+10,lease->local,6);
    memcpy(frame+16,dest,6);
    memcpy(frame+24,snap,6);
    put16(frame+30,type);
}

static void link_arp(uint8_t frame[60],const struct transaction *lease,
                     const uint8_t *peer,const uint8_t *address){
    link_header(frame,lease,peer?peer:broadcast,0x806);
    uint8_t *arp=frame+LINK_HEADER;
    memset(arp,0,28);
    put16(arp,1);
    put16(arp+2,0x800);
    arp[4]=6;
    arp[5]=4;
    put16(arp+6,peer?2:1);
    memcpy(arp+8,lease->local,6);
    memcpy(arp+14,lease->address,4);
    if(peer)memcpy(arp+18,peer,6);
    memcpy(arp+24,address,4);
}

static size_t link_ip_size(const uint8_t *ip,size_t available){
    if(available<20 || ip[0]>>4!=4)return 0;
    size_t header=(ip[0]&15)*4, total=net16(ip+2);
    if(header<20 || total<header || total>available || total>LINK_MTU ||
       fold16(sum16(ip,header)))return 0;
    return total;
}

enum link_event { LINK_IGNORE, LINK_REPLY, LINK_INPUT, LINK_DOWN, LINK_GATEWAY };
static enum link_event link_receive(struct link_state *state,const struct transaction *lease,
        const uint8_t *frame,size_t size,uint8_t *output,size_t *length){
    *length=0;
    if(size<24 || memcmp(frame+10,lease->ap,6))return LINK_IGNORE;
    int local=!memcmp(frame+4,lease->local,6);
    if(local && size>=26 && !(frame[1]&3) && (frame[0]==0xa0 || frame[0]==0xc0) &&
       !memcmp(frame+16,lease->ap,6))return LINK_DOWN;
    if((frame[0]!=8 && frame[0]!=0x88) || (frame[1]&0xc7)!=2 ||
       (!local && memcmp(frame+4,broadcast,6)) || (frame[22]&15))return LINK_IGNORE;
    size_t offset=frame[0]==8?24:26;
    if(size<offset+8 || (offset==26 && (frame[24]&128)) ||
       memcmp(frame+offset,snap,6))return LINK_IGNORE;
    unsigned type=net16(frame+offset+6);
    const uint8_t *payload=frame+offset+8;
    size-=offset+8;
    if(type==0x806 && size>=28 && net16(payload)==1 && net16(payload+2)==0x800 &&
       payload[4]==6 && payload[5]==4 && unicast_addr(payload+8) &&
       !memcmp(payload+8,frame+16,6) && !memcmp(payload+24,lease->address,4)){
        if(net16(payload+6)==2 && local && !memcmp(payload+18,lease->local,6) &&
           !memcmp(payload+14,lease->router,4)){
            memcpy(state->gateway,payload+8,6);
            state->resolved=1;
            return LINK_GATEWAY;
        }else if(net16(payload+6)==1 && !memcmp(payload+14,lease->router,4)){
            link_arp(output,lease,payload+8,payload+14);
            *length=60;
            return LINK_REPLY;
        }
    }
    if(type!=0x800 || !local || !state->resolved ||
       memcmp(frame+16,state->gateway,6))return LINK_IGNORE;
    size_t total=link_ip_size(payload,size);
    if(!total || memcmp(payload+16,lease->address,4))return LINK_IGNORE;
    unsigned stream=offset==26?(frame[24]&15):16;
    unsigned sequence=le16r(frame+22)>>4;
    uint16_t *last=&state->recent[stream][sequence%32];
    if((frame[1]&8) && *last==sequence+1){
        state->duplicates++;
        return LINK_IGNORE;
    }
    *last=sequence+1;
    memcpy(output,payload,total);
    *length=total;
    return LINK_INPUT;
}
#endif
