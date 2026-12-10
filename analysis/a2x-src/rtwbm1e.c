#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static void rmw(uint32_t o,uint32_t v,uint32_t m){uint32_t x=rr(o);wr(o,(x&~m)|(v&m));}
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,void**va){
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<50;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(3000);}
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k){printf("map fail 0x%x\n",k);return (int)k;} *va=(void*)a; printf("  dma 0x%llx idx=%llu phys=0x%llx\n",(unsigned long long)sz,(unsigned long long)out[0],(unsigned long long)out[1]);return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define TX16 0xd4400
#define TX17 0xd4410
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 const int N=16;
 uint64_t ti,tp,ri,dp; void*tva,*dva;
 uint64_t rdi[6],rdp[6]; void*rdva[6];
 uint64_t bi,bp; void*bva;
 if(dmalloc(0x1000,&ti,&tp,&tva))return 4;
 if(dmalloc(0x1000,&ri,&dp,&dva))return 4;
 for(int i=0;i<6;i++){ if(dmalloc(0x1000,&rdi[i],&rdp[i],&rdva[i]))return 4; memset(rdva[i],0,0x1000);} 
 if(dmalloc(0x30000,&bi,&bp,&bva))return 4;
 memset(tva,0,0x1000); memset(bva,0,0x30000);
 uint32_t tot=64+12; uint8_t*tx=(uint8_t*)tva; uint32_t*w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 tx[36]=1;tx[37]=0xa0;tx[38]=3;tx[39]=1; memset(tx+40,0,4); memset(tx+44,0,20);
 *(uint32_t*)(tx+64)=0x400000u;*(uint32_t*)(tx+68)=0;*(uint32_t*)(tx+72)=0;__sync_synchronize();
 /* init */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 /* RX rings 0..5 at 0xd4500+0x10*i, each 16*2KB from bva section i */
 for(int i=0;i<6;i++){ struct{uint32_t b0,ctrl,b1,info;} *rd=(void*)rdva[i];
   for(int k=0;k<N;k++){rd[k].b0=(uint32_t)(bp+ (uint64_t)i*0x8000 + (uint64_t)k*2048); rd[k].ctrl=((2048u&0x3fff)<<16)|(1u<<30); rd[k].b1=0;rd[k].info=0;}
   uint32_t rb=0xd4500u+0x10u*i; wr(rb,(uint32_t)rdp[i]); wr(rb+4,N); wr(rb+8,N); wr(rb+0xc,0);}
 /* TX desc for both 16/17 (same buffer) */
 struct{uint32_t b0,ctrl,b1,info;} *td=(void*)tva; for(int k=0;k<N;k++){td[k].ctrl=0x80000000u;}
 td[0].b0=(uint32_t)dp; td[0].ctrl=((tot&0x3fff)<<16)|(1u<<30);
 wr(TX16,(uint32_t)tp); wr(TX16+4,N); wr(TX16+8,0); wr(TX16+0xc,0);
 wr(TX17,(uint32_t)tp); wr(TX17+4,N); wr(TX17+8,0); wr(TX17+0xc,0);
 /* bus+enable */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4));
 for(int i=0;i<6;i++){uint32_t e=0xd4680u+4u*i; wr(e,PF(0x40u*i,4));}
 wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x HOST_STA=0x%08x\n",rr(GLO),rr(0xd4200));
 /* kick 16 */
 wr(TX16+8,1);
 for(int t=0;t<100;t++){if(rr(TX16+0xc))break;usleep(10000);} 
 printf("after kick16: TX16_DIDX=%u HOST_STA=0x%08x\n",rr(TX16+0xc),rr(0xd4200));
 /* poll RX rings */
 uint32_t hit=-1; for(int t=0;t<200;t++){for(int i=0;i<6;i++){uint32_t rb=0xd4500u+0x10u*i;uint32_t c=((volatile uint32_t*)rdva[i])[1];if(rr(rb+0xc)||(c&0x80000000u)){hit=i;break;}}if(hit!=(uint32_t)-1)break;usleep(10000);} 
 for(int i=0;i<6;i++){uint32_t rb=0xd4500u+0x10u*i;uint32_t c=((volatile uint32_t*)rdva[i])[1];printf("  RXring%d(0x%x) DIDX=%u ctrl=0x%08x %s\n",i,rb,rr(rb+0xc),c,(c&0x80000000u)?"DONE":"");}
 printf("HOST_STA final=0x%08x HOST_ENA=0x%08x\n",rr(0xd4200),rr(0xd4204));
 /* kick 17 */
 wr(TX17+8,1); for(int t=0;t<100;t++){if(rr(TX17+0xc))break;usleep(10000);} printf("after kick17: TX17_DIDX=%u\n",rr(TX17+0xc));
 for(int i=0;i<6;i++){uint32_t rb=0xd4500u+0x10u*i;uint32_t c=((volatile uint32_t*)rdva[i])[1];if(rr(rb+0xc)||(c&0x80000000u))printf("  !! RXring%d DIDX=%u ctrl=0x%08x\n",i,rr(rb+0xc),c);}
 rmw(GLO,0,0x5u); buslead(0); dmfree(bi);for(int i=0;i<6;i++)dmfree(rdi[i]);dmfree(ri);dmfree(ti);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
