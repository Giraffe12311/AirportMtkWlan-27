/* Proper MT7922 firmware loader per mt76: patch(segments)+ram(regions)+starts */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>


static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);
static uint32_t rr(uint32_t o);
static void wr(uint32_t o,uint32_t v);
static uint32_t rg(uint32_t reg);
static uint32_t rgr(uint32_t reg);
static void mac_init(void);
static void scan_prereq(void);
static int keep_full_power(void);
static void chan_domain_full(void);
static void hal_prescan_seq(void);
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static void rmw(uint32_t o,uint32_t v,uint32_t m){uint32_t x=rr(o);wr(o,(x&~m)|(v&m));}
static uint32_t l1rr(uint32_t reg){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);return rr(0x40000u+off);}
static void l1wr(uint32_t reg,uint32_t v){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);wr(0x40000u+off,v);} 
struct fx{uint32_t p,m,sz;};
static const struct fx FX[]={
 {0x820d0000,0x30000,0x10000},
 {0x820ed000,0x24800,0x00800},
 {0x820e4000,0x21000,0x00400},
 {0x820e7000,0x21e00,0x00200},
 {0x820eb000,0x24200,0x00400},
 {0x820e2000,0x20800,0x00400},
 {0x820e3000,0x20c00,0x00400},
 {0x820e5000,0x21400,0x00800},
 {0x00400000,0x80000,0x10000},
 {0x00410000,0x90000,0x10000},
 {0x40000000,0x70000,0x10000},
 {0x54000000,0x02000,0x01000},
 {0x55000000,0x03000,0x01000},
 {0x58000000,0x06000,0x01000},
 {0x59000000,0x07000,0x01000},
 {0x7c000000,0xf0000,0x10000},
 {0x7c020000,0xd0000,0x10000},
 {0x7c060000,0xe0000,0x10000},
 {0x80020000,0xb0000,0x10000},
 {0x81020000,0xc0000,0x10000},
 {0x820c0000,0x08000,0x04000},
 {0x820c8000,0x0c000,0x02000},
 {0x820cc000,0x0e000,0x01000},
 {0x820cd000,0x0f000,0x01000},
 {0x820ce000,0x21c00,0x00200},
 {0x820cf000,0x22000,0x01000},
 {0x820e0000,0x20000,0x00400},
 {0x820e1000,0x20400,0x00200},
 {0x820e9000,0x23400,0x00200},
 {0x820ea000,0x24000,0x00200},
 {0x820ec000,0x24600,0x00200},
 {0x820f0000,0xa0000,0x00400},
 {0x820f1000,0xa0600,0x00200},
 {0x820f2000,0xa0800,0x00400},
 {0x820f3000,0xa0c00,0x00400},
 {0x820f4000,0xa1000,0x00400},
 {0x820f5000,0xa1400,0x00800},
 {0x820f7000,0xa1e00,0x00200},
 {0x820f9000,0xa3400,0x00200},
 {0x820fa000,0xa4000,0x00200},
 {0x820fb000,0xa4200,0x00400},
 {0x820fc000,0xa4600,0x00200},
 {0x820fd000,0xa4800,0x00800}
};
static uint32_t rg(uint32_t reg){ if(reg<0x100000)return reg; for(unsigned i=0;i<sizeof(FX)/sizeof(FX[0]);i++){ if(reg>=FX[i].p && reg-FX[i].p<=FX[i].sz) return FX[i].m+(reg-FX[i].p);} 
  uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu; rmw(0xfe24c,base,0xffffu); return 0x40000u+off; }
