#ifndef MTK_GATEWAY_TIME_H
#define MTK_GATEWAY_TIME_H
#include "link.h"

struct gateway_probe {
    uint32_t key;
    uint64_t read_us, fetched_us;
    uint64_t status_us, reply_us;
    unsigned pid, errors;
    uint32_t rate;
};

enum { PROBE_FIRST=16, PROBE_END=128, PROBE_SLOTS=64 };

static int gateway_status(struct gateway_probe *probe,unsigned pid,uint32_t word,uint64_t now){
    if(pid<PROBE_FIRST || pid>=PROBE_END || probe->pid!=pid || probe->status_us ||
       (!probe->read_us && !probe->reply_us))return 0;
    uint64_t start=probe->reply_us?probe->reply_us:probe->read_us;
    if(now<start || now-start>30000000)return 0;
    probe->status_us=now;
    probe->errors=(word>>16)&7;
    probe->rate=word&0x3fff;
    return probe->reply_us?2:1;
}

static int gateway_echo(const uint8_t *ip,size_t size,const uint8_t router[4],
                        int request,uint32_t *key){
    if(size<28 || ip[0]>>4!=4 || ip[9]!=1 || (net16(ip+6)&0x3fff) ||
       net16(ip+2)!=size || memcmp(ip+(request?16:12),router,4))return 0;
    size_t offset=(ip[0]&15)*4;
    if(offset<20 || offset+8>size || ip[offset]!=(request?8:0) || ip[offset+1])return 0;
    *key=net32(ip+offset+4);
    return 1;
}

static int gateway_elapsed(struct gateway_probe *probe,uint32_t key,uint64_t now,
                           uint64_t *local,uint64_t *after){
    if(probe->key!=key || !probe->read_us || probe->fetched_us<probe->read_us ||
       now<probe->fetched_us || now-probe->read_us>30000000)return 0;
    *local=probe->fetched_us-probe->read_us;
    *after=now-probe->fetched_us;
    probe->read_us=0;
    return 1;
}
#endif
