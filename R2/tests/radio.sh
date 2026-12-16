#!/bin/bash
# Exercise the real firmware payload builders with in-memory command sinks.
set -euo pipefail
cd "$(dirname "$0")/.."
source env.sh
{
cat <<'C'
#include <stdio.h>
#include <assert.h>
#include "src/mtk_review.h"
static unsigned requested_channel;
static int requested_band=-1,scanning;
static unsigned power_index;
static int mcu_ce(uint32_t,const void*,uint32_t,const char*);
static void mac_init(void){}
static int keep_full_power(void){return 0;}
static void mac_enable(void){}
static void hal_prescan_seq(void){}
static void usleep(unsigned n){(void)n;}
static int expected_fc,reply,io_error,disconnected,polls,sends,mode;
static int stop_requested(int t){(void)t;return mode==4 && polls>=50;}
static int do_auth(const uint8_t *ap,int seq){(void)ap;assert(seq==1 && expected_fc==0xb0);sends++;return mode==5;}
static int do_assoc_req(const uint8_t *ap){(void)ap;assert(expected_fc==0x10);sends++;return 0;}
static void pump(void *unused){
    (void)unused; polls++;
    if(mode==1 && sends==3)reply=1;
    if(mode==2)reply=-13;
    if(mode==3 && polls==1001)reply=1;
}
C
awk '
/^struct cdom_hdr2 / {p=1}
/^static int mcu_ce\(/ {p=0}
/^\/\* HAL preinit prerequisites/ {p=1}
/minimal UNI hw scan/ {p=1}
/^\/\* ==== HAL 扫描前序列/ {p=0}
/^static int set_rate_txpower\(void\)\{/ {p=1}
/^\/\* ================= TX/ {p=0}
/^static int do_scan\(uint8_t seq\)\{/ {p=1}
/^static int exchange_management\(/ {p=1}
p {print}
/^static int do_scan\(/ {scan=1}
scan && /^}/ {exit}
' src/rtwbdlload.c
cat <<'C'
static int mcu_ce(uint32_t cmd,const void *payload,uint32_t len,const char *tag){
    (void)tag;
    const uint8_t *p=payload;
    if(cmd==0x21ed)return 0;
    if(cmd==0x4000f){
        assert(len==12+8*26 && p[8]==13 && p[9]==13 && !p[10] && p[5]==3);
        for(unsigned i=0;i<26;i++)assert(p[12+8*i]==radio_channels[i]);
    }else if(cmd==0x4005d){
        assert(p[4] && p[4]<=8 && len==44+162u*p[4]);
        for(unsigned i=0;i<p[4];i++){
            assert(power_index<26 && p[44+162*i]==radio_channels[power_index]);
            assert(p[5]==1+radio_band(radio_channels[power_index++]));
        }
        assert(p[6]==(power_index==26));
    }else{
        const struct sc_req *scan=payload;
        assert(cmd==0x40003 && len==sizeof *scan && power_index==26);
        assert(!scan->probe_req_num && !scan->scan_type && scan->channel_type==4);
        unsigned n=0;
        for(unsigned i=0;i<26;i++){
            int band=i>=13;
            if(requested_band>=0 && requested_band!=band)continue;
            if(requested_channel && requested_channel!=radio_channels[i])continue;
            assert(scan->channels[n].ch==radio_channels[i] && scan->channels[n].band==band+1);
            n++;
        }
        assert(n==scan->channels_num && !scan->ext_channels_num);
        assert(scan->channel_dwell_time==(n==1?400:250));
        assert(scan->channel_min_dwell_time==(n==1?300:220));
        assert(scan->timeout_value==(uint16_t)(n*scan->channel_dwell_time*2+1000));
    }
    return 0;
}
int main(void){
    int result[]={0,1,-1,1,-1,-1},count[]={3,3,1,1,1,1};
    for(mode=0;mode<6;mode++){
        polls=sends=0;
        assert(exchange_management(NULL,mode==1?0x10:0xb0)==result[mode]);
        assert(!expected_fc && sends==count[mode]);
    }
    puts("PASS management retries, refusal, late response, cancellation and send failure");
    for(int i=-3;i<26;i++){
        requested_band=i<0?i+2:radio_band(radio_channels[i]);
        requested_channel=i<0?0:radio_channels[i];
        power_index=0;scanning=0;
        assert(!do_scan(1) && scanning);
    }
    puts("PASS firmware domain, power batches, passive scans across both bands and all 26 channels");
}
C
} >out/radio.c
"${CC:-clang}" -I . -std=c11 -Werror -O2 out/radio.c -o out/radio
sign_bin out/radio
out/radio | grep '^PASS'