static uint32_t rgr(uint32_t reg){ return rr(rg(reg)); }
static uint64_t allocations[16];
static unsigned allocated;
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,void**va){
  if(allocated>=16) return -1;
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<60;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(3000);}
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1]; allocations[allocated++]=*idx;mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k || s<sz || *phys>UINT32_MAX-(sz-1)) return -1; *va=(void*)a;return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
#define R17 0xd4410
#define R16 0xd4400
#define RXR 0xd4500
#define TXDOFF 0x78000u
#define RXOFF  0x79000u
#define RX2OFF 0x81000u
#define WA_CPU_OFF 0x0u   /* 试探：CPU 偏移可能为 0 */
static volatile uint32_t *D17,*D16,*DRX,*DRX2,*DDATA,*DTX; static uint8_t*TXWIV,*TXPAY; static uint64_t PTX,PTXWI,PTXPAY; static uint32_t txprod=0; 
static char g_target[33];
static uint8_t*DATAV; static uint64_t PDATA,DATAP; static uint8_t*WAV; static uint64_t PWA; static uint8_t*BIG; static uint64_t P17,P16,PRX,P2,BIGP;
static uint32_t p17=0,p16=0; static int g_wa_n=512; static uint32_t cons16=0,last16=0;
static uint32_t rd_be(const uint8_t*p){return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];}
static uint32_t rd_le(const uint8_t*p){return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
#include "mtk_review.h"
static uint8_t MYMAC[6];
static struct network selected;
static unsigned cursor[3], expected_fc;
static int reply, scanning, listening, seen, event_trace, io_error;
unsigned mtk_dbg_kind[32];
static uint16_t association_id;
static void dhcp_rx(const uint8_t *f, size_t len);
static void consume(const uint8_t *b,size_t n,struct pending *q) {
    if(n<4 || le16r(b)>n || le16r(b)<4) return;
    n=le16r(b);
    unsigned kind=le32r(b)>>27;
    { extern unsigned mtk_dbg_kind[32]; mtk_dbg_kind[kind&31]++; }
    if(kind==0){
        for(size_t i=0;i<status_count(b,n);i++){
            uint32_t v=status_word(b,i);
            printf("[发送状态] 状态=%08x 速率=%x 确认超时=%u 队列超时=%u 请求发送超时=%u\n",
                   v,v&0x3fff,(v>>16)&1,(v>>18)&1,(v>>17)&1);
        }
        return;
    }
    if(kind==7 && (q || !(b[2]&1))){
        if(q && !q->result && n>=36){
            q->result=command_result(b,n,q,MYMAC);
            if(event_trace && b[28]!=0xf0)
                printf("[回执] 事件=%02x 扩展=%02x 序号=%u 长度=%zu 标识=%02x 状态=%08x 匹配=%d\n",
                    b[28],b[32],b[29],n,n>36?b[36]:0,n>=44?le32r(b+40):0,q->result);
            if(!q->result)
                printf("   [回执未匹配] b2=%02x b28=%02x b29=%u b32=%02x want_seq=%u want_id=%02x\n",
                    b[2],b[28],b[29],b[32],q->seq,q->id);
        }
        return;
    }
    if(kind!=2 && kind!=8 && kind!=7) return;
    size_t off=frame_offset(b,n);
    if(!off) return;
    const uint8_t *f=b+off;
    size_t len=n-off;
    if(kind==2) dhcp_rx(f,len);
    if(scanning){
        if(kind==7 && off==56) scan_packet(&selected,b,n,g_target);
        else choose_network(&selected,f,len,g_target);
        return;
    }
    if(listening && kind==2 && unicast_addr((f[1]&0x01)?f+4:f+10) &&
       !(((f[1]&0x01)?f[4]:f[10])&0x02)){
        /* 只有"全局管理"地址才可能是 AP（locally-administered 的是客户端随机 MAC）。
         * ToDS=1 时 addr1 是 AP(BSSID)；否则 addr2 是 AP。*/
        /* 该信道上能从 AP 收到数据帧，就足以证明"信道正确、目标在场"。
         * 手机热点只发数据/管理帧、beacon 常被过滤，因此不再强依赖 beacon。*/
        { const uint8_t *apmac=(f[1]&0x01)?f+4:f+10;
          if(memcmp(apmac,selected.addr,6)){
            printf("按数据帧重锁定 AP：%02x:%02x:%02x:%02x:%02x:%02x -> %02x:%02x:%02x:%02x:%02x:%02x\n",
                selected.addr[0],selected.addr[1],selected.addr[2],selected.addr[3],selected.addr[4],selected.addr[5],
                apmac[0],apmac[1],apmac[2],apmac[3],apmac[4],apmac[5]);
            memcpy(selected.addr,apmac,6);
          } }
        seen=1;
        return;
    }
    if(listening){
        /* 诊断：打印前 12 个在监听阶段到达的帧，确认 RX 是否还在送数据 */
        { static int dbg;
          if(dbg<12){ dbg++;
            printf("[监听帧%d] kind=%d n=%zu off=%zu fc=%02x%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x\n",
              dbg,kind,n,off,f[0],f[1],
              f[4],f[5],f[6],f[7],f[8],f[9], f[10],f[11],f[12],f[13],f[14],f[15]); } }
        /* 手机热点的 BSSID 会轮换：不再要求与扫描时完全相同的 BSSID。
         * 只要同一 SSID、同一信道的 beacon/probe-resp 再次出现，就改用它实测到的地址。*/
        struct network current={0};
        if(choose_network(&current,f,len,g_target) && current.channel==selected.channel){
            if(memcmp(current.addr,selected.addr,6)){
                printf("目标BSSID变化 %02x:%02x:%02x:%02x:%02x:%02x -> %02x:%02x:%02x:%02x:%02x:%02x\n",
                    selected.addr[0],selected.addr[1],selected.addr[2],selected.addr[3],selected.addr[4],selected.addr[5],
                    current.addr[0],current.addr[1],current.addr[2],current.addr[3],current.addr[4],current.addr[5]);
                memcpy(selected.addr,current.addr,6);
            }
            seen=1;
        }
    }
    if(expected_fc && !reply){
        reply=management_result(f,len,&selected,MYMAC,expected_fc);
        if(reply==1 && expected_fc==0x10){
            association_id=(uint16_t)(le16r(f+28)&0x3fff);
            if(!association_id || association_id>2007) reply=-65536;
        }
    }
}
/* 重新武装 RX 数据环(0xd4520)：把 256 个描述符全部交回硬件。
 * 扫描/切信道后固件可能停止在该环写入，只有整环重填才能恢复收帧。*/
static void rx_refill_data(void){
    for(int i=0;i<256;i++){
        DDATA[i*4+0]=(uint32_t)(DATAP+(uint64_t)i*2048);
        DDATA[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);
        DDATA[i*4+2]=0; DDATA[i*4+3]=0;
    }
    __sync_synchronize();
    wr(0xd4520+8,255);
    usleep(2000);
    printf("  [refill] DIDX=%u (数据环已重填)\n", rr(0xd4520+12));
    cursor[2]=rr(0xd4520+12);
}
/* 环零、四、二各自只有一个消费位置。只归还已完成的槽，不追着硬件写指针跳转。 */
static unsigned pump(struct pending *q){
    unsigned total=0;
    for(unsigned k=0;k<3;k++){
        unsigned base=k==0?RXR:k==1?0xd4540:0xd4520;
        unsigned count=k==0?8:k==1?(unsigned)g_wa_n:256;
        volatile uint32_t *d=k==0?DRX:k==1?DRX2:DDATA;
        uint8_t *data=k==0?BIG+RXOFF:k==1?WAV:DATAV;
        uint64_t phys=k==0?BIGP+RXOFF:k==1?PWA:DATAP;
        unsigned end=rr(base+12);
        if(end>=count){ io_error=1; return total; }
        for(unsigned left=count;left && cursor[k]!=end;--left){
            unsigned idx=cursor[k];
            volatile uint32_t *s=d+4*idx;
            uint32_t ctl=s[1];
            if(!(ctl>>31)){
                /* 仅在旧槽为空、尾端回退且零号槽确实完成时恢复复位后的队列。 */
                if(end<idx && end && (d[1]>>31)){   /* 三个环都允许复位恢复（原来只覆盖 WA 环）*/
                    printf("[接收环] 索引复位 %u -> 0，硬件位置=%u\n",idx,end);
                    cursor[k]=0;
                    continue;
                }
                break;
            }
            __sync_synchronize();
            size_t len=(ctl>>16)&0x3fff;
            if(len<=2048) consume(data+idx*2048,len,q);
            s[0]=(uint32_t)(phys+idx*2048);
            s[2]=s[3]=0;
            __sync_synchronize();
            s[1]=(2048u<<16)|(1u<<30);
            __sync_synchronize();
            wr(base+8,idx);
            cursor[k]=next_slot(idx,count);
            total++;
        }
    }
    return total;
}
static int wait_command(const char *tag,enum command_kind kind,unsigned seq,unsigned id,int ms){
    struct pending q={kind,seq,id,0};
    for(int t=0;t<ms && !io_error;t++){
        pump(&q);
        if(q.result) return q.result==1?0:-3;
        usleep(1000);
    }
    printf("[%s] 无匹配回执 序号=%u 标识=%02x\n",tag,seq,id);
    return -1;
}
static int wait_management(unsigned fc,int ms){
    for(int t=0;t<ms && !reply && !io_error;t++){ pump(NULL); if(!reply) usleep(1000); }
    expected_fc=0;
    printf("[管理响应] 类型=%02x 结果=%d（1 成功，0 超时，负数为拒绝或无效）\n",fc,reply);
    return reply==1 && !io_error;
}

static int SCAT17=0, SCAT16T=0;
static int scatter17(const uint8_t*data,long len,const char*tag){
  long off=0; uint32_t total=0; const int MAXSLOT=8;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=BIG+slot*4096; memset(va,0,4096);
      uint32_t tot=64+(uint32_t)n; uint32_t*w=(uint32_t*)va; w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
      *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10)); va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17%15)+1);
      memcpy(va+64,data+off,n); __sync_synchronize();
      uint32_t di=(p17+slot)%256; D17[di*4]=(uint32_t)(BIGP+slot*4096); D17[di*4+1]=((tot&0x3fff)<<16)|(1u<<30); D17[di*4+2]=0; D17[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p17+=slot; total+=slot; wr(R17+8,p17&255);
    int ok=0; for(int t=0;t<8000;t++){ uint32_t d=rr(R17+0xc); if(d==p17 || ((d&255)==(p17&255))){ok=1;break;} usleep(1000);} 
    if(!ok){printf("  [%s] scatter17 TIMEOUT didx=%u\n",tag,rr(R17+0xc));return -1;} }
  printf("  [%s] scatter17 %u chunks ok\n",tag,total); return 0;
}
static int scatter16txd(const uint8_t*data,long len,const char*tag){
  long off=0; uint32_t total=0; const int MAXSLOT=1;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=BIG+slot*4096; memset(va,0,4096);
      uint32_t tot=64+(uint32_t)n; uint32_t*w=(uint32_t*)va; w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
      *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10)); va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p16&0xf)+1);
      memcpy(va+64,data+off,n); __sync_synchronize();
      uint32_t di=(p16+slot)%128; D16[di*4]=(uint32_t)(BIGP+slot*4096); D16[di*4+1]=((tot&0x3fff)<<16)|(1u<<30); D16[di*4+2]=0; D16[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p16+=slot; total+=slot; wr(R16+8,p16&127);
    int ok=0; for(int t=0;t<12000;t++){ uint32_t d=rr(R16+0xc)&127; uint32_t delta=(d-last16)&127; cons16+=delta; last16=d; if(cons16>=p16){ok=1;break;} usleep(1000);} 
    if(!ok){printf("  [%s] scatter16txd TIMEOUT didx=%u cons=%u p16=%u\n",tag,rr(R16+0xc),cons16,p16);return -1;} }
  printf("  [%s] scatter16txd %u chunks ok\n",tag,total); return 0;
}
static int scatter(const uint8_t*data,long len,const char*tag){
  if(SCAT17) return scatter17(data,len,tag);
  if(SCAT16T) return scatter16txd(data,len,tag);
  long off=0; uint32_t total=0; const int MAXSLOT=32;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; memcpy(BIG+slot*4096,data+off,n); __sync_synchronize();
      uint32_t di=(p16+slot)%128; D16[di*4]=(uint32_t)(BIGP+slot*4096); D16[di*4+1]=(((uint32_t)n&0x3fff)<<16)|(1u<<30); D16[di*4+2]=0; D16[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p16+=slot; total+=slot; wr(R16+8,p16&127);
    int ok=0; for(int t=0;t<12000;t++){ uint32_t d=rr(R16+0xc)&127; uint32_t delta=(d-last16)&127; cons16+=delta; last16=d; if(cons16>=p16){ok=1;break;} usleep(1000);} 
    if(!ok){printf("  [%s] scatter TIMEOUT didx=%u cons=%u p16=%u\n",tag,rr(R16+0xc),cons16,p16);return -1;} }
  printf("  [%s] scatter %u chunks ok\n",tag,total); return 0;
}
static uint32_t gen_mode(uint8_t fs,int is_wa){ uint32_t m=0; if(fs&1)m|=1u|8u; m|=(uint32_t)((fs>>1)&3)<<1; m|=0x80000000u; if(is_wa)m|=0x10u; return m; }
static int mcu(uint32_t cid,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=0; w[1]=0;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10));
  va[36]=(uint8_t)cid;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17%15)+1); if(len) memcpy(va+64,payload,len); __sync_synchronize();
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){ if((rr(R17+12)&255)==(p17&255)) break; if(t==999) return -2; usleep(1000); } 
  return wait_command(tag,BOOT_CMD,va[39],cid,800);
}
/* proper connac2 uni_txd (48B): len@32(u16), cid@34(u16), pkt@37, frag@38, seq@39, cksum@40, s2d@42, option@43 */
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096);
  uint32_t tot=48+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=(uint16_t)(tot-32);
  *(uint16_t*)(va+34)=(uint16_t)(cid&0xffff);
  va[36]=0; va[37]=0xa0; va[38]=0; va[39]=(uint8_t)((p17%15)+1);
  *(uint16_t*)(va+40)=0; va[42]=0; va[43]=(uint8_t)(option&0xff);
  memcpy(va+48,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYUNITXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  { int took=-1;
    for(int t=0;t<1000;t++){ if((rr(R17+0xc)&255)==(p17&255)){ took=t; break; } usleep(1000); }
    printf("  [uni-txd] %s prod=%u didx=%u fetched=%s(%dms) base=0x%08x cnt=%u\n",
           tag, p17, rr(R17+0xc), (took>=0)?"YES":"NO", took, rr(R17), rr(R17+4));
    if(took<0) return -2; }
  return wait_command(tag,UNI_CMD,va[39],cid&255,3000);
}

