#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>

static io_connect_t C; static volatile uint8_t *BAR;
static uint64_t cfg_read(uint64_t off,uint64_t len){uint64_t in[2]={off,len},o[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,in,2,o,&oc);return o[0];}
static kern_return_t cfg_write(uint64_t off,uint64_t len,uint64_t val){uint64_t in[3]={off,len,val},o[1]={0};uint32_t oc=0;return IOConnectCallScalarMethod(C,2,in,3,o,&oc);}

static uint32_t rr(uint32_t off){ if(!BAR) return 0xDEADBEEF; return *(volatile uint32_t*)(BAR+off); }
static void rmw(uint32_t off,uint32_t val,uint32_t mask){uint32_t o=rr(off);*(volatile uint32_t*)(BAR+off)=(o&~mask)|(val&mask);(void)rr(off);}
static uint32_t l1read(uint32_t reg){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);return rr(0x40000u+off);}

int main(void){
    setvbuf(stdout,NULL,_IONBF,0);
    io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
    if(!svc){printf("no service\n");return 1;}
    if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
    mach_vm_address_t a=0; mach_vm_size_t s=0;
    if(IOConnectMapMemory64(C,0,mach_task_self(),&a,&s,kIOMapAnywhere)){printf("map fail\n");return 3;}
    BAR=(volatile uint8_t*)a;
    printf("BAR mapped at %p size=0x%llx\n",(void*)BAR,(unsigned long long)s);

    printf("== 初始配置空间 ==\n");
    printf("  0x00 vendor/device = 0x%08llx\n",(unsigned long long)cfg_read(0,4));
    printf("  0x04 command/status= 0x%08llx\n",(unsigned long long)cfg_read(4,4));
    printf("  0x08 class/rev     = 0x%08llx\n",(unsigned long long)cfg_read(8,4));
    printf("  0x10 BAR0          = 0x%08llx\n",(unsigned long long)cfg_read(0x10,4));
    printf("  0x14 BAR0 hi       = 0x%08llx\n",(unsigned long long)cfg_read(0x14,4));
    printf("  0x34 cap ptr       = 0x%08llx\n",(unsigned long long)cfg_read(0x34,4));

    // 找 PM / PCIe capability
    uint64_t cap=(cfg_read(0x34,1))&0xfc; int pm=0,pcie=0;
    for(int i=0;i<24 && cap && cap<0x100;i++){
        uint64_t id=cfg_read(cap,1)&0xff, nxt=(cfg_read(cap+1,1))&0xfc;
        if(id==0x01){pm=(int)cap;}
        if(id==0x10){pcie=(int)cap;}
        cap=nxt;
    }
    printf("  PM cap=0x%x  PCIe cap=0x%x\n",pm,pcie);
    if(pm){ uint64_t pmcsr=cfg_read(pm+4,2); printf("  PMCSR=0x%llx (state=%llu)\n",(unsigned long long)pmcsr,(unsigned long long)(pmcsr&3));
        if((pmcsr&3)!=0){ cfg_write(pm+4,2,(pmcsr&~3ull)); usleep(20000); printf("  -> set D0, PMCSR now=0x%llx\n",(unsigned long long)cfg_read(pm+4,2)); } }

    // 打开 memory space (bit1)，保持 bus master 关
    uint64_t cmd=cfg_read(4,4)&0xffff;
    uint64_t newcmd=(cmd|0x2)&~0x4ull;
    if(newcmd!=cmd){ kern_return_t k=cfg_write(4,2,newcmd); printf("  cfgWrite cmd 0x%llx->0x%llx kr=0x%x\n",(unsigned long long)cmd,(unsigned long long)newcmd,k); usleep(20000);}
    printf("  command now=0x%08llx\n",(unsigned long long)cfg_read(4,4));

    printf("== BAR0 寄存器扫描（上电后）==\n");
    uint32_t offs[]={0x0,0x4,0x8,0x10,0x100,0x200,0x300,0x1000,0x2000,0x8000,0x10000,0x20000,0x80000};
    for(unsigned i=0;i<sizeof(offs)/4;i++) printf("  [0x%05x]=0x%08x\n",offs[i],rr(offs[i]));
    printf("== 芯片 ID（L1 remap）==\n");
    uint32_t chipid=l1read(0x70010200),hwrev=l1read(0x70010204);
    printf("  MT_HW_CHIPID(0x70010200)=0x%08x -> chip=0x%04x\n",chipid,chipid&0xffff);
    printf("  MT_HW_REV(0x70010204)  =0x%08x -> rev =0x%02x\n",hwrev,hwrev&0xff);
    IOServiceClose(C);IOObjectRelease(svc);return 0;
}
