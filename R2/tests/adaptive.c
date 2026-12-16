#include <assert.h>
#include <stdio.h>
#include "src/adaptive_rate.h"

static unsigned sample(struct adaptive_rate *state,uint64_t now){
    unsigned pid=0;
    for(unsigned packet=0;packet<RATE_SAMPLE_INTERVAL && !pid;packet++)
        pid=rate_sample(state,now);
    assert(pid>=RATE_PID_FIRST && pid<=255);
    assert(!rate_sample(state,now+1));
    return pid;
}

static int feedback_code(struct adaptive_rate *state,uint64_t now,
                         uint32_t reported,unsigned errors){
    unsigned pid=sample(state,now);
    uint32_t word=0x80008000u|((errors&7u)<<16)|(reported&0x3fffu);
    return rate_feedback(state,pid,word,now+10);
}

static int feedback(struct adaptive_rate *state,uint64_t now,unsigned errors){
    return feedback_code(state,now,state->code,errors);
}

static void climb_to(struct adaptive_rate *state,uint64_t *now,uint32_t target){
    assert(rate_mbps(target));
    while(state->code!=target){
        uint32_t current=state->code;
        uint32_t next=rate_above(current,state->max_code);
        unsigned threshold=rate_up_threshold(current);
        assert(next!=current && threshold);
        for(unsigned count=0;count<threshold;count++){
            *now+=RATE_STABLE_US+100;
            int changed=feedback(state,*now,0);
            if(count+1==threshold)
                assert(changed==1 && state->code==next && state->reason==RATE_REASON_STABLE);
            else
                assert(!changed && state->code==current);
        }
    }
}