/* HAL mt7921_mcu_set_channel_domain: hdr(12B) + n_2ch + n_5ch 条 {u16 hw_value,u16 pad,u32 flags} */
struct cdom_hdr2 { uint8_t alpha2[4]; uint8_t bw_2g,bw_5g,bw_6g,pad,n_2ch,n_5ch,n_6ch,pad2; };
static void chan_domain_full(void){
  struct cdom_hdr2 h; memset(&h,0,sizeof h);
  h.alpha2[0]='0'; h.alpha2[1]='0'; h.alpha2[2]=0; h.alpha2[3]=0;
  h.bw_2g=0; h.bw_5g=3; h.bw_6g=0; h.pad=0;
  uint8_t buf[12+64*8]; memset(buf,0,sizeof buf);
  memcpy(buf,&h,12);
  int n2=0,n5=0; uint8_t*e=buf+12;
  static const uint8_t ch2g[]={1,2,3,4,5,6,7,8,9,10,11,12,13};
  for(unsigned i=0;i<sizeof ch2g;i++){ e[n2*8]=(uint8_t)ch2g[i]; e[n2*8+1]=0; e[n2*8+2]=0; e[n2*8+3]=0; n2++; }
  struct cdom_hdr2 *hh=(struct cdom_hdr2*)buf;
  hh->n_2ch=(uint8_t)n2; hh->n_5ch=(uint8_t)n5; hh->n_6ch=0;
  uint32_t len=12+(uint32_t)(n2+n5)*8;
  printf("== SET_CHAN_DOMAIN full n_2ch=%d n_5ch=%d len=%u ==\n",n2,n5,len);
  int rc=mcu_ce(0x0004000fu,buf,len,"chan_domain_full");
  printf("  chan_domain_full rc=%d\n",rc);
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);

/* HAL preinit prerequisites before scanning */
#pragma pack(push,1)
struct ee_req { uint8_t buffer_mode, format, pad[2]; };
struct cdom_hdr { uint8_t alpha2[4]; uint8_t bw_2g,bw_5g,bw_6g,pad,n_2ch,n_5ch,n_6ch,pad2; };
#pragma pack(pop)
static void scan_prereq(void){
  struct ee_req e; memset(&e,0,sizeof e); e.buffer_mode=0; e.format=1;
  printf("== EFUSE_BUFFER_MODE(EXT 0x21ed) ==\n");
  int rc=mcu_ce(0x000021edu,&e,sizeof e,"efuse_mode");
  printf("  efuse_mode rc=%d\n",rc);
  struct cdom_hdr h; memset(&h,0,sizeof h);
  h.alpha2[0]='0'; h.alpha2[1]='0'; h.bw_2g=0; h.bw_5g=3; h.bw_6g=0;
  h.n_2ch=0; h.n_5ch=0; h.n_6ch=0;
  chan_domain_full();
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int keep_full_power(void);
static void scan_prereq(void);
static int keep_full_power(void);
static void chan_domain_full(void);
static void hal_prescan_seq(void);
static void mac_init(void);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);

/* ---- minimal UNI hw scan (mt76_connac_hw_scan_req, version 0) ---- */
#pragma pack(push,1)
struct sc_ssid { uint32_t ssid_len; uint8_t ssid[32]; };
struct sc_ch   { uint8_t band; uint8_t ch; };
struct sc_req {
  uint8_t seq_num, bss_idx, scan_type, ssid_type, ssids_num, probe_req_num, scan_func, version;
  struct sc_ssid ssids[4];
  uint16_t probe_delay_time, channel_dwell_time, timeout_value;
  uint8_t channel_type, channels_num;
  struct sc_ch channels[32];
  uint16_t ies_len;
  uint8_t ies[600];
  uint8_t ext_channels_num, ext_ssids_num;
  uint16_t channel_min_dwell_time;
  struct sc_ch ext_channels[32];
  struct sc_ssid ext_ssids[6];
  uint8_t bssid[6], random_mac[6], pad[63], ssid_type_ext;
};
#pragma pack(pop)
/* ==== HAL 扫描前序列（从 hal-log-nogate.txt 逐条还原）==== */
#pragma pack(push,1)
struct dev_info_req { uint8_t omac_idx, band_idx; uint16_t pad;
  uint16_t tag, len; uint8_t active, pad2; uint8_t omac[6]; };
struct bss_basic { uint16_t tag,len; uint8_t active,omac_idx,hw_bss_idx,band_idx;
  uint32_t conn_type; uint8_t conn_state,wmm_idx; uint8_t bssid[6];
  uint16_t bmc_tx_wlan_idx,bcn_interval; uint8_t dtim_period,phymode;
  uint16_t sta_idx,nonht_basic_phy; uint8_t phymode_ext,pad1; };
struct bss_info_req { uint8_t bss_idx; uint8_t pad[3]; struct bss_basic basic; };
struct edca_e { uint16_t cw_min,cw_max,txop,aifs; uint8_t guardtime,acm; };
struct tx_req { struct edca_e edca[4]; uint8_t bss_idx,qos,wmm_idx,pad; };
struct sniffer_req { uint8_t band_idx; uint8_t pad[3]; uint16_t tag,len; uint8_t enable; uint8_t pad2[3]; };
#pragma pack(pop)
static void hal_prescan_seq(void){
  printf("== HAL pre-scan sequence ==\n");
  struct dev_info_req d; memset(&d,0,sizeof d);
  d.tag=0; d.len=12; d.active=1; memcpy(d.omac,MYMAC,6);
  printf(" DEV_INFO_UPDATE(0x20001) sizeof=%zu\n",sizeof d);
  printf("  rc=%d\n", mcu_uni2(0x00020001u,7,&d,sizeof d,"dev_info"));
  struct bss_info_req b; memset(&b,0,sizeof b);
  b.basic.tag=0; b.basic.len=32; b.basic.active=1;
  b.basic.conn_type=0x00010001u; b.basic.conn_state=1;
  b.basic.bmc_tx_wlan_idx=19; b.basic.sta_idx=19; /* MWX_WTBL_RESERVED */
  printf(" BSS_INFO_UPDATE(0x20002) sizeof=%zu\n",sizeof b);
  printf("  rc=%d\n", mcu_uni2(0x00020002u,7,&b,sizeof b,"bss_info"));
  struct tx_req t; memset(&t,0,sizeof t);
  { static const int to_aci[4]={1,0,2,3};
    for(int ac=0;ac<4;ac++){ struct edca_e*e=&t.edca[to_aci[ac]];
      e->aifs=2; e->txop=0; e->cw_min=5; e->cw_max=10; } }
  printf(" SET_EDCA_PARMS(0x4001d) sizeof=%zu\n",sizeof t);
  printf("  rc=%d\n", mcu_ce(0x0004001du,&t,sizeof t,"edca"));
  struct sniffer_req sn; memset(&sn,0,sizeof sn);
  sn.tag=0; sn.len=8; sn.enable=0;
  printf(" SNIFFER(0x20024) sizeof=%zu\n",sizeof sn);
  printf("  rc=%d\n", mcu_uni2(0x00020024u,7,&sn,sizeof sn,"sniffer"));
}

/* HAL mt7921_mcu_set_mac_enable(sc, 0, 1): MCU_EXT_CMD_MAC_INIT_CTRL(0x000046ed) */
static void mac_enable(void){
  uint8_t req[4]={1,0,0,0}; /* enable=1, band=0 */
  int rc=mcu_ce(0x000046edu,req,sizeof req,"mac_enable");
  printf("  mac_enable(0x46ed) rc=%d\n",rc);
}

