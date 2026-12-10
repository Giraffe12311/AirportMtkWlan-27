#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);} 
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);} 
static void rmw(uint32_t o,uint32_t v,uint32_t m){uint32_t x=rr(o);wr(o,(x&~m)|(v&m));}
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
#define TXR 0xd4400
#define N 16
static volatile uint32_t *DESC; static uint64_t DPHYS; static uint8_t*DBUF; static uint64_t BPHYS;
static uint32_t prod=0; static int RAW=0;
static int sendpkt(uint8_t*payload,uint32_t len,uint32_t cid){
  int idx=prod%N;
  uint8_t*va=DBUF+idx*4096; memset(va,0,4096);
  uint32_t tot;
  if(RAW && cid==0xee){ tot=len; memcpy(va,payload,len); }
  else { tot=64+len; uint32_t*w=(uint32_t*)va;
    w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
    *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10));
    va[36]=(uint8_t)cid; va[37]=0xa0; va[38]=3; va[39]=(uint8_t)((prod&0xf)+1);
    memcpy(va+64,payload,len); }
  __sync_synchronize();
  DESC[idx*4+0]=(uint32_t)(BPHYS+idx*4096); DESC[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30); DESC[idx*4+2]=0; DESC[idx*4+3]=0;
  __sync_synchronize();
  prod++; wr(TXR+8,prod&0xffff);
  /* wait didx == prod mod N */
  uint32_t want=prod&(N-1);
  for(int t=0;t<200;t++){ if((rr(TXR+0xc)&(N-1))==want) return 0; usleep(2000);} 
  return -1;
}
int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 if(argc>2 && strcmp(argv[2],"raw")==0) RAW=1;
 const char*fwpath = argc>1?argv[1]:"/Users/macos/Documents/deepseek-harness/default-workspace/AirportMtkWlan-handover/analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin";
 FILE*f=fopen(fwpath,"rb"); if(!f){printf("open fw fail %s\n",fwpath);return 1;} fseek(f,0,SEEK_END); long fl=ftell(f); fseek(f,0,SEEK_SET);
 uint8_t*fw=malloc(fl); if(fread(fw,1,fl,f)!=(size_t)fl){printf("read fw fail\n");return 1;} fclose(f); printf("fw %s len=%ld\n",fwpath,fl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere))return 3; BAR=(volatile uint8_t*)ba;
 uint64_t di,bi; void*dv,*bv;
 if(dmalloc(0x1000,&di,&DPHYS,&dv))return 4; /* desc 16*16=256 */
 if(dmalloc(0x10000,&bi,&BPHYS,&bv))return 4; /* 16*4096 data */
 DESC=(volatile uint32_t*)dv; DBUF=(uint8_t*)bv; memset((void*)DESC,0,0x1000); memset(DBUF,0,0x10000);
 /* init */
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);} 
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);} 
 for(int i=0;i<N;i++){DESC[i*4+1]=0x80000000u;}
 wr(TXR,(uint32_t)DPHYS); wr(TXR+4,N); wr(TXR+8,0); wr(TXR+0xc,0);
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4640,PF(0x340,4)); wr(0xd420c,0xffffffffu); wr(0xd42f0,0);
 uint32_t m=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|m); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0xffffffffu);
 printf("GLO=0x%08x\n",rr(GLO));
 /* 1) TARGET_ADDRESS_LEN_REQ: addr=0x200000 len=fl mode=0 */
 uint8_t req[12]; *(uint32_t*)req=0x200000u; *(uint32_t*)(req+4)=(uint32_t)fl; *(uint32_t*)(req+8)=0;
 int r=sendpkt(req,12,0x01); printf("init_download(addr=0x200000 len=%ld) -> %s DIDX=%u\n",fl,r?"TIMEOUT":"ok",rr(TXR+0xc));
 /* 2) chunks 4032 bytes with cid=0xee */
 long off=0; int chunks=0,to=0;
 while(off<fl){ long n=fl-off; if(n>4032)n=4032; if(sendpkt(fw+off,(uint32_t)n,0xee)){to++;printf("chunk %d timeout at off=%ld\n",chunks,off); if(to>3)break;} off+=n; chunks++;
   if((chunks%8)==0) printf("  sent %d chunks off=%ld didx=%u\n",chunks,off,rr(TXR+0xc)); }
 printf("chunks done=%d timeout=%d\n",chunks,to);
 /* 3) FW_START_REQ cid=0x02 check_crc=0 */
 uint8_t st[4]={0,0,0,0}; r=sendpkt(st,4,0x02); printf("fw_start -> %s\n", r?"TIMEOUT":"ok");
 printf("final HOST_STA=0x%08x GLO=0x%08x\n",rr(0xd4200),rr(GLO));
 rmw(GLO,0,0x5u); buslead(0); dmfree(bi);dmfree(di);
 IOServiceClose(C);IOObjectRelease(svc);return 0;}
