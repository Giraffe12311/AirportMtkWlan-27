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
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k){printf("map fail 0x%x\n",k);return (int)k;} *va=(void*)a;
  printf("  dma sz=0x%llx idx=%llu phys=0x%llx\n",(unsigned long long)sz,(unsigned long long)out[0],(unsigned long long)out[1]);return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define TXR 0xd4400
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 const int N=16;
 uint64_t txi,txp,rxi[3],rxp[3],bi,bp; void*tva,*rva[3],*bva;
 if(dmalloc(0x1000,&txi,&txp,&tva))return 4;
 uint32_t rxr[3]={0xd4500,0xd4520,0xd4540}; const char*rn[3]={"rx?0xd4500","rx?0xd4520","rx?0xd4540"};
 for(int i=0;i<3;i++){ if(dmalloc(0x1000,&rxi[i],&rxp[i],&rva[i]))return 4; }
 if(dmalloc(0x8000,&bi,&bp,&bva))return 4;
 memset(tva,0,0x1000); for(int i=0;i<3;i++)memset(rva[i],0,0x1000); memset(bva,0,0x8000);
 /* TXD */
 uint32_t tot=64+12; uint8_t*tx=(uint8_t*)tva; uint32_t*w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 tx[36]=1;tx[37]=0xa0;tx[38]=3;tx[39]=1; memset(tx+40,0,4); memset(tx+44,0,20);
 *(uint32_t*)(tx+64)=0x400000u;*(uint32_t*)(tx+68)=0;*(uint32_t*)(tx+72)=0;__sync_synchronize();
 /* disable + wfsys */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 /* TX desc on ring 0xd4400 */
 struct D{uint32_t b0,ctrl,b1,info;} *d=(void*)tva; for(int k=0;k<N;k++){d[k].b0=d[k].b1=d[k].info=0;d[k].ctrl=0x80000000u;}
 d[0].b0=(uint32_t)txp; d[0].ctrl=((tot&0x3fff)<<16)|(1u<<30);
 wr(TXR,(uint32_t)txp); wr(TXR+4,N); wr(TXR+8,0); wr(TXR+0xc,0);
 /* RX rings: fill each with same 0x8000 buffer split */
 for(int i=0;i<3;i++){ struct D*rd=(void*)rva[i]; for(int k=0;k<N;k++){rd[k].b0=rd[k].b1=rd[k].info=0;rd[k].ctrl=0x80000000u;}
   for(int k=0;k<N;k++){rd[k].b0=(uint32_t)(bp+k*2048);rd[k].ctrl=((2048u&0x3fff)<<16)|(1u<<30);}
   wr(rxr[i],(uint32_t)rxp[i]); wr(rxr[i]+4,N); wr(rxr[i]+8,N); wr(rxr[i]+0xc,0);
   printf("  %s base=0x%08x\n",rn[i],rr(rxr[i])); }
 /* bus master + enable */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4690,PF(0xc0,4)); wr(0xd4694,PF(0x100,4));
 wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x cmd=0x%llx\n",rr(GLO),(unsigned long long)cfg_read4());
 wr(TXR+8,1); /* kick */
 uint32_t rxd[3]={0}; uint32_t hit=-1;
 for(int t=0;t<250;t++){ for(int i=0;i<3;i++){ rxd[i]=rr(rxr[i]+0xc); uint32_t c=((volatile uint32_t*)rva[i])[1]; if(rxd[i]||(c&0x80000000u)){ if(hit==(uint32_t)-1)hit=i; } }
   if(hit!=(uint32_t)-1)break; usleep(10000);} 
 printf("TX ring16 DIDX=%u\n",rr(TXR+0xc));
 for(int i=0;i<3;i++){uint32_t c=((volatile uint32_t*)rva[i])[1];printf("  %s DIDX=%u desc0.ctrl=0x%08x %s\n",rn[i],rr(rxr[i]+0xc),c,(c&0x80000000u)?"DMA_DONE!":"");}
 if(hit!=(uint32_t)-1){printf("== RX from %s ==\n",rn[hit]); uint8_t*b=(uint8_t*)bva; for(int i=0;i<64;i++){printf("%02x",b[i]);if(i%16==15)printf("\n");} }
 rmw(GLO,0,0x5u); buslead(0); for(int i=0;i<3;i++)dmfree(rxi[i]); dmfree(bi); dmfree(txi);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
