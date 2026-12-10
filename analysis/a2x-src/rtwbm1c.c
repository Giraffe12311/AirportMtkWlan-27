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
  for(int t=0;t<32;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(2000);}
  if(k){printf("dmalloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];
  mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k){printf("map %llu fail 0x%x\n",(unsigned long long)out[0],k);return (int)k;}
  *va=(void*)a; printf("  dma sz=0x%llx idx=%llu phys=0x%llx\n",(unsigned long long)sz,(unsigned long long)out[0],(unsigned long long)out[1]);return 0;}
static void dmfree(uint64_t idx){uint64_t in[1]={idx},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
static uint64_t cfg_read4(void){uint64_t in[2]={4,4},o[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,in,2,o,&oc);return o[0];}
static void cfgw(uint64_t off,uint64_t len,uint64_t v){uint64_t in[3]={off,len,v},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,2,in,3,o,&oc);} 
#define GLO 0xd4208
#define TXMCU 0xd4410
#define RXMCU 0xd4540
int main(void){
 setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0;
 if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere)){printf("map bar fail\n");return 3;}
 BAR=(volatile uint8_t*)ba; const int N=16;
 uint64_t ti,tp,di,dp,ri,rp,bi,bp; void *tva,*dva,*rva,*bva;
 if(dmalloc(0x1000,&ti,&tp,&tva))return 4;
 if(dmalloc(0x1000,&di,&dp,&dva))return 4;
 if(dmalloc(0x1000,&ri,&rp,&rva))return 4;
 if(dmalloc(0x8000,&bi,&bp,&bva))return 4;
 memset(tva,0,0x1000);memset(dva,0,0x1000);memset(rva,0,0x1000);memset(bva,0,0x8000);

 /* ---- 1) dma_disable(force) ---- */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u;
 rmw(GLO,0,clr);
 for(int i=0;i<200;i++){ if((rr(GLO)&(0x2u|0x8u))==0) break; usleep(1000);} 
 rmw(0xd42b0,0,0x40u);           /* EXT0: clear TX DMASHDL enable bit6 */
 wr(0xd6004, rr(0xd6004)|(1u<<28)); /* DMASHDL bypass */
 rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000); /* RST dmashdl/logic */
 printf("after disable: GLO=0x%08x EXT0=0x%08x RST=0x%08x\n",rr(GLO),rr(0xd42b0),rr(0xd4100));

 /* ---- 2) WFSYS reset ---- */
 { uint32_t st=rr(0xf0140); rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u);
   int ok=0; for(int i=0;i<50;i++){ if(rr(0xf0140)&(1u<<4)){ok=1;break;} usleep(100000);} 
   printf("WFSYS before=0x%08x INIT_DONE=%d reg=0x%08x\n",st,ok,rr(0xf0140)); }

 /* ---- 3) queue reset ---- */
 struct D{uint32_t b0,ctrl,b1,info;} *td=(void*)tva,*rd=(void*)rva;
 for(int i=0;i<N;i++){ td[i].b0=td[i].b1=td[i].info=0; td[i].ctrl=0x80000000u; rd[i].b0=rd[i].b1=rd[i].info=0; rd[i].ctrl=0x80000000u; }
 wr(TXMCU,(uint32_t)tp); wr(TXMCU+4,N); wr(TXMCU+8,0); wr(TXMCU+0xc,0);
 wr(RXMCU,(uint32_t)rp); wr(RXMCU+4,N); wr(RXMCU+8,0); wr(RXMCU+0xc,0);
 printf("rings reset: TX B=%08x RX B=%08x\n",rr(TXMCU),rr(RXMCU));

 /* ---- 4) RX fill ---- */
 for(int i=0;i<N;i++){ rd[i].b0=(uint32_t)(bp+i*2048); rd[i].ctrl=((2048u&0x3fff)<<16)|(1u<<30); rd[i].b1=0; rd[i].info=0; }
 wr(RXMCU+8,N); __sync_synchronize();

 /* ---- 5) TX descriptor + TXD ---- */
 uint32_t tot=64+12; uint8_t*tx=(uint8_t*)dva; uint32_t*w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 tx[36]=1; tx[37]=0xa0; tx[38]=3; tx[39]=1; memset(tx+40,0,4); memset(tx+44,0,20);
 *(uint32_t*)(tx+64)=0x00400000u; *(uint32_t*)(tx+68)=0; *(uint32_t*)(tx+72)=0;
 td[0].b0=(uint32_t)dp; td[0].ctrl=((tot&0x3fff)<<16)|(1u<<30); td[0].b1=0; td[0].info=0;
 __sync_synchronize();

 /* ---- 6) bus master ---- */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);uint64_t cmd=(oo[0]&0xffff)|0x4;cfgw(4,2,cmd);
  printf("cfg cmd=0x%llx (readback 0x%llx)\n",(unsigned long long)cmd,(unsigned long long)cfg_read4());}
 buslead(1);

 /* ---- 7) dma_enable ---- */
 #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4690,PF(0xc0,4)); wr(0xd4694,PF(0x100,4));
 wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u);
 wr(0xd41f4, rr(0xd41f4)|1u);      /* MCU2HOST_SW_INT_ENA */
 wr(0xd4204,0xffffffffu);          /* HOST_INT_ENA */
 printf("dma_enable: GLO=0x%08x\n",rr(GLO));

 /* ---- 8) kick + poll ---- */
 wr(TXMCU+8,1);
 uint32_t txd=0,rxd=0,ct=0;
 for(int i=0;i<300;i++){txd=rr(TXMCU+0xc);rxd=rr(RXMCU+0xc);ct=((volatile uint32_t*)rva)[1];
   if(txd||rxd||(ct&0x80000000u)){printf("poll %dms TX_D=%u RX_D=%u rxctl=0x%08x\n",i*10,txd,rxd,ct);break;} usleep(10000);} 
 printf("final TX_D=%u RX_D=%u rxctl=0x%08x GLO=0x%08x\n",rr(TXMCU+0xc),rr(RXMCU+0xc),((volatile uint32_t*)rva)[1],rr(GLO));
 if(rr(RXMCU+0xc)||(((volatile uint32_t*)rva)[1]&0x80000000u)){uint8_t*b=(uint8_t*)bva;printf("RX64:");for(int i=0;i<64;i++)printf("%02x",b[i]);printf("\n");}
 /* restore */
 rmw(GLO,0,0x5u); buslead(0);
 dmfree(bi);dmfree(ri);dmfree(di);dmfree(ti);
 IOServiceClose(C);IOObjectRelease(svc);return 0;
}