/* HAL mt7921_mcu_set_rate_txpower(): MCU_CE_CMD_SET_RATE_TX_POWER(0x0004005d) */
static void set_rate_txpower_2g(void){
  static const uint8_t ch2g[14]={1,2,3,4,5,6,7,8,9,10,11,12,13};
  uint8_t buf[44 + 8*162];
  for(int idx=0; idx<14; ){
    int n=(14-idx<8)?(14-idx):8;
    memset(buf,0,sizeof buf);
    /* 严格照 HAL mt7921_mcu_rate_txpower_band(): ver/len=0, n_chan=batch_size(8) */
    buf[4]=8;                              /* n_chan = batch_size 恒 8 */
    buf[5]=1;                              /* MT_TX_PWR_BAND_2GHZ */
    if(n<8 && idx+n>=14) buf[6]=1;         /* last_msg(仅最后一批) */
    buf[8]='0'; buf[9]='0';                /* alpha2 "00" */
    for(int j=0;j<n;j++,idx++){
      uint8_t *s=buf+44+j*162;
      s[0]=ch2g[idx];
      memset(s+1,0x28,161);                /* 20 dBm */
    }
    int rc=mcu_ce(0x0004005du,buf,(uint32_t)(44+n*162),"txpower_2g");
    printf("  txpower_2g n=%d last=%u rc=%d\n",n,buf[6],rc);
  }
}
/* ================= TX 通路（管理帧 auth） ================= */
#define TXRING 0xd4300u
struct txwi_t { uint32_t w[8]; uint16_t msdu_id[4]; struct { uint32_t b0; uint16_t len0, len1; uint32_t b1; } ptr[2]; };
static void tx_kick(uint32_t cidx){ wr(TXRING+8, cidx & 255); }
static uint32_t g_wcid=0, g_rate=0, g_qidx=3, g_txstatus=0;
static int tx_send_frame(const uint8_t *frame, uint32_t flen, uint32_t subtype, const char *tag){
  struct txwi_t *t=(struct txwi_t*)TXWIV;
  memcpy(TXPAY,frame,flen); __sync_synchronize();
  memset(TXWIV,0,64);
  uint32_t tb=(flen+32)&0xffffu;
  /* w0: bytes | MT_TX_TYPE_CT(0) | Q_IDX=3 (VO, HAL 管理帧队列) */
  t->w[0]=tb | ((g_qidx&0x1f)<<25);
  /* w1: LONG_FORMAT | wcid | HDR_FORMAT_802_11 | HDR_INFO(hdrlen/2=12) */
  t->w[1]=0x80000000u|0x00020000u|(12u<<11)|(g_wcid&0x3ffu);
  /* w2: FRAME_TYPE(0) | SUB_TYPE | FIX_RATE | HTC_VLD | MULTICAST(若 addr1 为组播/广播) */
  { uint32_t ftype=((frame[0]&0x0c)==0x08)?2u:0u;   /* 0=管理, 2=数据 */
    t->w[2]=(ftype<<4)|(subtype&0x0f)|(1u<<31)|(1u<<13)|((flen>=5 && (frame[4]&1))?(1u<<10):0u); }
  /* w3: REM_TX_COUNT(15) | BA_DISABLE */
  t->w[3]=(15u<<11)|(1u<<28);
  /* w5: 严格照 26 工作驱动 = PID=1（无 TX_STATUS_HOST 位） */
  t->w[5]= g_txstatus ? ((1u<<10)|1u) : 1u;
  /* w6: FIXED_BW | rate (0x3fff 保留 MT_TX_RATE_MODE 位，如 OFDM 6M=0x4b) */
  t->w[6]=(1u<<2)|((g_rate&0x3fffu)<<16);
  /* w7: 26 工作驱动为 0 */
  t->w[7]=0u;
  static uint32_t g_msdu=2; g_msdu++;
  if(g_msdu > 0x7ff0u) g_msdu = 3;
  t->msdu_id[0]=(uint16_t)(0x8000u | (g_msdu & 0x7fffu)); /* VALID|唯一idx(>=3) */
  t->ptr[0].b0=(uint32_t)PTXPAY;
  t->ptr[0].len0=(uint16_t)(flen|0x8000); /* MT_TXD_LEN_LAST */
  __sync_synchronize();
  /* CPU→设备 方向缓存一致性：把 TXWI 与 payload 的 D-cache 清理到内存 */
  __builtin___clear_cache((char*)TXWIV, (char*)TXWIV+64);
  __builtin___clear_cache((char*)TXPAY, (char*)TXPAY+flen);
  uint32_t idx=txprod&255;
  DTX[idx*4+0]=(uint32_t)PTXWI;
  DTX[idx*4+1]=((64u&0x3fff)<<16)|(1u<<30);   /* SD_LEN0(64)|LAST_SEC0 */
  DTX[idx*4+2]=0; DTX[idx*4+3]=0;
  __sync_synchronize();
  txprod++; tx_kick(txprod);
  printf("  [%s] TXWI w0=%08x w1=%08x w2=%08x w3=%08x w5=%08x w6=%08x w7=%08x len=%u cidx=%u\n",
         tag,t->w[0],t->w[1],t->w[2],t->w[3],t->w[5],t->w[6],t->w[7],flen,txprod&255);
  int ok=0; for(int i=0;i<200;i++){ if((rr(TXRING+0xc)&255)==(txprod&255)){ok=1;break;} usleep(2000);} 
  printf("  [%s] TX done=%d didx=%u HOST=0x%08x\n",tag,ok,rr(TXRING+0xc),rr(0xd4200));
  return ok?0:-1;
}

/* HAL mt7921_mcu_set_chan_info(MCU_EXT_CMD_CHANNEL_SWITCH=0x8ed) + mt7921_mac_set_timing() */
#pragma pack(push,1)
struct chan_info_req { uint8_t control_ch, center_ch, bw, tx_streams_num, rx_streams, switch_reason,
  band_idx, center_ch2; uint16_t cac_case; uint8_t channel_band, rsv0; uint32_t outband_freq;
  uint8_t txpower_drop, ap_bw, ap_center_ch, rsv1[57]; };
#pragma pack(pop)

/* HAL: MCU_EXT_CMD_SET_RX_PATH(0x4eed) 用同一 chan_info 结构，band/phy 使能相关 */
static int set_rx_path(int ch, int band){
  struct chan_info_req r; memset(&r,0,sizeof r);
  r.control_ch=(uint8_t)ch; r.center_ch=(uint8_t)ch; r.bw=0;
  r.tx_streams_num=2; r.rx_streams=2; r.switch_reason=0; r.band_idx=0;
  r.channel_band=(uint8_t)band;
  printf("== SET_RX_PATH ch=%d band=%d ==\n",ch,band);
  int rc=mcu_ce(0x00004eedu,&r,sizeof r,"set_rx_path");
  printf("  set_rx_path rc=%d\n",rc);
  usleep(50000);
  return rc;
}
static int set_channel(int ch, int band){
  struct chan_info_req r; memset(&r,0,sizeof r);
  r.control_ch=(uint8_t)ch; r.center_ch=(uint8_t)ch; r.bw=0; /* 20MHz */
  r.tx_streams_num=2; r.rx_streams=2; r.switch_reason=0; r.band_idx=0;
  r.channel_band=(uint8_t)band; /* 0=2.4GHz, 1=5GHz, 2=6GHz */
  printf("== CHANNEL_SWITCH ch=%d band=%d sizeof=%zu ==\n",ch,band,sizeof r);
  int rc=mcu_ce(0x000008edu,&r,sizeof r,"chan_switch");
  printf("  chan_switch rc=%d\n",rc);
  if(rc) return rc;
  /* HAL mt7921_mac_set_timing(): 配置 TMAC IFS/超时并清除 ARB_SCR TX/RX disable */
  wr(rg(0x820f3080u), rgr(0x820f3080u) | 0x300u);
  usleep(10);
  wr(rg(0x820f4090u), 231u | (41u << 16));
  wr(rg(0x820f4094u), 60u | (28u << 16));
  wr(rg(0x820f40a4u), 360u | (2u << 10) | ((band ? 16u : 10u) << 16) | (9u << 24));
  { uint32_t v = rgr(0x820f2084u); wr(rg(0x820f2084u), (v & ~0x3fffu) | 0x49u); }
  wr(rg(0x820f3080u), rgr(0x820f3080u) & ~0x300u);
  usleep(100000);
  return rc;
}

/* HAL mt7921_mcu_set_associated_bss(1): BSS_INFO_UPDATE conn_state=0(connected) */
static int bss_connect(const uint8_t *bssid, int ch, int band){
  struct bss_info_req b; memset(&b,0,sizeof b);
  b.bss_idx=0;
  b.basic.tag=0; b.basic.len=32; b.basic.active=1;
  b.basic.omac_idx=0; b.basic.hw_bss_idx=0; b.basic.band_idx=0;
  b.basic.conn_type=0x00010001u;          /* STA | INFRA */
  b.basic.conn_state=0;                   /* associated=1 -> 0 */
  b.basic.wmm_idx=0;
  memcpy(b.basic.bssid,bssid,6);
  b.basic.bmc_tx_wlan_idx=19; b.basic.sta_idx=1;
  b.basic.bcn_interval=100; b.basic.dtim_period=2;
  b.basic.phymode = (band==0)?0x06:0x11;  /* 0=2G: B|G ; 1=5G: A|AN */
  b.basic.nonht_basic_phy=0x0003;
  printf("== BSS_INFO conn_state=connected(bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%d) ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],ch);
  int rc=mcu_uni2(0x00020002u,7,&b,sizeof b,"bss_connect");
  printf("  bss_connect rc=%d\n",rc);
  return rc;
}

/* HAL mt7921_mcu_set_associated_peer: STA_REC_UPDATE(hdr + basic TLV + state TLV) */
#pragma pack(push,1)
struct sta_req_hdr_t { uint8_t bss_idx, wlan_idx_lo; uint16_t tlv_num; uint8_t is_tlv_append, muar_idx, wlan_idx_hi, rsv; };
struct sta_rec_basic_t { uint16_t tag, len; uint32_t conn_type; uint8_t conn_state, qos; uint16_t aid; uint8_t peer[6]; uint16_t extra_info; };
struct sta_rec_state_t { uint16_t tag, len; uint32_t flags; uint8_t state, vht_opmode, action, rsv; };
#pragma pack(pop)
static int sta_rec_peer(const uint8_t *bssid){
  uint8_t buf[128]; memset(buf,0,sizeof buf); int o=0;
  /* sta_req_hdr: wlan_idx_lo=1 (AP peer wcid=1, 与 HAL S_AUTH 一致) */
  buf[o]=0; buf[o+1]=1; *(uint16_t*)(buf+o+2)=3; buf[o+4]=1; buf[o+5]=0; buf[o+6]=0; buf[o+7]=0; o+=8;
  /* sta_rec_basic */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=0; t[1]=16; uint32_t*t32=(uint32_t*)(buf+o+4); *t32=0x00010001u;
    buf[o+8]=1; buf[o+9]=0; *(uint16_t*)(buf+o+10)=1; memcpy(buf+o+12,bssid,6); *(uint16_t*)(buf+o+18)=0x0003; o+=20; }
  /* sta_rec_state */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=7; t[1]=8; *(uint32_t*)(buf+o+4)=0; buf[o+8]=1; buf[o+9]=0; buf[o+10]=0; buf[o+11]=0; o+=12; }
  /* sta_rec_wtbl (含嵌套 generic + hdr_trans) */
  int wt=o; o+=12;                      /* 先留 12 字节头 */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=0; t[1]=16; memcpy(buf+o+4,bssid,6);
    buf[o+10]=0; buf[o+11]=0; buf[o+12]=0; buf[o+13]=0; buf[o+14]=0; buf[o+15]=0;
    *(uint16_t*)(buf+o+16)=0; buf[o+18]=0; buf[o+19]=0; o+=20; }
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=6; t[1]=4; buf[o+4]=0; buf[o+5]=0; buf[o+6]=0; buf[o+7]=0; o+=8; }
  { uint16_t*t=(uint16_t*)(buf+wt); t[0]=0x0d; t[1]=(uint16_t)(o-wt-4);
    buf[wt+4]=1; buf[wt+5]=1; /* wlan_idx_lo=1, operation=WTBL_RESET_AND_SET */
    *(uint16_t*)(buf+wt+6)=2; /* tlv_num=2 */
    buf[wt+8]=0; buf[wt+9]=0; buf[wt+10]=0; buf[wt+11]=0; }
  printf("== STA_REC_UPDATE+WTBL(hdr_trans) peer=%02x:%02x:%02x:%02x:%02x:%02x len=%d ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],o);
  int rc=mcu_uni2(0x00020003u,7,buf,o,"sta_rec");
  printf("  sta_rec+wtbl rc=%d\n",rc);
  return rc;
}

