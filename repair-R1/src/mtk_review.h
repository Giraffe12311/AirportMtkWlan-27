#ifndef MTK_REVIEW_H
#define MTK_REVIEW_H
#include <stdint.h>
#include <string.h>
struct network {
    uint8_t addr[6], name[32], len, channel, valid;
};
static unsigned le16r(const uint8_t *p) { return p[0] | ((unsigned)p[1]<<8); }
static uint32_t le32r(const uint8_t *p) { return le16r(p) | ((uint32_t)le16r(p+2)<<16); }
static int unicast_addr(const uint8_t *p) {
    static const uint8_t zero[6]={0};
    return !(p[0]&1) && memcmp(p,zero,6)!=0;
}
/* 只接收本轮支持的信道。每帧独立解析，信息不全时不猜测。 */
static int choose_network(struct network *dst,const uint8_t *f,size_t n,const char *target) {
    if(dst->valid || n<36 || (f[0]!=0x80 && f[0]!=0x50) || (f[1]&0x47) ||
       !unicast_addr(f+16) || memcmp(f+10,f+16,6)) return 0;
    struct network a={0};
    for(size_t i=36;i<n;){
        if(n-i<2) return 0;
        unsigned id=f[i++], len=f[i++];
        if(len>n-i) return 0;
        if(id==0){
            if(!len || len>32 || a.len) return 0;
            a.len=(uint8_t)len;
            memcpy(a.name,f+i,len);
        } else if(id==3 || id==61){
            if(len!=(id==3?1:22) || f[i]<1 || f[i]>13 ||
               (a.channel && a.channel!=f[i])) return 0;
            a.channel=f[i];
        }
        i+=len;
    }
    if(!a.channel || !a.len || strlen(target)!=a.len || memcmp(target,a.name,a.len)) return 0;
    memcpy(a.addr,f+16,6);
    a.valid=1;
    *dst=a;
    return 1;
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
    case BOOT_CMD: return p[28]==(q->id==0x10?4:1);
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
