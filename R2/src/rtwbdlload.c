/* Proper MT7922 firmware loader per mt76: patch(segments)+ram(regions)+starts */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach.h>
#include <IOKit/IOKitLib.h>


static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);
static uint32_t rr(uint32_t o);
static void wr(uint32_t o,uint32_t v);
static uint32_t rg(uint32_t reg);
static uint32_t rgr(uint32_t reg);
static void mac_init(void);
static int scan_prereq(void);
static int keep_full_power(void);
static int chan_domain_full(void);
static void hal_prescan_seq(void);
static io_connect_t C; static volatile uint8_t*BAR;
static uint32_t rr(uint32_t o){return *(volatile uint32_t*)(BAR+o);}
static void wr(uint32_t o,uint32_t v){*(volatile uint32_t*)(BAR+o)=v;(void)rr(o);}
static void rmw(uint32_t o,uint32_t v,uint32_t m){uint32_t x=rr(o);wr(o,(x&~m)|(v&m));}
static uint32_t l1rr(uint32_t reg){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);return rr(0x40000u+off);}
static void l1wr(uint32_t reg,uint32_t v){uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu;rmw(0xfe24c,base,0xffffu);wr(0x40000u+off,v);}
struct fx{uint32_t p,m,sz;};
static const struct fx FX[]={
 {0x820d0000,0x30000,0x10000},
 {0x820ed000,0x24800,0x00800},
 {0x820e4000,0x21000,0x00400},
 {0x820e7000,0x21e00,0x00200},
 {0x820eb000,0x24200,0x00400},
 {0x820e2000,0x20800,0x00400},
 {0x820e3000,0x20c00,0x00400},
 {0x820e5000,0x21400,0x00800},
 {0x00400000,0x80000,0x10000},
 {0x00410000,0x90000,0x10000},
 {0x40000000,0x70000,0x10000},
 {0x54000000,0x02000,0x01000},
 {0x55000000,0x03000,0x01000},
 {0x58000000,0x06000,0x01000},
 {0x59000000,0x07000,0x01000},
 {0x7c000000,0xf0000,0x10000},
 {0x7c020000,0xd0000,0x10000},
 {0x7c060000,0xe0000,0x10000},
 {0x80020000,0xb0000,0x10000},
 {0x81020000,0xc0000,0x10000},
 {0x820c0000,0x08000,0x04000},
 {0x820c8000,0x0c000,0x02000},
 {0x820cc000,0x0e000,0x01000},
 {0x820cd000,0x0f000,0x01000},
 {0x820ce000,0x21c00,0x00200},
 {0x820cf000,0x22000,0x01000},
 {0x820e0000,0x20000,0x00400},
 {0x820e1000,0x20400,0x00200},
 {0x820e9000,0x23400,0x00200},
 {0x820ea000,0x24000,0x00200},
 {0x820ec000,0x24600,0x00200},
 {0x820f0000,0xa0000,0x00400},
 {0x820f1000,0xa0600,0x00200},
 {0x820f2000,0xa0800,0x00400},
 {0x820f3000,0xa0c00,0x00400},
 {0x820f4000,0xa1000,0x00400},
 {0x820f5000,0xa1400,0x00800},
 {0x820f7000,0xa1e00,0x00200},
 {0x820f9000,0xa3400,0x00200},
 {0x820fa000,0xa4000,0x00200},
 {0x820fb000,0xa4200,0x00400},
 {0x820fc000,0xa4600,0x00200},
 {0x820fd000,0xa4800,0x00800}
};
static uint32_t rg(uint32_t reg){ if(reg<0x100000)return reg; for(unsigned i=0;i<sizeof(FX)/sizeof(FX[0]);i++){ if(reg>=FX[i].p && reg-FX[i].p<=FX[i].sz) return FX[i].m+(reg-FX[i].p);}
  uint32_t off=reg&0xffffu,base=(reg>>16)&0xffffu; rmw(0xfe24c,base,0xffffu); return 0x40000u+off; }
static uint32_t rgr(uint32_t reg){ return rr(rg(reg)); }
#define DMA_MAX_HANDLES 16u
#include "link.h"
#define DMA_BLOCK_SIZE  (128u*1024u)
#define DMA_BLOCKS      4u
#define DMA_SLOT_SIZE   2048u
#define SMALL_DMA_SIZE  (64u*1024u)
#define BIG_BLOCK_MASK  1u
#define SCATTER_SLOTS 16u
#define TXDOFF (SCATTER_SLOTS*4096u)
#define RXOFF (TXDOFF+4096u)
_Static_assert(RXOFF+8*DMA_SLOT_SIZE<=DMA_BLOCK_SIZE,"staging overflow");
_Static_assert(2+3*DMA_BLOCKS<=DMA_MAX_HANDLES,"DMA handle limit");

enum {
  SMALL_D17_OFF=0x0000, SMALL_D16_OFF=0x1000, SMALL_DRX_OFF=0x2000,
  SMALL_DRX2_OFF=0x3000, SMALL_DDATA_OFF=0x5000, SMALL_DTX_OFF=0x6000,
  SMALL_TXWI_OFF=0x7000, SMALL_TXWI_BYTES=256*64
};
_Static_assert(SMALL_TXWI_OFF+SMALL_TXWI_BYTES<=SMALL_DMA_SIZE,"small DMA layout");
_Static_assert(SMALL_DRX2_OFF+256*4*sizeof(uint32_t)<=SMALL_DDATA_OFF,"RX2 descriptor overlap");
_Static_assert(SMALL_DTX_OFF+256*4*sizeof(uint32_t)<=SMALL_TXWI_OFF,"TXWI overlap");

struct dma_block { uint64_t handle,phys; uint8_t*va; };
struct dma_split { struct dma_block block[DMA_BLOCKS]; uint64_t bytes; unsigned present; };
struct dma_allocation {
  uint64_t idx,size; uint32_t token; mach_vm_address_t va; mach_vm_size_t map_size;
  char stage[40];
};

