#ifndef MTK_ADAPTIVE_RATE_H
#define MTK_ADAPTIVE_RATE_H
#include <stdint.h>

enum { RATE_NORMAL=0x4a, RATE_ROBUST=0x4b, RATE_PID_FIRST=128,
       RATE_SAMPLE_INTERVAL=8, RATE_TIMEOUT_US=5000000 };

struct adaptive_rate {
    uint64_t sent_at;
    unsigned samples, accepted, expired, mismatched, errors, changes;
    unsigned pending, skip, successes, failures, code;
};

static int rate_stale(const struct adaptive_rate *state,uint64_t now){
    return now<state->sent_at || now-state->sent_at>=RATE_TIMEOUT_US;
}

static uint8_t rate_sample(struct adaptive_rate *state,uint64_t now){
    if(!state->code)return 0;
    if(state->pending){
        if(!rate_stale(state,now))return 0;
        state->expired++;
        state->successes=state->failures=0;
        state->skip=0;
    }
    if(state->skip){
        state->skip--;
        return 0;
    }
    state->pending=RATE_PID_FIRST+(state->samples++%128);
    state->sent_at=now;
    state->skip=RATE_SAMPLE_INTERVAL-1;
    return (uint8_t)state->pending;
}

static int rate_feedback(struct adaptive_rate *state,unsigned pid,uint32_t word,uint64_t now){
    if(!state->pending || pid!=state->pending)return 0;
    state->pending=0;
    if(rate_stale(state,now) || (word&0x3fff)!=state->code){
        if(rate_stale(state,now))state->expired++;
        else state->mismatched++;
        state->successes=state->failures=0;
        return 0;
    }
    state->accepted++;
    unsigned errors=(word>>16)&7;
    if(errors){
        state->errors++;
        state->successes=0;
        state->failures=(errors&1)?state->failures+1:0;
        if(state->code!=RATE_NORMAL || state->failures<2)return 0;
        state->code=RATE_ROBUST;
    }else{
        state->failures=0;
        if(state->code!=RATE_ROBUST || ++state->successes<12)return 0;
        state->code=RATE_NORMAL;
    }
    state->successes=state->failures=0;
    state->changes++;
    return 1;
}
#endif
