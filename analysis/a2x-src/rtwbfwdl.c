/* Faithful FWDL: raw scatter chunks, ring16, enqueue in batches of 16 (no per-chunk wait) */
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
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k)return (int)k; *va=(void*)a;return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
#define TXR 0xd4400
#define N 16
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 const char*fwpath="/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin";
 FILE*f=fopen(fwpath,"rb"); if(!f){printf("no fw\n");return 1;} fseek(f,0,SEEK_END); long fl=ftell(f); fseek(f,0,SEEK_SET);
 uint8_t*fw=malloc(fl); fread(fw,1,fl,f); fclose(f); printf("fwlen=%ld\n",fl);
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
 printf("GLO=0x%08x\n",rr(GLO));
 /* init_download as TXD cmd on ring16 idx0 */
 {uint8_t*va=DB;uint32_t tot=64+12;uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u;w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=tot-32;*(uint16_t*)(va+34)=(1u<<15)|(0x20u<<10);va[36]=1;va[37]=0xa0;va[38]=3;va[39]=1;
  *(uint32_t*)(va+64)=0x200000;*(uint32_t*)(va+68)=(uint32_t)fl;*(uint32_t*)(va+72)=0;__sync_synchronize();
  D[0]=(uint32_t)bph;D[1]=((tot&0x3fff)<<16)|(1u<<30);D[2]=0;D[3]=0;__sync_synchronize();
  wr(TXR+8,1); for(int t=0;t<300;t++){if(rr(TXR+0xc)>=1)break;usleep(2000);} printf("init DIDX=%u\n",rr(TXR+0xc)); if(rr(TXR+0xc)<1){printf("init 未被接受，中止(需干净重启)\n"); rmw(GLO,0,0x5u);buslead(0);dmfree(bi);dmfree(di);return 9;} }
 /* batches of raw chunks: data buffers slots 1..15 reuse; simply use slot (i%15)+1 */
 long off=0; uint32_t prod=1; int chunks=0;
 while(off<fl){
   uint32_t batch=0; long batchoff=off;
   while(batch<15 && off<fl){ uint32_t slot=(prod%15)+1; long n=fl-off; if(n>4032)n=4032; uint8_t*va=DB+slot*4096; memcpy(va,fw+off,n); __sync_synchronize();
     D[slot*4]=(uint32_t)(bph+slot*4096); D[slot*4+1]=(((uint32_t)n&0x3fff)<<16)|(1u<<30); D[slot*4+2]=0; D[slot*4+3]=0; __sync_synchronize();
     prod++; off+=n; batch++; chunks++; }
   wr(TXR+8,prod);
   int ok=0;
   for(int t=0;t<800;t++){ if(rr(TXR+0xc)>=prod){ok=1;break;} usleep(2000);} 
   printf("batch %d chunks=%d cidx=%u didx=%u %s\n",chunks,batch,prod,rr(TXR+0xc),ok?"ok":"TIMEOUT");
   if(!ok) break;
 }
 printf("chunks=%d off=%ld/%ld HOST=0x%08x\n",chunks,off,fl,rr(0xd4200));
 rmw(GLO,0,0x5u); buslead(0); dmfree(bi);dmfree(di);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