static struct dma_allocation allocations[DMA_MAX_HANDLES];
static unsigned allocated,dma_release_errors;
static int dma_split_range(const struct dma_split*r,uint64_t off,size_t len,uint64_t*phys,uint8_t**va){
  if(!r || !phys || !va || !len || off>UINT64_MAX-(uint64_t)len)return -1;
  uint64_t end=off+(uint64_t)len;
  unsigned block=(unsigned)(off/DMA_BLOCK_SIZE);
  if(block>=DMA_BLOCKS || (end-1)/DMA_BLOCK_SIZE!=block || !(r->present&(1u<<block)))return -1;
  uint64_t local=off%DMA_BLOCK_SIZE;
  if(local+len>DMA_BLOCK_SIZE)return -1;
  const struct dma_block*b=&r->block[block];
  if(!b->va || b->phys>UINT32_MAX || b->phys+local>UINT32_MAX ||
     b->phys+local>UINT32_MAX-(len-1u))return -1;
  *phys=b->phys+local;
  *va=b->va+(size_t)local;
  return 0;
}
static int dma_small_range(uint64_t off,size_t len,uint64_t phys_base,uint8_t*va_base,uint64_t*phys,uint8_t**va){
  if(!va_base || !phys || !va || !len || off>SMALL_DMA_SIZE || len>SMALL_DMA_SIZE-off ||
     phys_base>UINT32_MAX || phys_base+off>UINT32_MAX ||
     phys_base+off>UINT32_MAX-(len-1u))return -1;
  *phys=phys_base+off; *va=va_base+(size_t)off; return 0;
}
static int dma_release_index(uint64_t idx,const char*stage){
  uint64_t in[1]={idx},out[1]={0};uint32_t out_count=0;
  kern_return_t kr=IOConnectCallScalarMethod(C,5,in,1,out,&out_count);
  if(kr){dma_release_errors++;printf("DMA_RELEASE_ERROR stage=%s idx=%llu status=0x%x\n",stage,(unsigned long long)idx,kr);}
  return (int)kr;
}
static void dma_unmap_index(uint32_t token,mach_vm_address_t va,mach_vm_size_t size,const char*stage){
  if(!va)return;
  (void)size;
  kern_return_t kr=IOConnectUnmapMemory64(C,token,mach_task_self(),va);
  if(kr){dma_release_errors++;printf("DMA_UNMAP_ERROR stage=%s token=0x%x status=0x%x\n",stage,token,kr);}
}
static int dmalloc(uint64_t sz,const char*stage,uint64_t*idx,uint64_t*phys,void**va){
  if(!stage || !idx || !phys || !va || !sz || sz>DMA_BLOCK_SIZE){
    printf("DMA_ALLOC_ERROR stage=%s reason=invalid-request size=0x%llx\n",stage?stage:"?",(unsigned long long)sz);
    return -1;
  }
  if(allocated>=DMA_MAX_HANDLES){
    printf("DMA_ALLOC_ERROR stage=%s reason=handle-limit size=0x%llx\n",stage,(unsigned long long)sz);
    return -1;
  }
  printf("DMA_ALLOC_BEGIN stage=%s size=0x%llx\n",stage,(unsigned long long)sz);
  uint64_t in[1]={sz},out[3]={0};kern_return_t k=1;
  for(int t=0;t<60;t++){
    uint32_t out_count=3;out[0]=out[1]=out[2]=0;
    k=IOConnectCallScalarMethod(C,4,in,1,out,&out_count);if(!k)break;usleep(3000);
  }
  if(k){printf("DMA_ALLOC_ERROR stage=%s op=allocate size=0x%llx status=0x%x\n",stage,(unsigned long long)sz,k);return (int)k;}
  uint64_t index=out[0];
  uint32_t token=(uint32_t)(0x1000+index);
  mach_vm_address_t address=0;mach_vm_size_t mapped=0;
  k=IOConnectMapMemory64(C,token,mach_task_self(),&address,&mapped,kIOMapAnywhere);
  if(k){
    printf("DMA_ALLOC_ERROR stage=%s op=map index=%llu status=0x%x\n",stage,(unsigned long long)index,k);
    dma_release_index(index,"rollback-map");return (int)k;
  }
  if(!address || mapped<sz){
    printf("DMA_ALLOC_ERROR stage=%s op=map-size index=%llu mapped=0x%llx want=0x%llx\n",
           stage,(unsigned long long)index,(unsigned long long)mapped,(unsigned long long)sz);
    dma_unmap_index(token,address,mapped,"rollback-map-size");dma_release_index(index,"rollback-map-size");
    return -1;
  }
  if(out[1]>UINT32_MAX || out[1]>UINT32_MAX-(sz-1u)){
    printf("DMA_ALLOC_ERROR stage=%s op=address-bounds index=%llu phys=0x%llx size=0x%llx\n",
           stage,(unsigned long long)index,(unsigned long long)out[1],(unsigned long long)sz);
    dma_unmap_index(token,address,mapped,"rollback-address");dma_release_index(index,"rollback-address");
    return -1;
  }
  struct dma_allocation*a=&allocations[allocated++];
  a->idx=index;a->size=sz;a->token=token;a->va=address;a->map_size=mapped;
  snprintf(a->stage,sizeof a->stage,"%s",stage);
  *idx=index;*phys=out[1];*va=(void*)address;
  printf("DMA_ALLOC_OK stage=%s idx=%llu phys=0x%llx size=0x%llx\n",
         stage,(unsigned long long)index,(unsigned long long)out[1],(unsigned long long)sz);
  return 0;
}
static int dma_alloc_split(struct dma_split*r,const char*name,unsigned mask){
  if(!r || !name)return -1;
  memset(r,0,sizeof *r);r->bytes=(uint64_t)DMA_BLOCKS*DMA_BLOCK_SIZE;
  for(unsigned i=0;i<DMA_BLOCKS;i++)if(mask&(1u<<i)){
    char stage[40];snprintf(stage,sizeof stage,"%s[%u]",name,i);
    struct dma_block*b=&r->block[i];void*va=NULL;
    if(dmalloc(DMA_BLOCK_SIZE,stage,&b->handle,&b->phys,&va))return -1;
    b->va=(uint8_t*)va;r->present|=1u<<i;
  }
  return 0;
}
static int dma_zero_split(struct dma_split*r){
  for(unsigned i=0;i<DMA_BLOCKS;i++)if(r->present&(1u<<i)){
    if(!r->block[i].va)return -1;
    memset(r->block[i].va,0,DMA_BLOCK_SIZE);
  }
  return 0;
}
static int dma_fill_rx_descriptors(volatile uint32_t*desc,const struct dma_split*data,unsigned count){
  if(!desc || count>256)return -1;
  for(unsigned i=0;i<count;i++){
    uint64_t phys=0;uint8_t*va=NULL;
    if(dma_split_range(data,(uint64_t)i*DMA_SLOT_SIZE,DMA_SLOT_SIZE,&phys,&va))return -1;
    (void)va;
    desc[i*4+0]=(uint32_t)phys;
    desc[i*4+1]=((DMA_SLOT_SIZE&0x3fff)<<16)|(1u<<30);
    desc[i*4+2]=0;desc[i*4+3]=0;
  }
  __sync_synchronize();return 0;
}
static int dma_release_all(void){
  unsigned count=allocated;
  while(allocated){
    struct dma_allocation*a=&allocations[allocated-1];
    dma_unmap_index(a->token,a->va,a->map_size,a->stage);
    dma_release_index(a->idx,a->stage);
    allocated--;
  }
  printf("DMA_CLEANUP handles=%u release_errors=%u\n",count,dma_release_errors);
  return (int)dma_release_errors;
}
static void buslead(uint64_t on){uint64_t in[1]={on},o[1]={0};uint32_t oc=0;IOConnectCallScalarMethod(C,3,in,1,o,&oc);}
#define GLO 0xd4208
#define PF(b,d) (((uint32_t)(b)<<16)|(uint32_t)(d))
#define R17 0xd4410
#define R16 0xd4400
#define RXR 0xd4500
#define WA_CPU_OFF 0x0u   /* 试探：CPU 偏移可能为 0 */
static volatile uint32_t *D17,*D16,*DRX,*DRX2,*DDATA,*DTX; static uint8_t*TXWIV; static uint64_t PTX,PTXWI; static uint32_t txprod=0;
static char g_target[33];
static struct dma_split g_wa,g_rxdata,g_txpayload,g_big;
static uint8_t*SMALLV; static uint64_t SMALLP; static uint64_t P17,P16,PRX,P2;
static uint32_t p17=0,p16=0; static int g_wa_n=256; static uint32_t cons16=0,last16=0;
static uint32_t rd_be(const uint8_t*p){return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];}
static uint32_t rd_le(const uint8_t*p){return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
#include "mtk_review.h"
#include "wpa2.h"
static uint8_t MYMAC[6];
static void online_receive(const uint8_t *,size_t);
static void online_status(const uint8_t *);
static void tx_free_notification(const uint8_t *,size_t);
static struct network selected;
static uint8_t pinned_address[6];
static const uint8_t *pinned_bssid;
static int requested_band=-1;
static unsigned requested_channel;
static uint8_t previous_address[6];
static int retry_selection;
static uint8_t preferred_address[6];
static int prefer_known;
static struct network nearby[128];
static size_t nearby_count;
static int listing;
static unsigned scan_frames, target_frames;
static unsigned cursor[3], expected_fc;
static int firmware_ready;
static int reply, scanning, listening, seen, event_trace, io_error;
unsigned mtk_dbg_kind[32];
static uint16_t association_id;
static int disconnected;
static int lease_active;
static struct wpa2_state g_wpa2;
static int g_wpa2_mode;
static uint8_t g_rsn_group=4;
static char g_psk[128];
static uint8_t eapol_tx[256];
static size_t eapol_tx_len;
#include "lease.h"
static struct transaction lease;
static struct lease_renew renew;
static void consume(const uint8_t *b,size_t n,struct pending *q) {
    if(n<4 || le16r(b)>n || le16r(b)<4) return;
    n=le16r(b);
    unsigned kind=le32r(b)>>27;
    { extern unsigned mtk_dbg_kind[32]; mtk_dbg_kind[kind&31]++; }
    if(kind==6){
        tx_free_notification(b,n);
        return;
    }
    if(kind==0){
        for(size_t i=0;i<status_count(b,n);i++){
            uint32_t v=status_word(b,i);
            online_status(b+8+32*i);
            if(b[8+32*i+15]>=128)continue;
            printf("[发送状态] 状态=%08x 速率=%x 确认超时=%u 队列超时=%u 请求发送超时=%u\n",
                   v,v&0x3fff,(v>>16)&1,(v>>18)&1,(v>>17)&1);
        }
        return;
    }
    if(kind==7 && (q || !(b[2]&1))){
        if(q && !q->result && n>=36){
            q->result=command_result(b,n,q,MYMAC);
            if(event_trace && b[28]!=0xf0)
                printf("[回执] 事件=%02x 扩展=%02x 序号=%u 长度=%zu 标识=%02x 状态=%08x 匹配=%d\n",
                    b[28],b[32],b[29],n,n>36?b[36]:0,n>=44?le32r(b+40):0,q->result);
            if(!q->result)
                printf("   [回执未匹配] b2=%02x b28=%02x b29=%u b32=%02x want_seq=%u want_id=%02x\n",
                    b[2],b[28],b[29],b[32],q->seq,q->id);
        }
        return;
    }
    if(kind!=2 && kind!=8 && kind!=7) return;
    size_t off=frame_offset(b,n);
    if(!off) return;
    const uint8_t *f=b+off;
    size_t len=n-off;
    if(lease_active && lease_disconnect_frame(&selected,MYMAC,f,len)){
        disconnected=1;
        printf("[DHCP事件] 收到目标 AP 发给本机的断开管理帧\n");
    }
    if(kind==2){
        if(g_wpa2.stage!=WPA2_OFF){
            if((f[0]==0x08 || f[0]==0x88) && !(f[1]&0x40)){
                size_t rlen=0;
                int ev=wpa2_on_eapol(&g_wpa2,f,len,eapol_tx,sizeof eapol_tx,&rlen);
                if(ev>0 && rlen){
                    eapol_tx_len=rlen;
                    printf("MTK_WPA2 event=%d m1=%u m3=%u g1=%u gtk=%u\n",
                           ev,g_wpa2.m1_count,g_wpa2.m3_count,g_wpa2.g1_count,g_wpa2.have_gtk);
                }
            }else if(g_wpa2.stage==WPA2_READY && (f[0]==0x08 || f[0]==0x88) && (f[1]&0x40) &&
                     len>=41 && !memcmp(f+10,selected.addr,6)){
                int ucast=!memcmp(f+4,MYMAC,6);
                int bcast=(f[4]&1)!=0;
                const uint8_t *key=ucast?g_wpa2.tk:(bcast && g_wpa2.have_gtk?g_wpa2.gtk:NULL);
                if(key){
                    uint8_t plain[2048];
                    uint64_t pn=0; uint8_t kid=0;
                    size_t plen=wpa2_ccmp_decrypt(key,f,len,&pn,&kid,plain,sizeof plain);
                    if(!plen){
                        g_wpa2.decrypt_err++;
                    }else if(ucast && pn<=g_wpa2.rx_pn_ucast){
                        g_wpa2.replay_drop++;
                    }else if(!ucast && (kid!=g_wpa2.gtk_id || pn<=g_wpa2.rx_pn_bcast)){
                        g_wpa2.replay_drop++;
                    }else{
                        if(ucast)g_wpa2.rx_pn_ucast=pn; else g_wpa2.rx_pn_bcast=pn;
                        g_wpa2.decrypt_ok++;
                        size_t rlen=0;
                        int ev=wpa2_on_eapol(&g_wpa2,plain,plen,eapol_tx,sizeof eapol_tx,&rlen);
                        if(ev>0 && rlen){
                            eapol_tx_len=rlen;
                            printf("MTK_WPA2 event=%d m1=%u m3=%u g1=%u gtk=%u\n",
                                   ev,g_wpa2.m1_count,g_wpa2.m3_count,g_wpa2.g1_count,g_wpa2.have_gtk);
                        }else{
                            accept_reply(&lease,plain,plen);
                            accept_renew_reply(&renew,&lease,plain,plen);
                            online_receive(plain,plen);
                        }
                    }
                }
            }
        }else{
            accept_reply(&lease,f,len);
            accept_renew_reply(&renew,&lease,f,len);
            online_receive(f,len);
        }
    }
    if(scanning){
        if(listing){
            if(add_network_rcpi(nearby,&nearby_count,128,f,len,rx_rcpi(b,n))){
                const struct network *item=&nearby[nearby_count-1];
                printf("MTK_NETWORK %u %u ",item->channel,item->protected_network);
                for(unsigned pos=0;pos<item->len;pos++)printf("%02x",item->name[pos]);
                if(item->rcpi)printf(" %d",rcpi_to_dbm(item->rcpi));
                puts("");
                fflush(stdout);
            }
            return;
        }
        if(len>=36 && (f[0]==0x80 || f[0]==0x50)){
            scan_frames++;
            for(size_t pos=36;pos+2<=len;){
                size_t size=f[pos+1];
                if(size>len-pos-2)break;
                if(!f[pos] && size==strlen(g_target) && !memcmp(f+pos+2,g_target,size)){
                    target_frames++;
                    break;
                }
                pos+=2+size;
            }
        }
        if(!matches_bssid(pinned_bssid,f,len))return;
        struct network candidate={0};
        struct network *destination=&candidate;
        if(kind==7 && off==56) scan_packet(destination,b,n,g_target);
        else choose_network(destination,f,len,g_target);
        if(!candidate.valid || (requested_channel && candidate.channel!=requested_channel) ||
           (requested_band>=0 && radio_band(candidate.channel)!=requested_band))return;
        uint8_t cand_grp=4;
        if(g_wpa2_mode){
            if(!candidate.protected_network || !wpa2_parse_rsn(f,len,&cand_grp))return;
            candidate.protected_network=0; /* validated WPA2-PSK CCMP */
        }
        candidate.rcpi=rx_rcpi(b,n);
        if(!prefer_known && !retry_selection && (!selected.valid ||
           (selected.protected_network && !candidate.protected_network))){selected=candidate;g_rsn_group=cand_grp;}
        if(prefer_known && prefer_known_ap(&selected,&candidate,preferred_address)){
            g_rsn_group=cand_grp;
            printf("MTK_PREFERRED matched=%d\n",!memcmp(selected.addr,preferred_address,6));
        }
        if(retry_selection && prefer_retry_candidate(&selected,&candidate,previous_address)){
            g_rsn_group=cand_grp;
            printf("MTK_RETRY_AP previous=%d\n",!memcmp(selected.addr,previous_address,6));
        }
        if(!pinned_bssid && prefer_signal(&selected,&candidate,prefer_known?preferred_address:NULL,
                                          retry_selection?previous_address:NULL))
            g_rsn_group=cand_grp;
        return;
    }
    if(listening && same_ap(&selected,f,len,g_target)) seen=1;
    if(expected_fc && !reply){
        reply=management_result(f,len,&selected,MYMAC,expected_fc);
        if(reply==1 && expected_fc==0x10){
            association_id=(uint16_t)(le16r(f+28)&0x3fff);
            if(!association_id || association_id>2007) reply=-65536;
        }
    }
}
/* 环零、四、二各自只有一个消费位置。只归还已完成的槽，不追着硬件写指针跳转。 */
static unsigned pump(struct pending *q){
    unsigned total=0;
    for(unsigned k=0;k<3;k++){
        unsigned base=k==0?RXR:k==1?0xd4540:0xd4520;
        unsigned count=k==0?8:k==1?(unsigned)g_wa_n:256;
        volatile uint32_t *d=k==0?DRX:k==1?DRX2:DDATA;
        const struct dma_split *region=k==0?&g_big:k==1?&g_wa:&g_rxdata;
        unsigned end=rr(base+12);
        if(cursor[k]>=count || end>=count){ io_error=1; return total; }
        int full=(cursor[k]==end && (d[4*cursor[k]+1]>>31));
        for(unsigned left=count;left && (full || cursor[k]!=end);--left){
            full=0;
            unsigned idx=cursor[k];
            volatile uint32_t *s=d+4*idx;
            uint32_t ctl=s[1];
            if(!(ctl>>31)){
                /* 仅在旧槽为空、尾端回退且零号槽确实完成时恢复复位后的队列。 */
                if(end<idx && end && (d[1]>>31)){   /* 三个环都允许复位恢复（原来只覆盖 WA 环）*/
                    printf("[接收环] 索引复位 %u -> 0，硬件位置=%u\n",idx,end);
                    cursor[k]=0;
                    continue;
                }
                break;
            }
            __sync_synchronize();
            size_t len=(ctl>>16)&0x3fff;
            uint64_t phys=0;uint8_t*data=NULL;
            uint64_t off=(k==0?RXOFF:0)+(uint64_t)idx*DMA_SLOT_SIZE;
            if(len>DMA_SLOT_SIZE || dma_split_range(region,off,DMA_SLOT_SIZE,&phys,&data)){
                io_error=1;return total;
            }
            consume(data,len,q);
            s[0]=(uint32_t)phys;
            s[2]=s[3]=0;
            __sync_synchronize();
            s[1]=(2048u<<16)|(1u<<30);
            __sync_synchronize();
            wr(base+8,idx);
            cursor[k]=next_slot(idx,count);
            total++;
        }
    }
    return total;
}
static int wait_command(const char *tag,enum command_kind kind,unsigned seq,unsigned id,int ms){
    struct pending q={kind,seq,id,0};
    for(int t=0;t<ms && !io_error;t++){
        pump(&q);
        if(q.result) return q.result==1?0:-3;
        usleep(1000);
    }
    printf("[%s] 无匹配回执 序号=%u 标识=%02x\n",tag,seq,id);
    return -1;
}
static int stop_requested(int tick);
/* 重新武装 RX 数据环(0xd4520)：绝不在 DMA 运行期间整环覆写描述符或硬写 CIDX=255，
 * 改为逐槽排空已完成描述符并按顺序归还硬件，保持 CIDX 与 DIDX 同步。*/
static void rx_refill_data(void){
    unsigned drained=0;
    for(unsigned pass=0;pass<4 && !io_error;pass++){
        unsigned n=pump(NULL);
        drained+=n;
        if(!n)break;
    }
    printf("  [refill] DIDX=%u cursor=%u drained=%u (安全排空)\n",
           rr(0xd4520+12),cursor[2],drained);
}
static void pump_sleep(int ms){
    for(int t=0;t<ms && !io_error && !stop_requested(t);t++){
        pump(NULL);
        usleep(1000);
    }
}

static int SCAT17=0, SCAT16T=0;
static int scatter17(const uint8_t*data,long len,const char*tag){
  long off=0; uint32_t total=0; const int MAXSLOT=8;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=NULL;uint64_t slotphys=0;
      if(dma_split_range(&g_big,(uint64_t)slot*4096,4096,&slotphys,&va)){printf("  [%s] scatter17 layout fail slot=%u\n",tag,slot);return -3;}
      memset(va,0,4096);
      uint32_t tot=64+(uint32_t)n; uint32_t*w=(uint32_t*)va; w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
      *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10)); va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17%15)+1);
      memcpy(va+64,data+off,n); __sync_synchronize();
      uint32_t di=(p17+slot)%256; D17[di*4]=(uint32_t)slotphys; D17[di*4+1]=((tot&0x3fff)<<16)|(1u<<30); D17[di*4+2]=0; D17[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p17+=slot; total+=slot; wr(R17+8,p17&255);
    int ok=0; for(int t=0;t<8000;t++){ uint32_t d=rr(R17+0xc); if(d==p17 || ((d&255)==(p17&255))){ok=1;break;} usleep(1000);}
    if(!ok){printf("  [%s] scatter17 TIMEOUT didx=%u\n",tag,rr(R17+0xc));return -1;} }
  printf("  [%s] scatter17 %u chunks ok\n",tag,total); return 0;
}
static int scatter16txd(const uint8_t*data,long len,const char*tag){
  long off=0; uint32_t total=0; const int MAXSLOT=1;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=NULL;uint64_t slotphys=0;
      if(dma_split_range(&g_big,(uint64_t)slot*4096,4096,&slotphys,&va)){printf("  [%s] scatter16txd layout fail slot=%u\n",tag,slot);return -3;}
      memset(va,0,4096);
      uint32_t tot=64+(uint32_t)n; uint32_t*w=(uint32_t*)va; w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
      *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10)); va[36]=0xee;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p16&0xf)+1);
      memcpy(va+64,data+off,n); __sync_synchronize();
      uint32_t di=(p16+slot)%128; D16[di*4]=(uint32_t)slotphys; D16[di*4+1]=((tot&0x3fff)<<16)|(1u<<30); D16[di*4+2]=0; D16[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p16+=slot; total+=slot; wr(R16+8,p16&127);
    int ok=0; for(int t=0;t<12000;t++){ uint32_t d=rr(R16+0xc)&127; uint32_t delta=(d-last16)&127; cons16+=delta; last16=d; if(cons16>=p16){ok=1;break;} usleep(1000);}
    if(!ok){printf("  [%s] scatter16txd TIMEOUT didx=%u cons=%u p16=%u\n",tag,rr(R16+0xc),cons16,p16);return -1;} }
  printf("  [%s] scatter16txd %u chunks ok\n",tag,total); return 0;
}
static int scatter(const uint8_t*data,long len,const char*tag){
  if(SCAT17) return scatter17(data,len,tag);
  if(SCAT16T) return scatter16txd(data,len,tag);
  long off=0; uint32_t total=0; const int MAXSLOT=SCATTER_SLOTS;
  while(off<len){ uint32_t slot=0;
    while(slot<MAXSLOT && off<len){ long n=len-off; if(n>4032)n=4032; uint8_t*va=NULL;uint64_t slotphys=0;
      if(dma_split_range(&g_big,(uint64_t)slot*4096,4096,&slotphys,&va)){printf("  [%s] scatter layout fail slot=%u\n",tag,slot);return -3;}
      memcpy(va,data+off,n); __sync_synchronize();
      uint32_t di=(p16+slot)%128; D16[di*4]=(uint32_t)slotphys; D16[di*4+1]=(((uint32_t)n&0x3fff)<<16)|(1u<<30); D16[di*4+2]=0; D16[di*4+3]=0; __sync_synchronize();
      slot++; off+=n; }
    p16+=slot; total+=slot; wr(R16+8,p16&127);
    int ok=0; for(int t=0;t<12000;t++){ uint32_t d=rr(R16+0xc)&127; uint32_t delta=(d-last16)&127; cons16+=delta; last16=d; if(cons16>=p16){ok=1;break;} usleep(1000);}
    if(!ok){printf("  [%s] scatter TIMEOUT didx=%u cons=%u p16=%u\n",tag,rr(R16+0xc),cons16,p16);return -1;} }
  printf("  [%s] scatter %u chunks ok\n",tag,total); return 0;
}
static uint32_t gen_mode(uint8_t fs,int is_wa){ uint32_t m=0; if(fs&1)m|=1u|8u; m|=(uint32_t)((fs>>1)&3)<<1; m|=0x80000000u; if(is_wa)m|=0x10u; return m; }
static int mcu(uint32_t cid,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=NULL;uint64_t cmdphys=0;
  if(len>4096-64 || dma_split_range(&g_big,TXDOFF,4096,&cmdphys,&va)){printf("  [%s] command layout fail len=%u\n",tag,len);return -3;}
  memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=0; w[1]=0;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=(uint16_t)((1u<<15)|(0x20u<<10));
  va[36]=(uint8_t)cid;va[37]=0xa0;va[38]=3;va[39]=(uint8_t)((p17%15)+1); if(len) memcpy(va+64,payload,len); __sync_synchronize();
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)cmdphys;D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){ if((rr(R17+12)&255)==(p17&255)) break; if(t==999) return -2; usleep(1000); }
  return wait_command(tag,BOOT_CMD,va[39],cid,800);
}
/* proper connac2 uni_txd (48B): len@32(u16), cid@34(u16), pkt@37, frag@38, seq@39, cksum@40, s2d@42, option@43 */
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=NULL;uint64_t cmdphys=0;
  if(len>4096-48 || dma_split_range(&g_big,TXDOFF,4096,&cmdphys,&va)){printf("  [%s] uni command layout fail len=%u\n",tag,len);return -3;}
  memset(va,0,4096);
  uint32_t tot=48+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  *(uint16_t*)(va+32)=(uint16_t)(tot-32);
  *(uint16_t*)(va+34)=(uint16_t)(cid&0xffff);
  va[36]=0; va[37]=0xa0; va[38]=0; va[39]=(uint8_t)((p17%15)+1);
  *(uint16_t*)(va+40)=0; va[42]=0; va[43]=(uint8_t)(option&0xff);
  memcpy(va+48,payload,len); __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYUNITXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)cmdphys;D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  { int took=-1;
    for(int t=0;t<1000;t++){ if((rr(R17+0xc)&255)==(p17&255)){ took=t; break; } usleep(1000); }
    printf("  [uni-txd] %s prod=%u didx=%u fetched=%s(%dms) base=0x%08x cnt=%u\n",
           tag, p17, rr(R17+0xc), (took>=0)?"YES":"NO", took, rr(R17), rr(R17+4));
    if(took<0) return -2; }
  return wait_command(tag,UNI_CMD,va[39],cid&255,3000);
}

