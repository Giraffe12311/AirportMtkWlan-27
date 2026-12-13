#include <assert.h>
#include <stdio.h>
#include "src/adaptive_rate.h"

static void sample(struct adaptive_rate *state,unsigned errors,int change){
    uint64_t now=state->sent_at+100000;
    unsigned pid=0;
    for(unsigned packet=0;packet<RATE_SAMPLE_INTERVAL && !pid;packet++)
        pid=rate_sample(state,now);
    assert(pid>=RATE_PID_FIRST && pid<=255);
    assert(!rate_sample(state,now+1));
    unsigned word=0x80008000u|(errors<<16)|state->code;
    assert(!rate_feedback(state,17,word,now+10));
    assert(rate_feedback(state,pid,word,now+20)==change);
    assert(!rate_feedback(state,pid,word,now+30));
}

int main(void){
    struct adaptive_rate state={0};
    assert(!rate_sample(&state,0));
    state.code=RATE_NORMAL;
    assert(rate_sample(&state,10)==128);
    assert(!rate_feedback(&state,128,RATE_ROBUST,20) && state.mismatched==1);
    sample(&state,1,0);
    sample(&state,4,0);
    sample(&state,1,0);
    sample(&state,0,0);
    sample(&state,1,0);
    sample(&state,1,1);
    assert(state.code==RATE_ROBUST);
    for(unsigned count=0;count<11;count++)sample(&state,0,0);
    sample(&state,2,0);
    for(unsigned count=0;count<12;count++)sample(&state,0,count==11);
    assert(state.code==RATE_NORMAL && state.changes==2);
    for(unsigned count=0;count<300;count++)sample(&state,0,0);
    assert(state.accepted==330 && state.errors==6);
    state.skip=0;
    unsigned old=rate_sample(&state,50000000);
    unsigned fresh=rate_sample(&state,55000000);
    assert(old && fresh && old!=fresh && state.expired==1);
    assert(!rate_feedback(&state,old,RATE_NORMAL,55000001));
    assert(!rate_feedback(&state,fresh,RATE_NORMAL,1) && state.expired==2);
    puts("PASS adaptive rate fallback, recovery, PID wrap, stale and mismatched reports");
}
