#ifndef MTK_LINK_WATCH_H
#define MTK_LINK_WATCH_H
#include <stdint.h>

enum { WATCH_FIRST=2, WATCH_END=16, WATCH_IDLE=15, WATCH_GAP=5, WATCH_LIMIT=3 };
enum watch_action { WATCH_WAIT, WATCH_SEND, WATCH_LOST };
struct link_watch {
    uint64_t now, last, sent;
    unsigned enabled, next, pending, errors, rate;
};

static void watch_reset(struct link_watch *watch){
    watch->last=watch->now;
    watch->pending=0;
    watch->errors=0;
}

static void watch_start(struct link_watch *watch,uint64_t now){
    *watch=(struct link_watch){.now=now,.last=now,.enabled=1,.next=WATCH_FIRST};
}

static int watch_feedback(struct link_watch *watch,unsigned pid,uint32_t word){
    if(!watch->enabled || !watch->pending || watch->pending!=pid)return 0;
    unsigned errors=(word>>16)&7;
    if(watch->now<watch->sent || watch->now-watch->sent>=WATCH_GAP ||
       (word&0x3fff)!=watch->rate || errors!=1){
        watch_reset(watch);
    }else{
        watch->pending=0;
        watch->errors++;
    }
    return 1;
}

static enum watch_action watch_tick(struct link_watch *watch,uint64_t now,unsigned rate){
    if(!watch->enabled || now==watch->now)return WATCH_WAIT;
    int gap=now<watch->now || now-watch->now>2;
    watch->now=now;
    if(gap || (watch->pending && now-watch->sent>=WATCH_GAP)){
        watch_reset(watch);
        return WATCH_WAIT;
    }
    if(watch->pending || now-watch->last<WATCH_IDLE || now-watch->sent<WATCH_GAP)return WATCH_WAIT;
    if(watch->errors>=WATCH_LIMIT)return WATCH_LOST;
    watch->sent=now;
    watch->rate=rate;
    watch->pending=watch->next++;
    if(watch->next==WATCH_END)watch->next=WATCH_FIRST;
    return WATCH_SEND;
}
#endif