/* HAL mt7921_mcu_set_channel_domain: hdr(12B) + n_2ch + n_5ch 条 {u16 hw_value,u16 pad,u32 flags} */
struct cdom_hdr2 { uint8_t alpha2[4]; uint8_t bw_2g,bw_5g,bw_6g,pad,n_2ch,n_5ch,n_6ch,pad2; };
static int chan_domain_full(void){
  struct cdom_hdr2 h; memset(&h,0,sizeof h);
  h.alpha2[0]='0'; h.alpha2[1]='0'; h.alpha2[2]=0; h.alpha2[3]=0;
  h.bw_2g=0; h.bw_5g=3; h.bw_6g=0; h.pad=0;
  uint8_t buf[12+64*8]; memset(buf,0,sizeof buf);
  memcpy(buf,&h,12);
  int n2=CHANNELS_2G,n5=CHANNEL_COUNT-CHANNELS_2G;
  for(unsigned i=0;i<CHANNEL_COUNT;i++)buf[12+i*8]=radio_channels[i];
  struct cdom_hdr2 *hh=(struct cdom_hdr2*)buf;
  hh->n_2ch=(uint8_t)n2; hh->n_5ch=(uint8_t)n5; hh->n_6ch=0;
  uint32_t len=12+(uint32_t)(n2+n5)*8;
  printf("== SET_CHAN_DOMAIN full n_2ch=%d n_5ch=%d len=%u ==\n",n2,n5,len);
  int rc=mcu_ce(0x0004000fu,buf,len,"chan_domain_full");
  printf("  chan_domain_full rc=%d\n",rc);
  return rc;
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);

/* HAL preinit prerequisites before scanning */
#pragma pack(push,1)
struct ee_req { uint8_t buffer_mode, format, pad[2]; };
struct cdom_hdr { uint8_t alpha2[4]; uint8_t bw_2g,bw_5g,bw_6g,pad,n_2ch,n_5ch,n_6ch,pad2; };
#pragma pack(pop)
static int scan_prereq(void){
  struct ee_req e; memset(&e,0,sizeof e); e.buffer_mode=0; e.format=1;
  printf("== EFUSE_BUFFER_MODE(EXT 0x21ed) ==\n");
  int rc=mcu_ce(0x000021edu,&e,sizeof e,"efuse_mode");
  printf("  efuse_mode rc=%d\n",rc);
  return rc?rc:chan_domain_full();
}
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag);
static int keep_full_power(void);
static int scan_prereq(void);
static int keep_full_power(void);
static int chan_domain_full(void);
static void hal_prescan_seq(void);
static void mac_init(void);
static int mcu_uni2(uint32_t cid,uint32_t option,const void*payload,uint32_t len,const char*tag);

/* ---- minimal UNI hw scan (mt76_connac_hw_scan_req, version 0) ---- */
#pragma pack(push,1)
struct sc_ssid { uint32_t ssid_len; uint8_t ssid[32]; };
struct sc_ch   { uint8_t band; uint8_t ch; };
struct sc_req {
  uint8_t seq_num, bss_idx, scan_type, ssid_type, ssids_num, probe_req_num, scan_func, version;
  struct sc_ssid ssids[4];
  uint16_t probe_delay_time, channel_dwell_time, timeout_value;
  uint8_t channel_type, channels_num;
  struct sc_ch channels[32];
  uint16_t ies_len;
  uint8_t ies[600];
  uint8_t ext_channels_num, ext_ssids_num;
  uint16_t channel_min_dwell_time;
  struct sc_ch ext_channels[32];
  struct sc_ssid ext_ssids[6];
  uint8_t bssid[6], random_mac[6], pad[63], ssid_type_ext;
};
#pragma pack(pop)
/* ==== HAL 扫描前序列（从 hal-log-nogate.txt 逐条还原）==== */
#pragma pack(push,1)
struct dev_info_req { uint8_t omac_idx, band_idx; uint16_t pad;
  uint16_t tag, len; uint8_t active, pad2; uint8_t omac[6]; };
struct bss_basic { uint16_t tag,len; uint8_t active,omac_idx,hw_bss_idx,band_idx;
  uint32_t conn_type; uint8_t conn_state,wmm_idx; uint8_t bssid[6];
  uint16_t bmc_tx_wlan_idx,bcn_interval; uint8_t dtim_period,phymode;
  uint16_t sta_idx,nonht_basic_phy; uint8_t phymode_ext,pad1; };
struct bss_info_req { uint8_t bss_idx; uint8_t pad[3]; struct bss_basic basic; };
struct edca_e { uint16_t cw_min,cw_max,txop,aifs; uint8_t guardtime,acm; };
struct tx_req { struct edca_e edca[4]; uint8_t bss_idx,qos,wmm_idx,pad; };
struct sniffer_req { uint8_t band_idx; uint8_t pad[3]; uint16_t tag,len; uint8_t enable; uint8_t pad2[3]; };
#pragma pack(pop)
static void hal_prescan_seq(void){
  printf("== HAL pre-scan sequence ==\n");
  struct dev_info_req d; memset(&d,0,sizeof d);
  d.tag=0; d.len=12; d.active=1; memcpy(d.omac,MYMAC,6);
  printf(" DEV_INFO_UPDATE(0x20001) sizeof=%zu\n",sizeof d);
  printf("  rc=%d\n", mcu_uni2(0x00020001u,7,&d,sizeof d,"dev_info"));
  struct bss_info_req b; memset(&b,0,sizeof b);
  b.basic.tag=0; b.basic.len=32; b.basic.active=1;
  b.basic.conn_type=0x00010001u; b.basic.conn_state=1;
  b.basic.bmc_tx_wlan_idx=19; b.basic.sta_idx=19; /* MWX_WTBL_RESERVED */
  printf(" BSS_INFO_UPDATE(0x20002) sizeof=%zu\n",sizeof b);
  printf("  rc=%d\n", mcu_uni2(0x00020002u,7,&b,sizeof b,"bss_info"));
  struct tx_req t; memset(&t,0,sizeof t);
  { static const int to_aci[4]={1,0,2,3};
    for(int ac=0;ac<4;ac++){ struct edca_e*e=&t.edca[to_aci[ac]];
      e->aifs=2; e->txop=0; e->cw_min=5; e->cw_max=10; } }
  printf(" SET_EDCA_PARMS(0x4001d) sizeof=%zu\n",sizeof t);
  printf("  rc=%d\n", mcu_ce(0x0004001du,&t,sizeof t,"edca"));
  struct sniffer_req sn; memset(&sn,0,sizeof sn);
  sn.tag=0; sn.len=8; sn.enable=0;
  printf(" SNIFFER(0x20024) sizeof=%zu\n",sizeof sn);
  printf("  rc=%d\n", mcu_uni2(0x00020024u,7,&sn,sizeof sn,"sniffer"));
}

/* HAL mt7921_mcu_set_mac_enable(sc, 0, 1): MCU_EXT_CMD_MAC_INIT_CTRL(0x000046ed) */
static void mac_enable(void){
  uint8_t req[4]={1,0,0,0}; /* enable=1, band=0 */
  int rc=mcu_ce(0x000046edu,req,sizeof req,"mac_enable");
  printf("  mac_enable(0x46ed) rc=%d\n",rc);
}

/* HAL mt7921_mcu_set_rate_txpower(): MCU_CE_CMD_SET_RATE_TX_POWER(0x0004005d) */
static int set_rate_txpower(void){
  uint8_t buf[44+8*162];
  for(unsigned idx=0;idx<CHANNEL_COUNT;){
    int band=radio_band(radio_channels[idx]);
    unsigned end=band?CHANNEL_COUNT:CHANNELS_2G;
    unsigned n=end-idx>8?8:end-idx;
    memset(buf,0,sizeof buf);
    buf[4]=(uint8_t)n;
    buf[5]=(uint8_t)(band+1);
    buf[6]=(idx+n==CHANNEL_COUNT);
    buf[8]=buf[9]='0';
    for(unsigned j=0;j<n;j++){
      uint8_t *sku=buf+44+j*162;
      sku[0]=radio_channels[idx+j];
      memset(sku+1,band?0x20:0x28,161);
    }
    int rc=mcu_ce(0x0004005du,buf,44+n*162,band?"txpower_5g":"txpower_2g");
    printf("MTK_POWER band=%d count=%u last=%u rc=%d\n",band,n,buf[6],rc);
    if(rc)return rc;
    idx+=n;
  }
  return 0;
}
/* ================= TX 通路（管理帧 auth） ================= */
#define TXRING 0xd4300u
struct txwi_t { uint32_t w[8]; uint16_t msdu_id[4]; struct { uint32_t b0; uint16_t len0, len1; uint32_t b1; } ptr[2]; };
enum { TX_SLOTS=256, TX_PAYLOAD_SIZE=2048, TX_HEADER_SIZE=64, TX_IP_HEADER_OFFSET=32 };
_Static_assert(sizeof(struct txwi_t)==TX_HEADER_SIZE,"TXWI size");
static void tx_kick(uint32_t cidx){ wr(TXRING+8, cidx & 255); }
static uint32_t g_wcid=0, g_rate=0, g_data_rate=0x4a, g_qidx=3, g_txstatus=0;
static int set_data_rate(const char *value){
  static const struct { const char *mbps; uint32_t code; } rates[]={
    {"1",0x00},{"2",0x01},{"5.5",0x02},{"11",0x03},
    {"6",0x4b},{"9",0x4f},{"12",0x4a},{"18",0x4e},
    {"24",0x49},{"36",0x4d},{"48",0x48},{"54",0x4c}};
  if(!value)return 0;
  for(size_t i=0;i<sizeof rates/sizeof rates[0];i++)
    if(!strcmp(value,rates[i].mbps)){ g_data_rate=rates[i].code; return 0; }
  printf("MTK_DATA_RATE 只接受 1 2 5.5 11 6 9 12 18 24 36 48 54\n");
  return -1;
}
static int tx_is_adaptive_ipv4(const uint8_t *frame,uint32_t flen,const char *tag){
  return tag && !strcmp(tag,"ipv4") && flen>=TX_IP_HEADER_OFFSET+20 &&
         (frame[0]&0x0c)==0x08 && !(frame[4]&1) && !(frame[16]&1) &&
         !memcmp(frame+24,"\xaa\xaa\x03\x00\x00\x00",6) &&
         ((frame[30]<<8)|frame[31])==0x800 && (frame[TX_IP_HEADER_OFFSET]>>4)==4;
}
static uint32_t tx_frame_rate(const uint8_t *frame,int adaptive_ipv4){
  if((frame[0]&0x0c)!=0x08)return g_rate;
  return adaptive_ipv4?g_data_rate:0x4b;
}
static unsigned long long tx_waits,tx_polls,tx_spins;
static unsigned tx_peak;
static int tx_stalled;

