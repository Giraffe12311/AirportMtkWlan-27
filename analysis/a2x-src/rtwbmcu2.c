/* mt76-accurate: MCU cmd ring17(256), FWDL ring16(128), RX event ring0(8) */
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
int main(void){setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 uint64_t mdi,mdp,fdi,fdp,rxi[3],rxp[3],bi,bp; void*mdv,*fdv,*rxv[3],*bv;
 if(dmalloc(0x1000,&mdi,&mdp,&mdv))return 4;   /* ring17 desc 256*16=4096 */
 if(dmalloc(0x1000,&fdi,&fdp,&fdv))return 4;   /* ring16 desc 128*16=2048 */
 for(int q=0;q<3;q++){ if(dmalloc(0x1000,&rxi[q],&rxp[q],&rxv[q]))return 4; }
 if(dmalloc(0x20000,&bi,&bp,&bv))return 4;      /* tx mcu data + rx bufs */
 uint8_t*txd=bv; memset(mdv,0,0x1000);memset(fdv,0,0x1000);for(int q=0;q<3;q++)memset(rxv[q],0,0x1000);memset(bv,0,0x20000);
 /* TXD for init_download */
 uint32_t tot=64+12; uint32_t*w=(uint32_t*)txd;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
 *(uint16_t*)(txd+32)=(uint16_t)(tot-32); *(uint16_t*)(txd+34)=(uint16_t)((1u<<15)|(0x20u<<10));
 txd[36]=1;txd[37]=0xa0;txd[38]=3;txd[39]=1; memset(txd+40,0,4); memset(txd+44,0,20);
 *(uint32_t*)(txd+64)=0x200000u;*(uint32_t*)(txd+68)=137632u;*(uint32_t*)(txd+72)=0;__sync_synchronize();
 /* reset+disable */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 /* MCU driver-own handshake (mt76 mt7921_mcu_init) */
 { (void)l1rr(0x18060010); l1wr(0x18060010,0x2);
   int ok=0; for(int i=0;i<500;i++){ if((l1rr(0x18060010)&0x1)==0){ok=1;break;} usleep(10000);} 
   printf("LPCR drv-own=%d reg=0x%08x\n",ok,l1rr(0x18060010));
   wr(0x10194, rr(0x10194)|0x100u); }
 /* ring17 (MCU cmd) 256, ring16 (FWDL) 128 */
 volatile uint32_t*MD=(volatile uint32_t*)mdv; volatile uint32_t*FD=(volatile uint32_t*)fdv;
 for(int i=0;i<256;i++)MD[i*4+1]=0x80000000u; for(int i=0;i<128;i++)FD[i*4+1]=0x80000000u;
 MD[0]=(uint32_t)bp; MD[1]=((tot&0x3fff)<<16)|(1u<<30); MD[2]=0; MD[3]=0;
 wr(0xd4410,(uint32_t)mdp); wr(0xd4410+4,256); wr(0xd4410+8,0); wr(0xd4410+0xc,0);
 wr(0xd4400,(uint32_t)fdp); wr(0xd4400+4,128); wr(0xd4400+8,0); wr(0xd4400+0xc,0);
 /* RX event ring0 (0xd4500) size 8 */
 uint32_t rxbase[3]={0xd4500,0xd4520,0xd4540};
 for(int q=0;q<3;q++){ volatile uint32_t*RX=(volatile uint32_t*)rxv[q];
   for(int i=0;i<8;i++){RX[i*4]=(uint32_t)(bp+ (uint64_t)(q*8+i)*2048);RX[i*4+1]=((2048u&0x3fff)<<16)|(1u<<30);RX[i*4+2]=0;RX[i*4+3]=0;}
   wr(rxbase[q],(uint32_t)rxp[q]); wr(rxbase[q]+4,8); wr(rxbase[q]+8,8); wr(rxbase[q]+0xc,0); }
 /* bus + enable */
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4600,0x4);                     /* TX_RING0_EXT_CTRL=0x4 (mt76) */
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4)); wr(0xd4680,PF(0x0,4));
 wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x ring17 CNT=%u ring16 CNT=%u RX0 CNT=%u\n",rr(GLO),rr(0xd4414),rr(0xd4404),rr(0xd4504));
 /* kick ring17 */
 wr(0xd4410+8,1);
 uint32_t d17=0;for(int t=0;t<400;t++){d17=rr(0xd4410+0xc);if(d17)break;usleep(2000);} 
 printf("ring17 DIDX=%u HOST=0x%08x\n",d17,rr(0xd4200));
 wr(0xd4200,0xffffffffu); /* ack/clear host int */
 { wr(0xd4400+8,1); uint32_t d16=0; for(int t=0;t<200;t++){d16=rr(0xd4400+0xc);if(d16)break;usleep(2000);} printf("ring16(control) DIDX=%u\n",d16); }
 /* poll RX ring0 */
 int hit=-1; for(int t=0;t<1500;t++){for(int q=0;q<3;q++){uint32_t d=rr(rxbase[q]+0xc);uint32_t c=((volatile uint32_t*)rxv[q])[1];if(d||(c&0x80000000u)){hit=q;break;}}if(hit>=0)break;usleep(2000);} 
 for(int q=0;q<3;q++){uint32_t c=((volatile uint32_t*)rxv[q])[1];printf("RX@0x%x DIDX=%u ctrl=0x%08x %s\n",rxbase[q],rr(rxbase[q]+0xc),c,(c&0x80000000u)?"DONE":"");}
 if(hit>=0){printf("== hit RX@0x%x ==\n",rxbase[hit]);uint8_t*b=(uint8_t*)(bv);/*dump*/for(int i=0;i<64;i++){printf("%02x",b[i]);}printf("\n");}
 rmw(GLO,0,0x5u); buslead(0); dmfree(bi);for(int q=0;q<3;q++)dmfree(rxi[q]);dmfree(fdi);dmfree(mdi);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
