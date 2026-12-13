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
  if(k){printf("dmalloc fail 0x%x\n",k);return (int)k;} *idx=out[0];*phys=out[1];mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere); if(k)return (int)k; *va=(void*)a;return 0;}
static void dmfree(uint64_t i){uint64_t in[1]={i},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
#define GLO 0xd4208
#define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
static uint64_t it,pdi,ti,tdp,dp,ri,rp,bi,bp; static void*tva,*dva,*rva,*bva;
static void build_txd(uint8_t*tx,uint32_t cid,uint32_t addr,uint32_t len,uint32_t mode){
  uint32_t tot=64+12; uint32_t*w=(uint32_t*)tx; memset(tx,0,76);
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(tx+32)=(uint16_t)(tot-32); *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10));
  tx[36]=(uint8_t)cid; tx[37]=0xa0; tx[38]=3; tx[39]=1;
  *(uint32_t*)(tx+64)=addr; *(uint32_t*)(tx+68)=len; *(uint32_t*)(tx+72)=mode;
}
static void init_once(int bypass){
  uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
  for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
  if(bypass){rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28));} else {rmw(0xd42b0,0x40u,0x40u); wr(0xd6004,rr(0xd6004)&~(1u<<28));}
  rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
  rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u);
  for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
}
static void enable_all(void){
  {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
  wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4690,PF(0xc0,4));
  wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
  uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
  wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
}
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 if(dmalloc(0x1000,&ti,&tdp,&tva))return 4; if(dmalloc(0x1000,&pdi,&dp,&dva))return 4;
 if(dmalloc(0x1000,&ri,&rp,&rva))return 4; if(dmalloc(0x8000,&bi,&bp,&bva))return 4;
 struct{int ts;int cnt;uint32_t pf;uint32_t cid;} cfg[4]={
   {17,15,PF(0x380,4),0x1},
   {17,16,PF(0x380,1),0x1},
   {17,15,PF(0x000,4),0x1},
   {16,16,PF(0x340,4),0xee},
 };
 for(int k=0;k<4;k++){
   printf("\n===== TEST%d: ring%d CNT=%d prefetch=0x%x cid=0x%x =====\n",k,cfg[k].ts,cfg[k].cnt,cfg[k].pf,cfg[k].cid);
   init_once(1);
   build_txd((uint8_t*)dva,cfg[k].cid,0x00400000u,0,0);
   struct{uint32_t b0,ctrl,b1,info;} *td=(void*)tva; for(int i=0;i<16;i++){td[i].b0=0;td[i].b1=0;td[i].info=0;td[i].ctrl=0x80000000u;}
   td[0].b0=(uint32_t)dp; td[0].ctrl=((76u&0x3fff)<<16)|(1u<<30);
   struct{uint32_t b0,ctrl,b1,info;} *rd=(void*)rva; for(int i=0;i<16;i++){rd[i].b0=(uint32_t)(bp+i*2048);rd[i].ctrl=((2048u&0x3fff)<<16)|(1u<<30);rd[i].b1=0;rd[i].info=0;}
   uint32_t tr = (cfg[k].ts==17)?0xd4410:0xd4400;
   wr(tr,(uint32_t)tdp); wr(tr+4,cfg[k].cnt); wr(tr+8,0); wr(tr+0xc,0);
   wr(0xd4540,(uint32_t)rp); wr(0xd4540+4,16); wr(0xd4540+8,16); wr(0xd4540+0xc,0);
   if(cfg[k].ts==17) wr(0xd4644,cfg[k].pf); else wr(0xd4640,cfg[k].pf);
   enable_all();
   printf("GLO=0x%08x\n",rr(GLO));
   wr(tr+8,1);
   uint32_t dd=0; for(int t=0;t<200;t++){dd=rr(tr+0xc);if(dd)break;usleep(5000);} 
   usleep(50000);
   printf("  ring%d DIDX=%u HOST_STA=0x%08x RXring4 DIDX=%u ctrl=0x%08x\n",cfg[k].ts,dd,rr(0xd4200),rr(0xd4540+0xc),((volatile uint32_t*)rva)[1]);
   if(rr(0xd4540+0xc)||(((volatile uint32_t*)rva)[1]&0x80000000u)){uint8_t*b=(uint8_t*)bva;printf("  RX64:");for(int i=0;i<48;i++)printf("%02x",b[i]);printf("\n");}
   rmw(GLO,0,0x5u);
 }
 buslead(0); dmfree(bi);dmfree(ri);dmfree(pdi);dmfree(ti);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
