#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static void hexdump(const char*t,uint64_t*a,int n){printf("%s:",t);for(int i=0;i<n;i++)printf(" [%d]=0x%llx",i,(unsigned long long)a[i]);printf("\n");}
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    int nommio=(argc>1&&strcmp(argv[1],"nommio")==0);
    io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
    if(!svc){printf("no RTW89Bridge\n");return 1;}
    io_connect_t c=0; kern_return_t kr=IOServiceOpen(svc,mach_task_self(),0,&c);
    printf("open kr=0x%x conn=%u\n",kr,c); if(kr)return 2;
    uint64_t out[16]; uint32_t oc;
    /* handshake 0x100: try 2 outputs */
    memset(out,0,sizeof out); oc=2;
    kr=IOConnectCallScalarMethod(c,0x100,NULL,0,out,&oc);
    printf("sel0x100 kr=0x%x oc=%u o0=0x%llx o1=0x%llx\n",kr,oc,(unsigned long long)out[0],(unsigned long long)out[1]);
    /* info sel0: 10 outputs */
    memset(out,0,sizeof out); oc=10;
    kr=IOConnectCallScalarMethod(c,0,NULL,0,out,&oc);
    printf("info kr=0x%x oc=%u\n",kr,oc); if(!kr)hexdump("  info",out,(int)oc);
    /* map type0 */
    mach_vm_address_t addr=0; mach_vm_size_t size=0;
    kr=IOConnectMapMemory64(c,0,mach_task_self(),&addr,&size,kIOMapAnywhere);
    printf("map0 kr=0x%x addr=0x%llx size=0x%llx\n",kr,(unsigned long long)addr,(unsigned long long)size);
    /* cfgRead vendor/device */
    uint64_t in[3]={0,4,0},o1[2]={0,0}; uint32_t oc1=1;
    kr=IOConnectCallScalarMethod(c,1,in,2,o1,&oc1);
    printf("cfgRead(0,4) kr=0x%x v=0x%llx vendor=%04x device=%04x\n",kr,(unsigned long long)o1[0],(unsigned)(o1[0]&0xffff),(unsigned)((o1[0]>>16)&0xffff));
    in[0]=0x10;in[1]=4;o1[0]=0;oc1=1;
    kr=IOConnectCallScalarMethod(c,1,in,2,o1,&oc1);
    printf("cfgRead(0x10,4) kr=0x%x BAR0=0x%llx\n",kr,(unsigned long long)o1[0]);
    if(addr&&!nommio){volatile uint32_t*p=(volatile uint32_t*)addr;printf("BAR0[0x00]=0x%08x BAR0[0x100]=0x%08x\n",p[0],p[0x100/4]);}
    /* dmaAlloc */
    uint64_t din[1]={0x1000},dout[3]={0,0,0}; uint32_t doc=3;
    kr=IOConnectCallScalarMethod(c,4,din,1,dout,&doc);
    printf("dmaAlloc kr=0x%x oc=%u idx=0x%llx phys=0x%llx len=0x%llx\n",kr,doc,(unsigned long long)dout[0],(unsigned long long)dout[1],(unsigned long long)dout[2]);
    if(!kr){uint64_t fin[1]={dout[0]},fo[1]={0};uint32_t foc=0;kr=IOConnectCallScalarMethod(c,5,fin,1,fo,&foc);printf("dmaFree kr=0x%x\n",kr);}
    IOServiceClose(c);IOObjectRelease(svc);return 0;
}