/* DMA consumption and firmware TXWI reclamation are separate events.
 * DMA_DIDX only says the ring descriptor was fetched. The kind-6 TX-free
 * notification is the sole authority that can return a 15-bit MSDU token.
 * Keep a bounded token pool so a missing notification stops new submissions
 * well before the firmware's fixed resource table is exhausted. */
enum { TX_TOKEN_LIMIT=512, TX_TOKEN_FIRST=3, TX_FREE_RECORD_LIMIT=1024 };
static uint8_t tx_token_owned[TX_TOKEN_LIMIT];
static unsigned tx_token_cursor=TX_TOKEN_FIRST,tx_tokens_used,tx_tokens_peak;
static unsigned tx_slot_owned[TX_SLOTS],tx_slots_owned;
static unsigned long long tx_free_events,tx_free_examined,tx_free_released;
static unsigned long long tx_free_unmatched,tx_free_invalid,tx_free_malformed;

static void tx_ownership_reset(void){
  memset(tx_token_owned,0,sizeof tx_token_owned);
  memset(tx_slot_owned,0,sizeof tx_slot_owned);
  tx_token_cursor=TX_TOKEN_FIRST;tx_tokens_used=tx_tokens_peak=0;
  tx_slots_owned=0;tx_free_events=tx_free_examined=tx_free_released=0;
  tx_free_unmatched=tx_free_invalid=tx_free_malformed=0;
}
static int tx_token_acquire(void){
  if(tx_tokens_used>=TX_TOKEN_LIMIT-TX_TOKEN_FIRST)return -1;
  for(unsigned left=TX_TOKEN_LIMIT-TX_TOKEN_FIRST;left;left--){
    unsigned id=tx_token_cursor;
    tx_token_cursor=id+1<TX_TOKEN_LIMIT?id+1:TX_TOKEN_FIRST;
    if(!tx_token_owned[id]){
      tx_token_owned[id]=1;
      tx_tokens_used++;
      if(tx_tokens_used>tx_tokens_peak)tx_tokens_peak=tx_tokens_used;
      return (int)id;
    }
  }
  return -1;
}
static int tx_token_release(unsigned id){
  if(id<TX_TOKEN_FIRST || id>=TX_TOKEN_LIMIT || !tx_token_owned[id])return 0;
  tx_token_owned[id]=0;
  tx_tokens_used--;
  return 1;
}
static int tx_free_record_span(const uint8_t *b,size_t n,unsigned *span){
  if(n<8 || (n-8)%4){tx_free_malformed++;return -1;}
  uint32_t header=le32r(b);
  unsigned remaining=(header>>16)&0x03ffu;
  size_t available=(n-8)/4;
  unsigned records=0;
  while(remaining){
    if(records>=available || records>=TX_FREE_RECORD_LIMIT){
      tx_free_malformed++;return -1;
    }
    uint32_t word=le32r(b+8+(size_t)records*4);
    records++;
    remaining--;
    if(word&0x80000000u)remaining++;
  }
  *span=records;
  return 0;
}
static void tx_free_notification(const uint8_t *b,size_t n){
  tx_free_events++;
  unsigned records=0;
  if(tx_free_record_span(b,n,&records))return;
  for(unsigned i=0;i<records;i++){
    uint32_t word=le32r(b+8+(size_t)i*4);
    tx_free_examined++;
    if(word&0x80000000u)continue;
    unsigned id=(word>>16)&0x7fffu;
    if(id<TX_TOKEN_FIRST || id>=TX_TOKEN_LIMIT){
      tx_free_invalid++;
    }else if(tx_token_owned[id]){
      tx_token_release(id);
      tx_free_released++;
    }else{
      tx_free_unmatched++;
    }
  }
}
static void tx_ring_release_slot(unsigned idx){
  if(idx<TX_SLOTS && tx_slot_owned[idx]){
    tx_slot_owned[idx]=0;
    if(tx_slots_owned)tx_slots_owned--;
  }
}
static void tx_result_report(void){
  printf("MTK_TX_RESOURCE tokens_used=%u tokens_peak=%u free_events=%llu examined=%llu released=%llu unmatched=%llu invalid=%llu malformed=%llu ring_owned=%u\n",
         tx_tokens_used,tx_tokens_peak,tx_free_events,tx_free_examined,tx_free_released,
         tx_free_unmatched,tx_free_invalid,tx_free_malformed,tx_slots_owned);
}
static int tx_send_tagged(const uint8_t *frame, uint32_t flen, uint32_t subtype, const char *tag,uint8_t pid){
  if(tx_stalled || io_error)return -1;
  int adaptive_ipv4=tx_is_adaptive_ipv4(frame,flen,tag);
  uint8_t enc_buf[TX_PAYLOAD_SIZE];
  if(g_wpa2.stage==WPA2_READY && flen>=24 && (frame[0]&0x0c)==0x08 && !(frame[1]&0x40) &&
     strcmp(tag,"eapol")!=0){
    size_t elen=wpa2_ccmp_encrypt(g_wpa2.tk,g_wpa2.tx_pn++,0,frame,flen,enc_buf,sizeof enc_buf);
    if(!elen)return -1;
    frame=enc_buf;
    flen=(uint32_t)elen;
  }
  if(flen<24 || flen>TX_PAYLOAD_SIZE)return -1;
  uint32_t idx=txprod%TX_SLOTS;
  if(tx_slot_owned[idx]){
    printf("MTK_TX_OWNERSHIP_ERROR slot=%u prod=%u reason=slot_not_free\n",idx,txprod);
    tx_stalled=1;
    return -1;
  }
  uint8_t*tva=NULL;uint64_t txwi_phys=0;
  uint8_t*payload=NULL;uint64_t payload_phys=0;
  if(dma_small_range(SMALL_TXWI_OFF+(uint64_t)idx*TX_HEADER_SIZE,TX_HEADER_SIZE,
                     SMALLP,SMALLV,&txwi_phys,&tva) ||
     dma_split_range(&g_txpayload,(uint64_t)idx*TX_PAYLOAD_SIZE,TX_PAYLOAD_SIZE,
                     &payload_phys,&payload)){
    printf("  [%s] TX layout fail slot=%u\n",tag,idx);return -1;
  }
  int token=tx_token_acquire();
  if(token<0){
    (void)pump(NULL);
    if(io_error){
      printf("MTK_TX_RESOURCE_IO_ERROR tag=%s slot=%u prod=%u\n",tag,idx,txprod);
      tx_stalled=1;
      return -1;
    }
    token=tx_token_acquire();
  }
  if(token<0){
    printf("MTK_TX_RESOURCE_EXHAUSTED tag=%s slot=%u tokens_used=%u free_events=%llu released=%llu unmatched=%llu invalid=%llu\n",
           tag,idx,tx_tokens_used,tx_free_events,tx_free_released,tx_free_unmatched,tx_free_invalid);
    tx_stalled=1;
    return -1;
  }
  struct txwi_t *t=(struct txwi_t*)tva;
  memcpy(payload,frame,flen); __sync_synchronize();
  memset(t,0,sizeof *t);
  uint32_t tb=(flen+32)&0xffffu;
  t->w[0]=tb | ((g_qidx&0x1f)<<25);
  /* w1: LONG_FORMAT | wcid | HDR_FORMAT_802_11 | HDR_INFO(hdrlen/2=12) */
  t->w[1]=0x80000000u|0x00020000u|(12u<<11)|(g_wcid&0x3ffu);
  /* w2: FRAME_TYPE(0) | SUB_TYPE | FIX_RATE | HTC_VLD | MULTICAST(若 addr1 为组播/广播) */
  { uint32_t ftype=((frame[0]&0x0c)==0x08)?2u:0u;   /* 0=管理, 2=数据 */
    t->w[2]=(ftype<<4)|(subtype&0x0f)|(1u<<31)|(1u<<13)|((flen>=5 && (frame[4]&1))?(1u<<10):0u); }
  /* w3: REM_TX_COUNT(15) | BA_DISABLE */
  t->w[3]=(15u<<11)|(1u<<28);
  t->w[5]=pid ? ((1u<<10)|pid) : g_txstatus ? ((1u<<10)|1u) : 1u;
  /* w6: FIXED_BW | MT_TX_RATE mode/idx/NSS。只有普通单播 IPv4 使用自适应速率。 */
  { uint32_t rate=tx_frame_rate(frame,adaptive_ipv4);
    t->w[6]=(1u<<2)|((rate&0x3fffu)<<16); }
  /* w7: 26 工作驱动为 0 */
  t->w[7]=0u;
  t->msdu_id[0]=(uint16_t)(0x8000u | (unsigned)token); /* VALID|有界且由TX free确认回收的token */
  t->ptr[0].b0=(uint32_t)payload_phys;
  t->ptr[0].len0=(uint16_t)(flen|0x8000); /* MT_TXD_LEN_LAST */
  __sync_synchronize();
  /* CPU→设备 方向缓存一致性：把 TXWI 与 payload 的 D-cache 清理到内存 */
  __builtin___clear_cache((char*)t, (char*)t+sizeof *t);
  __builtin___clear_cache((char*)payload, (char*)payload+flen);
  DTX[idx*4+0]=(uint32_t)txwi_phys;
  DTX[idx*4+1]=((64u&0x3fff)<<16)|(1u<<30);   /* SD_LEN0(64)|LAST_SEC0 */
  DTX[idx*4+2]=0; DTX[idx*4+3]=0;
  __sync_synchronize();
  tx_slot_owned[idx]=1;
  tx_slots_owned++;
  txprod++; tx_kick(txprod);
  if(g_txstatus)printf("  [%s] TXWI w0=%08x w1=%08x w2=%08x w3=%08x w5=%08x w6=%08x w7=%08x len=%u cidx=%u\n",
         tag,t->w[0],t->w[1],t->w[2],t->w[3],t->w[5],t->w[6],t->w[7],flen,txprod&255);
  unsigned polls=0;
  unsigned spins=0;
  unsigned spin_budget=LINK_TX_SPIN_LIMIT;
  int ok=0;
  for(;;){
      unsigned turn=0;
      while(turn<spin_budget && (rr(TXRING+0xc)&255)!=(txprod&255) && !io_error){
#if defined(__aarch64__)
          __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__)
          __asm__ __volatile__("pause" ::: "memory");
#else
          __sync_synchronize();
#endif
          turn++;
      }
      spins+=turn;
      spin_budget-=turn;
      if((rr(TXRING+0xc)&255)==(txprod&255)){ok=1;break;}
      if(polls>=LINK_TX_POLL_LIMIT || io_error)break;
      if(!g_txstatus){
          pump(NULL);
          if(io_error)break;
      }
      polls++;
      if((rr(TXRING+0xc)&255)==(txprod&255)){ok=1;break;}
      usleep(link_tx_wait_us(polls-1));
  }
  if(polls)tx_waits++;
  tx_polls+=polls;
  tx_spins+=spins;
  if(polls>tx_peak)tx_peak=polls;
  if(ok)tx_ring_release_slot(idx);
  if(!ok){
    printf("MTK_TX_STALL tag=%s slot=%u prod=%u cidx=%u didx=%u glo=0x%08x host=0x%08x desc=%08x/%08x/%08x/%08x token=%d tokens_used=%u ring_owned=%u free_events=%llu released=%llu unmatched=%llu invalid=%llu\n",
           tag,idx,txprod,rr(TXRING+8)&255,rr(TXRING+0xc)&255,rr(GLO),rr(0xd4200),
           DTX[idx*4],DTX[idx*4+1],DTX[idx*4+2],DTX[idx*4+3],token,
           tx_tokens_used,tx_slots_owned,tx_free_events,tx_free_released,
           tx_free_unmatched,tx_free_invalid);
    tx_stalled=1;
  }else if(g_txstatus){
    printf("  [%s] TX done=1 didx=%u HOST=0x%08x\n",tag,rr(TXRING+0xc),rr(0xd4200));
  }
  return ok?0:-1;
}

static int tx_send_frame(const uint8_t *frame,uint32_t flen,uint32_t subtype,const char *tag){
    return tx_send_tagged(frame,flen,subtype,tag,0);
}

/* HAL mt7921_mcu_set_chan_info(MCU_EXT_CMD_CHANNEL_SWITCH=0x8ed) + mt7921_mac_set_timing() */
#pragma pack(push,1)
struct chan_info_req { uint8_t control_ch, center_ch, bw, tx_streams_num, rx_streams, switch_reason,
  band_idx, center_ch2; uint16_t cac_case; uint8_t channel_band, rsv0; uint32_t outband_freq;
  uint8_t txpower_drop, ap_bw, ap_center_ch, rsv1[57]; };
#pragma pack(pop)

/* HAL: MCU_EXT_CMD_SET_RX_PATH(0x4eed) 用同一 chan_info 结构，band/phy 使能相关 */
static int set_rx_path(int ch, int band){
  struct chan_info_req r; memset(&r,0,sizeof r);
  r.control_ch=(uint8_t)ch; r.center_ch=(uint8_t)ch; r.bw=0;
  /* SET_RX_PATH and BSS RLM take chain masks. CHANNEL_SWITCH takes a count. */
  r.tx_streams_num=2; r.rx_streams=0x03; r.switch_reason=0; r.band_idx=0;
  r.channel_band=(uint8_t)band;
  printf("== SET_RX_PATH ch=%d band=%d ==\n",ch,band);
  int rc=mcu_ce(0x00004eedu,&r,sizeof r,"set_rx_path");
  printf("  set_rx_path rc=%d\n",rc);
  pump_sleep(50);
  return rc;
}
static int set_channel(int ch, int band){
  struct chan_info_req r; memset(&r,0,sizeof r);
  r.control_ch=(uint8_t)ch; r.center_ch=(uint8_t)ch; r.bw=0; /* 20MHz */
  r.tx_streams_num=2; r.rx_streams=2; r.switch_reason=0; r.band_idx=0;
  r.channel_band=(uint8_t)band; /* 0=2.4GHz, 1=5GHz, 2=6GHz */
  printf("== CHANNEL_SWITCH ch=%d band=%d sizeof=%zu ==\n",ch,band,sizeof r);
  int rc=mcu_ce(0x000008edu,&r,sizeof r,"chan_switch");
  printf("  chan_switch rc=%d\n",rc);
  if(rc) return rc;
  /* HAL mt7921_mac_set_timing(): 配置 TMAC IFS/超时并清除 ARB_SCR TX/RX disable */
  wr(rg(0x820f3080u), rgr(0x820f3080u) | 0x300u);
  usleep(10);
  wr(rg(0x820f4090u), 231u | (41u << 16));
  wr(rg(0x820f4094u), 60u | (28u << 16));
  wr(rg(0x820f40a4u), 360u | (2u << 10) | ((band ? 16u : 10u) << 16) | (9u << 24));
  { uint32_t v = rgr(0x820f2084u); wr(rg(0x820f2084u), (v & ~0x3fffu) | 0x49u); }
  wr(rg(0x820f3080u), rgr(0x820f3080u) & ~0x300u);
  { uint32_t r0=0x820f5000u, r1=0x820e5000u;
    uint32_t v0=rgr(r0), v1=rgr(r1);
    if(v0 || v1){
      printf("  [ch切后] RFCR band0=0x%08x band1=0x%08x -> 清零\n", v0, v1);
      wr(rg(r0),0); wr(rg(r1),0);
    } }
  pump_sleep(100);
  return rc;
}