/* HAL: UNI_BSS_INFO_RLM(2) 通道上下文 */
#pragma pack(push,1)
struct bss_rlm_req { uint8_t bss_idx; uint8_t pad[3];
  uint16_t tag, len; uint8_t control_channel, center_chan, center_chan2, bw;
  uint8_t tx_streams, rx_streams, short_st, ht_op_info; uint8_t sco, band, pad2[2]; };
#pragma pack(pop)
static int bss_rlm(int ch, int band){
  struct bss_rlm_req r; memset(&r,0,sizeof r);
  r.bss_idx=0; r.tag=2; r.len=(uint16_t)sizeof(r)-4;
  r.control_channel=(uint8_t)ch; r.center_chan=(uint8_t)ch; r.center_chan2=0; r.bw=0;
  r.tx_streams=2; r.rx_streams=2; r.short_st=1; r.ht_op_info=0;
  r.sco=0; r.band=(uint8_t)(band==0?0:1);
  printf("== BSS_INFO RLM ch=%d band=%d sizeof=%zu ==\n",ch,band,sizeof r);
  int rc=mcu_uni2(0x00020002u,7,&r,sizeof r,"bss_rlm");
  printf("  bss_rlm rc=%d\n",rc);
  return rc;
}

/* 组装并发送 assoc request（mgmt subtype 0，方向位清零） */
static int do_assoc_req(const uint8_t *bssid){
  uint8_t f[256]; memset(f,0,sizeof f);
  int o=0;
  f[0]=0x00; f[1]=0x00;
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  o=24;
  f[o++]=0x01; f[o++]=0x04;            /* capability: ESS */
  f[o++]=10; f[o++]=0x00;              /* listen interval = 10 */
  f[o++]=0x00; f[o++]=(uint8_t)(int)selected.len;   /* SSID IE */
  if((int)selected.len){ memcpy(f+o,selected.name,(int)selected.len); o+=(int)selected.len; }
  f[o++]=0x01; f[o++]=0x08;            /* supported rates */
  f[o++]=0x82; f[o++]=0x84; f[o++]=0x8b; f[o++]=0x96; f[o++]=0x0c; f[o++]=0x12; f[o++]=0x18; f[o++]=0x24;
  printf("== ASSOC_REQ -> %02x:%02x:%02x:%02x:%02x:%02x ssid_len=%d len=%d ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],(int)selected.len,o);
  return tx_send_frame(f, (uint32_t)o, 0, "assoc");
}
/* ---- 数据面探测：DHCP DISCOVER -> OFFER -> REQUEST -> ACK ---- */
static uint16_t ip_csum(const uint8_t *d,int n){
    uint32_t sum=0;
    for(int i=0;i+1<n;i+=2) sum+=(uint16_t)((d[i]<<8)|d[i+1]);
    if(n&1) sum+=(uint16_t)(d[n-1]<<8);
    while(sum>>16) sum=(sum&0xffff)+(sum>>16);
    return (uint16_t)~sum;
}
struct dhcp_lease {
    int got_offer, got_ack;
    uint8_t yiaddr[4], server[4], mask[4], gw[4], dns[4];
};
static struct dhcp_lease lease;

static void put_ip(uint8_t *p,const char *s){
    unsigned a=0,b=0,c=0,d=0; sscanf(s,"%u.%u.%u.%u",&a,&b,&c,&d);
    p[0]=(uint8_t)a;p[1]=(uint8_t)b;p[2]=(uint8_t)c;p[3]=(uint8_t)d;
}
/* 构造并发送 DHCP 报文：msg=1 DISCOVER, 3 REQUEST */
static int dhcp_send(const uint8_t *bssid,uint8_t msg){
    uint8_t f[360]; memset(f,0,sizeof f); int o=0;
    f[o++]=0x08; f[o++]=0x01; o+=2;
    memcpy(f+o,bssid,6); o+=6;
    memcpy(f+o,MYMAC,6); o+=6;
    memset(f+o,0xff,6); o+=6;
    o+=2;
    static const uint8_t llc[8]={0xaa,0xaa,0x03,0x00,0x00,0x00,0x08,0x00};
    memcpy(f+o,llc,8); o+=8;
    int ip=o;
    int total=20+8+244;
    f[o+0]=0x45; f[o+1]=0; f[o+2]=(uint8_t)(total>>8); f[o+3]=(uint8_t)total;
    f[o+8]=64; f[o+9]=17;
    memset(f+o+12,0,4); memset(f+o+16,0xff,4);
    int udp=o+20;
    f[udp]=0;f[udp+1]=68; f[udp+2]=0;f[udp+3]=67;
    f[udp+4]=0; f[udp+5]=(uint8_t)(8+244);
    int bo=udp+8;
    f[bo]=1; f[bo+1]=1; f[bo+2]=6;
    f[bo+4]=0x12; f[bo+5]=0x34; f[bo+6]=0x56; f[bo+7]=0x78;
    memcpy(f+bo+28,MYMAC,6);
    f[bo+236]=99;f[bo+237]=130;f[bo+238]=83;f[bo+239]=99;
    int q=bo+240;
    f[q++]=53; f[q++]=1; f[q++]=msg;                       /* 消息类型 */
    if(msg==1){
        f[q++]=55; f[q++]=4; f[q++]=1; f[q++]=3; f[q++]=6; f[q++]=54;
    } else {
        f[q++]=50; f[q++]=4; memcpy(f+q,lease.yiaddr,4); q+=4;   /* 请求的 IP */
        f[q++]=54; f[q++]=4; memcpy(f+q,lease.server,4); q+=4;   /* 服务器标识 */
        f[q++]=55; f[q++]=4; f[q++]=1; f[q++]=3; f[q++]=6; f[q++]=54;
    }
    f[q++]=255;
    o=bo+244;
    uint16_t c=ip_csum(f+ip,20); f[ip+10]=(uint8_t)(c>>8); f[ip+11]=(uint8_t)c;
    printf("== DHCP %s -> 广播（经 %02x:%02x:%02x:%02x:%02x:%02x）len=%d ==\n",
        msg==1?"DISCOVER":"REQUEST",
        bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],o);
    return tx_send_frame(f,(uint32_t)o,0x00,msg==1?"dhcp-disc":"dhcp-req");
}
static void dhcp_rx(const uint8_t *f,size_t len){
    if(len<24+8+28) return;
    if((f[0]&0x0c)!=0x08) return;
    size_t p=24;
    if(f[0]&0x80) p+=2;
    if(len<p+8+20) return;
    if(memcmp(f+p,"\xaa\xaa\x03\x00\x00\x00\x08\x00",8)) return;
    p+=8;
    const uint8_t *ip=f+p;
    if((ip[0]>>4)!=4 || ip[9]!=17) return;
    int ihl=(ip[0]&0xf)*4;
    const uint8_t *udp=ip+ihl;
    if(!(udp[0]==0&&udp[1]==67&&udp[2]==0&&udp[3]==68)) return;
    const uint8_t *bo=udp+8;
    if(bo[0]!=2) return;
    if(bo[236]!=99||bo[237]!=130) return;
    int msg=0, has_sid=0, has_mask=0, has_gw=0, has_dns=0;
    const uint8_t *sid=NULL,*mask=NULL,*gw=NULL,*dns=NULL;
    for(int i=240;i<240+240 && bo[i]!=255;){
        int opt=bo[i], l=bo[i+1]; const uint8_t *v=bo+i+2;
        if(opt==0){ i++; continue; }
        if(i+2+l>480) break;
        if(opt==53 && l>=1) msg=v[0];
        else if(opt==54 && l>=4){ sid=v; has_sid=1; }
        else if(opt==1 && l>=4){ mask=v; has_mask=1; }
        else if(opt==3 && l>=4){ gw=v; has_gw=1; }
        else if(opt==6 && l>=4){ dns=v; has_dns=1; }
        i+=2+l;
    }
    if(msg==2){
        memcpy(lease.yiaddr,bo+16,4);
        if(has_sid) memcpy(lease.server,sid,4);
        lease.got_offer=1;
        printf("★★ DHCP OFFER: 提供地址 %u.%u.%u.%u  服务器 %u.%u.%u.%u\n",
            lease.yiaddr[0],lease.yiaddr[1],lease.yiaddr[2],lease.yiaddr[3],
            lease.server[0],lease.server[1],lease.server[2],lease.server[3]);
        return;
    }
    if(msg==5){
        memcpy(lease.yiaddr,bo+16,4);
        if(has_mask) memcpy(lease.mask,mask,4);
        if(has_gw)   memcpy(lease.gw,gw,4);
        if(has_dns)  memcpy(lease.dns,dns,4);
        lease.got_ack=1;
        printf("★★★ DHCP ACK：租约地址 %u.%u.%u.%u\n",lease.yiaddr[0],lease.yiaddr[1],lease.yiaddr[2],lease.yiaddr[3]);
        if(has_mask) printf("     子网掩码 %u.%u.%u.%u\n",mask[0],mask[1],mask[2],mask[3]);
        if(has_gw)   printf("     网关     %u.%u.%u.%u\n",gw[0],gw[1],gw[2],gw[3]);
        if(has_dns)  printf("     DNS      %u.%u.%u.%u\n",dns[0],dns[1],dns[2],dns[3]);
    }
}

