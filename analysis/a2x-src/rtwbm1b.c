#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static int dmalloc(uint64_t sz,uint64_t*idx,uint64_t*phys,uint64_t*len,void**va){
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<32;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);if(!k)break;usleep(2000);}
  if(k){printf("dmaAlloc 0x%llx fail 0x%x\n",(unsigned long long)sz,k);return (int)k;}
  *idx=out[0];*phys=out[1];*len=out[2];
  mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k){printf("map 0x%llx fail 0x%x\n",(unsigned long long)(0x1000+out[0]),k);return (int)k;}
  *va=(void*)a; printf("  dma sz=0x%llx idx=%llu phys=0x%llx va=%p\n",(unsigned long long)sz,(unsigned long long)out[0],(unsigned long long)out[1],*va);
  return 0;
}
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);} 
static void cfgw(uint64_t off,uint64_t len,uint64_t v){uint64_t in[3]={off,len,v},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,2,in,3,o,&oc);} 
static void dmfree(uint64_t idx){uint64_t in[1]={idx},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
#define TXMCU 0xd4410
#define RXMCU 0xd4540
#define GLO   0xd4208
int main(void){
 setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;}
 if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0;
 if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere)){printf("map bar fail\n");return 3;}
 BAR=(volatile uint8_t*)ba;
 uint64_t ti,tp,tl,di,dp,dl,ri,rp,rl,bi,bp,bl; void *tva,*dva,*rva,*bva;
 if(dmalloc(0x1000,&ti,&tp,&tl,&tva))return 4;   /* tx desc */
 if(dmalloc(0x1000,&di,&dp,&dl,&dva))return 4;   /* tx data */
 if(dmalloc(0x1000,&ri,&rp,&rl,&rva))return 4;   /* rx desc */
 if(dmalloc(0x8000,&bi,&bp,&bl,&bva))return 4;   /* rx data */

 const int N=16;
 memset(tva,0,0x1000); memset(dva,0,0x1000); memset(rva,0,0x1000); memset(bva,0,0x8000);

 /* 构造 TXD + payload : TARGET_ADDRESS_LEN_REQ, addr=0x00400000 len=0 mode=0 */
 uint32_t cmd=0x1, seq=1;
 uint32_t tot=64+12;
 uint8_t *tx=(uint8_t*)dva;
 uint32_t *w=(uint32_t*)tx;
 w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u;   /* len | TYPE_CMD | Q_IDX(0x20) */
 w[1]=0x80000000u|(1u<<16);                 /* LONG_FORMAT | HDR_FORMAT_CMD */
 *(uint16_t*)(tx+32)=(uint16_t)(tot-32);    /* mcu_txd.len */
 *(uint16_t*)(tx+34)=(uint16_t)((1u<<15)|(0x20u<<10)); /* pq_id */
 tx[36]=(uint8_t)(cmd&0xff);                /* cid */
 tx[37]=0xa0;                               /* pkt_type MCU_PKT_ID */
 tx[38]=3;                                  /* set_query MCU_Q_NA */
 tx[39]=(uint8_t)seq;
 tx[40]=0; tx[41]=0; tx[42]=0; tx[43]=0;
 memset(tx+44,0,20);
 /* payload: addr,len,mode (LE) */
 *(uint32_t*)(tx+64)=0x00400000u; *(uint32_t*)(tx+68)=0u; *(uint32_t*)(tx+72)=0u;
 __sync_synchronize();

 /* TX desc[0] */
 struct {uint32_t b0,ctrl,b1,info;} *td=(void*)tva;
 td[0].b0=(uint32_t)dp; td[0].ctrl=((tot&0x3fff)<<16)|(1u<<30); td[0].b1=0; td[0].info=0;
 /* RX desc all entries point into rx data */
 struct {uint32_t b0,ctrl,b1,info;} *rd=(void*)rva;
 for(int i=0;i<N;i++){ rd[i].b0=(uint32_t)(bp+i*2048); rd[i].ctrl=((2048u&0x3fff)<<16); rd[i].b1=0; rd[i].info=0; }
 __sync_synchronize();

 /* 编程环 */
 wr(TXMCU,(uint32_t)tp); wr(TXMCU+4,N); wr(TXMCU+8,0); wr(TXMCU+0xc,0);
 wr(RXMCU,(uint32_t)rp); wr(RXMCU+4,N); wr(RXMCU+8,0); wr(RXMCU+0xc,0);
 printf("rings: TX base=0x%08x RX base=0x%08x\n",rr(TXMCU),rr(RXMCU));
 /* 打开 PCI bus master：cmd bit2 + 桥 busLead(1) */
{uint64_t in1[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,in1,2,oo,&oc);uint64_t cmd=(oo[0]&0xffff)|0x4;cfgw(4,2,cmd);
 printf("cfg cmd -> 0x%llx\n",(unsigned long long)cmd);} 
buslead(1);
uint32_t g=rr(GLO); printf("GLO before=0x%08x\n",g);
 /* WFDMA 初始化（照 HAL mwx_dma_enable） */
 #define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
 wr(0xd4640,PF(0x340,4)); wr(0xd4644,PF(0x380,4));   /* TX ring16/17 prefetch */
 wr(0xd4690,PF(0xc0,4));  wr(0xd4694,PF(0x100,4));   /* RX ring4/5 prefetch */
 wr(0xd420c,0xffffffffu);  /* RST_DTX_PTR */
 wr(0xd42f0,0);            /* PRI_DLY_INT_CFG0 */
 uint32_t mask=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO, rr(GLO)|mask);
 wr(GLO, rr(GLO)|0x5);
 wr(0x2120, rr(0x2120)|2u); /* WFDMA_DUMMY_CR: NEED_REINIT */
 printf("GLO after init=0x%08x dummy=0x%08x\n",rr(GLO),rr(0x2120));
 /* kick: CPU idx = 1 for TX_MCU ; RX CPU idx = N (all buffers available) */
 wr(RXMCU+8,N);
 wr(TXMCU+8,1);
 printf("kicked TX cidx=1, RX cidx=%d\n",N);
 /* 轮询 */
 uint32_t txdidx=0,rxdidx=0,rxctrl=0;
 for(int i=0;i<200;i++){ txdidx=rr(TXMCU+0xc); rxdidx=rr(RXMCU+0xc); rxctrl=((volatile uint32_t*)rva)[1];
   if(txdidx!=0 || rxdidx!=0 || (rxctrl&(1u<<31))) { printf("poll %dms: TX_DIDX=%u RX_DIDX=%u rxctrl=0x%08x\n",i*10,txdidx,rxdidx,rxctrl); if(rxdidx!=0||(rxctrl&(1u<<31)))break; }
   usleep(10000); }
 printf("final: TX_DIDX=%u RX_DIDX=%u rxdesc0.ctrl=0x%08x\n",rr(TXMCU+0xc),rr(RXMCU+0xc),((volatile uint32_t*)rva)[1]);
 if(rxdidx!=0||((rxctrl)&(1u<<31))){
   printf("RX data first 64 bytes:\n");
   uint8_t*b=(uint8_t*)bva;
   for(int i=0;i<64;i++){printf("%02x",b[i]); if(i%16==15)printf("\n");}
 } else printf("no RX response in 2s\n");
 /* restore */
 wr(GLO,g); buslead(0);
 dmfree(bi);dmfree(ri);dmfree(di);dmfree(ti);
 IOServiceClose(C);IOObjectRelease(svc);return 0;
}
