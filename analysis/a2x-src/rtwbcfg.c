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
  if(k)return (int)k; *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k)return (int)k; *va=(void*)a;return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 const int N=16; uint64_t idxs[8],phys[8]; void*vas[8]; int nbuf=0;
 uint64_t dp,tp; void*dva,*tva;
 /* 简化：重新分配存 idx */
 uint64_t tidx, didx, rdx[4], rpx[4]; void*rtva[4]; uint64_t ridx[4]; uint64_t rddataidx,rddataphys; void*rddatava;
 if(dmalloc(0x1000,&tidx,&tp,&tva))return 4;
 if(dmalloc(0x1000,&didx,&dp,&dva))return 4;
 for(int i=0;i<4;i++){ if(dmalloc(0x1000,&ridx[i],&rpx[i],&rtva[i]))return 4; memset(rtva[i],0,0x1000);} 
 if(dmalloc(0x8000,&rddataidx,&rddataphys,&rddatava))return 4;
 memset(tva,0,0x1000);memset(dva,0,0x1000);memset(rddatava,0,0x8000);
 /* TXD once */
 uint32_t tot=64+12; uint8_t*tx=(uint8_t*)dva; uint32_t*w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 tx[36]=1;tx[37]=0xa0;tx[38]=3;tx[39]=1;memset(tx+40,0,4);memset(tx+44,0,20);
 *(uint32_t*)(tx+64)=0x400000u;*(uint32_t*)(tx+68)=0;*(uint32_t*)(tx+72)=0;__sync_synchronize();
 struct{uint32_t b0,ctrl,b1,info;} *td=(void*)tva; for(int k=0;k<N;k++)td[k].ctrl=0x80000000u;
 td[0].b0=(uint32_t)dp; td[0].ctrl=((tot&0x3fff)<<16)|(1u<<30);
 /* RX buffers for ring4 only */
 struct{uint32_t b0,ctrl,b1,info;} *rd=(void*)rtva[0]; for(int k=0;k<N;k++){rd[k].b0=(uint32_t)(rddataphys+k*2048);rd[k].ctrl=((2048u&0x3fff)<<16)|(1u<<30);}
 uint32_t rxs[4]={0xd4500,0xd4520,0xd4540,0xd4550};
 uint32_t txs[3]={0xd4300,0xd4400,0xd4410}; const char*tn[3]={"ring0","ring16","ring17"};
 for(int cfg=0; cfg<2; cfg++){
   int bypass = (cfg==0);
   printf("\n===== CFG%d: DMASHDL %s =====\n",cfg, bypass?"BYPASS":"ENABLED(normal)");
   /* dma_disable + wfsys */
   uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
   for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
   if(bypass){ rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); }
   else { rmw(0xd42b0,0x40u,0x40u); wr(0xd6004,rr(0xd6004)&~(1u<<28)); }
   rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
   rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u);
   for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
   /* program rings: all TX with same desc/data; RX ring4 only */
   for(int i=0;i<3;i++){ wr(txs[i],(uint32_t)tp); wr(txs[i]+4,N); wr(txs[i]+8,0); wr(txs[i]+0xc,0);} 
   wr(0xd4540,(uint32_t)rpx[0]); wr(0xd4540+4,N); wr(0xd4540+8,N); wr(0xd4540+0xc,0);
   {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
   #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
   wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4690,PF(0xc0,4));
   wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
   uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
   wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
   printf("GLO=0x%08x EXT0=0x%08x\n",rr(GLO),rr(0xd42b0));
   for(int i=0;i<3;i++){ wr(txs[i]+8,1);
     uint32_t dd=0; for(int t=0;t<60;t++){dd=rr(txs[i]+0xc);if(dd)break;usleep(5000);} 
     printf("  kick %-7s DIDX=%u HOST_STA=0x%08x\n",tn[i],dd,rr(0xd4200)); }
   uint32_t rc=((volatile uint32_t*)rtva[0])[1]; printf("  RXring4 DIDX=%u ctrl=0x%08x\n",rr(0xd4540+0xc),rc);
   rmw(GLO,0,0x5u);
 }
 buslead(0); dmfree(rddataidx); for(int i=0;i<4;i++)dmfree(ridx[i]); dmfree(didx); dmfree(tidx);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
