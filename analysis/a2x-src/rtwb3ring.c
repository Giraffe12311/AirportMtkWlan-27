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
static uint64_t cfg_read4(void){uint64_t in[2]={4,4},o[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,in,2,o,&oc);return o[0];}
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,void**va){
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<40;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(2000);}
  if(k){printf("dmalloc fail 0x%x\n",k);return (int)k;}
  *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k){printf("map fail 0x%x\n",k);return (int)k;} *va=(void*)a; return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3;
 BAR=(volatile uint8_t*)ba;
 uint32_t rings[3]={0xd4300,0xd4400,0xd4410}; const char*names[3]={"ring0(TX_DATA)","ring16(TX_FWDL)","ring17(TX_MCU)"};
 uint64_t rix[3],dphys[3],dix; void*dva[3];
 uint64_t tidx,dataphys; void*dava;
 for(int i=0;i<3;i++){ if(dmalloc(0x1000,&rix[i],&dphys[i],&dva[i]))return 4; memset(dva[i],0,0x1000);} 
 if(dmalloc(0x1000,&tidx,&dataphys,&dava))return 4;
 /* TXD+payload once (shared data buffer, same phys used by all three) */
 uint32_t tot=64+12; uint8_t*tx=(uint8_t*)dava; uint32_t*w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 tx[36]=1;tx[37]=0xa0;tx[38]=3;tx[39]=1; memset(tx+40,0,4); memset(tx+44,0,20);
 *(uint32_t*)(tx+64)=0x400000u; *(uint32_t*)(tx+68)=0; *(uint32_t*)(tx+72)=0; __sync_synchronize();

 /* dma_disable(force) + WFSYS reset */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u);
 for(int i=0;i<50;i++){if(rr(0xf0140)&(1u<<4))break;usleep(100000);} 
 printf("WFSYS reg=0x%08x\n",rr(0xf0140));
 /* program 3 rings: desc[0] points to shared data */
 struct D{uint32_t b0,ctrl,b1,info;} *d;
 for(int i=0;i<3;i++){ d=(void*)dva[i]; for(int k=0;k<16;k++){d[k].b0=d[k].b1=d[k].info=0;d[k].ctrl=0x80000000u;}
   d[0].b0=(uint32_t)dataphys; d[0].ctrl=((tot&0x3fff)<<16)|(1u<<30); d[0].b1=0; d[0].info=0;
   wr(rings[i],(uint32_t)dphys[i]); wr(rings[i]+4,16); wr(rings[i]+8,0); wr(rings[i]+0xc,0);
   printf("  %s base=0x%08x\n",names[i],rr(rings[i]));
 }
 /* bus master */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 printf("cmd=0x%llx\n",(unsigned long long)cfg_read4());
 /* dma_enable */
 #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4690,PF(0xc0,4)); wr(0xd4694,PF(0x100,4));
 wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x\n",rr(GLO));
 /* kick all three */
 for(int i=0;i<3;i++) wr(rings[i]+8,1);
 for(int t=0;t<150;t++){int any=0;for(int i=0;i<3;i++){if(rr(rings[i]+0xc))any=1;} if(any)break; usleep(10000);} 
 for(int i=0;i<3;i++){printf("  %s: BASE=0x%08x CNT=%u CIDX=%u DIDX=%u\n",names[i],rr(rings[i]),rr(rings[i]+4),rr(rings[i]+8),rr(rings[i]+0xc));}
 rmw(GLO,0,0x5u); buslead(0);
 dmfree(tidx); for(int i=0;i<3;i++) dmfree(rix[i]);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
