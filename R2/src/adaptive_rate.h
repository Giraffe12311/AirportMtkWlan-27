#ifndef MTK_ADAPTIVE_RATE_H
#define MTK_ADAPTIVE_RATE_H
#include <stdint.h>
#include <string.h>

/* Legacy OFDM MT_TX_RATE values, as used by mt76's mt76_rates[]. */
enum {
    RATE_ROBUST=0x4b,             /* 6 Mbps */
    RATE_NORMAL=0x4a,             /* 12 Mbps, protected starting point */
    RATE_FAST=0x4e,               /* 18 Mbps */
    RATE_TURBO=0x49,              /* 24 Mbps */
    RATE_36=0x4d,                 /* 36 Mbps */
    RATE_48=0x48,                 /* 48 Mbps */
    RATE_54=0x4c,                 /* 54 Mbps */
    RATE_MAX_AUTO=RATE_54,
    RATE_PID_FIRST=128,
    RATE_SAMPLE_INTERVAL=8,
    RATE_TIMEOUT_US=5000000,
    RATE_STABLE_US=1000000,
    RATE_UP_NORMAL=12,
    RATE_UP_FAST=16,
    RATE_UP_TURBO=20,
    RATE_UP_36=24,
    RATE_UP_48=28,
    RATE_UP_54=32,
    RATE_BASE_ERRORS=2
};

enum rate_change_reason {
    RATE_REASON_NONE,
    RATE_REASON_STABLE,
    RATE_REASON_ERROR,
    RATE_REASON_TIMEOUT
};

struct adaptive_rate {
    uint64_t sent_at, last_change;
    unsigned samples, matched, accepted, expired, mismatched, errors, changes;
    unsigned upshifts, downshifts, timeout_streak;
    unsigned pending, skip, successes, failures, code, max_code;
    enum rate_change_reason reason;
};

static unsigned rate_mbps(uint32_t code){
    switch(code){
        case RATE_ROBUST:return 6;
        case RATE_NORMAL:return 12;
        case RATE_FAST:return 18;
        case RATE_TURBO:return 24;
        case RATE_36:return 36;
        case RATE_48:return 48;
        case RATE_54:return 54;
        default:return 0;
    }
}

static unsigned rate_below(uint32_t code){
    switch(code){
        case RATE_54:return RATE_48;
        case RATE_48:return RATE_36;
        case RATE_36:return RATE_TURBO;
        case RATE_TURBO:return RATE_FAST;
        case RATE_FAST:return RATE_NORMAL;
        case RATE_NORMAL:return RATE_ROBUST;
        default:return RATE_ROBUST;
    }
}

static unsigned rate_above(uint32_t code,uint32_t maximum){
    switch(code){
        case RATE_ROBUST:return rate_mbps(maximum)>=rate_mbps(RATE_NORMAL)?RATE_NORMAL:code;
        case RATE_NORMAL:return rate_mbps(maximum)>=rate_mbps(RATE_FAST)?RATE_FAST:code;
        case RATE_FAST:return rate_mbps(maximum)>=rate_mbps(RATE_TURBO)?RATE_TURBO:code;
        case RATE_TURBO:return rate_mbps(maximum)>=rate_mbps(RATE_36)?RATE_36:code;
        case RATE_36:return rate_mbps(maximum)>=rate_mbps(RATE_48)?RATE_48:code;
        case RATE_48:return rate_mbps(maximum)>=rate_mbps(RATE_54)?RATE_54:code;
        default:return code;
    }
}

static unsigned rate_up_threshold(uint32_t code){
    switch(code){
        case RATE_ROBUST:return RATE_UP_NORMAL;
        case RATE_NORMAL:return RATE_UP_FAST;
        case RATE_FAST:return RATE_UP_TURBO;
        case RATE_TURBO:return RATE_UP_36;
        case RATE_36:return RATE_UP_48;
        case RATE_48:return RATE_UP_54;
        default:return 0;
    }
}

static const char *rate_reason_name(enum rate_change_reason reason){
    switch(reason){
        case RATE_REASON_STABLE:return "stable";
        case RATE_REASON_ERROR:return "tx_error";
        case RATE_REASON_TIMEOUT:return "status_timeout";
        default:return "none";
    }
}

static void rate_init(struct adaptive_rate *state,uint32_t code,uint32_t maximum,uint64_t now){
    memset(state,0,sizeof *state);
    state->code=rate_mbps(code)?code:RATE_NORMAL;
    state->max_code=rate_mbps(maximum) && rate_mbps(maximum)>=rate_mbps(state->code)?
                    maximum:state->code;
    state->last_change=now;
}

static int rate_stale(const struct adaptive_rate *state,uint64_t now){
    return now<state->sent_at || now-state->sent_at>=RATE_TIMEOUT_US;
}

static int rate_transition(struct adaptive_rate *state,uint32_t code,
                           enum rate_change_reason reason,uint64_t now){
    if(!rate_mbps(code) || code==state->code)return 0;
    int up=rate_mbps(code)>rate_mbps(state->code);
    state->code=code;
    state->reason=reason;
    state->last_change=now;
    state->successes=state->failures=state->timeout_streak=0;
    state->changes++;
    if(up)state->upshifts++; else state->downshifts++;
    return 1;
}

static int rate_timeout(struct adaptive_rate *state,uint64_t now){
    state->expired++;
    state->successes=state->failures=0;
    state->timeout_streak++;
    unsigned threshold=state->code==RATE_NORMAL?RATE_BASE_ERRORS:1;
    if(state->timeout_streak<threshold || state->code==RATE_ROBUST)return 0;
    state->timeout_streak=0;
    return rate_transition(state,rate_below(state->code),RATE_REASON_TIMEOUT,now);
}

static uint8_t rate_sample(struct adaptive_rate *state,uint64_t now){
    if(!state->code)return 0;
    if(state->pending){
        if(!rate_stale(state,now))return 0;
        state->pending=0;
        (void)rate_timeout(state,now);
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
    state->matched++;
    if(rate_stale(state,now))return rate_timeout(state,now);
    if((word&0x3fff)!=state->code){
        state->mismatched++;
        state->successes=state->failures=state->timeout_streak=0;
        state->reason=RATE_REASON_NONE;
        return 0;
    }

    state->timeout_streak=0;
    unsigned tx_errors=(word>>16)&7;
    if(tx_errors){
        state->errors++;
        state->successes=0;
        state->failures++;
        if(state->code==RATE_ROBUST ||
           (state->code==RATE_NORMAL && state->failures<RATE_BASE_ERRORS)){
            state->reason=RATE_REASON_NONE;
            return 0;
        }
        return rate_transition(state,rate_below(state->code),RATE_REASON_ERROR,now);
    }

    state->accepted++;
    state->failures=0;
    if(rate_mbps(state->code)>=rate_mbps(state->max_code) || now<state->last_change ||
       now-state->last_change<RATE_STABLE_US){
        state->reason=RATE_REASON_NONE;
        return 0;
    }
    state->successes++;
    unsigned threshold=rate_up_threshold(state->code);
    if(state->successes<threshold){
        state->reason=RATE_REASON_NONE;
        return 0;
    }
    return rate_transition(state,rate_above(state->code,state->max_code),
                           RATE_REASON_STABLE,now);
}
#endif
