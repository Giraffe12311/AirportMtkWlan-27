/* Full MT7922 patch download: init(ring17) + scatter(ring16) + start(ring17); ACK via RX 0xd4500 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static void rmw(uint32_t o,uint32_t v,uint32_t m){uint32_t x=rr(o);wr(o,(x&~m)|(v&m));}
static uint32_t l1rr(uint32_t reg){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);return rr(0x40000u+off);}
static void l1wr(uint32_t reg,uint32_t v){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);wr(0x40000u+off,v);} 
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
static volatile uint32_t *D17,*D16,*DRX; static uint8_t*BIG; static uint64_t P17,P16,PRX,BIGP;
static uint32_t p17=0,p16=0; /* producers */
static int wait_didx(uint32_t base,uint32_t want,int ms){for(int t=0;t<ms;t++){if(rr(base+0xc)>=want)return 0;usleep(1000);}return -1;}
static void ack(const char*tag){ uint32_t d=0; for(int t=0;t<1500;t++){d=rr(RXR+0xc); if(d)break; usleep(1000);} if(!d){printf("  [%s] no ACK within 1.5s\n",tag);return;}
  uint32_t c=DRX[1]; printf("  [%s] RXDIDX=%u ctrl=0x%08x data:",tag,d,c);
  uint8_t*b=BIG+0x24000; /* rx bufs region */ for(int i=0;i<24;i++)printf("%02x",b[i]); printf("\n");
  wr(RXR+8,d); }
