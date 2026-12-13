/* Proper MT7922 firmware loader per mt76: patch(segments)+ram(regions)+starts */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>


static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_ce_nowait(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_uniq(uint32_t cmd,uint32_t option,const void*payload,uint32_t len,const char*tag);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);
static int drain_ack(const char*tag,int ms);
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_uniq(uint32_t cmd,uint32_t option,const void*payload,uint32_t len,const char*tag);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);
static int drain_ack(const char*tag,int ms);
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
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,void**va){
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<60;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(3000);}
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k)return (int)k; *va=(void*)a;return 0;}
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
static volatile uint32_t *D17,*D16,*DRX,*DRX2,*DDATA,*DTX; static uint8_t*TXWIV,*TXPAY; static uint64_t PTX,PTXWI,PTXPAY; static uint32_t txprod=0; static uint8_t g_first_bssid[6]; static int g_first_chan=0; static uint8_t g_ssid[32]; static int g_ssid_len=0;
static char g_target[33]; static uint8_t g_tbssid[6]; static int g_tchan=0;
static uint8_t g_seen_bssid[6]; static int g_seen_ch=0; static uint8_t*DATAV; static uint64_t PDATA,DATAP; static uint8_t*WAV; static uint64_t PWA,PWA2; static uint8_t*BIG; static uint64_t P17,P16,PRX,P2,BIGP;
static uint32_t p17=0,p16=0; static int g_wa_n=512; static uint32_t cons16=0,last16=0;
static uint32_t rd_be(const uint8_t*p){return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];}
static uint32_t rd_le(const uint8_t*p){return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static int last_rx=0, last_rx2=0, last_wa=0; static uint32_t rd0=0, rd4=0; static int ce_opt=7; static uint32_t last_slot=0,last_off=0;


/* 环形回看：从硬件 didx 往回扫 n 个槽，打印最近真实写入的条目（不受我们游标影响） */
static void wa_ring_scan(const char *tag, int n){
  uint32_t d = rr(0xd4540+0xc);
  printf("  [%s] ring4 didx=%u scan_last=%d\n", tag, d, n);
  for(int k=n;k>=1;k--){
    uint32_t i = (d - (uint32_t)k) % (uint32_t)g_wa_n;
    uint32_t c = DRX2[i*4+1];
    if(!(c & 0x80000000u)) continue;
    uint8_t *b = WAV + WA_CPU_OFF + i*2048;
    uint32_t w0=*(uint32_t*)b, w1=*(uint32_t*)(b+4), w2=*(uint32_t*)(b+8);
    printf("     slot=%u ctrl=%08x L=%u ptype=%u w0=%08x w1=%08x w2=%08x\n",
      i, c, (c>>16)&0x3fff, (w0>>27)&0x1f, w0, w1, w2);
  }
}
/* 非破坏性窥视 WA 环：打印接下来 n 个槽的 ctrl/w0(ptype)/w1，用于确认 MCU 响应格式 */
static void wa_peek(const char *tag, int n){
  uint32_t d = rr(0xd4540+0xc);
  printf("  [%s] WA peek: didx=%u rd4=%u\n", tag, d, rd4);
  uint32_t c4 = rd4;
  for(int i=0;i<n && c4!=d;i++){
    uint32_t idx = c4 % (uint32_t)g_wa_n; c4++;
    uint32_t c = DRX2[idx*4+1];
    uint8_t *b = WAV + WA_CPU_OFF + idx*2048;
    uint32_t w0 = *(uint32_t*)b, w1 = *(uint32_t*)(b+4);
    printf("     slot=%u done=%u ctrl=0x%08x L=%u ptype=%u w0=%08x w1=%08x\n",
      idx, (c>>31)&1, c, (c>>16)&0x3fff, (w0>>27)&0x1f, w0, w1);
  }
}
static int drain_ack(const char*tag,int ms){
  int got=0; uint8_t *b=NULL; volatile uint32_t *DR=NULL;
  for(int t=0;t<ms;t++){
    uint32_t d1=rr(RXR+0xc), d2=rr(0xd4540+0xc); int hit=0;
    if(d2!=rd4) hit=2; else if(d1!=rd0) hit=1;
    if(!hit){ if(got) break; usleep(1000); continue; }
    uint32_t idx; uint32_t base;
    if(hit==1){
      uint32_t i0=rd0&7; if(!(DRX[i0*4+1]&0x80000000u)){ usleep(1000); continue; }
      idx=i0; rd0++; DR=DRX; base=RXR; b=BIG+RXOFF+idx*2048; last_wa=0;
    } else {
      uint32_t i4=rd4 % (uint32_t)g_wa_n;
      static int stall=0;
      if(!(DRX2[(rd4 % (uint32_t)g_wa_n)*4+1]&0x80000000u)){
        if(++stall > 50 && rr(0xd4540+0xc) != rd4){
          printf("  [%s] ring4 游标重同步: rd4 %u -> %u (硬件复位了索引)\n", tag, rd4, rr(0xd4540+0xc));
          rd4 = rr(0xd4540+0xc); stall=0; continue;
        }
        usleep(1000); continue;
      }
      stall=0;
      idx=i4; rd4++; DR=DRX2; base=0xd4540; b=WAV+WA_CPU_OFF+idx*2048; last_wa=1;
    }
    last_slot=idx; last_off=0;
    uint32_t c=DR[idx*4+1];
    printf("  [%s] ack ring%u slot=%u ctrl=0x%08x len=%u d0=%02x%02x%02x%02x\n",tag,hit==1?0:4,idx,c,(c>>16)&0x3fff,b[0],b[1],b[2],b[3]);
    wr(base+8, hit==1? rd0 : rd4);
    got=1;
  }
  if(!got){ wa_ring_scan(tag, 24); return -1; }
  return 0;
}


/* 逐帧消费 RX 环（cons 指针），按 hdr_gap 剥离 RXD，识别 802.11 类型 */
static void rx_consume(uint32_t base, volatile uint32_t *D, uint8_t *bufbase, uint64_t buf_phys, uint32_t count,
                       uint32_t *cons, int *nbeacon, int *nauth, int *nassoc, int *ndata, int *nother){
  for(;;){
    uint32_t d = rr(base+0xc);
    if (d == *cons) break;
    uint32_t idx = (*cons) % count;
    uint32_t c = D[idx*4+1];
    uint8_t *b = bufbase + idx*2048;
    (*cons)++;
    uint32_t L = (c>>16)&0x3fff; if(L>2048) L=2048;
    /* 重新武装该槽（RX 环必须回收缓冲，否则只收一批就停） */
    D[idx*4+0] = (uint32_t)(buf_phys + (uint64_t)idx*2048);
    D[idx*4+1] = ((2048u & 0x3fff)<<16) | (1u<<30);
    D[idx*4+2] = 0; D[idx*4+3] = 0;
    __sync_synchronize();

    uint32_t r1 = *(uint32_t*)(b+4), r2 = *(uint32_t*)(b+8);
    int nr = 6;
    if(r1&(1u<<14)) nr+=4;
    if(r1&(1u<<11)) nr+=4;
    if(r1&(1u<<12)) nr+=2;
    if(r1&(1u<<13)) nr+=2;
    if(r1&(1u<<15)) nr+=18;
    int pad = (r2>>14)&3;
    int gap = nr*4 + 2*pad;
    if ((uint32_t)gap + 24 > L) { (*nother)++; continue; }
    uint8_t *f = b + gap;
    uint8_t f0 = f[0], f1 = f[1];
    if ((f0 & 0x03) != 0) { (*nother)++; continue; }
    int ty = (f0>>2)&3, st = (f0>>4)&0xf;
    if (ty==0 && (st==0x8 || st==0x5)) { (*nbeacon)++; }
    else if (ty==0 && st==0xb) { (*nauth)++;
        printf("      *** AUTH frame: fc=%02x%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x algo=%u seq=%u status=%u\n",
          f0,f1, f[4],f[5],f[6],f[7],f[8],f[9], f[10],f[11],f[12],f[13],f[14],f[15],
          f[24]|(f[25]<<8), f[26]|(f[27]<<8), f[28]|(f[29]<<8)); }
    else if (ty==0 && st==0x1) { (*nassoc)++; printf("      *** ASSOC RESP: fc=%02x%02x status=%u\n", f0,f1, f[28]|(f[29]<<8)); }
    else if (ty==2) { (*ndata)++; }
    else { (*nother)++; }
  }
}
static int SCAT17=0, SCAT16T=0;
static int scatter17(const uint8_t*data,long len,const char*tag){
  long off=0; uint32_t total=0; const int MAXSLOT=8;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=BIG+slot*4096; memset(va,0,4096);
      uint32_t tot=64+(uint32_t)n; uint32_t*w=(uint32_t*)va; w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
      *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10)); va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17&0xf)+1);
      memcpy(va+64,data+off,n); __sync_synchronize();
      uint32_t di=(p17+slot)%256; D17[di*4]=(uint32_t)(BIGP+slot*4096); D17[di*4+1]=((tot&0x3fff)<<16)|(1u<<30); D17[di*4+2]=0; D17[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p17+=slot; total+=slot; wr(R17+8,p17);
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
  va[36]=(uint8_t)cid;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17&0xf)+1); memcpy(va+64,payload,len); __sync_synchronize();
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17);
  for(int t=0;t<1000;t++){if(rr(R17+0xc)>=p17)break;usleep(1000);} 
  return drain_ack(tag,800);
}