static int do_auth(const uint8_t *bssid, uint16_t authseq){
  uint8_t f[64]; memset(f,0,sizeof f);
  f[0]=0xb0; f[1]=0x00;                      /* mgmt / auth */
  f[2]=0; f[3]=0;                            /* duration */
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  f[22]=0; f[23]=0;                          /* seq */
  f[24]=0; f[25]=0;                          /* algo = open */
  f[26]=(uint8_t)(authseq&0xff); f[27]=(uint8_t)(authseq>>8);
  f[28]=0; f[29]=0;                          /* status success */
  printf("== AUTH(open) -> %02x:%02x:%02x:%02x:%02x:%02x seq=%u ==\n",bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],authseq);
  return tx_send_frame(f,30,0x0b,"auth");
}

static int do_scan(uint8_t seq){
  mac_init(); keep_full_power(); mac_enable(); scan_prereq(); set_rate_txpower_2g(); hal_prescan_seq(); usleep(100000);
  struct sc_req r; memset(&r,0,sizeof r);
  /* 逐字段对齐 HAL mt7921_mcu_hw_scan() */
  static const uint8_t ch2g[]={1,2,3,4,5,6,7,8,9,10,11,12,13};
  int nchan=0;
  for(unsigned i=0;i<sizeof ch2g;i++){ r.channels[nchan].band=1; r.channels[nchan++].ch=ch2g[i]; }
  r.seq_num=seq; r.bss_idx=0;
  r.scan_type=0; r.probe_req_num=0; r.version=1;
  r.ssid_type=1; r.ssid_type_ext=0; r.ssids_num=0;
  r.channel_type=4; r.channels_num=(uint8_t)nchan; r.ext_channels_num=0;
  r.timeout_value=(uint16_t)(nchan*120*2+1000);
  r.channel_min_dwell_time=120; r.channel_dwell_time=120;
  r.ies_len=0; r.scan_func=0;
  memset(r.bssid,0xff,6);
  printf("== START_HW_SCAN seq=%u nchan=%d timeout=%u dwell=%u min_dwell=%u scan_func=0x%x ==\n",
         seq,nchan,r.timeout_value,r.channel_dwell_time,r.channel_min_dwell_time,r.scan_func);
  /* CE 命令必须用 mcu_txd(64B)，HAL TXDUMP: w8=800004c2 w9=0101a003 */
  scanning=1;
  int rc=mcu_ce(0x00040003u,&r,sizeof r,"start_hw_scan");
  printf("  start_hw_scan rc=%d\n",rc);
  return rc;
}

/* HAL: mwx_mcu_set_deep_sleep -> MCU_CE_CMD_CHIP_CONFIG(0x000400ca) with "KeepFullPwr 1" */
#pragma pack(push,1)
struct connac_cfg { uint16_t id; uint8_t type; uint8_t resp_type; uint16_t data_size; uint16_t resv; uint8_t data[320]; };
#pragma pack(pop)
static int keep_full_power(void){
  struct connac_cfg c; memset(&c,0,sizeof c); c.resp_type=0;
  snprintf((char*)c.data,sizeof c.data,"KeepFullPwr 1");
  printf("== CHIP_CONFIG KeepFullPwr 1 (sizeof=%zu) ==\n",sizeof c);
  int rc=mcu_ce(0x000400cau,&c,sizeof c,"chip_config");
  printf("  chip_config rc=%d\n",rc);
  return rc;
}
/* HAL mwx_mac_init + mwx_mac_init_band（寄存器写，未映射地址走 L1） */
static void mac_init(void){
  printf("== mwx_mac_init ==\n");
  /* MDP_DCR1: max rx len 8191<<3 */
  { uint32_t r=0x820cd004; uint32_t v=rgr(r); wr(rg(r),(v&~0xfff8u)|((8191u<<3)&0xfff8u)); printf("  MDP_DCR1 0x%08x -> 0x%08x\n",v,rgr(r)); }
  /* MDP_DCR0: clear DAMSDU_EN bit15 */
  { uint32_t r=0x820cd000; uint32_t v=rgr(r); wr(rg(r),v&~(1u<<15)); printf("  MDP_DCR0 0x%08x -> 0x%08x\n",v,rgr(r)); }
  /* WTBL update idx 0..19 */
  { int ok=0; for(int i=0;i<20;i++){ uint32_t r=0x820d4230; uint32_t v=rgr(r); uint32_t nv=(v&~0x3ffu)|((uint32_t)i&0x3ffu)|(1u<<12); wr(rg(r),nv);
      for(int t=0;t<50;t++){ if((rgr(r)&(1u<<31))==0){ok++;break;} usleep(1000);} }
    printf("  WTBL update ok=%d/20\n",ok); }
  for(int band=0;band<2;band++){
    uint32_t base=0x820f0000u-(uint32_t)band*0x10000u;
    { uint32_t r=base+0x40f4; uint32_t v=rgr(r); v=(v&~0x3fu)|0x3fu; v|=(1u<<17)|(1u<<18); wr(rg(r),v); printf("  band%d TMAC_CTCR0 -> 0x%08x\n",band,rgr(r)); }
    { uint32_t r=base+0x53c4; wr(rg(r),rgr(r)|(1u<<30)); }
    { uint32_t r=base+0x5380; wr(rg(r),rgr(r)|(1u<<30)); }
    { uint32_t r=base+0xd004; uint32_t v=rgr(r)|0x100u; wr(rg(r),v); v=rgr(r)|0x200u; wr(rg(r),v); }
    { uint32_t r=base+0x7000; uint32_t v=rgr(r); v=(v&~0xfff8u)|((8191u<<3)&0xfff8u); v&=~(1u<<23); wr(rg(r),v); printf("  band%d DMA_DCR0 -> 0x%08x\n",band,rgr(r)); }
    { uint32_t r=base+0x9008; uint32_t v=rgr(r); v=(v&~((0x3u<<30)|(0x3u<<24)))|(0u<<30)|(0x3u<<24); wr(rg(r),v); printf("  band%d WTBLOFF_RSCR -> 0x%08x\n",band,rgr(r)); }
  }
  /* RX 过滤：清零 MT_WF_RFCR(0/1) = 不过滤任何帧（关键！否则收不到 beacon/auth） */
  { uint32_t r0=0x820f5000u, r1=0x820e5000u;
    printf("  RFCR before: band0=0x%08x band1=0x%08x\n",rgr(r0),rgr(r1));
    wr(rg(r0),0); wr(rg(r1),0);
    printf("  RFCR after : band0=0x%08x band1=0x%08x\n",rgr(r0),rgr(r1)); }
}
static uint32_t rr(uint32_t o);
static void wr(uint32_t o,uint32_t v);
static uint32_t rg(uint32_t reg);
static uint32_t rgr(uint32_t reg);
static void rmw(uint32_t o,uint32_t v,uint32_t m);
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  uint8_t id=cmd&0xff, ext=(cmd>>8)&0xff, query=(cmd>>16)&1;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=0x8000;
  va[36]=id; va[37]=0xa0; va[38]=query?2:1; va[39]=(uint8_t)((p17%15)+1);
  va[40]=0; va[41]=ext; va[42]=0; va[43]=ext?1:0;
  if(len) memcpy(va+64,payload,len);
  __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYTXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){ if((rr(R17+12)&255)==(p17&255)) break; if(t==999) return -2; usleep(1000); } 
  if(id==0x8a) return wait_command(tag,CAP_CMD,va[39],id,1500);
  if(ext) return wait_command(tag,EXT_CMD,va[39],ext,1500);
  /* 无同步结果的命令只报告提交状态，异步事件统一转交接收函数。 */
  printf("[%s] 已提交，未声明固件确认\n",tag);
  return 0;
}
static uint8_t *load_file(const char *path,long *n){
    FILE *in=fopen(path,"rb");
    if(!in) return NULL;
    uint8_t *p=NULL;
    if(!fseek(in,0,SEEK_END) && (*n=ftell(in))>0 && *n<=32*1024*1024 && !fseek(in,0,SEEK_SET)){
        p=malloc((size_t)*n);
        if(p && fread(p,1,(size_t)*n,in)!=(size_t)*n){ free(p); p=NULL; }
    }
    fclose(in);
    return p;
}
static int valid_files(const uint8_t *p,size_t n,const uint8_t *r,size_t m){
    if(n<96 || m<36) return 0;
    unsigned np=rd_be(p+44),nr=r[m-34];
    if(!np || np>(n-96)/64 || !nr || nr>(m-36)/40) return 0;
    for(unsigned i=0;i<np;i++){
        const uint8_t *s=p+96+64*i;
        size_t off=rd_be(s+4);
        if(off>n || rd_be(s+16)>n-off) return 0;
    }
    size_t start=m-36-40*nr,left=start;
    for(unsigned i=0;i<nr;i++){
        size_t len=rd_le(r+start+40*i+20);
        if(len>left) return 0;
        left-=len;
    }
    return 1;
}