/* HAL mt7921_mcu_set_associated_bss(1): BSS_INFO_UPDATE conn_state=0(connected) */
static int bss_connect(const uint8_t *bssid, int ch, int band){
  struct bss_info_req b; memset(&b,0,sizeof b);
  b.bss_idx=0;
  b.basic.tag=0; b.basic.len=32; b.basic.active=1;
  b.basic.omac_idx=0; b.basic.hw_bss_idx=0; b.basic.band_idx=0;
  b.basic.conn_type=0x00010001u;          /* STA | INFRA */
  b.basic.conn_state=0;                   /* associated=1 -> 0 */
  b.basic.wmm_idx=0;
  memcpy(b.basic.bssid,bssid,6);
  b.basic.bmc_tx_wlan_idx=19; b.basic.sta_idx=1;
  b.basic.bcn_interval=100; b.basic.dtim_period=2;
  b.basic.phymode = (band==0)?0x06:0x11;  /* 0=2G: B|G ; 1=5G: A|AN */
  b.basic.nonht_basic_phy=band?0x0008:0x0003;
  printf("== BSS_INFO conn_state=connected(bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%d) ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],ch);
  int rc=mcu_uni2(0x00020002u,7,&b,sizeof b,"bss_connect");
  printf("  bss_connect rc=%d\n",rc);
  return rc;
}

/* HAL mt7921_mcu_set_associated_peer: STA_REC_UPDATE(hdr + basic TLV + state TLV) */
#pragma pack(push,1)
struct sta_req_hdr_t { uint8_t bss_idx, wlan_idx_lo; uint16_t tlv_num; uint8_t is_tlv_append, muar_idx, wlan_idx_hi, rsv; };
struct sta_rec_basic_t { uint16_t tag, len; uint32_t conn_type; uint8_t conn_state, qos; uint16_t aid; uint8_t peer[6]; uint16_t extra_info; };
struct sta_rec_state_t { uint16_t tag, len; uint32_t flags; uint8_t state, vht_opmode, action, rsv; };
#pragma pack(pop)
static int sta_rec_peer(const uint8_t *bssid){
  uint8_t buf[128]; memset(buf,0,sizeof buf); int o=0;
  /* sta_req_hdr: wlan_idx_lo=1 (AP peer wcid=1, 与 HAL S_AUTH 一致) */
  buf[o]=0; buf[o+1]=1; *(uint16_t*)(buf+o+2)=3; buf[o+4]=1; buf[o+5]=0; buf[o+6]=0; buf[o+7]=0; o+=8;
  /* sta_rec_basic */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=0; t[1]=16; uint32_t*t32=(uint32_t*)(buf+o+4); *t32=0x00010001u;
    buf[o+8]=1; buf[o+9]=0; *(uint16_t*)(buf+o+10)=1; memcpy(buf+o+12,bssid,6); *(uint16_t*)(buf+o+18)=0x0003; o+=20; }
  /* sta_rec_state */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=7; t[1]=8; *(uint32_t*)(buf+o+4)=0; buf[o+8]=1; buf[o+9]=0; buf[o+10]=0; buf[o+11]=0; o+=12; }
  /* sta_rec_wtbl (含嵌套 generic + hdr_trans) */
  int wt=o; o+=12;                      /* 先留 12 字节头 */
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=0; t[1]=16; memcpy(buf+o+4,bssid,6);
    buf[o+10]=0; buf[o+11]=0; buf[o+12]=0; buf[o+13]=0; buf[o+14]=0; buf[o+15]=0;
    *(uint16_t*)(buf+o+16)=0; buf[o+18]=0; buf[o+19]=0; o+=20; }
  { uint16_t*t=(uint16_t*)(buf+o); t[0]=6; t[1]=4; buf[o+4]=0; buf[o+5]=0; buf[o+6]=0; buf[o+7]=0; o+=8; }
  { uint16_t*t=(uint16_t*)(buf+wt); t[0]=0x0d; t[1]=(uint16_t)(o-wt-4);
    buf[wt+4]=1; buf[wt+5]=1; /* wlan_idx_lo=1, operation=WTBL_RESET_AND_SET */
    *(uint16_t*)(buf+wt+6)=2; /* tlv_num=2 */
    buf[wt+8]=0; buf[wt+9]=0; buf[wt+10]=0; buf[wt+11]=0; }
  printf("== STA_REC_UPDATE+WTBL(hdr_trans) peer=%02x:%02x:%02x:%02x:%02x:%02x len=%d ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],o);
  int rc=mcu_uni2(0x00020003u,7,buf,o,"sta_rec");
  printf("  sta_rec+wtbl rc=%d\n",rc);
  return rc;
}

/* HAL: UNI_BSS_INFO_RLM(2) 通道上下文 */
#pragma pack(push,1)
struct bss_rlm_req { uint8_t bss_idx; uint8_t pad[3];
  uint16_t tag, len; uint8_t control_channel, center_chan, center_chan2, bw;
  uint8_t tx_streams, rx_streams, short_st, ht_op_info; uint8_t sco, band, pad2[2]; };
#pragma pack(pop)
static int bss_rlm(int ch, int band){
  struct bss_rlm_req r; memset(&r,0,sizeof r);
  r.bss_idx=0; r.tag=2; r.len=(uint16_t)sizeof(r)-4;
  r.control_channel=(uint8_t)ch; r.center_chan=(uint8_t)ch; r.center_chan2=0; r.bw=0;
  r.tx_streams=2; r.rx_streams=0x03; r.short_st=1; r.ht_op_info=0;
  r.sco=0; r.band=(uint8_t)(band==0?0:1);
  printf("== BSS_INFO RLM ch=%d band=%d sizeof=%zu ==\n",ch,band,sizeof r);
  int rc=mcu_uni2(0x00020002u,7,&r,sizeof r,"bss_rlm");
  printf("  bss_rlm rc=%d\n",rc);
  return rc;
}

/* 组装并发送 assoc request（mgmt subtype 0，方向位清零） */
static int do_assoc_req(const uint8_t *bssid){
  uint8_t f[256]; memset(f,0,sizeof f);
  int o=0;
  f[0]=0x00; f[1]=0x00;
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  o=24;
  f[o++]=0x01; f[o++]=0x04;            /* capability: ESS */
  f[o++]=10; f[o++]=0x00;              /* listen interval = 10 */
  f[o++]=0x00; f[o++]=(uint8_t)(int)selected.len;   /* SSID IE */
  if((int)selected.len){ memcpy(f+o,selected.name,(int)selected.len); o+=(int)selected.len; }
  o+=(int)assoc_rates(f+o,radio_band(selected.channel));
  if(g_wpa2_mode){ memcpy(f+o,g_wpa2.rsn_ie,sizeof g_wpa2.rsn_ie); o+=(int)sizeof g_wpa2.rsn_ie; }
  printf("== ASSOC_REQ -> %02x:%02x:%02x:%02x:%02x:%02x ssid_len=%d len=%d wpa2=%d ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],(int)selected.len,o,g_wpa2_mode);
  return tx_send_frame(f, (uint32_t)o, 0, "assoc");
}
static int do_deauth(const uint8_t *bssid){
  uint8_t f[26]; memset(f,0,sizeof f);
  f[0]=0xc0; f[1]=0x00;
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  f[24]=0x03; f[25]=0x00;
  printf("== DEAUTH -> %02x:%02x:%02x:%02x:%02x:%02x ==\n",
         bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5]);
  return tx_send_frame(f, 26, 0, "deauth");
}
static int run_wpa2_handshake(void){
  puts("[WPA2] 等待 4 次握手…");
  for(int t=0;t<5000 && g_wpa2.stage!=WPA2_READY && !io_error && !disconnected;t++){
    if(stop_requested(t))return 34;
    pump(NULL);
    if(eapol_tx_len){
      size_t n=eapol_tx_len; eapol_tx_len=0;
      if(tx_send_frame(eapol_tx,(uint32_t)n,0,"eapol"))return 41;
    }
    if(g_wpa2.stage==WPA2_READY)break;
    usleep(1000);
  }
  if(eapol_tx_len){
    size_t n=eapol_tx_len; eapol_tx_len=0;
    if(tx_send_frame(eapol_tx,(uint32_t)n,0,"eapol"))return 41;
  }
  if(g_wpa2.stage!=WPA2_READY){
    printf("[WPA2] 握手未完成 stage=%d m1=%u m3=%u\n",(int)g_wpa2.stage,g_wpa2.m1_count,g_wpa2.m3_count);
    return disconnected?41:41;
  }
  printf("[WPA2] 4 次握手完成 gtk=%u key_id=%u group=%u\n",g_wpa2.have_gtk,g_wpa2.gtk_id,g_wpa2.group_cipher);
  return 0;
}
struct lease_runtime {
    const uint8_t *ap;
    uint8_t previous_xid[4];
    int have_xid;
    unsigned waited_ms;
};
static enum lease_wait_status lease_runtime_guard(void *context){
    (void)context;
    if(stop_requested(0))return LEASE_WAIT_CANCELLED;
    if(disconnected)return LEASE_WAIT_LINK_DOWN;
    if(io_error)return LEASE_WAIT_IO_ERROR;
    return LEASE_WAIT_READY;
}
static void lease_runtime_prepare(struct transaction *t,unsigned transaction,void *context){
    (void)transaction;
    struct lease_runtime *runtime=context;
    do{
        arc4random_buf(t->xid,sizeof t->xid);
    }while(runtime->have_xid && !memcmp(runtime->previous_xid,t->xid,sizeof t->xid));
    memcpy(runtime->previous_xid,t->xid,sizeof t->xid);
    runtime->have_xid=1;
    memcpy(t->local,MYMAC,6);
    memcpy(t->ap,runtime->ap,6);
}
static enum lease_send_status lease_runtime_send(struct transaction *t,enum stage waiting,
                                                 unsigned attempt,void *context){
    (void)attempt;(void)context;
    enum lease_wait_status guard=lease_runtime_guard(NULL);
    if(guard==LEASE_WAIT_CANCELLED)return LEASE_SEND_CANCELLED;
    if(guard==LEASE_WAIT_LINK_DOWN)return LEASE_SEND_LINK_DOWN;
    if(guard==LEASE_WAIT_IO_ERROR)return LEASE_SEND_IO_ERROR;
    uint8_t packet[360];
    size_t len=make_packet(t,packet,sizeof packet);
    if(!len || tx_send_frame(packet,(uint32_t)len,0,waiting==REQUESTING?"request":"discover"))
        return LEASE_SEND_IO_ERROR;
    return LEASE_SEND_OK;
}
static struct lease_wait_result lease_runtime_wait(struct transaction *t,enum stage waiting,
                                                   unsigned attempt,unsigned limit_ms,void *context){
    struct lease_runtime *runtime=context;
    unsigned elapsed=0, rx_frames=0;
    for(;elapsed<limit_ms;elapsed++){
        if(stop_requested((int)elapsed) || disconnected || io_error || t->stage!=waiting)break;
        rx_frames+=pump(NULL);
        if(stop_requested((int)elapsed) || disconnected || io_error || t->stage!=waiting)break;
        usleep(1000);
    }
    runtime->waited_ms+=elapsed;
    printf("MTK_DHCP phase=%s attempt=%u prefer=%s reply=%s candidates=%u matched=%u rx_frames=%u wait_ticks=%u\n",
           waiting==REQUESTING?"request":"discover",attempt,
           t->prefer_unicast?"unicast":"broadcast",
           t->stage==waiting?"none":t->reply_broadcast?"broadcast":"unicast",
           t->rx_candidates,t->rx_matched,rx_frames,elapsed);
    if(waiting==REQUESTING && t->rx_matched){
        printf("MTK_DHCP_DETAIL extra_offers=%u wrong_server=%u wrong_address=%u no_duration=%u",
               t->extra_offers,t->wrong_server,t->wrong_address,t->no_duration);
        if(t->wrong_server)
            printf(" server=%u.%u.%u.%u wrong_server_ip=%u.%u.%u.%u",
                   t->server[0],t->server[1],t->server[2],t->server[3],
                   t->wrong_server_ip[0],t->wrong_server_ip[1],
                   t->wrong_server_ip[2],t->wrong_server_ip[3]);
        puts("");
    }
    if(stop_requested(0))return(struct lease_wait_result){LEASE_WAIT_CANCELLED,elapsed};
    if(disconnected)return(struct lease_wait_result){LEASE_WAIT_LINK_DOWN,elapsed};
    if(io_error)return(struct lease_wait_result){LEASE_WAIT_IO_ERROR,elapsed};
    if(t->stage!=waiting)return(struct lease_wait_result){LEASE_WAIT_READY,elapsed};
    printf("[DHCP诊断] 本次等待预算=%u 剩余总预算=%u 毫秒 UDP候选=%u 事务匹配=%u\n",
           limit_ms,lease_total_wait_ms-runtime->waited_ms,t->rx_candidates,t->rx_matched);
    return(struct lease_wait_result){LEASE_WAIT_TIMEOUT,limit_ms};
}
static const char *lease_event_stage_name(enum stage stage){
    return stage==REQUESTING?"request":"discover";
}
static void lease_runtime_event(enum lease_event event,const struct transaction *t,
                                unsigned transaction,unsigned attempt,int result,void *context){
    (void)context;
    switch(event){
    case LEASE_EVENT_START:
        printf("[DHCP事件] 开始事务%u xid=%02x%02x%02x%02x\n",transaction+1,
               t->xid[0],t->xid[1],t->xid[2],t->xid[3]);break;
    case LEASE_EVENT_SEND:
        printf("[地址分配] 事务%u %s 第%u次\n",transaction+1,
               lease_event_stage_name(t->stage),attempt);break;
    case LEASE_EVENT_OFFER:puts("已收到本次事务的有效地址提供报文");break;
    case LEASE_EVENT_PHASE_TIMEOUT:
        printf("[DHCP事件] 事务%u %s 第%u次超时\n",transaction+1,
               lease_event_stage_name(t->stage),attempt);break;
    case LEASE_EVENT_RESTART:
        printf("[DHCP事件] 事务%u 超时码%d，同一关联内启动新事务\n",transaction+1,result);break;
    case LEASE_EVENT_LIMIT:
        printf("[DHCP事件] 总等待达到%u毫秒\n",lease_total_wait_ms);break;
    case LEASE_EVENT_CONFIRMED:puts("[DHCP事件] 租约确认");break;
    case LEASE_EVENT_REFUSED:puts("[DHCP事件] 服务器拒绝租约");break;
    case LEASE_EVENT_TIMEOUT:printf("[DHCP事件] 租约超时码%d\n",result);break;
    case LEASE_EVENT_CANCELLED:puts("[DHCP事件] 租约等待已取消");break;
    case LEASE_EVENT_IO_ERROR:puts("[DHCP事件] 租约 I/O 错误");break;
    case LEASE_EVENT_LINK_DOWN:puts("[DHCP事件] 关联已断开");break;
    }
}
static int run_lease(const uint8_t *ap,int recover_timeouts){
    struct lease_runtime runtime={.ap=ap};
    const struct lease_run_ops ops={
        .guard=lease_runtime_guard,
        .prepare=lease_runtime_prepare,
        .send=lease_runtime_send,
        .wait=lease_runtime_wait,
        .event=lease_runtime_event,
        .context=&runtime
    };
    lease_active=1;
    int result=lease_run_controller(&lease,&ops,recover_timeouts,lease_total_wait_ms);
    lease_active=0;
    if(!result && lease.stage==CONFIRMED){
        printf("本机租约确认 %u.%u.%u.%u，有效期 %u 秒。未配置系统接口。\n",
               lease.address[0],lease.address[1],lease.address[2],lease.address[3],lease.seconds);
        printf("  服务器 %u.%u.%u.%u 掩码 %u.%u.%u.%u 网关 %u.%u.%u.%u DNS %u.%u.%u.%u\n",
               lease.server[0],lease.server[1],lease.server[2],lease.server[3],
               lease.mask[0],lease.mask[1],lease.mask[2],lease.mask[3],
               lease.router[0],lease.router[1],lease.router[2],lease.router[3],
               lease.dns[0],lease.dns[1],lease.dns[2],lease.dns[3]);
    }else puts("本机租约未确认");
    return result;
}

