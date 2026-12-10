#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static int dma_alloc(uint64_t size,uint64_t*o_idx,uint64_t*o_phys,uint64_t*o_len,void**va){
  uint64_t in[1]={size},out[3]={0,0,0};kern_return_t k=1;
  for(int t=0;t<32;t++){uint32_t oc=3;out[0]=out[1]=out[2]=0;
    k=IOConnectCallScalarMethod(C,4,in,1,out,&oc);
    if(k==0) break; usleep(2000);
  }
  if(k) { printf("  dmaAlloc(0x%llx) failed kr=0x%x after retries\n",(unsigned long long)size,k); return (int)k; }
  *o_idx=out[0];*o_phys=out[1];*o_len=out[2];
  mach_vm_address_t a=0;mach_vm_size_t s=0;
  k=IOConnectMapMemory64(C,(uint32_t)(0x1000+out[0]),mach_task_self(),&a,&s,kIOMapAnywhere);
  if(k) return (int)k;
  *va=(void*)a; printf("  dmaAlloc size=0x%llx idx=%llu phys=0x%llx len=0x%llx va=%p mapsz=0x%llx\n",
      (unsigned long long)size,(unsigned long long)out[0],(unsigned long long)out[1],(unsigned long long)out[2],*va,(unsigned long long)s);
  return 0;
}
static void dma_free(uint64_t idx){uint64_t in[1]={idx},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,5,in,1,o,&oc);} 
int main(void){
 setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;}
 if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t a=0;mach_vm_size_t s=0;
 if(IOConnectMapMemory64(C,0,mach_task_self(),&a,&s,kIOMapAnywhere)){printf("map bar fail\n");return 3;}
 BAR=(volatile uint8_t*)a;

 const int N=16; const uint32_t TXMCU=0xd4410, RXMCU=0xd4540, GLO=0xd4208;
 printf("== 分配环缓冲 ==\n");
 uint64_t ti,tp,tl,ri,rp,rl,rbi,rbp,rbl; void *tva,*rva,*rbva;
 for(int i=0;i<1;i++){ if(dma_alloc(0x2000,&ti,&tp,&tl,&tva)) {printf("txdesc alloc fail\n");return 4;} }
 if(dma_alloc(0x2000,&ri,&rp,&rl,&rva)){printf("rxdesc alloc fail\n");return 4;}
 if(dma_alloc(0x8000,&rbi,&rbp,&rbl,&rbva)){printf("rxdata alloc fail\n");return 4;}
 memset(tva,0,0x2000); memset(rva,0,0x2000); memset(rbva,0,0x8000);

 printf("== 编程 TX_MCU/RX_MCU 环 ==\n");
 printf("  之前: TXMCU B/C/CI/DI=%08x/%08x/%08x/%08x\n",rr(TXMCU),rr(TXMCU+4),rr(TXMCU+8),rr(TXMCU+0xc));
 wr(TXMCU,(uint32_t)tp); wr(TXMCU+4,N); wr(TXMCU+8,0); wr(TXMCU+0xc,0);
 wr(RXMCU,(uint32_t)rp); wr(RXMCU+4,N); wr(RXMCU+8,0); wr(RXMCU+0xc,0);
 printf("  之后: TXMCU B/C/CI/DI=%08x/%08x/%08x/%08x\n",rr(TXMCU),rr(TXMCU+4),rr(TXMCU+8),rr(TXMCU+0xc));
 printf("        RXMCU B/C/CI/DI=%08x/%08x/%08x/%08x\n",rr(RXMCU),rr(RXMCU+4),rr(RXMCU+8),rr(RXMCU+0xc));

 printf("== 开/关 DMA 引擎测试 ==\n");
 uint32_t g=rr(GLO); printf("  GLO before=0x%08x\n",g);
 wr(GLO,g|0x5); usleep(20000);
 uint32_t g2=rr(GLO); printf("  GLO after set TX|RX EN=0x%08x (TX_EN=%u RX_EN=%u)\n",g2,g2&1,(g2>>2)&1);
 wr(GLO,g); usleep(20000); printf("  GLO restored=0x%08x\n",rr(GLO));

 printf("== 清理 ==\n");
 dma_free(rbi); dma_free(ri); dma_free(ti);
 IOServiceClose(C);IOObjectRelease(svc);return 0;
}
