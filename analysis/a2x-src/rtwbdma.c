#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t *BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
int main(void){
 setvbuf(stdout,NULL,_IONBF,0);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;}
 if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t a=0;mach_vm_size_t s=0;
 if(IOConnectMapMemory64(C,0,mach_task_self(),&a,&s,kIOMapAnywhere)){printf("map fail\n");return 3;}
 BAR=(volatile uint8_t*)a;
 printf("WFDMA survey (BAR=%p)\n",(void*)BAR);
 printf("GLO_CFG(0xd4208)=0x%08x  INT_STA(0xd4200)=0x%08x  INT_ENA(0xd4204)=0x%08x\n",rr(0xd4208),rr(0xd4200),rr(0xd4204));
 struct {const char*n;uint32_t b;} rings[]={
  {"TX_DATA",0xd4300},{"TX_FWDL",0xd4400},{"TX_MCU",0xd4410},
  {"RX_DATA",0xd4520},{"RX_FWDL",0xd4500},{"RX_MCU",0xd4540}};
 for(unsigned i=0;i<sizeof(rings)/sizeof(rings[0]);i++){
   uint32_t b=rings[i].b;
   printf("  %-8s @0x%05x  BASE=0x%08x CNT=0x%08x CIDX=0x%08x DIDX=0x%08x\n",
     rings[i].n,b,rr(b),rr(b+4),rr(b+8),rr(b+0xc));
 }
 /* 一些 MCU/ROM 状态寄存器 */
 printf("0x7c000140(CONN_INFRA WFSYS)=0x%08x\n",rr(0xf0140));
 printf("0xd4208 GLO_CFG bits: TX_EN=%u RX_EN=%u\n",rr(0xd4208)&1,(rr(0xd4208)>>2)&1);
 IOServiceClose(C);IOObjectRelease(svc);return 0;
}
