#include <assert.h>
#include <stdio.h>
#include "src/link_watch.h"

static enum watch_action advance(struct link_watch *watch,unsigned seconds){
    while(seconds>1){
        assert(watch_tick(watch,watch->now+1,0x4b)==WATCH_WAIT);
        seconds--;
    }
    return watch_tick(watch,watch->now+1,0x4b);
}
static void timeout_probe(struct link_watch *watch){
    unsigned pid=watch->pending;
    assert(pid>=WATCH_FIRST && pid<WATCH_END);
    assert(!watch_feedback(watch,pid+1,0x1004b));
    assert(watch_feedback(watch,pid,0x1004b));
    assert(!watch_feedback(watch,pid,0x1004b));
}
int main(void){
    struct link_watch watch={0};
    assert(watch_tick(&watch,100,0x4b)==WATCH_WAIT);
    watch_start(&watch,100);
    assert(advance(&watch,15)==WATCH_SEND);
    for(unsigned cycle=0;cycle<50;cycle++){
        assert(watch.pending>=WATCH_FIRST && watch.pending<WATCH_END);
        assert(watch_feedback(&watch,watch.pending,0x4b));
        assert(advance(&watch,15)==WATCH_SEND);
    }
    timeout_probe(&watch);
    assert(advance(&watch,5)==WATCH_SEND);
    timeout_probe(&watch);
    watch_reset(&watch);
    assert(advance(&watch,15)==WATCH_SEND);
    timeout_probe(&watch);
    assert(advance(&watch,5)==WATCH_SEND);
    unsigned late=watch.pending;
    assert(advance(&watch,5)==WATCH_WAIT && !watch.errors && !watch.pending);
    assert(!watch_feedback(&watch,late,0x1004b));
    unsigned invalid[]={0x1004a,0x2004b,0x4004b,0x3004b};
    for(unsigned index=0;index<4;index++){
        assert(advance(&watch,15)==WATCH_SEND);
        assert(watch_feedback(&watch,watch.pending,invalid[index]) && !watch.errors);
    }
    assert(advance(&watch,15)==WATCH_SEND);
    timeout_probe(&watch);
    assert(watch_tick(&watch,watch.now+50000,0x4b)==WATCH_WAIT && !watch.errors);
    assert(watch_tick(&watch,3,0x4b)==WATCH_WAIT);
    assert(advance(&watch,15)==WATCH_SEND);
    for(unsigned count=1;count<=3;count++){
        timeout_probe(&watch);
        assert(watch.errors==count);
        assert(advance(&watch,5)==(count==3?WATCH_LOST:WATCH_SEND));
    }
    puts("PASS silent link: idle ACK, PID wrap, receive recovery, stale/missing status, clock jump, three ACK timeouts");
}