static int do_auth(const uint8_t *bssid, uint16_t authseq){
  uint8_t f[64]; memset(f,0,sizeof f);
  f[0]=0xb0; f[1]=0x00;                      /* mgmt / auth */
  f[2]=0; f[3]=0;                            /* duration */
  memcpy(f+4,bssid,6); memcpy(f+10,MYMAC,6); memcpy(f+16,bssid,6);
  f[22]=0; f[23]=0;                          /* seq */
  f[24]=0; f[25]=0;                          /* algo = open */
  f[26]=(uint8_t)(authseq&0xff); f[27]=(uint8_t)(authseq>>8);
  f[28]=0; f[29]=0;                          /* status success */
  printf("== AUTH(open) -> %02x:%02x:%02x:%02x:%02x:%02x seq=%u ==\n",bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],authseq);
  return tx_send_frame(f,30,0x0b,"auth");
}

/* Share the original 5000-poll budget. Keep receiving late replies between sends. */
static int exchange_management(const uint8_t *ap,unsigned fc){
    reply=0;
    expected_fc=fc;
    int failed=0;
    for(int t=0;t<5000 && !reply && !io_error && !disconnected;t++){
        if(stop_requested(t))break;
        if(t==0 || t==1000 || t==2500){
            if(t)pump(NULL);
            if(reply || io_error || disconnected || stop_requested(0))break;
            printf("MTK_MGMT fc=%02x attempt=%d\n",fc,t==0?1:t==1000?2:3);
            if(fc==0xb0?do_auth(ap,1):do_assoc_req(ap)){failed=1;break;}
        }
        pump(NULL);
        if(!reply)usleep(1000);
    }
    expected_fc=0;
    printf("[管理响应] 类型=%02x 结果=%d（1 成功，0 超时，负数为拒绝或无效）\n",fc,reply);
    if(failed || io_error || disconnected || stop_requested(0))return -1;
    return reply==1?1:reply? -1:0;
}

static int do_scan(uint8_t seq){
  mac_init(); keep_full_power(); mac_enable();
  if(scan_prereq() || set_rate_txpower())return -1;
  hal_prescan_seq(); usleep(100000);
  struct sc_req r; memset(&r,0,sizeof r);
  /* 逐字段对齐 HAL mt7921_mcu_hw_scan() */
  _Static_assert(CHANNEL_COUNT<=32,"use extended scan list");
  int nchan=0;
  for(unsigned i=0;i<CHANNEL_COUNT;i++){
    int band=radio_band(radio_channels[i]);
    if(requested_band>=0 && requested_band!=band)continue;
    if(requested_channel && requested_channel!=radio_channels[i])continue;
    r.channels[nchan].band=(uint8_t)(band+1);
    r.channels[nchan++].ch=radio_channels[i];
  }
  if(!nchan)return -1;
  r.seq_num=seq; r.bss_idx=0;
  r.scan_type=0; r.probe_req_num=0; r.version=1;
  r.ssid_type=1; r.ssid_type_ext=0; r.ssids_num=0;
  r.channel_type=4; r.channels_num=(uint8_t)nchan; r.ext_channels_num=0;
  uint16_t dwell=(uint16_t)scan_dwell_ms(nchan);
  r.timeout_value=(uint16_t)((unsigned)nchan*dwell*2u+1000u);
  r.channel_min_dwell_time=(uint16_t)scan_min_dwell_ms(nchan);
  r.channel_dwell_time=dwell;
  r.ies_len=0; r.scan_func=0;
  memset(r.bssid,0xff,6);
  printf("== START_HW_SCAN seq=%u nchan=%d timeout=%u dwell=%u min_dwell=%u scan_func=0x%x ==\n",
         seq,nchan,r.timeout_value,r.channel_dwell_time,r.channel_min_dwell_time,r.scan_func);
  /* CE 命令必须用 mcu_txd(64B)，HAL TXDUMP: w8=800004c2 w9=0101a003 */
  scanning=1;
  int rc=mcu_ce(0x00040003u,&r,sizeof r,"start_hw_scan");
  printf("  start_hw_scan rc=%d\n",rc);
  return rc;
}

/* HAL: mwx_mcu_set_deep_sleep -> MCU_CE_CMD_CHIP_CONFIG(0x000400ca) with "KeepFullPwr 1" */
#pragma pack(push,1)
struct connac_cfg { uint16_t id; uint8_t type; uint8_t resp_type; uint16_t data_size; uint16_t resv; uint8_t data[320]; };
#pragma pack(pop)
static int keep_full_power(void){
  struct connac_cfg c; memset(&c,0,sizeof c); c.resp_type=0;
  snprintf((char*)c.data,sizeof c.data,"KeepFullPwr 1");
  printf("== CHIP_CONFIG KeepFullPwr 1 (sizeof=%zu) ==\n",sizeof c);
  int rc=mcu_ce(0x000400cau,&c,sizeof c,"chip_config");
  printf("  chip_config rc=%d\n",rc);
  return rc;
}
/* HAL mwx_mac_init + mwx_mac_init_band（寄存器写，未映射地址走 L1） */
static void mac_init(void){
  printf("== mwx_mac_init ==\n");
  /* MDP_DCR1: max rx len 8191<<3 */
  { uint32_t r=0x820cd004; uint32_t v=rgr(r); wr(rg(r),(v&~0xfff8u)|((8191u<<3)&0xfff8u)); printf("  MDP_DCR1 0x%08x -> 0x%08x\n",v,rgr(r)); }
  /* MDP_DCR0: clear DAMSDU_EN bit15 */
  { uint32_t r=0x820cd000; uint32_t v=rgr(r); wr(rg(r),v&~(1u<<15)); printf("  MDP_DCR0 0x%08x -> 0x%08x\n",v,rgr(r)); }
  /* WTBL update idx 0..19 */
  { int ok=0; for(int i=0;i<20;i++){ uint32_t r=0x820d4230; uint32_t v=rgr(r); uint32_t nv=(v&~0x3ffu)|((uint32_t)i&0x3ffu)|(1u<<12); wr(rg(r),nv);
      for(int t=0;t<50;t++){ if((rgr(r)&(1u<<31))==0){ok++;break;} usleep(1000);} }
    printf("  WTBL update ok=%d/20\n",ok); }
  for(int band=0;band<2;band++){
    uint32_t base=0x820f0000u-(uint32_t)band*0x10000u;
    { uint32_t r=base+0x40f4; uint32_t v=rgr(r); v=(v&~0x3fu)|0x3fu; v|=(1u<<17)|(1u<<18); wr(rg(r),v); printf("  band%d TMAC_CTCR0 -> 0x%08x\n",band,rgr(r)); }
    { uint32_t r=base+0x53c4; wr(rg(r),rgr(r)|(1u<<30)); }
    { uint32_t r=base+0x5380; wr(rg(r),rgr(r)|(1u<<30)); }
    { uint32_t r=base+0xd004; uint32_t v=rgr(r)|0x100u; wr(rg(r),v); v=rgr(r)|0x200u; wr(rg(r),v); }
    { uint32_t r=base+0x7000; uint32_t v=rgr(r); v=(v&~0xfff8u)|((8191u<<3)&0xfff8u); v&=~(1u<<23); wr(rg(r),v); printf("  band%d DMA_DCR0 -> 0x%08x\n",band,rgr(r)); }
    { uint32_t r=base+0x9008; uint32_t v=rgr(r); v=(v&~((0x3u<<30)|(0x3u<<24)))|(0u<<30)|(0x3u<<24); wr(rg(r),v); printf("  band%d WTBLOFF_RSCR -> 0x%08x\n",band,rgr(r)); }
  }
  /* RX 过滤：清零 MT_WF_RFCR(0/1) = 不过滤任何帧（关键！否则收不到 beacon/auth） */
  { uint32_t r0=0x820f5000u, r1=0x820e5000u;
    printf("  RFCR before: band0=0x%08x band1=0x%08x\n",rgr(r0),rgr(r1));
    wr(rg(r0),0); wr(rg(r1),0);
    printf("  RFCR after : band0=0x%08x band1=0x%08x\n",rgr(r0),rgr(r1)); }
}
static uint32_t rr(uint32_t o);
static void wr(uint32_t o,uint32_t v);
static uint32_t rg(uint32_t reg);
static uint32_t rgr(uint32_t reg);
static void rmw(uint32_t o,uint32_t v,uint32_t m);
static int mcu_ce(uint32_t cmd,const void*payload,uint32_t len,const char*tag){
  uint8_t*va=NULL;uint64_t cmdphys=0;
  if(len>4096-64 || dma_split_range(&g_big,TXDOFF,4096,&cmdphys,&va)){printf("  [%s] CE command layout fail len=%u\n",tag,len);return -3;}
  memset(va,0,4096); uint32_t tot=64+len; uint32_t*w=(uint32_t*)va;
  w[0]=(tot&0xffffu)|(2u<<23)|0x40000000u; w[1]=0x80000000u|(1u<<16);
  uint8_t id=cmd&0xff, ext=(cmd>>8)&0xff, query=(cmd>>16)&1;
  *(uint16_t*)(va+32)=(uint16_t)(tot-32); *(uint16_t*)(va+34)=0x8000;
  va[36]=id; va[37]=0xa0; va[38]=query?2:1; va[39]=(uint8_t)((p17%15)+1);
  va[40]=0; va[41]=ext; va[42]=0; va[43]=ext?1:0;
  if(len) memcpy(va+64,payload,len);
  __sync_synchronize();
  { uint32_t*ww=(uint32_t*)va; printf("  MYTXD %s len=%u w0=%08x w1=%08x w8=%08x w9=%08x w10=%08x\n",tag,tot,ww[0],ww[1],ww[8],ww[9],ww[10]); }
  uint32_t idx=p17%256; D17[idx*4]=(uint32_t)cmdphys;D17[idx*4+1]=((tot&0x3fff)<<16)|(1u<<30);D17[idx*4+2]=0;D17[idx*4+3]=0;__sync_synchronize();
  p17++; wr(R17+8,p17&255);
  for(int t=0;t<1000;t++){ if((rr(R17+12)&255)==(p17&255)) break; if(t==999) return -2; usleep(1000); }
  if(id==0x8a) return wait_command(tag,CAP_CMD,va[39],id,1500);
  if(ext) return wait_command(tag,EXT_CMD,va[39],ext,1500);
  /* 无同步结果的命令只报告提交状态，异步事件统一转交接收函数。 */
  printf("[%s] 已提交，未声明固件确认\n",tag);
  return 0;
}
#include "online.h"
static uint8_t *load_file(const char *path,long *n){
    FILE *in=fopen(path,"rb");
    if(!in) return NULL;
    uint8_t *p=NULL;
    if(!fseek(in,0,SEEK_END) && (*n=ftell(in))>0 && *n<=32*1024*1024 && !fseek(in,0,SEEK_SET)){
        p=malloc((size_t)*n);
        if(p && fread(p,1,(size_t)*n,in)!=(size_t)*n){ free(p); p=NULL; }
    }
    fclose(in);
    return p;
}
static int valid_files(const uint8_t *p,size_t n,const uint8_t *r,size_t m){
    if(n<96 || m<36) return 0;
    unsigned np=rd_be(p+44),nr=r[m-34];
    if(!np || np>(n-96)/64 || !nr || nr>(m-36)/40) return 0;
    for(unsigned i=0;i<np;i++){
        const uint8_t *s=p+96+64*i;
        size_t off=rd_be(s+4);
        if(off>n || rd_be(s+16)>n-off) return 0;
    }
    size_t start=m-36-40*nr,left=start;
    for(unsigned i=0;i<nr;i++){
        size_t len=rd_le(r+start+40*i+20);
        if(len>left) return 0;
        left-=len;
    }
    return 1;
}

