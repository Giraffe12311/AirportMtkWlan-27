#ifndef MTK_REVIEW_H
#define MTK_REVIEW_H
#include <stdint.h>
#include <string.h>
/* 20 MHz primary channels across 2.4 GHz (1-13) and 5 GHz (36-64, 149-165). */
static const uint8_t radio_channels[]={1,2,3,4,5,6,7,8,9,10,11,12,13,
                                       36,40,44,48,52,56,60,64,149,153,157,161,165};
enum { CHANNELS_2G=13, CHANNEL_COUNT=sizeof radio_channels };
static int radio_band(unsigned channel){
    for(unsigned i=0;i<CHANNEL_COUNT;i++)
        if(radio_channels[i]==channel)return i<CHANNELS_2G?0:1;
    return -1;
}
static size_t assoc_rates(uint8_t *dst,int band){
    static const uint8_t rates2[]={1,8,0x82,0x84,0x8b,0x96,12,18,24,36,50,4,48,72,96,108};
    static const uint8_t rates5[]={1,8,0x8c,18,0x98,36,0xb0,72,96,108};
    if(band!=0 && band!=1)return 0;
    size_t len=band?sizeof rates5:sizeof rates2;
    memcpy(dst,band?rates5:rates2,len);
    return len;
}
struct network {
    uint8_t addr[6], name[32], len, channel, valid;
    uint8_t protected_network,rcpi;
};
static unsigned le16r(const uint8_t *p) { return p[0] | ((unsigned)p[1]<<8); }
static uint32_t le32r(const uint8_t *p) { return le16r(p) | ((uint32_t)le16r(p+2)<<16); }
static int unicast_addr(const uint8_t *p) {
    static const uint8_t zero[6]={0};
    return !(p[0]&1) && memcmp(p,zero,6)!=0;
}
static int parse_bssid(const char *text,uint8_t address[6]){
    if(!text || strlen(text)!=17)return 0;
    const char *digits="0123456789abcdefABCDEF";
    for(unsigned index=0;index<6;index++){
        if(index && text[3*index-1]!=':')return 0;
        unsigned value=0;
        for(unsigned part=0;part<2;part++){
            const char *digit=strchr(digits,text[3*index+part]);
            if(!digit)return 0;
            unsigned nibble=(unsigned)(digit-digits);
            value=value*16+(nibble>=16?nibble-6:nibble);
        }
        address[index]=(uint8_t)value;
    }
    return unicast_addr(address);
}
static int matches_bssid(const uint8_t *filter,const uint8_t *frame,size_t length){
    return !filter || (length>=22 && !memcmp(filter,frame+16,6));
}
static unsigned scan_dwell_ms(int nchan){
    return nchan==1?400u:250u;
}
static unsigned scan_min_dwell_ms(int nchan){
    return nchan==1?300u:220u;
}
static int scan_poll_limit(unsigned requested_channel){
    return requested_channel?2000:15000;
}
static int scan_target_ready(const struct network *selected,const uint8_t *preferred,
                             int system_connection,unsigned polls,unsigned requested_channel){
    if(!system_connection || !selected->valid || selected->protected_network ||
       radio_band(selected->channel)<0)return 0;
    if(preferred && !memcmp(selected->addr,preferred,6))return 1;
    return polls>=(requested_channel?600u:4500u);
}
static int prefer_known_ap(struct network *current,const struct network *candidate,
                           const uint8_t *preferred){
    if(!candidate->valid || candidate->protected_network)return 0;
    if(current->valid && (current->protected_network || current->len!=candidate->len ||
       memcmp(current->name,candidate->name,current->len) ||
       !memcmp(current->addr,preferred,6) || memcmp(candidate->addr,preferred,6)))return 0;
    *current=*candidate;
    return 1;
}
static int prefer_retry_candidate(struct network *current,const struct network *candidate,
                                  const uint8_t *previous){
    if(!candidate->valid || candidate->protected_network)return 0;
    if(current->valid && (!previous || current->protected_network ||
       memcmp(current->addr,previous,6) || !memcmp(candidate->addr,previous,6) ||
       current->len!=candidate->len || memcmp(current->name,candidate->name,current->len)))return 0;
    *current=*candidate;
    return 1;
}
/* 只接收本轮支持的信道。每帧独立解析，信息不全时不猜测。 */
static int choose_network(struct network *dst,const uint8_t *f,size_t n,const char *target) {
    if(dst->valid || n<36 || (f[0]!=0x80 && f[0]!=0x50) || (f[1]&0x47) ||
       !unicast_addr(f+16) || memcmp(f+10,f+16,6)) return 0;
    struct network a={0};
    a.protected_network=(f[34]&0x10)!=0;
    for(size_t i=36;i<n;){
        if(n-i<2) return 0;
        unsigned id=f[i++], len=f[i++];
        if(len>n-i) return 0;
        if(id==0){
            if(!len || len>32 || a.len) return 0;
            a.len=(uint8_t)len;
            memcpy(a.name,f+i,len);
        } else if(id==48 || (id==221 && len>=4 && !memcmp(f+i,"\x00\x50\xf2\x01",4))){
            a.protected_network=1;
        } else if(id==3 || id==61){
            if(len!=(id==3?1:22) || radio_band(f[i])<0 ||
               (a.channel && a.channel!=f[i])) return 0;
            a.channel=f[i];
        }
        i+=len;
    }
    if(!a.channel || !a.len || (target && (strlen(target)!=a.len || memcmp(target,a.name,a.len)))) return 0;
    memcpy(a.addr,f+16,6);
    a.valid=1;
    *dst=a;
    return 1;
}
static int rcpi_to_dbm(uint8_t rcpi){
    return rcpi?(int)(rcpi/2)-110:0;
}
static int add_network_rcpi(struct network *list,size_t *count,size_t capacity,
                            const uint8_t *frame,size_t length,uint8_t rcpi){
    struct network item={0};
    if(!choose_network(&item,frame,length,NULL) || memchr(item.name,0,item.len))return 0;
    item.rcpi=rcpi;
    for(size_t index=0;index<*count;index++){
        struct network *other=&list[index];
        if(other->channel==item.channel && other->len==item.len && other->protected_network==item.protected_network &&
           !memcmp(other->name,item.name,item.len)){
            if(rcpi>other->rcpi)other->rcpi=rcpi;
            return 0;
        }
    }
    if(*count>=capacity)return 0;
    list[(*count)++]=item;
    return 1;
}
static int add_network(struct network *list,size_t *count,size_t capacity,
                       const uint8_t *frame,size_t length){
    return add_network_rcpi(list,count,capacity,frame,length,0);
}
static int scan_packet(struct network *a,const uint8_t *p,size_t n,const char *target) {
    if(n<92 || le16r(p)!=n || (le32r(p)>>27)!=7 || !(p[2]&1)) return 0;
    return choose_network(a,p+56,n-56,target);
}
/* 返回零表示无关，正数表示成功，负数保存拒绝码。 */
static int management_result(const uint8_t *f,size_t n,const struct network *a,
                             const uint8_t *local,unsigned want) {
    if(!a->valid || n<30 || f[0]!=want || (f[1]&0x47) ||
       memcmp(f+4,local,6) || memcmp(f+10,a->addr,6) || memcmp(f+16,a->addr,6)) return 0;
    if(want==0xb0 && (le16r(f+24)!=0 || le16r(f+26)!=2)) return 0;
    if(want!=0xb0 && want!=0x10) return 0;
    int status=(int)le16r(f+(want==0xb0?28:26));
    return status?-status:1;
}
static size_t frame_offset(const uint8_t *p,size_t n) {
    if(n<24) return 0;
    uint32_t a=le32r(p+4),b=le32r(p+8);
    if((a&((1u<<25)|(1u<<27))) || (b&(1u<<13))) return 0;
    size_t words=6+4*((a>>14)&1)+4*((a>>11)&1)+2*((a>>12)&1)+2*((a>>13)&1);
    if((a&(1u<<13)) && (a&(1u<<15))) words+=18;
    size_t off=words*4+2*((b>>14)&3);
    return off+24<=n?off:0;
}
/* Group 3 carries RCPI in word 1. Monitor descriptors override it in group 5. */
static uint8_t rx_rcpi(const uint8_t *p,size_t n){
    size_t off=frame_offset(p,n);
    if(!off)return 0;
    unsigned kind=le32r(p)>>27;
    if(kind!=2 && !(kind==7 && (p[2]&1) && off==56 && le16r(p)==n))return 0;
    uint32_t groups=le32r(p+4);
    if(!(groups&(1u<<13)))return 0;
    size_t pos=24+16*((groups>>14)&1)+16*((groups>>11)&1)+8*((groups>>12)&1);
    pos+=(groups&(1u<<15))?32:4;
    if(pos+4>off)return 0;
    uint8_t best=0;
    for(unsigned i=0;i<2;i++)if(p[pos+i]<=220 && p[pos+i]>best)best=p[pos+i];
    return best;
}
static int prefer_signal(struct network *current,const struct network *candidate,
                         const uint8_t *preferred,const uint8_t *previous){
    if(!current->valid || !candidate->valid || current->protected_network ||
       candidate->protected_network || candidate->rcpi<=current->rcpi ||
       current->len!=candidate->len || memcmp(current->name,candidate->name,current->len) ||
       (preferred && !memcmp(current->addr,preferred,6)) ||
       (previous && !memcmp(candidate->addr,previous,6)))return 0;
    *current=*candidate;
    return 1;
}
static size_t status_count(const uint8_t *p,size_t n) {
    if(n<40 || (le32r(p)>>27)!=0 || le16r(p)!=n || (n-8)%32) return 0;
    return (n-8)/32;
}
static uint32_t status_word(const uint8_t *p,size_t i) {
    return le32r(p+8+32*i);
}
static unsigned next_slot(unsigned i,unsigned count) { return (i+1)%count; }
enum command_kind { BOOT_CMD, UNI_CMD, EXT_CMD, CAP_CMD, OTHER_CMD };
struct pending { enum command_kind kind; unsigned seq,id; int result; };
static int read_local(const uint8_t *p,size_t n,uint8_t *mac) {
    if(n<40) return 0;
    size_t pos=40;
    for(unsigned i=0;i<le16r(p+36);i++){
        if(n-pos<8) return 0;
        unsigned tag=le32r(p+pos),len=le32r(p+pos+4);
        pos+=8;
        if(len>n-pos) return 0;
        if(tag==7 && len>=6 && unicast_addr(p+pos)){ memcpy(mac,p+pos,6); return 1; }
        pos+=len;
    }
    return 0;
}
/* 命令响应与扫描、调试日志分流。未知格式不会当成成功。 */
static int command_result(const uint8_t *p,size_t n,struct pending *q,uint8_t *mac) {
    if(!q || n<36 || le16r(p)!=n || (le32r(p)>>27)!=7 || le16r(p+24)!=n-24 ||
       p[29]!=q->seq || p[28]==0xf0 || p[28]==0x0d || p[28]==0x27) return 0;
    switch(q->kind){
    case CAP_CMD: return p[28]==0xec && read_local(p,n,mac);
    case BOOT_CMD: return p[28]==(q->id==0x10?4:q->id==4?3:1);
    case UNI_CMD:
        if(n<44 || p[28]!=1 || p[36]!=q->id) return 0;
        return le32r(p+40)?-1:1;
    case EXT_CMD:
        if(n<44 || p[28]!=0xed || p[32]!=0 || p[36]!=q->id) return 0;
        return le32r(p+40)?-1:1;
    default: return 0;
    }
}
#endif