static int mcu(uint32_t cid,uint8_t*payload,uint32_t len,const char*tag){
  uint8_t*va=BIG+0x27000; memset(va,0,4096);
  uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10));
  va[36]=(uint8_t)cid;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17&0xf)+1);
  memcpy(va+64,payload,len); __sync_synchronize();
  uint32_t idx=p17%256;
  D17[idx*4+0]=(uint32_t)(BIGP+0x27000); D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30); D17[idx*4+2]=0; D17[idx*4+3]=0; __sync_synchronize();
  p17++; wr(R17+8,p17);
  if(wait_didx(R17,p17,1000)){printf("  [%s] ring17 timeout\n",tag);return -1;}
  usleep(20000); ack(tag); return 0;
}
int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 const char*pp="/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin";
 const char*rp="/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin";
 if(argc>1)pp=argv[1]; if(argc>2)rp=argv[2];
 const char*fp=pp;
 FILE*f=fopen(fp,"rb"); if(!f){printf("no fw\n");return 1;} fseek(f,0,SEEK_END); long fl=ftell(f); fseek(f,0,SEEK_SET);
 uint8_t*fw=malloc(fl); fread(fw,1,fl,f); fclose(f); printf("patch=%ld\n",fl);
 FILE*fr=fopen("/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin","rb"); if(!fr){printf("no ram\n");return 1;} fseek(fr,0,SEEK_END); long rl=ftell(fr); fseek(fr,0,SEEK_SET); uint8_t*ram=malloc(rl); fread(ram,1,rl,fr); fclose(fr); printf("ram=%ld\n",rl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 uint64_t d17i,d16i,drxi,bigi; void*dv17,*dv16,*dvrx,*dvb;
 if(dmalloc(0x1000,&d17i,&P17,&dv17))return 4; if(dmalloc(0x1000,&d16i,&P16,&dv16))return 4;
 if(dmalloc(0x1000,&drxi,&PRX,&dvrx))return 4; if(dmalloc(0x80000,&bigi,&BIGP,&dvb))return 4; /* 512K */
 D17=(volatile uint32_t*)dv17;D16=(volatile uint32_t*)dv16;DRX=(volatile uint32_t*)dvrx;BIG=(uint8_t*)dvb;
 memset((void*)D17,0,0x1000);memset((void*)D16,0,0x1000);memset((void*)DRX,0,0x1000);memset(BIG,0,0x80000);
 /* reset+disable */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 /* driver own */
 (void)l1rr(0x18060010); l1wr(0x18060010,0x2); {int ok=0;for(int i=0;i<500;i++){if((l1rr(0x18060010)&1)==0){ok=1;break;}usleep(10000);} printf("drv-own=%d\n",ok);} 
 wr(0x10194,rr(0x10194)|0x100u);
 /* rings */
 for(int i=0;i<256;i++)D17[i*4+1]=0x80000000u; for(int i=0;i<128;i++)D16[i*4+1]=0x80000000u;
 wr(R17,(uint32_t)P17);wr(R17+4,256);wr(R17+8,0);wr(R17+0xc,0);
 wr(R16,(uint32_t)P16);wr(R16+4,128);wr(R16+8,0);wr(R16+0xc,0);
 for(int i=0;i<8;i++){DRX[i*4]=(uint32_t)(BIGP+0x24000+i*2048);DRX[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);DRX[i*4+2]=0;DRX[i*4+3]=0;}
 wr(RXR,(uint32_t)PRX);wr(RXR+4,8);wr(RXR+8,8);wr(RXR+0xc,0);
 /* bus+enable */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4600,0x4);wr(0xd4640,PF(0x340,4));wr(0xd4644,PF(0x380,4));wr(0xd4680,PF(0,4));
 wr(0xd420c,0xffffffffu);wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x\n",rr(GLO));
 /* ---- download helper inline: patch then ram ---- */
 for(int stage=0; stage<2; stage++){
   uint8_t*data = stage? ram: fw; long dlen = stage? rl: fl; uint32_t dladdr = stage? 0x900000u: 0x200000u;
   printf("== stage %d (%s) addr=0x%x len=%ld ==\n",stage,stage?"ram":"patch",dladdr,dlen);
   uint32_t req[3]={dladdr,(uint32_t)dlen,0}; mcu(0x01,(uint8_t*)req,12,"init");
   long off=0; uint32_t total=0; const int MAXSLOT=120;
   while(off<dlen){ uint32_t slot=0;
     while(slot<MAXSLOT && off<dlen){ long n=dlen-off; if(n>4032)n=4032; memcpy(BIG+slot*4096,data+off,n); __sync_synchronize();
       D16[((p16+slot)%128)*4]=(uint32_t)(BIGP+slot*4096); D16[((p16+slot)%128)*4+1]=(((uint32_t)n&0x3fff)<<16)|(1u<<30); D16[((p16+slot)%128)*4+2]=0; D16[((p16+slot)%128)*4+3]=0; __sync_synchronize();
       slot++; off+=n; }
     p16+=slot; total+=slot; wr(R16+8,p16);
     uint32_t want=p16&127; int ok=0; for(int t=0;t<8000;t++){ if((rr(R16+0xc)&127)==want){ok=1;break;} usleep(1000);} 
     printf("   batch slots=%u total=%u didx=%u %s\n",slot,total,rr(R16+0xc),ok?"ok":"TIMEOUT"); if(!ok) break; }
   printf(" stage %d done total=%u off=%ld/%ld\n",stage,total,off,dlen); usleep(30000); ack("stage-done");
   if(stage==0){ uint8_t ps[4]={0,0,0,0}; printf(" -- PATCH_START_REQ(0x5) --\n"); mcu(0x05,ps,4,"patch_start"); }
 }
 /* fw_start on ring17 */
 uint8_t st[4]={0,0,0,0}; mcu(0x02,st,4,"fw_start"); usleep(200000); ack("after-start");
 printf("final HOST=0x%08x GLO=0x%08x\n",rr(0xd4200),rr(GLO));
 /* 读 chip / N9 ready */
 printf("CONN_ON_MISC(0x7c0600f0)=0x%08x\n",l1rr(0x7c0600f0));
 { int rd=0; for(int t=0;t<500;t++){ uint32_t v=l1rr(0x7c0600f0); if((v&0x3)==0x3){rd=1;printf("N9_RDY=1 after %dms reg=0x%08x\n",t*10,v);break;} usleep(10000);} if(!rd)printf("N9_RDY timeout reg=0x%08x\n",l1rr(0x7c0600f0)); }
 rmw(GLO,0,0x5u);buslead(0);dmfree(bigi);dmfree(drxi);dmfree(d16i);dmfree(d17i);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
