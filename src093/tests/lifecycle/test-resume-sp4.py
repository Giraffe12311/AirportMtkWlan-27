"""Exercise the actual SP5 recovery methods against retained/lost/failing hardware."""
from pathlib import Path
import os, shlex, subprocess

r=Path(__file__).resolve().parents[2]
s=(r/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
a=s.index('static bool\nmwx_resume_rings_valid(')
body=s[a:s.index('\nvoid MtkMwx::pollInterrupts()',a)]
a=s.index('void\nmwx_queue_reset(')
queue_body=s[a:s.index('\n}\n',a)+2]
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <map>
#include <set>
#include <vector>
using IOReturn=int;
constexpr int kIOReturnSuccess=0,kIOReturnNotReady=1,kIOReturnNoDevice=2,kIOReturnTimeout=3,kIOReturnError=4;
constexpr int MT_PACKET_ID_FIRST=3,IFF_RUNNING=0x40,kIOPCIConfigVendorID=0;
constexpr unsigned MT_DMA_DESC_BASE=0,MT_DMA_RING_SIZE=4,MT_DMA_CPU_IDX=8,MT_DMA_DMA_IDX=12;
constexpr unsigned MT_CONN_ON_MISC=0x10000,MT_TOP_MISC2_FW_N9_RDY=3,MT_WFDMA0_HOST_INT_ENA=0x10004,MT_WFDMA0_GLO_CFG=0x10008;
constexpr unsigned MT_WFDMA0_GLO_CFG_TX_DMA_EN=1,MT_WFDMA0_GLO_CFG_RX_DMA_EN=2,MT_WFDMA0_GLO_CFG_TX_DMA_BUSY=4,MT_WFDMA0_GLO_CFG_RX_DMA_BUSY=8;
constexpr unsigned MT_PCIE_MAC_INT_ENABLE=0x1000c,MT_MCU2HOST_SW_INT_ENA=0x10010,MT_MCU_CMD_WAKE_RX_PCIE=16,MWX_FLAG_SCANNING=1,MWX_FLAG_BGSCAN=2;
#define MWX_LOG(...) ((void)0)
#define MWX_DEV_LOG(...) ((void)0)
#define nitems(a) (sizeof(a)/sizeof(a[0]))
#define KASSERT assert
#define htole32(x) (x)
constexpr unsigned MT_DMA_CTL_DMA_DONE=0x80000000;
constexpr int BUS_DMASYNC_PREWRITE=1,BUS_DMASYNC_POSTWRITE=2,BUS_DMASYNC_POSTREAD=4;
using u_int=unsigned;
struct mbuf{int id;};
struct Map{int dm_nsegs=1;size_t dm_mapsize=64;struct{uint64_t ds_addr=0x1000;}dm_segs[1];};
struct Desc{uint32_t buf0,buf1,info,ctrl;};
struct mwx_queue_data{mbuf*md_mbuf=nullptr;void*md_txwi=nullptr;Map*md_map=nullptr;};
using Slot=mwx_queue_data;
struct mwx_queue{Map*mq_map=nullptr;Desc*mq_desc=nullptr;Slot*mq_data=nullptr;unsigned mq_count=4,mq_regbase=0,mq_cons=0,mq_prod=0;int mq_wakeme=0;mbuf*mq_partial=nullptr,*mq_partial_tail=nullptr;bool mq_partial_discard=false;unsigned mq_rx_frame_segs=0;};
struct Token{Map*mt_map=nullptr;bool mt_busy=false;mbuf*mt_mbuf=nullptr;};
struct TokenPool{Map*mt_map=nullptr;Desc*mt_desc=nullptr;Token*mt_data=nullptr;unsigned mt_count=8;};
struct Intr{bool enabled=false;void enable(){enabled=true;}void disable(){enabled=false;}};
struct Handle{Intr*intr;void*workloop;};
using pci_intr_handle_t=Handle*;
struct Wait{mbuf*mcu_m=nullptr;unsigned mcu_cmd=0,mcu_int=0;};
struct mwx_softc{void*sc_memh=(void*)1;void*sc_dmat=nullptr;bool sc_fw_stop_pending=false,sc_detaching=false,sc_suspended=true,sc_quiescing=true,sc_fw_loaded=true,sc_resetting=false,sc_intr_active=false;void*sc_ih=nullptr;struct{struct{int if_flags=0;}ic_if;}sc_ic;
 mwx_queue sc_txq,sc_txmcuq,sc_txfwdlq,sc_rxq,sc_rxmcuq,sc_rxfwdlq;TokenPool sc_txwi;Wait sc_mcu_wait[16];int sc_mcu_seq=12,sc_coredump_cnt=1,sc_flags=3,sc_chw_valid=1,sc_wcl_ready_pending=1,sc_ba_start=1,sc_ba_stop=1,sc_txba_start=1,sc_txba_stop=1,sc_preinit_error=0;unsigned sc_intr_mask=0xff;void*sc_nswq=(void*)1;};
bool owned=false;int ownerFail=0,stopFail=0,initFail=0,corruptVerify=0,fwVerifyFail=0,inits=0,resumes=0,reclaims=0,masterEnables=0,readsBeforeOwn=0;std::map<unsigned,uint32_t>regs;std::set<mbuf*>freed;
struct Device{bool master=false,memory=false;int vendor=0x14c3;int configRead16(int){return vendor;}void setMemoryEnable(bool x){memory=x;}void setBusMasterEnable(bool x){master=x;if(x){assert(!(regs[MT_WFDMA0_GLO_CFG]&12));++masterEnables;}}};
struct PCI{Device*pa_tag;};
class MtkMwx{public:mwx_softc*com=nullptr;PCI*pci=nullptr;bool taskQueueOwned=true;int lastResumeFail=0;IOReturn resumeHardware();void abandonResume();};
void*systq=(void*)2;
void m_freem(mbuf*m){assert(m&&freed.insert(m).second);}
void bus_dmamap_sync(void*,Map*,size_t,size_t,int){}
void bus_dmamap_unload(void*,Map*){}
void mwx_txwi_put(mwx_softc*,Token*t){assert(t->mt_busy);if(t->mt_mbuf){m_freem(t->mt_mbuf);t->mt_mbuf=nullptr;}t->mt_busy=false;++reclaims;}
void mwx_amsdu_flush(mwx_softc*){}
void taskq_resume(void*){++resumes;}
template<class Ifp> void mwx_stop(Ifp*ifp){ifp->if_flags&=~IFF_RUNNING;}
uint32_t mwx_read(mwx_softc*,unsigned reg){if(!owned){++readsBeforeOwn;return 0;}return regs[reg];}
void mwx_write(mwx_softc*,unsigned reg,unsigned val){regs[reg]=val;}
void mwx_set(mwx_softc*,unsigned reg,unsigned val){regs[reg]|=val;}
int mwx_mcu_drv_pmctrl(mwx_softc*){if(ownerFail)return ownerFail;owned=true;return 0;}
int mwx_dma_disable(mwx_softc*,int force){assert(force==1);regs[MT_WFDMA0_GLO_CFG]=stopFail?4:0;return stopFail;}
void set_rings(mwx_softc*sc){mwx_queue*qs[]={&sc->sc_txq,&sc->sc_txmcuq,&sc->sc_txfwdlq,&sc->sc_rxq,&sc->sc_rxmcuq,&sc->sc_rxfwdlq};for(auto q:qs){regs[q->mq_regbase+MT_DMA_DESC_BASE]=(uint32_t)q->mq_map->dm_segs[0].ds_addr;regs[q->mq_regbase+MT_DMA_RING_SIZE]=q->mq_count;regs[q->mq_regbase+MT_DMA_CPU_IDX]=0;regs[q->mq_regbase+MT_DMA_DMA_IDX]=0;}}
Device*activeDevice=nullptr;Intr*activeIntr=nullptr;
int mwx_init_hardware(mwx_softc*sc){assert(sc->sc_quiescing&&!sc->sc_suspended&&!sc->sc_fw_loaded);assert(resumes==0&&!activeIntr->enabled&&activeDevice->master);assert(regs[MT_WFDMA0_GLO_CFG]==0);++inits;
 set_rings(sc);regs[MT_CONN_ON_MISC]=fwVerifyFail?0:3;if(corruptVerify)regs[sc->sc_txmcuq.mq_regbase]=0;regs[MT_WFDMA0_GLO_CFG]=3;return initFail;}
struct Fixture{mwx_softc sc;MtkMwx hal;Device dev;PCI pci{&dev};Intr intr;Handle ih{&intr,(void*)1};Map maps[7];Desc desc[7][8];Slot slots[6][4];Token tokens[8];mbuf m[3]{{1},{2},{3}};
 Fixture(){owned=false;ownerFail=stopFail=initFail=corruptVerify=fwVerifyFail=inits=resumes=reclaims=masterEnables=readsBeforeOwn=0;regs.clear();freed.clear();activeDevice=&dev;activeIntr=&intr;hal.com=&sc;hal.pci=&pci;sc.sc_ih=&ih;
 mwx_queue*qs[]={&sc.sc_txq,&sc.sc_txmcuq,&sc.sc_txfwdlq,&sc.sc_rxq,&sc.sc_rxmcuq,&sc.sc_rxfwdlq};
 for(int i=0;i<6;++i){maps[i].dm_segs[0].ds_addr=0x1000*(i+1);qs[i]->mq_map=&maps[i];qs[i]->mq_desc=desc[i];qs[i]->mq_data=slots[i];qs[i]->mq_regbase=i*0x100;for(auto&slot:slots[i])slot.md_map=&maps[i];}
 maps[6].dm_mapsize=sizeof(desc[6]);sc.sc_txwi={&maps[6],desc[6],tokens,8};for(auto&t:tokens)t.mt_map=&maps[6];tokens[3].mt_busy=true;tokens[3].mt_mbuf=&m[0];sc.sc_mcu_wait[2].mcu_m=&m[1];regs[MT_CONN_ON_MISC]=3;
 }
 void safeFailure(){assert(!dev.master&&!intr.enabled&&resumes==0&&sc.sc_suspended&&sc.sc_quiescing);}
};
'''
post=r'''
int main(){
 {Fixture f;owned=true;auto q=&f.sc.sc_txq;q->mq_cons=2;q->mq_prod=3;q->mq_wakeme=1;q->mq_data[0].md_txwi=&f.tokens[3];q->mq_data[1].md_mbuf=&f.m[2];mwx_queue_reset(&f.sc,q);assert(!q->mq_data[0].md_txwi&&!q->mq_data[1].md_mbuf&&!q->mq_wakeme&&q->mq_cons==0&&q->mq_prod==0&&freed.size()==1);mwx_queue_reset(&f.sc,q);assert(freed.size()==1);}
 {Fixture f;set_rings(&f.sc);assert(f.hal.resumeHardware()==0);assert(inits==0&&resumes==2&&readsBeforeOwn==0&&f.intr.enabled&&!f.sc.sc_suspended&&!f.sc.sc_quiescing);assert(freed.empty());}
 {Fixture f;assert(f.hal.resumeHardware()==0);assert(inits==1&&resumes==2&&reclaims==1&&freed.size()==2&&f.sc.sc_fw_loaded&&readsBeforeOwn==0);assert(f.sc.sc_mcu_seq==0&&f.sc.sc_flags==0);for(int cycle=0;cycle<3;cycle++){f.sc.sc_suspended=f.sc.sc_quiescing=true;f.intr.enabled=false;f.dev.master=false;regs.clear();regs[MT_CONN_ON_MISC]=0;owned=false;resumes=0;assert(f.hal.resumeHardware()==0);assert(resumes==2&&freed.size()==2);}}
 {Fixture f;set_rings(&f.sc);f.sc.sc_fw_stop_pending=true;assert(f.hal.resumeHardware()==0&&inits==1&&!f.sc.sc_fw_stop_pending);}
 {Fixture f;set_rings(&f.sc);regs[f.sc.sc_txmcuq.mq_regbase]=0;assert(f.hal.resumeHardware()==0&&inits==1);} // RX alone is not enough.
 {Fixture f;set_rings(&f.sc);regs[MT_CONN_ON_MISC]=0;assert(f.hal.resumeHardware()==0&&inits==1);}
 {Fixture f;f.sc.sc_rxq.mq_map=nullptr;assert(f.hal.resumeHardware()==kIOReturnNotReady);f.safeFailure();assert(inits==0&&masterEnables==0);}
 {Fixture f;f.maps[0].dm_segs[0].ds_addr=0x100000000ull;assert(f.hal.resumeHardware()==kIOReturnNotReady);f.safeFailure();}
 {Fixture f;f.slots[0][0].md_map=nullptr;assert(f.hal.resumeHardware()==kIOReturnNotReady);f.safeFailure();}
 {Fixture f;f.tokens[4].mt_mbuf=&f.m[2];assert(f.hal.resumeHardware()==kIOReturnNotReady);f.safeFailure();}
 {Fixture f;f.dev.vendor=0xffff;assert(f.hal.resumeHardware()==kIOReturnNoDevice);f.safeFailure();}
 {Fixture f;ownerFail=35;assert(f.hal.resumeHardware()==kIOReturnTimeout);f.safeFailure();}
 {Fixture f;regs[MT_CONN_ON_MISC]=0xffffffff;assert(f.hal.resumeHardware()==kIOReturnNoDevice);f.safeFailure();}
 {Fixture f;stopFail=35;assert(f.hal.resumeHardware()==kIOReturnTimeout);f.safeFailure();assert(inits==0&&freed.empty());}
 {Fixture f;initFail=35;assert(f.hal.resumeHardware()==kIOReturnError);f.safeFailure();assert(inits==1&&f.sc.sc_fw_loaded==false&&regs[MT_WFDMA0_GLO_CFG]==0);}
 {Fixture f;corruptVerify=1;assert(f.hal.resumeHardware()==kIOReturnError);f.safeFailure();}
 {Fixture f;fwVerifyFail=1;assert(f.hal.resumeHardware()==kIOReturnError);f.safeFailure();}
 {Fixture f;f.sc.sc_ic.ic_if.if_flags=IFF_RUNNING;assert(f.hal.resumeHardware()==0&&inits==1);}
 {Fixture f;f.sc.sc_quiescing=false;assert(f.hal.resumeHardware()==0&&inits==1);}
 {Fixture f;f.sc.sc_suspended=false;assert(f.hal.resumeHardware()==0&&inits==0&&masterEnables==0&&resumes==0);}
 {Fixture f;f.sc.sc_fw_stop_pending=true;f.hal.abandonResume();assert(!f.sc.sc_fw_stop_pending&&!f.sc.sc_fw_loaded&&!f.sc.sc_resetting);}
 {Fixture f;owned=true;f.sc.sc_rxq.mq_partial=&f.m[2];f.sc.sc_rxq.mq_partial_tail=&f.m[2];f.sc.sc_rxq.mq_rx_frame_segs=1;mwx_queue_reset(&f.sc,&f.sc.sc_rxq);assert(!f.sc.sc_rxq.mq_partial&&!f.sc.sc_rxq.mq_rx_frame_segs&&freed.size()==1);mwx_queue_reset(&f.sc,&f.sc.sc_rxq);assert(freed.size()==1);}
 puts("PASS actual SP5 recovery: ownership-first retained resume, lost-ring/firmware reload, all-ring verification, repeated cycles, no duplicate frees, invalid mappings, inaccessible PCI, stop/init/verification failures and producer/DMA isolation.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+queue_body+body+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'));flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