int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 if((argc!=6 && argc!=7) || !argv[5][0] || strlen(argv[5])>32 ||
    (argc==7 && strcmp(argv[6],"verify") && strcmp(argv[6],"join"))){
    puts("参数为补丁、固件、两个空参数、网络名、可选模式 verify 或 join"); return 2;
 }
 strcpy(g_target,argv[5]);
 const char *pp=argv[1], *rp=argv[2];
 if(argc>1)pp=argv[1]; if(argc>2)rp=argv[2]; if(argc>3&&strcmp(argv[3],"r17")==0)SCAT17=1; if(argc>3&&strcmp(argv[3],"r16txd")==0)SCAT16T=1;
 long pl=0,rl=0;
 uint8_t *pf=load_file(pp,&pl), *rf=load_file(rp,&rl);
 if(!pf || !rf || !valid_files(pf,pl,rf,rl)){ free(pf); free(rf); puts("固件读取或分段检查失败"); return 3; }
 printf("patch=%ld ram=%ld\n",pl,rl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere) || bs<0x100000) return 3; BAR=(volatile uint8_t*)ba;
 int result=4;
 uint64_t a1,a2,a3,a4; void*v1,*v2,*v3,*v4;
 if(dmalloc(0x1000,&a1,&P17,&v1))goto cleanup; if(dmalloc(0x1000,&a2,&P16,&v2))goto cleanup; if(dmalloc(0x1000,&a3,&PRX,&v3))goto cleanup; {uint64_t a5; void*v5; if(dmalloc(0x2000,&a5,&P2,&v5))goto cleanup; DRX2=(volatile uint32_t*)v5;}
 {uint64_t a6; void*v6; g_wa_n=512; if(dmalloc(0x100000,&a6,&PWA,&v6)){ printf("  1MB WA alloc failed, fallback 512KB (WA ring=256)\n"); g_wa_n=256; a6=0; if(dmalloc(0x80000,&a6,&PWA,&v6))goto cleanup; } WAV=(uint8_t*)v6; memset(WAV,0,(size_t)g_wa_n*2048);
 {uint64_t a8,a9; void*v8,*v9; if(dmalloc(0x1000,&a8,&PDATA,&v8))goto cleanup; if(dmalloc(0x80000,&a9,&DATAP,&v9))goto cleanup; DDATA=(volatile uint32_t*)v8; DATAV=(uint8_t*)v9; memset((void*)DDATA,0,0x1000); memset(DATAV,0,0x80000); printf("RXDATA desc=0x%llx buf=0x%llx\n",(unsigned long long)PDATA,(unsigned long long)DATAP);}
 {uint64_t t1,t2,t3; void*v1,*v2,*v3;
  if(dmalloc(0x1000,&t1,&PTX,&v1))goto cleanup; if(dmalloc(0x1000,&t3,&PTXWI,&v3))goto cleanup; if(dmalloc(0x1000,&t2,&PTXPAY,&v2))goto cleanup;
  DTX=(volatile uint32_t*)v1; TXWIV=(uint8_t*)v3; TXPAY=(uint8_t*)v2;
  memset((void*)DTX,0,0x1000); memset(TXWIV,0,0x1000); memset(TXPAY,0,0x1000);
  printf("TXRING desc=0x%llx txwi=0x%llx pay=0x%llx\n",(unsigned long long)PTX,(unsigned long long)PTXWI,(unsigned long long)PTXPAY);} printf("PWA=0x%llx P2=0x%llx\n",(unsigned long long)PWA,(unsigned long long)P2); /*desc reuse DRX2*/ }
 if(dmalloc(0xC0000,&a4,&BIGP,&v4))goto cleanup;
 D17=(volatile uint32_t*)v1;D16=(volatile uint32_t*)v2;DRX=(volatile uint32_t*)v3;BIG=(uint8_t*)v4;
 memset((void*)D17,0,0x1000);memset((void*)D16,0,0x1000);memset((void*)DRX,0,0x1000);memset((void*)DRX2,0,0x2000);memset(BIG,0,0xC0000);
 /* MT_CONN_ON_LPCTL fw_own->drv_own (HAL attach: mwx_mcu_fw_pmctrl + drv_pmctrl) */
 { uint32_t lp=0xe0010; /* 0x7c060010 */ wr(lp,0x1u); int ok=0; for(int t=0;t<300;t++){ if(rr(lp)&0x4u){ok=1;break;} usleep(5000);} 
   printf("LPCTL fw_own=%d reg=0x%08x\n",ok,rr(lp));
   wr(lp,0x2u); usleep(3000); ok=0; for(int t=0;t<300;t++){ if((rr(lp)&0x4u)==0){ok=1;break;} usleep(5000);} 
   printf("LPCTL drv_own=%d reg=0x%08x\n",ok,rr(lp)); }
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 (void)l1rr(0x18060010); l1wr(0x18060010,0x2); {int ok=0;for(int i=0;i<500;i++){if((l1rr(0x18060010)&1)==0){ok=1;break;}usleep(10000);} printf("drv-own=%d\n",ok);} 
 wr(0x10194,rr(0x10194)|0x100u);
 for(int i=0;i<256;i++)D17[i*4+1]=0u; for(int i=0;i<128;i++)D16[i*4+1]=0u;
 wr(R17,(uint32_t)P17);wr(R17+4,256);wr(R17+8,0);wr(R17+0xc,0);
 wr(R16,(uint32_t)P16);wr(R16+4,128);wr(R16+8,0);wr(R16+0xc,0);
 for(int i=0;i<8;i++){DRX[i*4]=(uint32_t)(BIGP+RXOFF+i*2048);DRX[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);DRX[i*4+2]=0;DRX[i*4+3]=0;}
 wr(RXR,(uint32_t)PRX);wr(RXR+4,8);wr(RXR+8,7);wr(RXR+0xc,0);
 for(int i=0;i<g_wa_n;i++){DRX2[i*4]=(uint32_t)(PWA+i*2048);DRX2[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);DRX2[i*4+2]=0;DRX2[i*4+3]=0;}
 wr(0xd4540,(uint32_t)P2);wr(0xd4540+4,(uint32_t)g_wa_n);wr(0xd4540+8,(uint32_t)(g_wa_n-1));wr(0xd4540+0xc,0);
 for(int i=0;i<256;i++){DDATA[i*4]=(uint32_t)(DATAP+i*2048);DDATA[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);DDATA[i*4+2]=0;DDATA[i*4+3]=0;}
 wr(0xd4520,(uint32_t)PDATA);wr(0xd4520+4,256);wr(0xd4520+8,255);wr(0xd4520+0xc,0);
 for(int i=0;i<256;i++)DTX[i*4+1]=0; wr(TXRING,(uint32_t)PTX);wr(TXRING+4,256);wr(TXRING+8,0);wr(TXRING+0xc,0);
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4600,PF(0x140,4));wr(0xd4604,PF(0x180,4));wr(0xd4608,PF(0x1c0,4));wr(0xd460c,PF(0x200,4));
 wr(0xd4610,PF(0x240,4));wr(0xd4614,PF(0x280,4));wr(0xd4618,PF(0x2c0,4));
 wr(0xd4640,PF(0x340,4));wr(0xd4644,PF(0x380,4));
 wr(0xd4680,PF(0x0,4));wr(0xd4688,PF(0x40,4));wr(0xd468c,PF(0x80,4));wr(0xd4690,PF(0xc0,4));wr(0xd4694,PF(0x100,4));
 wr(0xd420c,0xffffffffu);wr(0xd42f0,0);
 uint32_t mm=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|mm); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0x2c47fff5u);
 printf("GLO=0x%08x\n",rr(GLO));
 /* MT76: mt76_connac_mcu_restart -> NIC_POWER_CTRL(0x04){power_mode=1}, then poll FW_PWR_ON */
 {uint8_t pw[4]={1,0,0,0}; mcu(0x04,pw,4,"nic_power_ctrl");}
 {int ok=0;for(int t=0;t<1000;t++){uint32_t v=rgr(0x7c0600f0)&7;if(v==1){ok=1;break;}usleep(1000);} printf("FW_PWR_ON=%d reg=0x%08x\n",ok,rgr(0x7c0600f0));}
 /* PATCH SEM GET */
 {uint32_t op=1; mcu(0x10,&op,4,"patch_sem_get");}
 /* PATCH: header 96, sec 64 */
 uint32_t nreg=rd_be(pf+44); printf("patch regions=%u\n",nreg);
 for(uint32_t i=0;i<nreg;i++){ const uint8_t*sec=pf+96+i*64; uint32_t type=rd_be(sec); uint32_t offs=rd_be(sec+4); uint32_t addr=rd_be(sec+12); uint32_t len=rd_be(sec+16); uint32_t keyidx=rd_be(sec+20);
   if((type&0xffff)!=0x2){printf("  sec%u bad type %x\n",i,type);continue;}
   uint32_t mode=0x80000000u; /* NEED_RSP */
   if(keyidx!=0xffffffffu){ uint32_t enc=(keyidx>>24)&0xff; if(enc==1){ mode|=1u|8u; mode|=(keyidx<<1)&0x6u; } else if(enc==2){ mode|=1u|0x40u|8u; } }
   printf(" patch sec%u addr=0x%x len=%u mode=0x%x\n",i,addr,len,mode);
   uint32_t cid = (addr==0x200000u||addr==0x900000u)?0x05u:0x01u;
   uint32_t req[3]={addr,len,mode}; if(mcu(cid,req,12,"init")){ result=5; goto done; }
   if(scatter(pf+offs,len,"scatter")){ result=5; goto done; }
 }
 if(mcu(0x07,(uint8_t[4]){0,0,0,0},4,"patch_finish")){ result=5; goto done; } printf("  MISC after patch = 0x%08x\n",rgr(0x7c0600f0));
 {uint32_t op=0; mcu(0x10,&op,4,"patch_sem_rel");}
 /* RAM: trailer 36 at end, regions 40 before it */
 const uint8_t*tr=rf+rl-36; uint32_t rn=tr[2]; printf("ram regions=%u\n",rn);
 long off=0; uint32_t override=0,option=0;
 for(uint32_t i=0;i<rn;i++){ const uint8_t*reg=rf+(rl-36)- (rn-i)*40; uint32_t addr=rd_le(reg+16),len=rd_le(reg+20); uint8_t fs=reg[24];
   if(fs&(1<<6)){ off+=len; continue; }
   if(fs&(1<<5)) override=addr;
   uint32_t mode=gen_mode(fs,0);
   printf(" ram reg%u addr=0x%x len=%u fs=0x%x mode=0x%x\n",i,addr,len,fs,mode);
   uint32_t cid=(addr==0x200000u||addr==0x900000u)?0x05u:0x01u; uint32_t req[3]={addr,len,mode}; if(mcu(cid,req,12,"init")){ result=5; goto done; }
   if(scatter(rf+off,len,"scatter")){ result=5; goto done; } off+=len;
 }
 if(argc>4&&strcmp(argv[4],"noover")==0){override=0;option=0;} else { if(override) option|=1u; }
 printf("  MISC after ram = 0x%08x\n",rgr(0x7c0600f0)); printf("ram start override=0x%x option=0x%x\n",override,option);
 {uint32_t req[2]={option,override}; mcu(0x02,req,8,"fw_start");}
 {int rd=0;for(int t=0;t<1000;t++){uint32_t v=rgr(0x7c0600f0);if((v&3)==3){rd=1;printf("N9_RDY=1 at %dms reg=0x%08x\n",t*10,v);break;}usleep(10000);} if(!rd) io_error=1; if(!rd)printf("N9 timeout reg(0x7c0600f0)=0x%08x\n",rgr(0x7c0600f0));} 
 printf("final HOST=0x%08x\n",rr(0xd4200));
 result=10;
 if(io_error) goto done;
 event_trace=1;
 if(mcu_ce(0x0004008au,NULL,0,"capab") || !unicast_addr(MYMAC)){
     puts("未取得有效的本机地址，停止"); goto done;
 }
 if(do_scan(1)){ puts("扫描请求未提交"); goto done; }
 for(int t=0;t<15000 && !io_error;t++){
     pump(NULL);
     usleep(1000);
 }
 scanning=0;
 /* 扫描结束后必须取消硬件扫描：否则固件继续在其它信道扫描，
  * 切到目标信道后收不到任何数据帧（实测：监听 3.5s 内零帧）。*/
 mcu_ce(0x0004001bu,NULL,0,"cancel_scan");
 usleep(200000);
 /* 空闲态下固件往往不再向主机送帧：打开 sniffer(monitor) 让 RX 继续工作，
  * 否则切到目标信道后 3.5 秒只前进 1 帧（实测）。*/
 { struct sniffer_req sn; memset(&sn,0,sizeof sn); sn.tag=0; sn.len=8; sn.enable=1; sn.band_idx=0;
   printf("  [sniffer] enable=1 (band0)\n");
   printf("  rc=%d\n", mcu_uni2(0x00020024u,7,&sn,sizeof sn,"sniffer_on")); }
 usleep(50000);
 rx_refill_data();
 /* 扫描后固件通常会重设 RX 过滤：再次清零 RFCR，否则切到目标信道后一帧也收不到 */
 { uint32_t r0=0x820f5000u, r1=0x820e5000u;
   printf("  [scan后] RFCR band0=0x%08x band1=0x%08x -> 清零\n", rgr(r0), rgr(r1));
   wr(rg(r0),0); wr(rg(r1),0);
   printf("  [scan后] RFCR now  band0=0x%08x band1=0x%08x\n", rgr(r0), rgr(r1)); }
 if(io_error || !selected.valid){
     puts("没有找到匹配的有效低频段目标，停止"); result=11; goto done;
 }
 const uint8_t *ap=selected.addr;
 unsigned ch=selected.channel;
 printf("目标=%02x:%02x:%02x:%02x:%02x:%02x 信道=%u\n",
        ap[0],ap[1],ap[2],ap[3],ap[4],ap[5],ch);
 if(argc==6){ puts("仅扫描完成"); result=0; goto done; }
 result=12;
 if(set_rx_path(ch,0) || set_channel(ch,0) || io_error) goto done;
 pump(NULL);
 listening=1;
 for(int t=0;t<3500 && !seen && !io_error;t++){
     pump(NULL); usleep(1000);
     if(t%500==0) printf("   [监听%4dms] DIDX2=%u cursor2=%u io_error=%d\n", t, rr(0xd4520+12), cursor[2], io_error);
 }
 listening=0;
 { unsigned tot=0; for(int i=0;i<32;i++) tot+=mtk_dbg_kind[i];
   printf("[pump统计] 累计消费=%u 分布:", tot);
   for(int i=0;i<32;i++) if(mtk_dbg_kind[i]) printf(" kind%d=%u", i, mtk_dbg_kind[i]);
   printf("\n"); }
 if(!seen || io_error){ puts("切换后未再次确认同一目标，停止"); result=13; goto done; }
 puts("目标信道复核通过");
 if(strcmp(argv[6],"join")!=0){ result=0; goto done; }
 result=14;
 /* HAL 顺序：先登记 BSS/信道上下文(bss_info/rlm)，再登记 peer(sta_rec)。
  * 顺序颠倒时固件常不回应 STA_REC（实测：无匹配回执）。*/
 if(bss_connect(ap,ch,0) || bss_rlm(ch,0) || io_error) goto done;
 /* sta_rec 失败不阻断：先看 auth 是否能有回应（固件可能已由 bss_connect 建好 WTBL）*/
 if(sta_rec_peer(ap)) printf("  [warn] sta_rec 无回执，继续尝试 AUTH\n");
 g_wcid=1; g_rate=0; g_txstatus=1;
 pump(NULL);
 result=15;
 reply=0; expected_fc=0xb0;
 if(do_auth(ap,1) || !wait_management(0xb0,5000)) goto done;
 result=16;
 pump(NULL);
 reply=0; expected_fc=0x10;
 if(do_assoc_req(ap) || !wait_management(0x10,5000)) goto done;
 printf("关联响应成功，关联编号=%u。尚未验证密钥协商或联网。\n",association_id);
 { /* 数据面探测：发 DHCP DISCOVER 并听 3 秒 */
   result=0;
   /* DISCOVER 重试 3 次（校园网 DHCP 偶发不回应）*/
   for(int a=0;a<3 && !lease.got_offer && !io_error;a++){
       if(dhcp_send(ap,1)) break;
       for(int t=0;t<2000 && !lease.got_offer && !io_error;t++){ pump(NULL); usleep(1000); }
       printf("   (第 %d 次 DISCOVER 结束，offer=%d)\n", a+1, lease.got_offer);
   }
   /* REQUEST 同样重试 */
   for(int a=0;a<3 && lease.got_offer && !lease.got_ack && !io_error;a++){
       if(dhcp_send(ap,3)) break;
       for(int t=0;t<2000 && !lease.got_ack && !io_error;t++){ pump(NULL); usleep(1000); }
       printf("   (第 %d 次 REQUEST 结束，ack=%d)\n", a+1, lease.got_ack);
   }
   printf("===== DHCP 结果：%s =====\n",
       lease.got_ack ? "拿到完整租约（ACK）"
       : lease.got_offer ? "只收到 OFFER（未收到 ACK）"
       : "未收到 OFFER（可能需校园网认证/加密）");
 }
 result=0;
done:
 if(io_error) result=17;
 printf("结束，返回值=%d\n",result);
 rmw(GLO,0,0x5u); buslead(0);
cleanup:
 while(allocated) dmfree(allocations[--allocated]);
 IOServiceClose(C); IOObjectRelease(svc);
 free(pf); free(rf);
 return result;
}
