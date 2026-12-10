#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t *BAR;
static uint64_t cfg_read(uint64_t off,uint64_t len){uint64_t i[2]={off,len},o[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i,2,o,&oc);return o[0];}
static kern_return_t cfg_write(uint64_t off,uint64_t len,uint64_t v){uint64_t i[3]={off,len,v},o[1]={0};uint32_t oc=0;return IOConnectCallScalarMethod(C,2,i,3,o,&oc);}
static uint32_t rr(uint32_t off){return *(volatile uint32_t*)(BAR+off);}
static void wr(uint32_t off,uint32_t v){*(volatile uint32_t*)(BAR+off)=v; (void)rr(off);}
static void rmw(uint32_t off,uint32_t v,uint32_t m){uint32_t o=rr(off);wr(off,(o&~m)|(v&m));}
static uint32_t l1rr(uint32_t reg){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);return rr(0x40000u+off);}
static void l1rmw(uint32_t reg,uint32_t v,uint32_t m){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);rmw(0x40000u+off,v,m);}


struct fxmap{uint32_t phys,mapped,size;};
static const struct fxmap FIX[]={
 {0x820d0000,0x30000,0x10000},{0x00400000,0x80000,0x10000},{0x00410000,0x90000,0x10000},
 {0x40000000,0x70000,0x10000},{0x7c000000,0xf0000,0x10000},{0x7c020000,0xd0000,0x10000},
 {0x7c060000,0xe0000,0x10000},{0x80020000,0xb0000,0x10000},{0x81020000,0xc0000,0x10000},
 {0x820c0000,0x08000,0x04000},{0x820c8000,0x0c000,0x02000},{0x820cc000,0x0e000,0x01000},
};
static uint32_t bar_of(uint32_t reg){
    if(reg<0x100000) return reg;
    for(unsigned i=0;i<sizeof(FIX)/sizeof(FIX[0]);i++){ if(reg>=FIX[i].phys && reg-FIX[i].phys<=FIX[i].size) return FIX[i].mapped+(reg-FIX[i].phys);} 
    /* L1 */
    {uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu; rmw(0xfe24c,base,0xffffu); return 0x40000u+off;}
}
static uint32_t rd(uint32_t reg){ return rr(bar_of(reg)); }
static void wrd(uint32_t reg,uint32_t v){ uint32_t o=bar_of(reg); wr(o,v);} 
static void rmwd(uint32_t reg,uint32_t v,uint32_t m){ uint32_t o=bar_of(reg); rmw(o,v,m);} 

int main(void){
    setvbuf(stdout,NULL,_IONBF,0);
    io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
    if(!svc){printf("no service\n");return 1;}
    if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
    mach_vm_address_t a=0;mach_vm_size_t s=0;
    if(IOConnectMapMemory64(C,0,mach_task_self(),&a,&s,kIOMapAnywhere)){printf("map fail\n");return 3;}
    BAR=(volatile uint8_t*)a;
    printf("BAR %p size=0x%llx\n",(void*)BAR,(unsigned long long)s);

    uint32_t chip=l1rr(0x70010200)&0xffff, rev=l1rr(0x70010204)&0xff;
    printf("chip=0x%04x rev=0x%02x\n",chip,rev);

    /* WFSYS reset: 0x7c000140 bit0 clear->set, poll bit4 */
    uint32_t st0=rd(0x7c000140);
    printf("WFSYS before: 0x%08x\n",st0);
    rmwd(0x7c000140,0,1u); usleep(50000);
    rmwd(0x7c000140,1u,1u);
    int ok=0;
    for(int i=0;i<50;i++){ uint32_t v=rd(0x7c000140); if(v&(1u<<4)){ok=1;printf("WFSYS INIT_DONE after %d*100ms reg=0x%08x\n",i*100,v);break;} usleep(100000); }
    if(!ok) printf("WFSYS INIT_DONE timeout, last=0x%08x\n",rd(0x7c000140));

    /* SRAM write/readback: global 0x00400000 -> BAR 0x80000 ; 0x00410000 -> 0x90000 */
    struct { uint32_t g; uint32_t bar; } maps[]={{0x00400000,0x80000},{0x00410000,0x90000}};
    for(int m=0;m<2;m++){
        printf("== SRAM global 0x%08x (BAR 0x%05x) ==\n",maps[m].g,maps[m].bar);
        for(int k=0;k<4;k++){uint32_t off=maps[m].bar+k*0x100;uint32_t pat=0xDEAD0000u+k;
            uint32_t before=rr(off); wr(off,pat); uint32_t after=rr(off);
            printf("  +0x%03x before=0x%08x wrote=0x%08x read=0x%08x %s\n",k*0x100,before,pat,after,(after==pat)?"MATCH":"DIFF");
        }
    }
    printf("chip after reset=0x%04x\n",l1rr(0x70010200)&0xffff);
    IOServiceClose(C);IOObjectRelease(svc);return 0;
}
