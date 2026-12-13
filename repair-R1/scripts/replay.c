#include <stdio.h>
#include <stdlib.h>
#include "src/analysis/a2x-src/mtk_review.h"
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
            if(scan_packet(&a,p,n,target)) CHECK(frame_offset(p,n)==56);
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
    memcpy(f+36,(uint8_t[]){0,1,65,3,1,36},6);
    struct network a={0};
    CHECK(!choose_network(&a,f,42,"A"));
    f[41]=1;
    CHECK(!choose_network(&a,f,41,"A") && !choose_network(&a,f,42,"B"));
    f[42]=61; f[43]=22; f[44]=36;
    CHECK(!choose_network(&a,f,66,"A"));
    f[44]=1;
    CHECK(choose_network(&a,f,66,"A"));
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
    CHECK(!replay("logs-26/b-26-run-1212-174315.txt",40));
    CHECK(!replay("logs-27/c1.txt",24));CHECK(!replay("logs-27/d1.txt",24));
    CHECK(!replay("logs-27/e1.txt",4));CHECK(!replay("logs-27/f1.txt",4));
    CHECK(!replay("logs-27/m1.txt",40));
    puts("六份历史日志及边界测试全部通过");
    return 0;
}