int main(int argc,char**argv){setvbuf(stdout,NULL,_IONBF,0);
 listing=argc==7 && !strcmp(argv[6],"list");
 int online=argc==7 && (!strcmp(argv[6],"online") || !strcmp(argv[6],"scoped"));
 if((argc!=6 && argc!=7) || !argv[5][0] || strlen(argv[5])>32 ||
    (argc==7 && !listing && !online && strcmp(argv[6],"verify") && strcmp(argv[6],"join"))){
    puts("参数为补丁、固件、两个空参数、网络名、可选模式 verify、join、scoped 或 online"); return 2;
 }
 const char *band_choice=getenv("MTK_BAND");
 if(!listing && band_choice){
    if(!strcmp(band_choice,"2"))requested_band=0;
    else if(!strcmp(band_choice,"5"))requested_band=1;
    else return 2;
 }
 const char *choice=getenv("MTK_CHANNEL");
 if(!listing && choice){
    if(!*choice || strlen(choice)>3 || strspn(choice,"0123456789")!=strlen(choice))return 2;
    requested_channel=(unsigned)atoi(choice);
    int band=radio_band(requested_channel);
    if(band<0 || (requested_band>=0 && requested_band!=band))return 2;
    requested_band=band;
 }
 const char *pin=getenv("MTK_TEST_BSSID");
 retry_selection=online && !pin && parse_bssid(getenv("MTK_PREVIOUS_AP"),previous_address);
 prefer_known=online && !pin && !retry_selection && !strcmp(argv[6],"online") &&
              parse_bssid(getenv("MTK_PREFERRED_AP"),preferred_address);
 if(pin){
    if(!online || !parse_bssid(pin,pinned_address)){puts("无效的测试 BSSID");return 2;}
    pinned_bssid=pinned_address;
    printf("MTK_PIN %s\n",pin);
 }
 if(claim_service()){perror("桥接服务锁定失败");return 5;}
 if(stop_requested(0))return 34;
 if(set_data_rate(getenv("MTK_DATA_RATE")))return 2;
 if(online){
    signal(SIGINT,stop_link);
    signal(SIGTERM,stop_link);
    signal(SIGHUP,stop_link);
 }
 strcpy(g_target,argv[5]);
 const char *psk_file=getenv("MTK_PSK_FILE");
 if(!listing && psk_file && *psk_file){
    FILE *pf_psk=fopen(psk_file,"rb");
    if(!pf_psk){puts("无法读取 WPA2 密码文件");return 2;}
    size_t pn=fread(g_psk,1,sizeof g_psk-1,pf_psk);
    fclose(pf_psk);
    g_psk[pn]=0;
    while(pn && (g_psk[pn-1]=='\n' || g_psk[pn-1]=='\r'))g_psk[--pn]=0;
    if(pn<8 || pn>64){memset(g_psk,0,sizeof g_psk);puts("WPA2 密码长度需为 8–63 字符或 64 位十六进制");return 2;}
    g_wpa2_mode=1;
 }
 const char *pp=argv[1], *rp=argv[2];
 if(argc>1)pp=argv[1]; if(argc>2)rp=argv[2]; if(argc>3&&strcmp(argv[3],"r17")==0)SCAT17=1; if(argc>3&&strcmp(argv[3],"r16txd")==0)SCAT16T=1;
 long pl=0,rl=0;
 uint8_t *pf=load_file(pp,&pl), *rf=load_file(rp,&rl);
 if(!pf || !rf || !valid_files(pf,pl,rf,rl)){ free(pf); free(rf); puts("固件读取或分段检查失败"); return 3; }
 printf("patch=%ld ram=%ld\n",pl,rl);
 io_service_t svc=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("RTW89Bridge"));
 if(!svc){printf("no svc\n");return 1;} if(IOServiceOpen(svc,mach_task_self(),0,&C)){printf("open fail\n");return 2;}
 mach_vm_address_t ba=0;mach_vm_size_t bs=0; if(IOConnectMapMemory64(C,0,mach_task_self(),&ba,&bs,kIOMapAnywhere) || bs<0x100000) return 3; BAR=(volatile uint8_t*)ba;
 int result=4;
 uint64_t small_index=0,small_phys=0; void*small_va=NULL;
 if(dmalloc(SMALL_DMA_SIZE,"small-descriptors-txwi",&small_index,&small_phys,&small_va))goto cleanup;
 SMALLP=small_phys;SMALLV=(uint8_t*)small_va;
 if(dma_alloc_split(&g_wa,"wa",0xfu) || dma_alloc_split(&g_rxdata,"rx-data",0xfu) ||
    dma_alloc_split(&g_txpayload,"tx-payload",0xfu) || dma_alloc_split(&g_big,"big",BIG_BLOCK_MASK))goto cleanup;
 if((small_phys&0xfffu) || ((uintptr_t)SMALLV&0xfffu)){
   printf("DMA_LAYOUT_ERROR stage=small-alignment phys=0x%llx va=%p\n",
          (unsigned long long)small_phys,SMALLV);goto cleanup;
 }
 P17=SMALLP+SMALL_D17_OFF;P16=SMALLP+SMALL_D16_OFF;PRX=SMALLP+SMALL_DRX_OFF;
 P2=SMALLP+SMALL_DRX2_OFF;PTX=SMALLP+SMALL_DTX_OFF;PTXWI=SMALLP+SMALL_TXWI_OFF;
 D17=(volatile uint32_t*)(SMALLV+SMALL_D17_OFF);
 D16=(volatile uint32_t*)(SMALLV+SMALL_D16_OFF);
 DRX=(volatile uint32_t*)(SMALLV+SMALL_DRX_OFF);
 DRX2=(volatile uint32_t*)(SMALLV+SMALL_DRX2_OFF);
 DDATA=(volatile uint32_t*)(SMALLV+SMALL_DDATA_OFF);
 DTX=(volatile uint32_t*)(SMALLV+SMALL_DTX_OFF);TXWIV=SMALLV+SMALL_TXWI_OFF;
 memset(SMALLV,0,SMALL_DMA_SIZE);
 if(dma_zero_split(&g_wa) || dma_zero_split(&g_rxdata) || dma_zero_split(&g_txpayload) || dma_zero_split(&g_big)){
   puts("DMA_LAYOUT_ERROR stage=zero-region");goto cleanup;
 }
 for(unsigned i=0;i<SCATTER_SLOTS;i++){
   uint64_t phys=0;uint8_t*va=NULL;
   if(dma_split_range(&g_big,(uint64_t)i*4096,4096,&phys,&va)){
     printf("DMA_LAYOUT_ERROR stage=scatter slot=%u\n",i);goto cleanup;
   }
   (void)phys;(void)va;
 }
 {uint64_t phys=0;uint8_t*va=NULL;
  if(dma_split_range(&g_big,TXDOFF,4096,&phys,&va)){puts("DMA_LAYOUT_ERROR stage=command");goto cleanup;}
  if(dma_split_range(&g_big,RXOFF,8*DMA_SLOT_SIZE,&phys,&va)){puts("DMA_LAYOUT_ERROR stage=rx-staging");goto cleanup;}}
 for(unsigned i=0;i<8;i++){uint64_t phys=0;uint8_t*va=NULL;
   if(dma_split_range(&g_big,RXOFF+(uint64_t)i*DMA_SLOT_SIZE,DMA_SLOT_SIZE,&phys,&va)){
     printf("DMA_LAYOUT_ERROR stage=rx-staging slot=%u\n",i);goto cleanup;
   }
   DRX[i*4]=(uint32_t)phys;DRX[i*4+1]=((DMA_SLOT_SIZE&0x3fff)<<16)|(1u<<30);DRX[i*4+2]=0;DRX[i*4+3]=0;
 }
 if(dma_fill_rx_descriptors(DRX2,&g_wa,(unsigned)g_wa_n) ||
    dma_fill_rx_descriptors(DDATA,&g_rxdata,256)){
   puts("DMA_LAYOUT_ERROR stage=rx-descriptors");goto cleanup;
 }
 printf("DMA_LAYOUT ok handles=%u small=0x%llx wa=%08llx/%08llx/%08llx/%08llx rx=%08llx/%08llx/%08llx/%08llx tx=%08llx/%08llx/%08llx/%08llx staging=%08llx\n",
        allocated,(unsigned long long)SMALLP,
        (unsigned long long)g_wa.block[0].phys,(unsigned long long)g_wa.block[1].phys,
        (unsigned long long)g_wa.block[2].phys,(unsigned long long)g_wa.block[3].phys,
        (unsigned long long)g_rxdata.block[0].phys,(unsigned long long)g_rxdata.block[1].phys,
        (unsigned long long)g_rxdata.block[2].phys,(unsigned long long)g_rxdata.block[3].phys,
        (unsigned long long)g_txpayload.block[0].phys,(unsigned long long)g_txpayload.block[1].phys,
        (unsigned long long)g_txpayload.block[2].phys,(unsigned long long)g_txpayload.block[3].phys,
        (unsigned long long)g_big.block[0].phys);
 /* MT_CONN_ON_LPCTL fw_own->drv_own (HAL attach: mwx_mcu_fw_pmctrl + drv_pmctrl)
  * LPCTL bit2 = OWN_SYNC。取不回驱动所有权时说明上一轮退出没把固件停住、
  * MCU 已经不响应；此时继续写环/复位只会把状态弄得更糟，直接按 22 停止。
  * 实测：WFSYS 复位(0x7c000140)不会清掉 OWN_SYNC，软件救不回，需重启。 */
 { uint32_t lp=0xe0010; /* 0x7c060010 */ wr(lp,0x1u); int fw=0; for(int t=0;t<300;t++){ if(rr(lp)&0x4u){fw=1;break;} usleep(5000);}
   printf("LPCTL fw_own=%d reg=0x%08x\n",fw,rr(lp));
   wr(lp,0x2u); usleep(3000); int drv=0; for(int t=0;t<300;t++){ if((rr(lp)&0x4u)==0){drv=1;break;} usleep(5000);}
   printf("LPCTL drv_own=%d reg=0x%08x\n",drv,rr(lp));
   if(!drv){ puts("未取回驱动所有权，固件已挂死；请重启后再运行，避免继续写硬件。"); result=22; goto done; } }
 uint32_t clr=0x1u|0x4u|0x8000u|0x10000000u|0x08000000u|0x00200000u; rmw(GLO,0,clr);
 for(int i=0;i<200;i++){if((rr(GLO)&0xau)==0)break;usleep(1000);}
 rmw(0xd42b0,0,0x40u); wr(0xd6004,rr(0xd6004)|(1u<<28)); rmw(0xd4100,0,0x30u); rmw(0xd4100,0x30u,0x30u); usleep(20000);
 rmw(0xf0140,0,1u); usleep(50000); rmw(0xf0140,1u,1u); for(int i=0;i<50;i++){if(rr(0xf0140)&0x10)break;usleep(100000);}
 (void)l1rr(0x18060010); l1wr(0x18060010,0x2); {int ok=0;for(int i=0;i<500;i++){if((l1rr(0x18060010)&1)==0){ok=1;break;}usleep(10000);} printf("drv-own=%d\n",ok);}
 wr(0x10194,rr(0x10194)|0x100u);
 for(int i=0;i<256;i++)D17[i*4+1]=0u; for(int i=0;i<128;i++)D16[i*4+1]=0u;
 wr(R17,(uint32_t)P17);wr(R17+4,256);wr(R17+8,0);wr(R17+0xc,0);
 wr(R16,(uint32_t)P16);wr(R16+4,128);wr(R16+8,0);wr(R16+0xc,0);
 wr(RXR,(uint32_t)PRX);wr(RXR+4,8);wr(RXR+8,7);wr(RXR+0xc,0);
 wr(0xd4540,(uint32_t)P2);wr(0xd4540+4,(uint32_t)g_wa_n);wr(0xd4540+8,(uint32_t)(g_wa_n-1));wr(0xd4540+0xc,0);
 wr(0xd4520,(uint32_t)(SMALLP+SMALL_DDATA_OFF));wr(0xd4520+4,256);wr(0xd4520+8,255);wr(0xd4520+0xc,0);
 for(int i=0;i<256;i++)DTX[i*4+1]=0; wr(TXRING,(uint32_t)PTX);wr(TXRING+4,256);wr(TXRING+8,0);wr(TXRING+0xc,0);
 tx_ownership_reset();
 {uint64_t i2[2]={4,4},oo[1]={0};uint32_t oc=1;IOConnectCallScalarMethod(C,1,i2,2,oo,&oc);} buslead(1);
 wr(0xd4600,PF(0x140,4));wr(0xd4604,PF(0x180,4));wr(0xd4608,PF(0x1c0,4));wr(0xd460c,PF(0x200,4));
 wr(0xd4610,PF(0x240,4));wr(0xd4614,PF(0x280,4));wr(0xd4618,PF(0x2c0,4));
 wr(0xd4640,PF(0x340,4));wr(0xd4644,PF(0x380,4));
 wr(0xd4680,PF(0x0,4));wr(0xd4688,PF(0x40,4));wr(0xd468c,PF(0x80,4));wr(0xd4690,PF(0xc0,4));wr(0xd4694,PF(0x100,4));
 wr(0xd420c,0xffffffffu);wr(0xd42f0,0);
 uint32_t mm=0x40000000u|0x10000000u|0x00200000u|0x00008000u|0x00002000u|0x00001000u|0x00000800u|0x00000030u|0x00000040u;
 wr(GLO,rr(GLO)|mm); wr(GLO,rr(GLO)|0x5u); wr(0x2120,rr(0x2120)|2u); wr(0xd41f4,rr(0xd41f4)|1u); wr(0xd4204,0x2c47fff5u);
 printf("GLO=0x%08x\n",rr(GLO));
 /* MT76: mt76_connac_mcu_restart -> NIC_POWER_CTRL(0x04){power_mode=1}, then poll FW_PWR_ON */
 /* 固件仍在运行时先请求返回下载态。绝不向运行态继续写补丁。 */
 {
    uint8_t pw[4]={1,0,0,0};
    int ok=0;
    for(int attempt=0;attempt<2 && !ok && !io_error;attempt++){
        int rc=mcu(4,pw,4,"nic_power_ctrl");
        for(int i=0;i<1500;i++){
            if((rgr(0x7c0600f0)&7)==1){ok=1;break;}
            usleep(1000);
        }
        printf("固件准备 %d 回执=%d 就绪=%d 状态=%08x\n",attempt+1,rc,ok,rgr(0x7c0600f0));
        if(rc==-2)break;
    }
    if(!ok || io_error){result=22;goto done;}
 }

 /* PATCH SEM GET */
 {uint32_t op=1; mcu(0x10,&op,4,"patch_sem_get");}
 /* PATCH: header 96, sec 64 */
 uint32_t nreg=rd_be(pf+44); printf("patch regions=%u\n",nreg);
 for(uint32_t i=0;i<nreg;i++){ const uint8_t*sec=pf+96+i*64; uint32_t type=rd_be(sec); uint32_t offs=rd_be(sec+4); uint32_t addr=rd_be(sec+12); uint32_t len=rd_be(sec+16); uint32_t keyidx=rd_be(sec+20);
   if((type&0xffff)!=0x2){printf("  sec%u bad type %x\n",i,type);continue;}
   uint32_t mode=0x80000000u; /* NEED_RSP */
   if(keyidx!=0xffffffffu){ uint32_t enc=(keyidx>>24)&0xff; if(enc==1){ mode|=1u|8u; mode|=(keyidx<<1)&0x6u; } else if(enc==2){ mode|=1u|0x40u|8u; } }
   printf(" patch sec%u addr=0x%x len=%u mode=0x%x\n",i,addr,len,mode);
   uint32_t cid = (addr==0x200000u||addr==0x900000u)?0x05u:0x01u;
   uint32_t req[3]={addr,len,mode}; if(mcu(cid,req,12,"init")){ result=5; goto done; }
   if(scatter(pf+offs,len,"scatter")){ result=5; goto done; }
 }
 if(mcu(0x07,(uint8_t[4]){0,0,0,0},4,"patch_finish")){ result=5; goto done; } printf("  MISC after patch = 0x%08x\n",rgr(0x7c0600f0));
 {uint32_t op=0; mcu(0x10,&op,4,"patch_sem_rel");}
 /* RAM: trailer 36 at end, regions 40 before it */
 const uint8_t*tr=rf+rl-36; uint32_t rn=tr[2]; printf("ram regions=%u\n",rn);
 long off=0; uint32_t override=0,option=0;
 for(uint32_t i=0;i<rn;i++){ const uint8_t*reg=rf+(rl-36)- (rn-i)*40; uint32_t addr=rd_le(reg+16),len=rd_le(reg+20); uint8_t fs=reg[24];
   if(fs&(1<<6)){ off+=len; continue; }
   if(fs&(1<<5)) override=addr;
   uint32_t mode=gen_mode(fs,0);
   printf(" ram reg%u addr=0x%x len=%u fs=0x%x mode=0x%x\n",i,addr,len,fs,mode);
   uint32_t cid=(addr==0x200000u||addr==0x900000u)?0x05u:0x01u; uint32_t req[3]={addr,len,mode}; if(mcu(cid,req,12,"init")){ result=5; goto done; }
   if(scatter(rf+off,len,"scatter")){ result=5; goto done; } off+=len;
 }
 if(argc>4&&strcmp(argv[4],"noover")==0){override=0;option=0;} else { if(override) option|=1u; }
 printf("  MISC after ram = 0x%08x\n",rgr(0x7c0600f0)); printf("ram start override=0x%x option=0x%x\n",override,option);
 {uint32_t req[2]={option,override}; mcu(0x02,req,8,"fw_start");}
 {int rd=0;for(int t=0;t<1000;t++){uint32_t v=rgr(0x7c0600f0);if((v&3)==3){rd=1;printf("N9_RDY=1 at %dms reg=0x%08x\n",t*10,v);break;}usleep(10000);} if(!rd) io_error=1; if(!rd)printf("N9 timeout reg(0x7c0600f0)=0x%08x\n",rgr(0x7c0600f0));}
 printf("final HOST=0x%08x\n",rr(0xd4200));
 result=10;
 if(io_error) goto done;
 firmware_ready=1;
 event_trace=1;
 if(mcu_ce(0x0004008au,NULL,0,"capab") || !unicast_addr(MYMAC)){
     puts("未取得有效的本机地址，停止"); goto done;
 }
 if(stop_requested(0))goto done;
 if(do_scan(1)){ puts("扫描请求未提交"); goto done; }
 uint64_t scan_start=probe_time();
 int system_scan=online && !pin && (!strcmp(argv[6],"online") || requested_band>=0);
 int fast_scan=0,scan_polls=0,poll_limit=scan_poll_limit(requested_channel);
 for(;scan_polls<poll_limit && !io_error && !stop_requested(scan_polls);){
     pump(NULL);
     scan_polls++;
     if(!io_error && scan_target_ready(&selected,prefer_known?preferred_address:NULL,system_scan,scan_polls,requested_channel)){
         fast_scan=!stop_requested(0);
         break;
     }
     usleep(1000);
 }
 scanning=0;
 uint64_t scan_end=probe_time();
 printf("MTK_SCAN_WAIT mode=%s preferred=%d early=%d polls=%d elapsed_us=%lld\n",
        listing?"list":online?argv[6]:"other",prefer_known,fast_scan,scan_polls,
        scan_end>=scan_start?(long long)(scan_end-scan_start):-1LL);
 printf("扫描 %s 管理帧=%u 目标帧=%u 有效=%u RX=%u/%u/%u\n",
        g_target,scan_frames,target_frames,selected.valid,cursor[0],cursor[1],cursor[2]);
 /* 扫描结束后必须取消硬件扫描：否则固件继续在其它信道扫描，
  * 切到目标信道后收不到任何数据帧（实测：监听 3.5s 内零帧）。*/
 int cancel_status=mcu_ce(0x0004001bu,NULL,0,"cancel_scan");
 pump_sleep(200);
 if(stop_requested(0)){result=34;goto done;}
 if(cancel_status || io_error){puts("扫描取消提交或接收失败，停止切换信道");result=10;goto done;}
 if(listing){
     result=0;
     goto done;
 }
 if(stopping || !selected.valid || io_error){ result=11; goto done; }
 if(online && selected.protected_network && !g_wpa2_mode){puts("暂不支持加密网络");result=33;goto done;}
 if(argc==6){ printf("仅扫描完成，信道=%u\n",selected.channel); result=0; goto done; }
 /* 空闲态下固件往往不再向主机送帧：打开 sniffer(monitor) 让 RX 继续工作，
  * 否则切到目标信道后 3.5 秒只前进 1 帧（实测）。*/
 { struct sniffer_req sn; memset(&sn,0,sizeof sn); sn.tag=0; sn.len=8; sn.enable=1; sn.band_idx=0;
   printf("  [sniffer] enable=1 (band0)\n");
   printf("  rc=%d\n", mcu_uni2(0x00020024u,7,&sn,sizeof sn,"sniffer_on")); }
 pump_sleep(50);
 rx_refill_data();
 /* 扫描后固件通常会重设 RX 过滤：再次清零 RFCR，否则切到目标信道后一帧也收不到 */
 { uint32_t r0=0x820f5000u, r1=0x820e5000u;
   printf("  [scan后] RFCR band0=0x%08x band1=0x%08x -> 清零\n", rgr(r0), rgr(r1));
   wr(rg(r0),0); wr(rg(r1),0);
   printf("  [scan后] RFCR now  band0=0x%08x band1=0x%08x\n", rgr(r0), rgr(r1)); }
 if(io_error || !selected.valid){
     puts("没有找到匹配的有效双频目标，停止"); result=11; goto done;
 }
 const uint8_t *ap=selected.addr;
 if(online && getenv("MTK_SESSION_REPORT"))
    dprintf(4,"%02x:%02x:%02x:%02x:%02x:%02x\n",ap[0],ap[1],ap[2],ap[3],ap[4],ap[5]);
 unsigned ch=selected.channel;
 int band=radio_band(ch);
 if(band<0){result=11;goto done;}
 printf("MTK_RADIO band=%s channel=%u width=20 rcpi=%u\n",band?"5":"2.4",ch,selected.rcpi);
 printf("目标=%02x:%02x:%02x:%02x:%02x:%02x 信道=%u\n",
        ap[0],ap[1],ap[2],ap[3],ap[4],ap[5],ch);

 result=12;
 if(set_rx_path(ch,band) || set_channel(ch,band) || io_error) goto done;
 pump(NULL);
 listening=1;
 unsigned listen_last_didx=rr(0xd4520+12), listen_stall_ms=0;
 int listen_nudged=0;
 for(int t=0;t<3500 && !seen && !io_error && !stop_requested(t);t++){
     pump(NULL); usleep(1000);
     unsigned cur_didx=rr(0xd4520+12);
     if(cur_didx!=listen_last_didx){ listen_last_didx=cur_didx; listen_stall_ms=0; }
     else listen_stall_ms++;
     if(listen_stall_ms==1000 && !listen_nudged){
         listen_nudged=1;
         uint32_t cidx2=rr(0xd4520+8), glo=rr(GLO);
         uint32_t rf0=rgr(0x820f5000u), rf1=rgr(0x820e5000u), arb=rgr(0x820f3080u);
         printf("MTK_RX_STALL t=%d didx=%u cidx=%u cursor=%u glo=0x%08x rfcr0=0x%08x rfcr1=0x%08x arb=0x%08x\n",
                t,cur_didx,cidx2,cursor[2],glo,rf0,rf1,arb);
         if(rf0 || rf1){ wr(rg(0x820f5000u),0); wr(rg(0x820e5000u),0); }
         if(arb&0x300u) wr(rg(0x820f3080u),arb&~0x300u);
         unsigned want_cidx=(cursor[2]+255u)&255u;
         if(cursor[2]==cur_didx && !(DDATA[4*cursor[2]+1]>>31) && cidx2!=want_cidx)
             wr(0xd4520+8,want_cidx);
         struct sniffer_req sn={0}; sn.tag=0; sn.len=8; sn.enable=1; sn.band_idx=0;
         (void)mcu_uni2(0x00020024u,7,&sn,sizeof sn,"sniffer_nudge");
     }
     if(t%500==0) printf("   [监听%4dms] DIDX2=%u cursor2=%u io_error=%d\n", t, cur_didx, cursor[2], io_error);
 }
 listening=0;
 { unsigned tot=0; for(int i=0;i<32;i++) tot+=mtk_dbg_kind[i];
   printf("[pump统计] 累计消费=%u 分布:", tot);
   for(int i=0;i<32;i++) if(mtk_dbg_kind[i]) printf(" kind%d=%u", i, mtk_dbg_kind[i]);
   printf("\n"); }
 if(!seen || io_error){ puts("切换后未再次确认同一目标，停止"); result=13; goto done; }
 puts("目标信道复核通过");
 if(!online && strcmp(argv[6],"join")!=0){ result=0; goto done; }
 result=14;
 /* HAL 顺序：先登记 BSS/信道上下文(bss_info/rlm)，再登记 peer(sta_rec)。
  * 顺序颠倒时固件常不回应 STA_REC（实测：无匹配回执）。*/
 if(bss_connect(ap,ch,band) || bss_rlm(ch,band) || io_error) goto done;
 /* sta_rec 失败不阻断：先看 auth 是否能有回应（固件可能已由 bss_connect 建好 WTBL）
  * MTK_NOSTA=1 时整条 SKIP：实测这条命令会让固件进入 0xf0 事件风暴
  * （3 秒内 ~1390 条），之后 MCU 命令通道不再应答，收尾的停机命令也就发不进去。*/
 int station=0;
 if(!getenv("MTK_STA")){
   puts("跳过 STA_REC_UPDATE（默认；MTK_STA=1 才发送这条实测会让固件刷 0xf0 风暴的报文）");
 } else {
   station=sta_rec_peer(ap);
   if(io_error || (station && station!=-1))goto done;
   if(station==-1)puts("站点命令回执超时，仅以认证和关联响应继续验证");
 }
 g_wcid=1; g_rate=band?0x4b:0; g_txstatus=1;
 if(g_wpa2_mode){
   if(wpa2_init(&g_wpa2,selected.name,selected.len,g_psk,MYMAC,ap,g_rsn_group)){
     memset(g_psk,0,sizeof g_psk); puts("WPA2 密钥派生失败"); result=41; goto done;
   }
   memset(g_psk,0,sizeof g_psk);
 }
 pump(NULL);
 result=15;
 int auth=exchange_management(ap,0xb0);
 if(auth!=1){if(menu_stop && !auth)result=35;goto done;}
 result=16;
 pump(NULL);
 int assoc=exchange_management(ap,0x10);
 if(assoc!=1){if(menu_stop && !assoc)result=36;goto done;}
 printf("关联响应成功，关联编号=%u。\n",association_id);
 if(g_wpa2_mode){
   lease_active=1;
   result=run_wpa2_handshake();
   lease_active=0;
   if(result)goto done;
 }
 result=run_lease(ap,online);
 if(!result && online && !stop_requested(0) && !io_error)result=run_online(!strcmp(argv[6],"online"));