static void scanwa(const char*tag){ int f=-1; for(int i=0;i<0x100000;i++){ if(WAV[i]){f=i;break;} }
  if(f<0){printf("  SCANWA %s all zero\n",tag);return;}
  printf("  SCANWA %s first nonzero off=0x%x:",tag,f); for(int k=0;k<64;k++)printf("%02x",WAV[f+k]); printf("\n");
  for(int i=0;i<0x100000-6;i++){ if(WAV[i]==0x00&&WAV[i+1]==0x41&&WAV[i+2]==0x0e&&WAV[i+3]==0x9f&&WAV[i+4]==0x94&&WAV[i+5]==0xf5){ printf("  *** MAC FOUND in WA buf at off=0x%x ***\n",i); break; } } }

/* find capability response by signature 18 02 00 38 in WA buffer, parse TLV */
static void find_capab(void){
  for(int i=0;i<0x100000-536;i++){
    if(WAV[i]==0x18&&WAV[i+1]==0x02&&WAV[i+2]==0x00&&WAV[i+3]==0x38){
      uint8_t*b=WAV+i; printf("  CAPAB frame at off=0x%x\n",i);
      printf("   head:"); for(int k=0;k<64;k++)printf("%02x",b[k]); printf("\n");
      /* connac2 mcu rxd: rxd[6]=24B then len/pkt_type/eid/seq/option/pad/ext_eid/pad1/s2d => 24+12=36 */
      for(int hofs=36;hofs<=44;hofs+=4){
        uint16_t ne=(uint16_t)(b[hofs]|(b[hofs+1]<<8)); printf("   hdr@%d n_elements=%u\n",hofs,ne);
        int o=hofs+4;
        for(int e=0;e<ne&&o+8<=512;e++){
          uint32_t t=b[o]|(b[o+1]<<8)|((uint32_t)b[o+2]<<16)|((uint32_t)b[o+3]<<24);
          uint32_t l=b[o+4]|(b[o+5]<<8)|((uint32_t)b[o+6]<<16)|((uint32_t)b[o+7]<<24);
          printf("    tlv[%d] type=%u len=%u",e,t,l);
          if(t==7&&l>=6){ printf("  MAC=%02x:%02x:%02x:%02x:%02x:%02x",b[o+8],b[o+9],b[o+10],b[o+11],b[o+12],b[o+13]); }
          printf("\n"); o+=8+l; if(l>512)break;
        }
      }
      return;
    }
  }
  printf("  CAPAB signature 18020038 not found in WA buffer\n");
}
static void parse_capab(const uint8_t*b,int tag_off);

/* proper connac2 uni_txd (48B): len@32(u16), cid@34(u16), pkt@37, frag@38, seq@39, cksum@40, s2d@42, option@43 */
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096);
  uint32_t tot=48+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=(uint16_t)(tot-32);
  *(uint16_t*)(va+34)=(uint16_t)(cid&0xffff);
  va[36]=0; va[37]=0xa0; va[38]=0; va[39]=(uint8_t)((p17&0xf)+1);
  *(uint16_t*)(va+40)=0; va[42]=0; va[43]=(uint8_t)(option&0xff);
  memcpy(va+48,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYUNITXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  { int took=-1;
    for(int t=0;t<1000;t++){ if(rr(R17+0xc)>=p17){ took=t; break; } usleep(1000); }
    printf("  [uni-txd] %s prod=%u didx=%u fetched=%s(%dms) base=0x%08x cnt=%u\n",
           tag, p17, rr(R17+0xc), (took>=0)?"YES":"NO", took, rr(R17), rr(R17+4));
    if(took<0) return -2; }
  return drain_ack(tag,1500);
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
  static const uint8_t ch5g[]={36,40,44,48,52,56,60,64,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165};
  for(unsigned i=0;i<sizeof ch2g;i++){ e[n2*8]=(uint8_t)ch2g[i]; e[n2*8+1]=0; e[n2*8+2]=0; e[n2*8+3]=0; n2++; }
  for(unsigned i=0;i<sizeof ch5g;i++){ uint8_t*q=e+(n2+n5)*8; q[0]=(uint8_t)ch5g[i]; q[1]=0; q[2]=0; q[3]=0; n5++; }
  struct cdom_hdr2 *hh=(struct cdom_hdr2*)buf;
  hh->n_2ch=(uint8_t)n2; hh->n_5ch=(uint8_t)n5; hh->n_6ch=0;
  uint32_t len=12+(uint32_t)(n2+n5)*8;
  printf("== SET_CHAN_DOMAIN full n_2ch=%d n_5ch=%d len=%u ==\n",n2,n5,len);
  int rc=mcu_ce(0x0004000fu,buf,len,"chan_domain_full");
  printf("  chan_domain_full rc=%d\n",rc);
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_uniq(uint32_t cmd,uint32_t option,const void*payload,uint32_t len,const char*tag);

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
static void scanall(const char*tag){
  const uint8_t *bufs[2]={WAV,BIG}; const char*nm[2]={"WAV","BIG"}; int sz[2]={0x100000,0xC0000};
  for(int k=0;k<2;k++){ for(int i=0;i<sz[k]-8;i++){ if(bufs[k][i]==0x18&&bufs[k][i+1]==0x02&&bufs[k][i+2]==0x00&&bufs[k][i+3]==0x38){ printf("  SIG18 %s in %s at 0x%x\n",tag,nm[k],i); parse_capab(bufs[k]+i,i); } } }
}
static void parse_capab(const uint8_t*b,int tag_off){
  printf("   frame@0x%x full512:",tag_off); for(int k=0;k<160;k++)printf("%02x",b[k]); printf("\n");
  for(int hofs=36;hofs<=40;hofs+=4){
    uint16_t ne=(uint16_t)(b[hofs]|(b[hofs+1]<<8));
    printf("   try hdr@%d n_elements=%u\n",hofs,ne);
    if(ne==0||ne>64) continue;
    int o=hofs+4;
    for(int e=0;e<ne && o+8<=480;e++){
      uint32_t t=b[o]|(b[o+1]<<8)|((uint32_t)b[o+2]<<16)|((uint32_t)b[o+3]<<24);
      uint32_t l=b[o+4]|(b[o+5]<<8)|((uint32_t)b[o+6]<<16)|((uint32_t)b[o+7]<<24);
      printf("     tlv%02d type=%u len=%u data=",e,t,l);
      for(uint32_t k=0;k<l&&k<24;k++)printf("%02x",b[o+8+k]);
      printf("\n");
      if(t==7&&l>=6) printf("     *** MAC = %02x:%02x:%02x:%02x:%02x:%02x ***\n",b[o+8],b[o+9],b[o+10],b[o+11],b[o+12],b[o+13]);
      o+=8+l; if(l>480)break;
    }
  }
  for(int k=0;k<480;k++){ if(b[k]==0x00&&b[k+1]==0x41&&b[k+2]==0x0e&&b[k+3]==0x9f&&b[k+4]==0x94&&b[k+5]==0xf5){ printf("   *** MAC bytes found at frame+%d ***\n",k);} }
}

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
static const uint8_t MYMAC[6]={0x00,0x41,0x0e,0x9f,0x94,0xf5};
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
  static const uint8_t ch2g[14]={1,2,3,4,5,6,7,8,9,10,11,12,13,14};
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
    int rc=mcu_ce_nowait(0x0004005du,buf,(uint32_t)(44+n*162),"txpower_2g");
    printf("  txpower_2g n=%d last=%u rc=%d\n",n,buf[6],rc);
  }
}