int main(void){
    puts("adaptive test: init");
    struct adaptive_rate state;
    rate_init(&state,RATE_NORMAL,RATE_MAX_AUTO,10);
    assert(state.code==RATE_NORMAL && state.max_code==RATE_MAX_AUTO &&
           state.max_code==RATE_54 && !state.changes);
    assert(rate_mbps(RATE_ROBUST)==6 && rate_mbps(RATE_NORMAL)==12 &&
           rate_mbps(RATE_FAST)==18 && rate_mbps(RATE_TURBO)==24 &&
           rate_mbps(RATE_36)==36 && rate_mbps(RATE_48)==48 &&
           rate_mbps(RATE_54)==54 && !rate_mbps(0xffff));
    assert(!strcmp(rate_reason_name(RATE_REASON_STABLE),"stable") &&
           !strcmp(rate_reason_name(RATE_REASON_ERROR),"tx_error") &&
           !strcmp(rate_reason_name(RATE_REASON_TIMEOUT),"status_timeout"));
    /* Linux mt76 mt76_rates[] Legacy OFDM indices: 12, 18, 24, 36, 48, 54. */
    assert(RATE_NORMAL==0x4a && RATE_FAST==0x4e && RATE_TURBO==0x49 &&
           RATE_36==0x4d && RATE_48==0x48 && RATE_54==0x4c &&
           RATE_ROBUST==0x4b);
    puts("adaptive test: mt76 legacy OFDM codes and 24 Mbps compatibility");

    unsigned pid=sample(&state,20);
    assert(pid==RATE_PID_FIRST && state.pending==pid);
    assert(!rate_feedback(&state,pid+1,RATE_FAST,30));
    assert(state.pending==pid && state.code==RATE_NORMAL);
    assert(!rate_feedback(&state,pid,RATE_NORMAL,30) && state.code==RATE_NORMAL &&
           state.accepted==1 && state.mismatched==0);
    pid=sample(&state,40);
    assert(!rate_feedback(&state,pid,RATE_FAST,40) && state.mismatched==1 &&
           state.code==RATE_NORMAL && state.matched==2);
    assert(state.pending==0 && state.accepted==1 && state.successes==0);
    puts("adaptive test: mismatch");

    uint64_t now=100;
    climb_to(&state,&now,RATE_54);
    assert(state.upshifts==5 && state.changes==5);
    puts("adaptive test: safe six-code ladder 6/12/18/24/36/48/54 Mbps");

    assert(feedback(&state,now+=100,1)==1 && state.code==RATE_48 &&
           state.reason==RATE_REASON_ERROR);
    assert(state.matched>state.accepted && state.errors==1);
    assert(feedback(&state,now+=100,4)==1 && state.code==RATE_36);
    assert(feedback(&state,now+=100,1)==1 && state.code==RATE_TURBO);
    assert(feedback(&state,now+=100,1)==1 && state.code==RATE_FAST);
    assert(feedback(&state,now+=100,1)==1 && state.code==RATE_NORMAL);
    assert(!feedback(&state,now+=100,1) && state.code==RATE_NORMAL && state.failures==1);
    assert(feedback(&state,now+=100,2)==1 && state.code==RATE_ROBUST &&
           state.changes==11 && state.downshifts==6);
    assert(!feedback(&state,now+=100,7) && state.code==RATE_ROBUST);
    puts("adaptive test: one-step weak-signal fallback from every automatic code");

    now+=RATE_STABLE_US+100;
    climb_to(&state,&now,RATE_FAST);
    assert(state.code==RATE_FAST && state.upshifts==7);
    puts("adaptive test: stable recovery resumes stepwise only");

    struct adaptive_rate capped;
    rate_init(&capped,RATE_36,RATE_48,500);
    now=500;
    for(unsigned count=0;count<RATE_UP_48+RATE_UP_54;count++){
        now+=RATE_STABLE_US+100;
        (void)feedback(&capped,now,0);
    }
    assert(capped.code==RATE_48 && capped.max_code==RATE_48 && capped.upshifts==1);
    puts("adaptive test: 36/48 maximum caps");

    struct adaptive_rate ceiling;
    rate_init(&ceiling,RATE_54,RATE_MAX_AUTO,600);
    now=600;
    for(unsigned count=0;count<RATE_UP_54*2;count++){
        now+=RATE_STABLE_US+100;
        assert(!feedback(&ceiling,now,0));
    }
    assert(ceiling.code==RATE_54 && !ceiling.changes && !ceiling.upshifts);
    puts("adaptive test: 54 Mbps ceiling");

    struct adaptive_rate cooldown;
    rate_init(&cooldown,RATE_54,RATE_MAX_AUTO,10000);
    assert(feedback(&cooldown,10000,1)==1 && cooldown.code==RATE_48);
    uint64_t changed_at=10010;
    for(unsigned count=0;count<RATE_UP_54;count++){
        now=changed_at+count*10;
        assert(!feedback(&cooldown,now,0) && cooldown.code==RATE_48 &&
               cooldown.successes==0);
    }
    now=changed_at+RATE_STABLE_US-10;
    assert(!feedback(&cooldown,now,0) && cooldown.code==RATE_48 &&
           cooldown.successes==1);
    puts("adaptive test: post-error cooldown prevents oscillation and accepts the exact stable boundary");

    struct adaptive_rate normal;
    rate_init(&normal,RATE_NORMAL,RATE_TURBO,1000);
    pid=sample(&normal,1010);
    assert(!rate_sample(&normal,1010+RATE_TIMEOUT_US));
    assert(normal.expired==1 && normal.code==RATE_NORMAL);
    uint64_t fresh_at=1010+RATE_TIMEOUT_US+8;
    unsigned fresh=sample(&normal,fresh_at);
    assert(fresh && !rate_feedback(&normal,pid,RATE_NORMAL,fresh_at+1));
    assert(!rate_sample(&normal,fresh_at+RATE_TIMEOUT_US));
    assert(normal.expired==2 && normal.code==RATE_ROBUST &&
           normal.reason==RATE_REASON_TIMEOUT);
    puts("adaptive test: timeout ladder");

    struct adaptive_rate fast;
    rate_init(&fast,RATE_FAST,RATE_TURBO,2000);
    pid=sample(&fast,2010);
    assert(rate_feedback(&fast,pid,RATE_FAST,2010+RATE_TIMEOUT_US)==1);
    assert(fast.code==RATE_NORMAL && fast.expired==1 &&
           fast.reason==RATE_REASON_TIMEOUT);
    puts("adaptive test: late status");

    struct adaptive_rate high_timeout;
    rate_init(&high_timeout,RATE_54,RATE_MAX_AUTO,2500);
    pid=sample(&high_timeout,2510);
    assert(!rate_sample(&high_timeout,2510+RATE_TIMEOUT_US));
    assert(high_timeout.code==RATE_48 && high_timeout.expired==1 &&
           high_timeout.reason==RATE_REASON_TIMEOUT);
    pid=sample(&high_timeout,2510+RATE_TIMEOUT_US+RATE_SAMPLE_INTERVAL);
    assert(!rate_feedback(&high_timeout,pid,RATE_54,2510+RATE_TIMEOUT_US+9));
    assert(high_timeout.mismatched==1 && high_timeout.code==RATE_48);
    puts("adaptive test: high-rate timeout and stale-code mismatch protection");

    struct adaptive_rate clock_wrap;
    rate_init(&clock_wrap,RATE_48,RATE_MAX_AUTO,UINT64_MAX-2);
    pid=sample(&clock_wrap,UINT64_MAX-1);
    assert(rate_feedback(&clock_wrap,pid,RATE_48,1)==1);
    assert(clock_wrap.code==RATE_36 && clock_wrap.expired==1 &&
           clock_wrap.reason==RATE_REASON_TIMEOUT);
    puts("adaptive test: timestamp wrap is treated as one bounded timeout");

    struct adaptive_rate wrap;
    rate_init(&wrap,RATE_TURBO,RATE_TURBO,3000);
    now=3010;
    for(unsigned count=0;count<129;count++){
        pid=sample(&wrap,now);
        if(count==0)assert(pid==RATE_PID_FIRST);
        if(count==128)assert(pid==RATE_PID_FIRST);
        assert(!rate_feedback(&wrap,pid,RATE_TURBO,now+10));
        now+=100;
    }
    assert(wrap.samples==129 && wrap.accepted==129 && wrap.errors==0 &&
           wrap.expired==0 && wrap.mismatched==0 && wrap.code==RATE_TURBO);
    puts("adaptive test: pid wrap");

    struct adaptive_rate collision;
    rate_init(&collision,RATE_NORMAL,RATE_TURBO,8000);
    now=8001;
    pid=sample(&collision,now);
    assert(pid==RATE_PID_FIRST && !rate_feedback(&collision,pid,RATE_NORMAL,now++) &&
           collision.accepted==1);
    unsigned accepted=collision.accepted;
    assert(!rate_feedback(&collision,pid,RATE_NORMAL,now++) &&
           collision.accepted==accepted);
    for(unsigned count=0;count<255;count++,now+=2){
        pid=sample(&collision,now);
        assert(!rate_feedback(&collision,pid,RATE_NORMAL,now+1));
    }
    pid=sample(&collision,now+=2);
    assert(pid==RATE_PID_FIRST);
    accepted=collision.accepted;
    /* 8-bit PID has wrapped. A same-code old/current status is indistinguishable here. */
    assert(!rate_feedback(&collision,pid,RATE_NORMAL,now) &&
           collision.accepted==accepted+1 && collision.mismatched==0);
    puts("adaptive test: PID wrap same-code ambiguity is bounded by one outstanding sample and the 5-second window");

    struct adaptive_rate bounds;
    rate_init(&bounds,0,0xffff,4000);
    assert(bounds.code==RATE_NORMAL && bounds.max_code==RATE_NORMAL);
    rate_init(&bounds,RATE_TURBO,RATE_ROBUST,5000);
    assert(bounds.code==RATE_TURBO && bounds.max_code==RATE_TURBO);
    rate_init(&bounds,RATE_ROBUST,RATE_NORMAL,6000);
    assert(bounds.code==RATE_ROBUST && bounds.max_code==RATE_NORMAL);
    assert(rate_transition(&bounds,0xffff,RATE_REASON_STABLE,7000)==0 &&
           rate_transition(&bounds,RATE_ROBUST,RATE_REASON_STABLE,7000)==0);

    puts("PASS adaptive mt76 6/12/18/24/36/48/54 ladders, fallback, timeout, mismatch, PID-wrap and bounds");
    return 0;
}
