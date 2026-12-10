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
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,void**va){
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<60;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(3000);}
  if(k){printf("dmalloc fail 0x%x\n",k);return (int)k;} *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k)return (int)k; *va=(void*)a;return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
#define TXR 0xd4400
#define N 16
int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 int RAW=(argc>1&&strcmp(argv[1],"raw")==0);
 const char*fwpath="/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin";
 FILE*f=fopen(fwpath,"rb"); fseek(f,0,SEEK_END); long fl=ftell(f); fseek(f,0,SEEK_SET); uint8_t*fw=malloc(fl); fread(fw,1,fl,f); fclose(f);
 printf("mode=%s fwlen=%ld\n",RAW?"raw":"txd",fl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 uint64_t di,bi,dph,bph; void*dv,*bv;
 if(dmalloc(0x1000,&di,&dph,&dv))return 4; if(dmalloc(0x10000,&bi,&bph,&bv))return 4;
 volatile uint32_t*D=(volatile uint32_t*)dv; uint8_t*DB=(uint8_t*)bv; memset((void*)D,0,0x1000); memset(DB,0,0x10000);
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 for(int i=0;i<N;i++)D[i*4+1]=0x80000000u;
 wr(TXR,(uint32_t)dph); wr(TXR+4,N); wr(TXR+8,0); wr(TXR+0xc,0);
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4640,PF(0x340,4)); wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("ring CNT=%u CIDX=%u DIDX=%u GLO=0x%08x\n",rr(TXR+4),rr(TXR+8),rr(TXR+0xc),rr(GLO));
 uint32_t prod=0;
 /* init cmd TXD */
 {int idx=0;uint8_t*va=DB;uint32_t len=12,tot=64+12;uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u;w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=tot-32;*(uint16_t*)(va+34)=(1u<<15)|(0x20u<<10);va[36]=1;va[37]=0xa0;va[38]=3;va[39]=1;
  *(uint32_t*)(va+64)=0x200000;*(uint32_t*)(va+68)=fl;*(uint32_t*)(va+72)=0;__sync_synchronize();
  D[0]=(uint32_t)bph;D[1]=((tot&0x3fff)<<16)|(1u<<30);D[2]=0;D[3]=0;__sync_synchronize();
  prod=1;wr(TXR+8,prod);
  for(int t=0;t<200;t++){if(rr(TXR+0xc)>=1)break;usleep(2000);} printf("init: DIDX=%u HOST=0x%08x\n",rr(TXR+0xc),rr(0xd4200));}
 /* one chunk */
 {int idx=1;uint8_t*va=DB+idx*4096;uint32_t len=4032,tot=RAW?len:64+len;memset(va,0,4096);
  if(RAW) memcpy(va,fw,len); else {uint32_t*w=(uint32_t*)va;w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u;w[1]=0x80000000u|(1u<<16);
    *(uint16_t*)(va+32)=tot-32;*(uint16_t*)(va+34)=(1u<<15)|(0x20u<<10);va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=2;memcpy(va+64,fw,len);}
  __sync_synchronize();
  D[idx*4]=(uint32_t)(bph+idx*4096);D[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D[idx*4+2]=0;D[idx*4+3]=0;__sync_synchronize();
  prod=2;wr(TXR+8,prod);
  for(int t=0;t<300;t++){printf("t=%dms DIDX=%u HOST=0x%08x\n",t*5,rr(TXR+0xc),rr(0xd4200)); if(rr(TXR+0xc)>=2)break; usleep(5000);} }
 printf("FINAL DIDX=%u HOST=0x%08x GLO=0x%08x\n",rr(TXR+0xc),rr(0xd4200),rr(GLO));
 rmw(GLO,0,0x5u); buslead(0); dmfree(bi);dmfree(di);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