done:
 if(stop_requested(0) && !io_error && !tx_stalled)result=0;
 if(io_error)result=17;
  if(tx_stalled)result=24;
 if(firmware_ready && !io_error){
   if(tx_stalled){ puts("MTK_CLEANUP skipped_mcu=1 reason=tx_stalled"); goto hardware_cleanup; }
    if(association_id && !disconnected){
     do_deauth(selected.addr);
     usleep(20000);
   }
   if(tx_stalled){ puts("MTK_CLEANUP skipped_mcu=1 reason=tx_stalled"); goto hardware_cleanup; }
   /* 普通固件收尾照 HAL mwx_stop() 的顺序：撤 BSS → 关 MAC → 深睡眠（KeepFullPwr 0）。
    * 不能发 NIC_POWER_CTRL：mt76_connac_mcu_restart 只在重下固件时用，
    * 实测它会把 MCU 直接停死，下一轮 LPCTL 拿不回所有权（bit2 恒 1）。
    * 深睡眠才是可唤醒的挂起态：下一轮 lpctl CLR_OWN 就能把固件叫醒。*/
   for(int i=0;i<64;i++){ if(!pump(NULL)) break; }      /* 先排空事件，回执才不会被淹没 */
   struct dev_info_req d; memset(&d,0,sizeof d);
   d.tag=0; d.len=12; d.active=0; memcpy(d.omac,MYMAC,6);
   int r1=mcu_uni2(0x00020001u,7,&d,sizeof d,"dev_remove");
   int r2=mcu_ce(0x000046edu,(uint8_t[4]){0,0,0,0},4,"mac_off");
   struct connac_cfg c; memset(&c,0,sizeof c);
   snprintf((char*)c.data,sizeof c.data,"KeepFullPwr 0");
   int r3=mcu_ce(0x000400cau,&c,sizeof c,"deep_sleep_on");
   printf("退出：撤BSS=%d 关MAC=%d 深睡眠=%d 状态=0x%08x\n",r1,r2,r3,rgr(0x7c0600f0));
   if((r1==-2 || r2==-2 || r3==-2) && (!result || menu_stop))result=23;
   if(result==40 && (r1 || r2 || r3))result=23;
 }
hardware_cleanup:
 rmw(GLO,0,0x5u);
 for(int i=0;i<500 && (rr(GLO)&10);i++)usleep(1000);
 if((rr(GLO)&10) && (!result || menu_stop))result=24;
 buslead(0);
cleanup:
 if(tx_stalled)result=24;
 if(menu_stop && stop_requested(0) && result!=23 && result!=24)result=34;
 if(io_error)result=17;
 int release_errors=dma_release_all();
 tx_result_report();
 if(release_errors && (result==0 || result==34 || menu_stop))result=24;
 int close_error=IOServiceClose(C)!=KERN_SUCCESS;
 if(close_error && menu_stop)result=24;
 if(tx_stalled && !io_error && !release_errors && !close_error)
   dprintf(4,"MTK_SESSION_TX_STALL safe=1 dma_release=ok mcu_cleanup=skipped ownership=unproven\n");
 IOObjectRelease(svc);
 printf("结束，返回值=%d release_errors=%d\n",result,release_errors);
 free(pf); free(rf);
 return result;
}