/* 排空 RX Ring 4 (0xd4540) 查看 TXS(type=0) / TX_FREE(type=1) 报告 */

/* 在当前信道上静听 secs 秒，统计 RX 数据环里来自 target BSSID(addr2/addr3) 的帧 */

/* 整环重填 RX 数据环(0xd4520)：把所有 256 个描述符重新交给硬件，CPU_IDX=255 */
static void rx_ring_refill(void){
  for(int i=0;i<256;i++){
    DDATA[i*4+0]=(uint32_t)(DATAP + (uint64_t)i*2048);
    DDATA[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);
    DDATA[i*4+2]=0; DDATA[i*4+3]=0;
  }
  __sync_synchronize();
  wr(0xd4520+8, 255);
  printf("  [RXREFILL] all 256 desc returned, CPU_IDX=255, DIDX=%u\n", rr(0xd4520+0xc));
}

/* 诊断：把 RX 数据环里 N 帧完整 dump（RXD 全部 dword + 前 96 字节 hex）
   用于离线确定 RXD 头长度与 802.11 起点，避免解析器错位误判 */

/* 802.11 起点：实测 RX 数据环为 offset 56（与 WA 扫描帧一致）。带回退扫描。 */
static int find11(const uint8_t *b, uint32_t L){
  int cands[4]={56,40,64,72};
  for(int i=0;i<4;i++){ int o=cands[i]; if((uint32_t)o+24>L) continue;
    uint8_t f0=b[o]; if((f0&3)!=0) continue; int ty=(f0>>2)&3; if(ty>2) continue; int st=(f0>>4)&0xf;
    if(ty==0 && !(st==8||st==5||st==0xb||st==1||st==0xd||st==0xc||st==0xa||st==0x9)) continue;
    if(ty==2 && !(st==0||st==8||st==4)) continue;
    uint8_t*a2=b+o+10; int zz=0,ff=0; for(int q=0;q<6;q++){if(!a2[q])zz++;if(a2[q]==0xff)ff++;}
    if(zz==6||ff==6) continue;
    return o;
  }
  return -1;
}
static void rx_dump_frames(int nframes){
  static uint32_t dc = 0xffffffffu; static int din=0;
  int got=0; printf("== RX FULL DUMP (最多 %d 帧) ==\n", nframes);
  for(int t=0;t<60 && got<nframes;t++){
    uint32_t d=rr(0xd4520+0xc);
    if(!din){ dc=(d>16)?d-16:0; din=1; }
    while(dc!=d && got<nframes){
      uint32_t idx=dc%256; dc++;
      uint32_t c=DDATA[idx*4+1];
      if((c&0x80000000u)==0) continue;
      uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      uint8_t*b=DATAV+idx*2048;
      printf("  FRM slot=%u ctrl=0x%08x L=%u\n", idx, c, L);
      printf("    dw0-7:");
      for(int i=0;i<8;i++) printf(" %08x", *(uint32_t*)(b+i*4));
      printf("\n    hex:");
      uint32_t zmax=(L<96)?L:96;
      for(uint32_t z=0;z<zmax;z++){ if(z%16==0)printf(" |"); printf("%02x",b[z]); }
      printf("\n");
      /* 尝试在 0..80 找 802.11 合理头，打印候选 */
      for(uint32_t o=0;o+24<L && o<80;o++){
        uint8_t f0=b[o],f1=b[o+1];
        if((f0&0x03)!=0 || f1!=0) continue;
        int ty=(f0>>2)&3, st=(f0>>4)&0xf;
        if(!((ty==0&&(st==0x8||st==0x5||st==0xb||st==0x1||st==0xd))||(ty==2&&(st==0||st==8)))) continue;
        uint8_t*a2=b+o+10; int zz=0,ff=0; for(int q=0;q<6;q++){ if(!a2[q])zz++; if(a2[q]==0xff)ff++; }
        if(zz==6||ff==6) continue;
        printf("    cand@%u fc=%02x ty=%d st=%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x a3=%02x:%02x:%02x:%02x:%02x:%02x\n",
          o,f0,ty,st, b[o+4],b[o+5],b[o+6],b[o+7],b[o+8],b[o+9], b[o+10],b[o+11],b[o+12],b[o+13],b[o+14],b[o+15],
          b[o+16],b[o+17],b[o+18],b[o+19],b[o+20],b[o+21]);
        break;
      }
      got++;
    }
    usleep(50000);
  }
  printf("== RX FULL DUMP END (%d 帧) ==\n", got);
}

