#include <stdio.h>
#include <stdlib.h>
#include "src/mtk_review.h"
#define CHECK(x) do { if(!(x)){fprintf(stderr,"失败：第 %d 行，%s\n",__LINE__,#x);return 1;} } while(0)
static int replay(const char *path,int expected){
    FILE *in=fopen(path,"rb");
    CHECK(in);
    struct network a={0};
    char line[16384],target[33]={0};
    unsigned reports=0,timeouts=0,events=0;
    while(fgets(line,sizeof line,in)){
        if(!strncmp(line,"target SSID = ",14)){
            line[strcspn(line,"\r\n")]=0;
            CHECK(strlen(line+14)<=32);
            strcpy(target,line+14);
        }
        char *r=strstr(line,"EV4HEX ");
        if(r){
            unsigned idx,n;
            int pos=0;
            CHECK(sscanf(r,"EV4HEX %u %u %n",&idx,&n,&pos)==2 && n<=2048);
            r+=pos;
            CHECK(strcspn(r,"\r\n")==2*n);
            uint8_t p[2048];
            for(unsigned i=0;i<n;i++){
                unsigned x;
                CHECK(sscanf(r+2*i,"%2x",&x)==1);
                p[i]=(uint8_t)x;
            }
            events++;
            if(scan_packet(&a,p,n,target)){
                CHECK(frame_offset(p,n)==56);
                CHECK(rx_rcpi(p,n)>0 && rx_rcpi(p,n)<=220);
            }
        }
        r=strstr(line,"txs0=");
        if(r && strstr(line,"[TXS]")){
            unsigned head,w1,w2;
            CHECK(sscanf(r,"txs0=%x w1=%x w2=%x",&head,&w1,&w2)==3);
            uint8_t p[40]={0};
            for(unsigned i=0;i<4;i++){
                p[i]=(uint8_t)(head>>(8*i)); p[4+i]=(uint8_t)(w1>>(8*i));
                p[8+i]=(uint8_t)(w2>>(8*i));
            }
            CHECK(status_count(p,sizeof p)==1);
            reports++;
            timeouts+=(status_word(p,0)>>16)&1;
        }
    }
    CHECK(!ferror(in)); fclose(in);
    printf("%s 扫描事件=%u 目标有效=%d 信道=%u 状态=%u 确认超时=%u\n",path,events,a.valid,a.channel,reports,timeouts);
    CHECK(a.valid && a.channel==1 && !a.addr[0] && reports==(unsigned)expected && !timeouts);
    return 0;
}
int main(void){
    uint8_t f[96]={0x80},mac[6]={0,1,2,3,4,5},ap[6]={0,0xff,2,3,4,6};
    memcpy(f+10,ap,6); memcpy(f+16,ap,6);
    uint8_t pin[6];
    CHECK(!parse_bssid("00:ff:02:03:04",pin));
    CHECK(!parse_bssid("00:ff:02:03:04:g6",pin));
    CHECK(!parse_bssid("00-ff:02:03:04:06",pin));
    CHECK(!parse_bssid("01:ff:02:03:04:06",pin));
    CHECK(!parse_bssid("00:00:00:00:00:00",pin));
    CHECK(parse_bssid("00:Ff:02:03:04:06",pin) && !memcmp(ap,pin,6));
    CHECK(matches_bssid(pin,f,22) && !matches_bssid(pin,f,21));
    pin[5]++;
    CHECK(!matches_bssid(pin,f,22) && matches_bssid(NULL,f,22));
    memcpy(f+36,(uint8_t[]){0,1,65,3,1,36},6);
    struct network a={0};
    struct network dual[3]={0};
    size_t count=0;
    CHECK(add_network(dual,&count,3,f,42) && dual[0].channel==36);
    CHECK(scan_target_ready(&dual[0],ap,1,0,36));
    CHECK(scan_poll_limit(36)==2000 && scan_poll_limit(0)==15000);
    CHECK(scan_dwell_ms(1)==400 && scan_min_dwell_ms(1)==300);
    CHECK(scan_dwell_ms(9)==250 && scan_min_dwell_ms(9)==220);
    for(unsigned i=0;i<CHANNEL_COUNT;i++){
        struct network item={0};
        f[41]=radio_channels[i];
        CHECK(choose_network(&item,f,42,"A") && radio_band(item.channel)==(i>=13));
    }
    f[41]=11;CHECK(add_network(dual,&count,3,f,42));
    f[41]=149;CHECK(add_network(dual,&count,3,f,42) && count==3);
    CHECK(!add_network(dual,&count,3,f,42));
    uint8_t descriptor[160]={0};
    descriptor[3]=0x10;descriptor[5]=0x20;
    descriptor[28]=40;descriptor[29]=79;
    CHECK(rx_rcpi(descriptor,56)==79 && !rx_rcpi(descriptor,55));
    CHECK(rcpi_to_dbm(0)==0 && rcpi_to_dbm(142)==-39 && rcpi_to_dbm(100)==-60);
    struct network siglist[2]={0}; size_t sigcnt=0;
    CHECK(add_network_rcpi(siglist,&sigcnt,2,f,42,90) && siglist[0].rcpi==90);
    CHECK(!add_network_rcpi(siglist,&sigcnt,2,f,42,140) && siglist[0].rcpi==140);
    CHECK(!add_network_rcpi(siglist,&sigcnt,2,f,42,100) && siglist[0].rcpi==140);
    descriptor[5]=0xa0;descriptor[56]=255;descriptor[57]=95;
    CHECK(rx_rcpi(descriptor,128)==95 && !rx_rcpi(descriptor,127));
    struct network weak=dual[0],strong=dual[1];
    weak.rcpi=42;strong.rcpi=99;strong.addr[5]++;
    CHECK(!prefer_signal(&weak,&strong,weak.addr,NULL));
    CHECK(!prefer_signal(&weak,&strong,NULL,strong.addr));
    CHECK(prefer_signal(&weak,&strong,NULL,NULL) && weak.channel==11);
    f[41]=100;CHECK(!choose_network(&a,f,42,"A"));
    uint8_t rates[16];
    CHECK(assoc_rates(rates,1)==10 && rates[2]==0x8c && rates[6]==0xb0);
    CHECK(assoc_rates(rates,0)==16 && rates[2]==0x82 && rates[10]==50);
    f[41]=1;
    CHECK(!choose_network(&a,f,41,"A") && !choose_network(&a,f,42,"B"));
    f[42]=61; f[43]=22; f[44]=36;
    CHECK(!choose_network(&a,f,66,"A"));
    f[44]=1;
    CHECK(choose_network(&a,f,66,"A"));
    struct network current={0},alternate=a;
    alternate.addr[5]++;
    struct network first={0},other=alternate;
    CHECK(!scan_target_ready(&first,ap,1,15000,0));
    CHECK(prefer_known_ap(&first,&alternate,ap) && !memcmp(first.addr,alternate.addr,6));
    CHECK(!scan_target_ready(&first,ap,1,4499,0));
    CHECK(scan_target_ready(&first,ap,1,4500,0));
    CHECK(!scan_target_ready(&first,ap,1,599,36));
    CHECK(scan_target_ready(&first,ap,1,600,36));
    CHECK(!scan_target_ready(&first,ap,0,15000,0));
    CHECK(scan_target_ready(&first,NULL,1,4500,0));
    other.addr[5]++;
    CHECK(!prefer_known_ap(&first,&other,ap));
    other=a; other.protected_network=1;
    CHECK(!scan_target_ready(&other,ap,1,15000,0));
    CHECK(!prefer_known_ap(&first,&other,ap));
    other=a; other.name[0]='B';
    CHECK(!prefer_known_ap(&first,&other,ap));
    CHECK(prefer_known_ap(&first,&a,ap) && !memcmp(first.addr,ap,6));
    CHECK(scan_target_ready(&first,ap,1,1,0) && !scan_target_ready(&first,NULL,1,1,0));
    CHECK(!scan_target_ready(&first,ap,0,1,0));
    other=first; other.channel=0;
    CHECK(!scan_target_ready(&other,ap,1,4500,0));
    other.channel=14;
    CHECK(!scan_target_ready(&other,ap,1,4500,0));
    CHECK(!prefer_known_ap(&first,&alternate,ap));
    CHECK(prefer_retry_candidate(&current,&a,ap));
    CHECK(!prefer_retry_candidate(&current,&a,ap) && !memcmp(current.addr,ap,6));
    alternate.protected_network=1;
    CHECK(!prefer_retry_candidate(&current,&alternate,ap));
    alternate.protected_network=0;
    alternate.name[0]='B';
    CHECK(!prefer_retry_candidate(&current,&alternate,ap));
    alternate.name[0]='A';
    CHECK(prefer_retry_candidate(&current,&alternate,ap));
    CHECK(!prefer_retry_candidate(&current,&a,ap) && !memcmp(current.addr,alternate.addr,6));
    f[10]=f[16]=2; CHECK(!choose_network(&a,f,66,"A") && !memcmp(a.addr,ap,6));
    CHECK(!unicast_addr((uint8_t[6]){0}) && !unicast_addr((uint8_t[6]){1,2}));
    f[10]=f[16]=0; memcpy(f+4,mac,6); f[0]=0xb0; f[26]=2;
    CHECK(management_result(f,30,&a,mac,0xb0)==1);
    f[28]=13; CHECK(management_result(f,30,&a,mac,0xb0)==-13);
    f[26]=1; CHECK(!management_result(f,30,&a,mac,0xb0));
    f[0]=0x10; CHECK(management_result(f,30,&a,mac,0x10)==-1);
    f[26]=0; CHECK(management_result(f,30,&a,mac,0x10)==1);
    f[10]=2; CHECK(!management_result(f,30,&a,mac,0x10));
    CHECK(next_slot(7,8)==0 && next_slot(255,256)==0 && next_slot(511,512)==0);
    uint8_t p[72]={44,0,0,0x38}; p[24]=20; p[28]=1;p[29]=5;p[36]=3;
    struct pending q={UNI_CMD,5,3,0};
    CHECK(command_result(p,44,&q,mac)==1);
    p[40]=1; CHECK(command_result(p,44,&q,mac)==-1);
    p[29]=4; CHECK(!command_result(p,44,&q,mac));
    p[29]=5;p[28]=0xf0;CHECK(!command_result(p,44,&q,mac));
    q.kind=EXT_CMD;p[28]=0xed;p[40]=0;CHECK(command_result(p,44,&q,mac)==1);
    p[36]=2;CHECK(!command_result(p,44,&q,mac));
    memset(p,0,sizeof p);p[0]=72;p[42]=1;
    CHECK(status_count(p,72)==2 && !status_count(p,71) && status_word(p,1)==65536);
    puts("PASS synthetic frame boundaries");
    return 0;
}
