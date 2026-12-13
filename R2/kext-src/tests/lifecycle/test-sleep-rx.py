"""Exercise the real RX dequeue body against invalid/power-lost DMA indices."""
from pathlib import Path
import os, shlex, subprocess

root = Path(__file__).resolve().parents[2]
s = (root/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
a = s.index('void\nmwx_dma_rx_dequeue(')
body = s[a:s.index('\n}\n',a)+3]
pre = r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
struct mbuf {int slot;unsigned len=0,total=0;mbuf*next=nullptr;};
struct mbuf_list {int count=0;};
struct Map {unsigned dm_mapsize=1;};
struct mwx_queue_data {mbuf*md_mbuf;Map*md_map;};
struct mwx_desc {uint32_t ctrl;};
struct mwx_queue {unsigned mq_cons=0,mq_count=0,mq_regbase=0;Map*mq_map=nullptr;mwx_queue_data*mq_data=nullptr;mwx_desc*mq_desc=nullptr;};
struct mwx_softc {void*sc_dmat=nullptr;bool sc_suspended=false;};
const int MT_DMA_DMA_IDX=0,BUS_DMASYNC_PREREAD=1,BUS_DMASYNC_POSTREAD=2;
const unsigned MT_DMA_CTL_DMA_DONE=1,MT_DMA_CTL_LAST_SEC0=2;
#define MT_DNA_CTL_SD_GET_LEN0(x) 64
#define le32toh(x) (x)
unsigned reads=0,fixed=1;bool moving=false,replenish=false;mwx_queue_data*data=nullptr;
uint32_t mwx_read(mwx_softc*,unsigned){++reads;return moving?reads%4:fixed;}
void bus_dmamap_sync(void*,Map*m,unsigned,unsigned,int){assert(m);}
void bus_dmamap_unload(void*,Map*m){assert(m);}
void mbuf_setlen(mbuf*m,unsigned n){assert(m);m->len=n;}
void mbuf_pkthdr_setlen(mbuf*m,unsigned n){assert(m);m->total=n;}
unsigned mbuf_len(mbuf*m){return m->len;}unsigned mbuf_pkthdr_len(mbuf*m){return m->total;}
void mbuf_setnext(mbuf*m,mbuf*n){m->next=n;}void m_freem(mbuf*m){assert(m);}
void ml_enqueue(mbuf_list*l,mbuf*m){++l->count;if(replenish)data[m->slot].md_mbuf=m;}
'''
post = r'''
int main(){
 mwx_softc sc;mwx_queue q;mbuf_list list;
 mwx_dma_rx_dequeue(&sc,&q,&list);assert(reads==0);
 Map map;Map maps[4];mbuf buffers[4]={{0},{1},{2},{3}};
 mwx_queue_data slots[4];mwx_desc desc[4];
 for(int i=0;i<4;i++){slots[i]={&buffers[i],&maps[i]};desc[i].ctrl=3;}
 data=slots;q.mq_count=4;q.mq_map=&map;q.mq_data=slots;q.mq_desc=desc;
 sc.sc_suspended=true;mwx_dma_rx_dequeue(&sc,&q,&list);assert(reads==0);sc.sc_suspended=false;
 q.mq_cons=4;mwx_dma_rx_dequeue(&sc,&q,&list);assert(reads==0);q.mq_cons=0;
 fixed=0xffffffff;mwx_dma_rx_dequeue(&sc,&q,&list);assert(reads==1&&list.count==0);
 fixed=4;mwx_dma_rx_dequeue(&sc,&q,&list);assert(list.count==0);
 fixed=1;slots[0].md_map=nullptr;mwx_dma_rx_dequeue(&sc,&q,&list);assert(list.count==0);slots[0].md_map=&maps[0];
 mwx_dma_rx_dequeue(&sc,&q,&list);assert(list.count==1&&q.mq_cons==1&&slots[0].md_mbuf==nullptr);
 // A producer that always advances must still give up the gate after one ring.
 for(int i=0;i<4;i++)slots[i].md_mbuf=&buffers[i];
 q.mq_cons=0;reads=0;list.count=0;moving=replenish=true;
 mwx_dma_rx_dequeue(&sc,&q,&list);assert(list.count==4&&q.mq_cons==0&&reads==5);
 puts("PASS real RX body: missing state, suspended device, invalid consumer/producer, missing DMA map, valid dequeue and bounded continuous producer.");
}
'''
out=Path(__file__).parent/'test-sleep-rx.cpp'
out.write_text(pre+body+post,encoding='utf-8')
exe=out.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'))
flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(out),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