/* 紧凑列出 RX 数据环收到的帧（fc/addr/len），限 n 条，用于确认是否收到 probe/auth 响应 */
static void rx_list_frames(int secs, int maxn){
  static uint32_t lc=0xffffffffu; static int li=0;
  int got=0; printf("  == RX 帧列表 ==\n");
  for(int t=0;t<secs*20 && got<maxn;t++){
    uint32_t d=rr(0xd4520+0xc);
    if(!li){ lc=(d>32)?d-32:0; li=1; }
    while(lc!=d && got<maxn){
      uint32_t idx=lc%256; lc++;
      uint32_t c=DDATA[idx*4+1]; if((c&0x80000000u)==0) continue;
      uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      uint8_t*b=DATAV+idx*2048; int o=find11(b,L);
      if(o>=0){ uint8_t f0=b[o],f1=b[o+1];
        /* 记录 AP MAC：数据帧 a2 就是 AP；用于后续对该 AP 发 auth */
        if(((f0>>2)&3)==2){ uint8_t*ap=b+o+10; int z=0,ff=0; for(int q=0;q<6;q++){if(!ap[q])z++;if(ap[q]==0xff)ff++;}
          if(z<6&&ff<6){ memcpy(g_seen_bssid,ap,6); } }
        printf("    fc=%02x%02x ty=%d st=%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x a3=%02x:%02x:%02x:%02x:%02x:%02x len=%u\n",
          f0,f1,(f0>>2)&3,(f0>>4)&0xf, b[o+4],b[o+5],b[o+6],b[o+7],b[o+8],b[o+9],
          b[o+10],b[o+11],b[o+12],b[o+13],b[o+14],b[o+15], b[o+16],b[o+17],b[o+18],b[o+19],b[o+20],b[o+21], L);
      } else {
        uint32_t w0=*(uint32_t*)b; printf("    (非802.11) L=%u dw0=%08x\n", L, w0);
      }
      got++;
    }
    usleep(50000);
  }
}
static int rx_sniff_target(const uint8_t *bssid, int secs){
  static uint32_t sc = 0xffffffffu; static int inited=0;
  int total=0, fromt=0, beacons=0;
  uint32_t didx0 = rr(0xd4520+0xc);
  for(int t=0;t<secs*20;t++){
    uint32_t d=rr(0xd4520+0xc);
    if(!inited){ sc = (d>16)? d-16 : 0; inited=1; }
    while(sc != d && total < 400){
      uint32_t idx = sc%256; sc++; total++;
      uint32_t c=DDATA[idx*4+1]; uint8_t*b=DATAV+idx*2048;
      if((c & 0x80000000u)==0){ continue; }   /* DMA_DONE 未置：跳过未填充的槽 */
      uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      { static int dumped=0; if(dumped<3 && L>32){ dumped++;
          printf("      DUMP slot=%u ctrl=0x%08x L=%u:", idx, c, L);
          for(uint32_t z=0; z<L && z<64; z++) printf("%02x", b[z]); printf("\n"); } }
      { int o=find11(b,L);
        if(o>=0){ uint8_t f1=b[o+1]; int ty=(b[o]>>2)&3, st=(b[o]>>4)&0xf;
          if(ty==0 && st==0x8){
            beacons++;
            uint8_t*bm=b+o+16;
            if(!g_seen_bssid[0]){ int z=0; for(int q2=0;q2<6;q2++) if(!bm[q2])z++;
              if(z<6){ memcpy(g_seen_bssid,bm,6); g_seen_ch=g_first_chan;
                printf("      [SEEN] 当前信道实收AP: %02x:%02x:%02x:%02x:%02x:%02x\n",bm[0],bm[1],bm[2],bm[3],bm[4],bm[5]); } }
            if(beacons<=6){ char ss[33]; int sl=0;
              uint32_t q=(uint32_t)o+36; while(q+2<L){ uint8_t t2=b[q],l2=b[q+1]; if(q+2u+l2>L)break; if(t2==0&&l2<=32){memcpy(ss,b+q+2,l2);sl=l2;break;} q+=2+l2; }
              ss[sl]=0; printf("      beacon %02x:%02x:%02x:%02x:%02x:%02x '%s'\n",bm[0],bm[1],bm[2],bm[3],bm[4],bm[5],ss); }
            if(!memcmp(b+o+10,bssid,6)||!memcmp(bm,bssid,6)) fromt++;
          }
          (void)f1;
        }
      }
    }
    usleep(50000);
  }
  printf("  [SNIFF ch] 总帧=%d beacon=%d 来自目标BSSID=%d DIDX %u→%u %s\n", total, beacons, fromt,
         didx0, rr(0xd4520+0xc), fromt>0?"✅ 信道/接收正常":"⚠️ 未收到目标帧");
  return fromt;
}
static void poll_txs_wa(int ms){
  static uint32_t wac = 0xffffffffu; static int winit=0;
  for(int t=0;t<ms;t++){
    uint32_t d2=rr(0xd4540+0xc);
    if(!winit){ wac = d2; winit=1; } if(d2 < wac){ printf("  [WA重同步] wac %u -> %u\n", wac, d2); wac = d2; }
    if(wac == d2){ usleep(1000); continue; }
    int n=0;
    while(wac != d2 && n<32){
      uint32_t idx = wac % (uint32_t)g_wa_n; wac++; n++;
      uint32_t c = DRX2[idx*4+1];
      uint32_t L = (c>>16)&0x3fff; if(L>2048) L=2048;
      uint8_t *b = WAV + WA_CPU_OFF + idx*2048;
      uint32_t w0 = *(uint32_t*)b;
      uint32_t ptype = (w0>>27)&0x1fu;
      if(ptype==0){   /* TXS - 全位解码 */
        uint32_t txs0=w0, rate=txs0&0x3fffu;
        uint32_t mode=(rate&0x3c0u)>>6, ridx=rate&0x3fu;
        int ba_err=(txs0>>22)&1, txop_to=(txs0>>20)&1, queue_to=(txs0>>18)&1,
            rts_to=(txs0>>17)&1, ack_to=(txs0>>16)&1;
        printf("    [TXS] slot=%u rate(模%u idx%u mcs?) | BA_ERR=%d TXOP_TO=%d QUEUE_TO=%d RTS_TO=%d ACK_TO=%d | txs0=%08x w1=%08x w2=%08x w3=%08x w4=%08x\n",
          idx, mode, ridx, ba_err, txop_to, queue_to, rts_to, ack_to, txs0,
          *(uint32_t*)(b+4), *(uint32_t*)(b+8), *(uint32_t*)(b+12), *(uint32_t*)(b+16));
      } else if(ptype==6){
        printf("    [NOTIFY] slot=%u L=%u w0=%08x w1=%08x\n", idx, L, w0, *(uint32_t*)(b+4));
      }
      DRX2[idx*4+0]=(uint32_t)(PWA + (uint64_t)idx*2048);
      DRX2[idx*4+1]=((2048u&0x3fff)<<16)|(1u<<30);
      DRX2[idx*4+2]=0; DRX2[idx*4+3]=0;
      __sync_synchronize();
      wr(0xd4540+8, idx);
    }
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
  t->w[2]=(0u<<4)|(subtype&0x0f)|(1u<<31)|(1u<<13)|((flen>=5 && (frame[4]&1))?(1u<<10):0u);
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
  poll_txs_wa(80);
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

/* HAL mt7921_mcu_set_bss_pm(enable): CE SET_BSS_CONNECTED(0x40016) */
static int bss_pm(void){
  struct { uint8_t bss_idx, dtim_period; uint16_t aid, bcn_interval;
           uint8_t cts_to_self, rts_thres, txpower, pad[9]; } r;
  memset(&r,0,sizeof r);
  r.bss_idx=0; r.dtim_period=2; r.aid=1; r.bcn_interval=100;
  printf("== SET_BSS_CONNECTED(pm) sizeof=%zu ==\n",sizeof r);
  int rc=mcu_ce(0x00040016u,&r,sizeof r,"bss_pm");
  printf("  bss_pm rc=%d\n",rc);
  return rc;
}

/* 在 RX 数据环按 DIDX 增量扫帧，找指定 fc0（如 0xb0 auth / 0x10 assoc resp），并回收描述符 */

/* 在 WA 环(0xd4540) 里找 fc=want_fc 的 802.11 帧。
   WA 环帧布局：前 56B 为 RXD/事件头，其后为标准 802.11（扫描事件已验证）。
   同时在 WA 环里 dump 所有"非扫描事件"的帧，看 auth/assoc response 是否也从这里来。 */
static int wa_scan_for(uint8_t want_fc, int secs, const char *tag, int dump_others){
  static uint32_t wsc = 0xffffffffu; static int win=0;
  int got=0, dumps=0;
  for(int t=0;t<secs*20;t++){
    uint32_t d=rr(0xd4540+0xc);
    if(!win){ wsc=(d>32)? d-32:0; win=1; }
    while(wsc != d){
      uint32_t idx=wsc&511u; wsc++;
      uint32_t c=DRX2[idx*4+1];
      if((c & 0x80000000u)==0){ continue; }      /* 未填充槽 */
      uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      uint8_t*b=WAV+WA_CPU_OFF+idx*2048;
      uint32_t w0=*(uint32_t*)b; uint32_t ptype=(w0>>27)&0x1fu;
      int is_scan_ev = (L>200 && b[0]==0xa2);    /* 扫描事件 418B 特征 */
      if(!is_scan_ev && dump_others && dumps<6){
        dumps++;
        printf("      [WA-OTHER] slot=%u ptype=%u L=%u dw0=%08x hex:", idx, ptype, L, w0);
        for(uint32_t z=0; z<L && z<64; z++) printf("%02x", b[z]); printf("\n");
      }
      /* 在帧内多个偏移找 802.11 头（WA 环可能也带可变 RXD） */
      for(uint32_t o=0; o+24<L && o<120; o++){
        uint8_t f0=b[o], f1=b[o+1];
        if((f0&0x03)!=0) continue;
        int ty=(f0>>2)&3, st=(f0>>4)&0xf;
        if(!((ty==0&&(st==0x8||st==0x5||st==0xb||st==0x1||st==0xd))||(ty==2&&(st==0||st==8)))) continue;
        uint8_t*a2=b+o+10; int zz=0,ff=0; for(int q=0;q<6;q++){ if(!a2[q])zz++; if(a2[q]==0xff)ff++; }
        if(zz==6||ff==6) continue;
        if((want_fc&0x0c)==0 && f1!=0) continue;
        if((want_fc==0xb0||want_fc==0x10) && memcmp(b+o+4,MYMAC,6)!=0) continue;
        if(f0==want_fc){
          printf("      [%s] ★FOUND@%u fc=%02x%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x\n",
            tag,o,f0,f1, b[o+4],b[o+5],b[o+6],b[o+7],b[o+8],b[o+9], b[o+10],b[o+11],b[o+12],b[o+13],b[o+14],b[o+15]);
          got=1;
        }
        break;
      }
      /* 重新武装 WA 槽 */
      DRX2[idx*4+0]=(uint32_t)(PWA+(uint64_t)idx*2048);
      DRX2[idx*4+1]=((2048u&0x3fff)<<16)|(1u<<30);
      DRX2[idx*4+2]=0;DRX2[idx*4+3]=0; __sync_synchronize(); wr(0xd4540+8, idx);
      if(got) return 1;
    }
    usleep(50000);
  }
  if(!got) printf("      [%s] WA环未找到 fc=%02x\n", tag, want_fc);
  return got;
}
static int rx_scan_for(uint8_t want_fc, int secs, const char *tag){
  static uint32_t parsed = 0; static int inited = 0;
  int got = 0;
  for(int t=0;t<secs*20;t++){
    uint32_t dd = rr(0xd4520+0xc) & 255u;
    if(!inited){ parsed = dd; inited = 1; }
    while((parsed & 255u) != dd){
      uint32_t idx = parsed & 255u; parsed++;
      uint32_t c = DDATA[idx*4+1];
      uint8_t *b = DATAV + idx*2048;
      uint32_t L = (c>>16)&0x3fff; if(L>2048) L=2048;
      int match = 0;
      uint8_t mf0=0, mf1=0, ma1[6]={0}, ma2[6]={0};
      if(L >= 30){
        int o = find11(b, L);
        if(o>=0){
          uint8_t *f = b + o;
          int okm=1;
          if((want_fc & 0x0c)==0 && f[1]!=0) okm=0;                /* 管理响应帧 fc1 必须全 0 */
          { int zz=0,ff=0; for(int q=0;q<6;q++){ if(!f[q+4])zz++; if(f[q+4]==0xff)ff++; } if(zz==6||ff==6) okm=0; }
          if((want_fc==0xb0||want_fc==0x10) && memcmp(f+4,MYMAC,6)!=0) okm=0;
          if(want_fc==0x50 && memcmp(f+10,g_tbssid,6)!=0 && memcmp(f+10,g_first_bssid,6)!=0) okm=0;
          if(okm && f[0]==want_fc){
            match = 1; mf0 = f[0]; mf1 = f[1];
            memcpy(ma1, f+4, 6); memcpy(ma2, f+10, 6);
          }
        }
      }
      /* 必须重新武装该槽并推进 CPU_IDX，否则 RX Ring 2 收满 256 帧后停止接收 */
      DDATA[idx*4+0] = (uint32_t)(DATAP + (uint64_t)idx*2048);
      DDATA[idx*4+1] = ((2048u & 0x3fff)<<16) | (1u<<30);
      DDATA[idx*4+2] = 0; DDATA[idx*4+3] = 0;
      __sync_synchronize();
      wr(0xd4520+8, idx);
      if(match){
        printf("    [%s] FOUND fc=%02x%02x a1=%02x:%02x:%02x:%02x:%02x:%02x a2=%02x:%02x:%02x:%02x:%02x:%02x\n",
          tag,mf0,mf1, ma1[0],ma1[1],ma1[2],ma1[3],ma1[4],ma1[5], ma2[0],ma2[1],ma2[2],ma2[3],ma2[4],ma2[5]);
        got = 1; return 1;
      }
    }
    usleep(50000);
  }
  printf("    [%s] 未收到 fc=%02x\n", tag, want_fc);
  return got;
}

static int tx_send_mgmt(const uint8_t*f, uint32_t len, uint32_t fc0, uint32_t fc1){ (void)fc1; return tx_send_frame(f,len,fc0&0x0f,"assoc"); }
/* 组装并发送 assoc request（mgmt subtype 0，fc1=0x01 ToDS） */
static int do_assoc_req(const uint8_t *bssid){
  uint8_t f[256]; memset(f,0,sizeof f);
  int o=0;
  f[0]=0x00; f[1]=0x01;
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  o=24;
  f[o++]=0x01; f[o++]=0x04;            /* capability: ESS */
  f[o++]=10; f[o++]=0x00;              /* listen interval = 10 */
  f[o++]=0x00; f[o++]=(uint8_t)g_ssid_len;   /* SSID IE */
  if(g_ssid_len){ memcpy(f+o,g_ssid,g_ssid_len); o+=g_ssid_len; }
  f[o++]=0x01; f[o++]=0x08;            /* supported rates */
  f[o++]=0x82; f[o++]=0x84; f[o++]=0x8b; f[o++]=0x96; f[o++]=0x0c; f[o++]=0x12; f[o++]=0x18; f[o++]=0x24;
  printf("== ASSOC_REQ -> %02x:%02x:%02x:%02x:%02x:%02x ssid_len=%d len=%d ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],g_ssid_len,o);
  /* 管理帧 subtype 0：临时改 TXWI 的 subtype 需要独立函数，这里直接构造 */
  return tx_send_mgmt(f, (uint32_t)o, 0x00, 0x01);
}

/* Probe Request（广播）：最纯粹的"能否发射"测试，无需任何 peer/BSS 上下文 */

static int do_probe_self(void){
  uint8_t f[128]; memset(f,0,sizeof f);
  static const uint8_t bc[6]={0xff,0xff,0xff,0xff,0xff,0xff};
  f[0]=0x40; f[1]=0x00;                             /* mgmt / probe req */
  memcpy(f+4,MYMAC,6);                              /* addr1 = 自己 */
  memcpy(f+10,MYMAC,6); memcpy(f+16,bc,6);
  int o=24;
  f[o++]=0x00; f[o++]=0x04; const char ss[]="SELF"; memcpy(f+o,ss,4); o+=4;  /* SSID 可能触发 */
  f[o++]=0x01; f[o++]=0x08;
  f[o++]=0x82; f[o++]=0x84; f[o++]=0x8b; f[o++]=0x96; f[o++]=0x0c; f[o++]=0x12; f[o++]=0x18; f[o++]=0x24;
  return tx_send_frame(f,(uint32_t)o,0x04,"selfprobe");
}
/* 自发自收验证：发一个 addr1=自己MAC 的 Probe Request，看 RX 能否收回同一帧
   （若收回→TX 帧确实进入了空口/射频链路；若收不回→TX 未出芯片） */
static int do_self_rx_test(void){
  printf("== SELF-RX TEST (addr1 = 自己 MAC) ==\n");
  int before = (int)(rr(0xd4520+0xc));
  do_probe_self();
  /* 等 1 秒，扫 RX 数据环看有没有 addr2(SA)=自己MAC 的 probe(0x40/0x00) */
  int found=0;
  for(int t=0;t<20;t++){
    uint32_t d=rr(0xd4520+0xc);
    while((uint32_t)before!=d){
      uint32_t idx=(uint32_t)before%256; before++;
      uint32_t c=DDATA[idx*4+1];
      if((c&0x80000000u)==0) continue;          /* 未填充槽跳过 */
      uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      uint8_t*b=DATAV+idx*2048;
      for(uint32_t o=0;o+24<L && o<120;o++){
        if(b[o]==0x40 && b[o+1]==0x00){         /* probe request */
          if(!memcmp(b+o+10,MYMAC,6)){ found=1;
            printf("  [SELF-RX] ★ 收回自发的 probe! (SA=自己MAC) slot=%u\n", idx); break; }
        }
      }
      if(found) break;
    }
    if(found) break;
    usleep(50000);
  }
  if(!found) printf("  [SELF-RX] 未收回自发 probe（可能芯片内部不回环，需外部旁证）\n");
  return found;
}

/* 定向 Probe Request（带指定 SSID），AP 应回 probe response */
static int do_probe_ssid(const char *ssid){
  uint8_t f[160]; memset(f,0,sizeof f);
  static const uint8_t bc[6]={0xff,0xff,0xff,0xff,0xff,0xff};
  f[0]=0x40; f[1]=0x00;
  memcpy(f+4,bc,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bc,6);
  int o=24; uint8_t sl=(uint8_t)strlen(ssid);
  f[o++]=0x00; f[o++]=sl; memcpy(f+o,ssid,sl); o+=sl;
  f[o++]=0x01; f[o++]=0x08; f[o++]=0x82; f[o++]=0x84; f[o++]=0x8b; f[o++]=0x96; f[o++]=0x0c; f[o++]=0x12; f[o++]=0x18; f[o++]=0x24;
  printf("== DIRECTED PROBE ssid='%s' len=%d ==\n", ssid, o);
  return tx_send_frame(f,(uint32_t)o,0x04,"dprobe");
}
static int do_probe_req(void){
  uint8_t f[128]; memset(f,0,sizeof f);
  static const uint8_t bc[6]={0xff,0xff,0xff,0xff,0xff,0xff};
  f[0]=0x40; f[1]=0x00;
  memcpy(f+4,bc,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bc,6);
  int o=24;
  f[o++]=0x00; f[o++]=0x00;                       /* SSID: wildcard */
  f[o++]=0x01; f[o++]=0x08;                       /* supported rates */
  f[o++]=0x82; f[o++]=0x84; f[o++]=0x8b; f[o++]=0x96; f[o++]=0x0c; f[o++]=0x12; f[o++]=0x18; f[o++]=0x24;
  printf("== PROBE_REQ (broadcast) len=%d ==\n", o);
  return tx_send_frame(f,(uint32_t)o,0x04,"probe");
}


/* TX 参数矩阵扫描：一次性覆盖 (wcid, qidx, rate) 组合，用"是否有 probe response/ACK"判定。
 * 目的：在没有空口抓包的情况下，用 AP 的回应作为唯一客观判据。 */
static void tx_matrix(void){
  static const uint32_t wc[3]={1,0,19};
  static const uint32_t rt[3]={0,0x4b,0x100};
  int hits=0;
  printf("  == TX 参数矩阵 (wcid × qidx × rate) ==\n");
  for(int wi=0; wi<3; wi++){
    for(int qi=0; qi<4; qi++){
      for(int ri=0; ri<3; ri++){
        g_wcid=wc[wi]; g_qidx=(uint32_t)qi; g_rate=rt[ri]; g_txstatus=1;
        if(g_target[0]) do_probe_ssid(g_target);
        poll_txs_wa(60);
        int got = rx_scan_for(0x50, 1, "probe-resp");
        printf("     [矩阵] wcid=%u qidx=%d rate=0x%x -> probe-resp=%s\n",
               g_wcid, qi, rt[ri], got?"YES":"no");
        if(got) hits++;
        if(got) return;
      }
    }
  }
  g_wcid=1; g_qidx=3; g_rate=0; g_txstatus=0;
  printf("  == 矩阵完成: 命中 %d ==\n", hits);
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
static int g_scan_only_ch=0, g_scan_only_band=0;
static int g_skip_scan=0;
static int do_scan(uint8_t seq){
  mac_init(); keep_full_power(); mac_enable(); scan_prereq(); set_rate_txpower_2g(); hal_prescan_seq(); usleep(100000);
  struct sc_req r; memset(&r,0,sizeof r);
  /* 逐字段对齐 HAL mt7921_mcu_hw_scan() */
  static const uint8_t ch2g[]={1,2,3,4,5,6,7,8,9,10,11,12,13,14};
  static const uint8_t ch5g[]={36,40,44,48,52,56,60,64,68,96,100,104,108,112,116,120,124,128,132,136,140,144,149,153,157,161,165};
  int nchan=0;
  if(g_scan_only_ch>0){ r.channels[0].band=(uint8_t)(g_scan_only_band?2:1); r.channels[0].ch=(uint8_t)g_scan_only_ch; nchan=1; }
  else {
  for(unsigned i=0;i<sizeof ch2g && nchan<32;i++){ r.channels[nchan].band=1; r.channels[nchan].ch=ch2g[i]; nchan++; }
  for(unsigned i=0;i<sizeof ch5g && nchan<32;i++){ r.channels[nchan].band=2; r.channels[nchan].ch=ch5g[i]; nchan++; }
  }
  r.seq_num=seq; r.bss_idx=0;
  r.scan_type=0; r.probe_req_num=0; r.version=1;
  r.ssid_type=1; r.ssid_type_ext=0; r.ssids_num=0;
  r.channel_type=4; r.channels_num=(uint8_t)nchan; r.ext_channels_num=0;
  r.timeout_value=(uint16_t)(nchan*(g_scan_only_ch>0?200:120)*2+1000);
  r.channel_min_dwell_time=120; r.channel_dwell_time=(g_scan_only_ch>0)?200:120;
  r.ies_len=0; r.scan_func=0;
  memset(r.bssid,0xff,6);
  printf("== START_HW_SCAN seq=%u nchan=%d timeout=%u dwell=%u min_dwell=%u scan_func=0x%x ==\n",
         seq,nchan,r.timeout_value,r.channel_dwell_time,r.channel_min_dwell_time,r.scan_func);
  /* CE 命令必须用 mcu_txd(64B)，HAL TXDUMP: w8=800004c2 w9=0101a003 */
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
static int mcu_ce_nowait(uint32_t cmd,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  uint8_t id=cmd&0xff, ext=(cmd>>8)&0xff, query=(cmd>>16)&1;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=0x8000;
  va[36]=id; va[37]=0xa0; va[38]=query?2:1; va[39]=(uint8_t)((p17&0xf)+1);
  va[40]=0; va[41]=ext; va[42]=0; va[43]=ext?1:0;
  memcpy(va+64,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYTXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){if(rr(R17+0xc)>=p17)break;usleep(1000);} 
  usleep(20000); printf("  MYTXD %s sent (no-wait)\n",tag); return 0;
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  uint8_t id=cmd&0xff, ext=(cmd>>8)&0xff, query=(cmd>>16)&1;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=0x8000;
  va[36]=id; va[37]=0xa0; va[38]=query?2:1; va[39]=(uint8_t)((p17&0xf)+1);
  va[40]=0; va[41]=ext; va[42]=0; va[43]=ext?1:0;
  memcpy(va+64,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYTXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){if(rr(R17+0xc)>=p17)break;usleep(1000);} 
  return drain_ack(tag,1500);
}
static int mcu_uniq(uint32_t cmd,uint32_t option,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+TXDOFF; memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  uint8_t id=cmd&0xff, ext=(cmd>>8)&0xff, query=(cmd>>16)&1;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=0x8000;
  va[36]=id; va[37]=0xa0; va[38]=query?2:1; va[39]=(uint8_t)((p17&0xf)+1);
  va[40]=0; va[41]=ext; va[42]=0; va[43]=ext?1:0;
  memcpy(va+64,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYTXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)(BIGP+TXDOFF);D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){if(rr(R17+0xc)>=p17)break;usleep(1000);} 
  return drain_ack(tag,1500);
}
int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 if(argc>5){ snprintf(g_target,sizeof g_target,"%s",argv[5]); printf("target SSID = %s\n", g_target); }
 if(argc>6 && strcmp(argv[6],"noscan")==0){ g_skip_scan=1; printf("MODE: noscan（跳过扫描，直接信道+probe）\n"); }
 const char*pp="/Users/user/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin";
 const char*rp="/Users/user/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin";
 if(argc>1)pp=argv[1]; if(argc>2)rp=argv[2]; if(argc>3&&strcmp(argv[3],"r17")==0)SCAT17=1; if(argc>3&&strcmp(argv[3],"r16txd")==0)SCAT16T=1;
 FILE*f=fopen(pp,"rb"); if(!f){printf("no patch\n");return 1;} fseek(f,0,SEEK_END); long pl=ftell(f); fseek(f,0,SEEK_SET); uint8_t*pf=malloc(pl); fread(pf,1,pl,f); fclose(f);
 FILE*g=fopen(rp,"rb"); if(!g){printf("no ram\n");return 1;} fseek(g,0,SEEK_END); long rl=ftell(g); fseek(g,0,SEEK_SET); uint8_t*rf=malloc(rl); fread(rf,1,rl,g); fclose(g);
 printf("patch=%ld ram=%ld\n",pl,rl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 uint64_t a1,a2,a3,a4; void*v1,*v2,*v3,*v4;
 if(dmalloc(0x1000,&a1,&P17,&v1))return 4; if(dmalloc(0x1000,&a2,&P16,&v2))return 4; if(dmalloc(0x1000,&a3,&PRX,&v3))return 4; {uint64_t a5; void*v5; if(dmalloc(0x2000,&a5,&P2,&v5))return 4; DRX2=(volatile uint32_t*)v5;}
 {uint64_t a6,a7; void*v6,*v7; g_wa_n=512; if(dmalloc(0x100000,&a6,&PWA,&v6)){ printf("  1MB WA alloc failed, fallback 512KB (WA ring=256)\n"); g_wa_n=256; a6=0; if(dmalloc(0x80000,&a6,&PWA,&v6))return 4; } if(dmalloc(0x1000,&a7,&PWA2,&v7))return 4; WAV=(uint8_t*)v6; memset(WAV,0,(size_t)g_wa_n*2048);
 {uint64_t a8,a9; void*v8,*v9; if(dmalloc(0x1000,&a8,&PDATA,&v8))return 4; if(dmalloc(0x80000,&a9,&DATAP,&v9))return 4; DDATA=(volatile uint32_t*)v8; DATAV=(uint8_t*)v9; memset((void*)DDATA,0,0x1000); memset(DATAV,0,0x80000); printf("RXDATA desc=0x%llx buf=0x%llx\n",(unsigned long long)PDATA,(unsigned long long)DATAP);}
 {uint64_t t1,t2,t3; void*v1,*v2,*v3;
  if(dmalloc(0x1000,&t1,&PTX,&v1))return 4; if(dmalloc(0x1000,&t3,&PTXWI,&v3))return 4; if(dmalloc(0x1000,&t2,&PTXPAY,&v2))return 4;
  DTX=(volatile uint32_t*)v1; TXWIV=(uint8_t*)v3; TXPAY=(uint8_t*)v2;
  memset((void*)DTX,0,0x1000); memset(TXWIV,0,0x1000); memset(TXPAY,0,0x1000);
  printf("TXRING desc=0x%llx txwi=0x%llx pay=0x%llx\n",(unsigned long long)PTX,(unsigned long long)PTXWI,(unsigned long long)PTXPAY);} printf("PWA=0x%llx P2=0x%llx\n",(unsigned long long)PWA,(unsigned long long)P2); /*desc reuse DRX2*/ }
 if(dmalloc(0xC0000,&a4,&BIGP,&v4))return 4;
 D17=(volatile uint32_t*)v1;D16=(volatile uint32_t*)v2;DRX=(volatile uint32_t*)v3;BIG=(uint8_t*)v4;
 memset((void*)D17,0,0x1000);memset((void*)D16,0,0x1000);memset((void*)DRX,0,0x1000);memset((void*)DRX2,0,0x1000);memset(BIG,0,0xC0000);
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
   uint32_t req[3]={addr,len,mode}; mcu(cid,req,12,"init");
   scatter(pf+offs,len,"scatter");
 }
 mcu(0x07,(uint8_t[4]){0,0,0,0},4,"patch_finish"); printf("  MISC after patch = 0x%08x\n",rgr(0x7c0600f0));
 {uint32_t op=0; mcu(0x10,&op,4,"patch_sem_rel");}
 /* RAM: trailer 36 at end, regions 40 before it */
 const uint8_t*tr=rf+rl-36; uint32_t rn=tr[2]; printf("ram regions=%u\n",rn);
 long off=0; uint32_t override=0,option=0;
 for(uint32_t i=0;i<rn;i++){ const uint8_t*reg=rf+(rl-36)- (rn-i)*40; uint32_t addr=rd_le(reg+16),len=rd_le(reg+20); uint8_t fs=reg[24];
   if(fs&(1<<6)){ off+=len; continue; }
   if(fs&(1<<5)) override=addr;
   uint32_t mode=gen_mode(fs,0);
   printf(" ram reg%u addr=0x%x len=%u fs=0x%x mode=0x%x\n",i,addr,len,fs,mode);
   uint32_t cid=(addr==0x200000u||addr==0x900000u)?0x05u:0x01u; uint32_t req[3]={addr,len,mode}; mcu(cid,req,12,"init");
   scatter(rf+off,len,"scatter"); off+=len;
 }
 if(argc>4&&strcmp(argv[4],"noover")==0){override=0;option=0;} else { if(override) option|=1u; }
 printf("  MISC after ram = 0x%08x\n",rgr(0x7c0600f0)); printf("ram start override=0x%x option=0x%x\n",override,option);
 {uint32_t req[2]={option,override}; mcu(0x02,req,8,"fw_start");}
 {int rd=0;for(int t=0;t<1000;t++){uint32_t v=rgr(0x7c0600f0);if((v&3)==3){rd=1;printf("N9_RDY=1 at %dms reg=0x%08x\n",t*10,v);break;}usleep(10000);} if(!rd)printf("N9 timeout reg(0x7c0600f0)=0x%08x\n",rgr(0x7c0600f0));} 
 printf("final HOST=0x%08x\n",rr(0xd4200));
 /* ---- EEPROM read: MCU_EXT_QUERY(EFUSE_ACCESS=0x01), addr=0x000 (covers 0x004 MAC) ---- */
 printf("== EEPROM read block0 (MAC@0x004) ==\n");
 { uint32_t addr=0; int rc=mcu_uniq(0x000101edu,3,&addr,4,"eeprom"); printf("  eeprom rc=%d didx2=%u\n",rc,rr(0xd4540+0xc)); uint8_t*b=(last_wa?(WAV+WA_CPU_OFF):BIG)+(last_wa?0:last_off)+last_slot*2048; printf("  eeprom data:"); for(int i=0;i<96;i++)printf("%02x",b[i]); printf("\n"); scanwa("eeprom"); }
 /* ---- business channel: GET_NIC_CAPAB -> read MAC ---- */
 { uint32_t d0=rr(RXR+0xc); wr(RXR+8,d0); rd0=(d0?d0-1:0); last_rx=(int)d0; uint32_t d2=rr(0xd4540+0xc); wr(0xd4540+8,d2); rd4=d2; last_rx2=(int)d2; printf("drained ring0=%u wa=%u\n",d0,d2);} printf("== GET_NIC_CAPAB options ==\n");
 { int opts[3]={7,5,1}; for(int oi=0;oi<3;oi++){ ce_opt=opts[oi]; int rc=mcu_ce(0x0004008au,NULL,0,"capab"); printf("  opt=%d rc=%d didx2=%u\n",ce_opt,rc,rr(0xd4540+0xc)); uint8_t*b=(last_wa?(WAV+WA_CPU_OFF):BIG)+(last_wa?0:last_off)+last_slot*2048; printf("    data:"); for(int i=0;i<48;i++)printf("%02x",b[i]); printf("\n"); } scanwa("capab"); find_capab(); scanall("capab"); if(!g_skip_scan) do_scan(1); /* wait events */
 { for(int t=0;t<300;t++){
    uint32_t d0=rr(RXR+0xc), d2=rr(0xd4540+0xc);
    if(d0!=rd0){ printf("    ring0 didx=%u\n",d0); drain_ack("scan-ev0",50); uint8_t*b=BIG+RXOFF+last_slot*2048; printf("    ev0:"); for(int i=0;i<64;i++)printf("%02x",b[i]); printf("\n"); }
    if(d2!=rd4){ printf("    ring4 didx=%u\n",d2); drain_ack("scan-ev4",50);
      uint8_t*b=WAV+WA_CPU_OFF+last_slot*2048; uint32_t c=DRX2[last_slot*4+1]; uint32_t L=(c>>16)&0x3fff; if(L>2048)L=2048;
      if(L<128){ printf("    TXSDUMP L=%u:",L); for(uint32_t i=0;i+4<=L && i<128;i+=4){ uint32_t w=*(uint32_t*)(b+i); printf(" %08x",w);} printf("\n"); }
      else { printf("    EV4HEX %u %u ",d2,L); for(uint32_t i=0;i<L;i++)printf("%02x",b[i]); printf("\n"); }
      if(L>80 && b[56]==0x80 && b[57]==0x00){ uint8_t*cand=b+72; int ok=1;
        for(int q=0;q<6;q++) if(cand[q]==0x00||cand[q]==0xff) ok=0;
        if(cand[0]&1) ok=0;
        int ch=0; int sl=0; { uint32_t p=56+36; while(p+2<L){ uint8_t t=b[p],l=b[p+1]; if(p+2u+l>L)break; if(t==3&&l>=1)ch=b[p+2]; if(t==0&&l<=32&&!sl){ memcpy(g_ssid,b+p+2,l); g_ssid_len=l; sl=1; } p+=2+l; } }
        if(ok && g_target[0] && g_ssid_len==(int)strlen(g_target) && memcmp(g_ssid,g_target,g_ssid_len)==0 && !g_tbssid[0]){
          g_tchan=(ch>=1&&ch<=14)?ch:1; memcpy(g_tbssid,cand,6);
          printf("    TARGET SSID '%s' -> %02x:%02x:%02x:%02x:%02x:%02x ch=%d\n",g_target,g_tbssid[0],g_tbssid[1],g_tbssid[2],g_tbssid[3],g_tbssid[4],g_tbssid[5],g_tchan); }
        if(ok && !g_first_bssid[0]){ g_first_chan=(ch>=1&&ch<=14)?ch:1; memcpy(g_first_bssid,cand,6);
          printf("    FIRST BSSID %02x:%02x:%02x:%02x:%02x:%02x ch=%d\n",g_first_bssid[0],g_first_bssid[1],g_first_bssid[2],g_first_bssid[3],g_first_bssid[4],g_first_bssid[5],g_first_chan); }
      }
    usleep(100000);}
    usleep(100000);} 
  uint32_t dd=rr(0xd4520+0xc); printf("  scan wait done: ring0=%u ring4=%u RXDATA=%u HOST=0x%08x\n",rr(RXR+0xc),rr(0xd4540+0xc),dd,rr(0xd4200));
   /* 用扫描到的第一个 BSSID 发 open auth，然后看 RX 数据环有无 auth response */
   if(g_skip_scan && !g_first_bssid[0]){ static const uint8_t CAMPUS[6]={0x02,0x26,0xac,0x8f,0xab,0xd2}; memcpy(g_first_bssid,CAMPUS,6); g_first_chan=1; printf("  [noscan] 用默认 CampusWiFi BSSID ch=1\n"); }
   if(g_tbssid[0]){ memcpy(g_first_bssid,g_tbssid,6); g_first_chan=g_tchan; }
   if(g_first_bssid[0]){
     printf("== CANCEL_HW_SCAN then set_channel ==\n");
     mcu_ce(0x0004001bu,NULL,0,"cancel_scan"); usleep(200000);
     /* 扫描结束后固件可能重设 RX 过滤(丢 beacon)，重新清零 RFCR */
     wr(rg(0x820f5000u),0); wr(rg(0x820e5000u),0); usleep(50000);
     printf("  [diag] RFCR re-cleared after scan: b0=0x%08x b1=0x%08x\n", rgr(0x820f5000u), rgr(0x820e5000u));
     rx_ring_refill();
     set_rx_path(g_first_chan,0);
     set_channel(g_first_chan,0); /* 0=2.4GHz */
     rx_sniff_target(g_first_bssid, 2);
     rx_dump_frames(5);
     if(0){
       printf("  → 单信道扫描兜底 ch=%d\n", g_first_chan);
       g_scan_only_ch=g_first_chan; g_scan_only_band=0;
       do_scan(2); usleep(200000);
       rx_sniff_target(g_first_bssid, 2);
       g_scan_only_ch=0;
     }
     /* 正确时序：先广播 probe 测试空口发射 + TXS，再 STA_REC + AUTH → ASSOC → BSS/RLM/PM */
     { uint32_t g=rr(GLO);
       printf("  [diag] GLO=0x%08x TX_EN=%u RX_EN=%u | TXRING base=0x%08x cnt=%u cidx=%u didx=%u ext=0x%08x\n",
         g,(g>>0)&1,(g>>2)&1, rr(0xd4300),rr(0xd4304),rr(0xd4308),rr(0xd430c),rr(0xd4600));
     }
     g_wcid=19; g_rate=0; /* 广播 probe 用 MWX_WTBL_RESERVED(19) + CCK 1Mbps */
     do_probe_req();
     if(g_target[0]) do_probe_ssid(g_target);
     /* Q_IDX 0..3 扫描：每档发定向probe,开TX_STATUS_HOST看TXS,再查probe-resp */
     { for(uint32_t q=0;q<4;q++){
         g_qidx=q; g_txstatus=1;
         printf("  --- QIDX=%u probe ---\n", q);
         if(g_target[0]) do_probe_ssid(g_target); else do_probe_req();
         poll_txs_wa(120);
         if(rx_scan_for(0x50, 2, "probe-resp")) printf("  ★★ QIDX=%u 收到 probe response!\n", q);
       }
       g_qidx=3; g_txstatus=0;
     }
     rx_list_frames(1, 8);
     do_self_rx_test();
     poll_txs_wa(200);
     if(rx_scan_for(0x50, 6, "probe-resp")) printf("  ★★ TX 工作正常（收到 probe response）\n");
     else printf("  ✗ 连 probe response 都没有 → 检查上方 [WA-TXS] 输出\n");
     if(g_seen_bssid[0]){ memcpy(g_first_bssid,g_seen_bssid,6); printf("  → 改用实收AP作为auth目标\n"); }
     sta_rec_peer(g_first_bssid);
     /* 关键顺序修正：固件要求"先登记 BSS/信道上下文，再发 auth"（对齐 mac80211:
     * auth 前会 bss_info_changed(BSSID/信道) → bss_info_update + STA_REC），
     * 否则固件不认识该 peer/wtbl，管理帧不会被真正发射。*/
     bss_connect(g_first_bssid,g_first_chan,0);
     bss_rlm(g_first_chan,0);
     sta_rec_peer(g_first_bssid);
     { static const uint32_t wc[3]={1,19,0}; static const uint32_t rt[2]={0,0x4b}; /* CCK 1M / OFDM 6M */
       for(int wi=0;wi<3;wi++) for(int ri=0;ri<2;ri++){
         g_wcid=wc[wi]; g_rate=rt[ri];
         printf("  --- try wcid=%u rate=0x%x ---\n", g_wcid, g_rate);
         do_auth(g_first_bssid,1);
         if(wa_scan_for(0xb0, 5, "auth-resp-WA", 1)) { printf("  ★★ AUTH-RESP(WA环) OK wcid=%u rate=0x%x\n", g_wcid, g_rate); goto auth_ok; }
       }
     }
     tx_matrix();
     auth_ok:
     if(1){
       do_assoc_req(g_first_bssid);
       if(rx_scan_for(0x10, 10, "assoc-resp")){
         printf("  === ASSOC OK, 开始配置 BSS ===\n");
         bss_connect(g_first_bssid,g_first_chan,0);
         bss_rlm(g_first_chan,0);
         bss_pm();
         sta_rec_peer(g_first_bssid);
         printf("  === CONNECT SEQUENCE COMPLETE ===\n");
       }
     }
   } } }
 { uint8_t*b=(last_wa?(WAV+WA_CPU_OFF):BIG)+(last_wa?0:last_off)+last_slot*2048; printf("CAPAB[off=0x%x slot=%u]:",last_off,last_slot); for(int i=0;i<256;i++){printf("%02x",b[i]); if(i%32==31)printf("\n");} }
 rmw(GLO,0,0x5u);buslead(0);dmfree(a4);dmfree(a3);dmfree(a2);dmfree(a1);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
