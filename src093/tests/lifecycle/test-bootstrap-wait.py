"""Test SP5's actual gated wait code without requiring a Wi-Fi adapter."""
from pathlib import Path
import os, shlex, subprocess

root=Path(__file__).resolve().parents[2]
s=(root/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
a=s.index('struct mwx_mcu_wait_check {')
b=s.index('\nint\nmwx_mcu_wait_resp_int(',a)
body=s[a:b]
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstddef>
using IOReturn=int;
constexpr int kIOReturnSuccess=0,kIOReturnNotReady=1,EINVAL=22,ENXIO=6,EWOULDBLOCK=35,EINTR=4;
constexpr uint32_t kSecondScale=1000000000u;
constexpr unsigned MT_WFDMA0_HOST_INT_STA=0,MT_WFDMA0_HOST_INT_ENA=1,MT_DMA_CPU_IDX=2,MT_DMA_DMA_IDX=3;
#define nitems(a) (sizeof(a)/sizeof(a[0]))
#define MSEC_TO_NSEC(n) (uint64_t(n)*1000000)
#define MWX_DEV_LOG(...) ((void)0)
struct OSObject{};
struct mwx_softc;
using Action=IOReturn(*)(OSObject*,void*,void*,void*,void*);
bool gateHeld=false;
int gates=0,interrupts=0,sleeps=0,mode=0,targetSeq=1;
uint64_t now=0;
struct Loop{IOReturn runAction(Action fn,OSObject*owner,void*arg){assert(!gateHeld);gateHeld=true;++gates;int ret=fn(owner,arg,nullptr,nullptr,nullptr);gateHeld=false;return ret;}};
struct Handle:OSObject{Loop*workloop=nullptr;};
using pci_intr_handle_t=Handle*;
struct Queue{unsigned mq_regbase=0,mq_prod=0,mq_cons=0;};
struct Slot{void*mcu_m=nullptr;};
struct mwx_softc{void*sc_memh=(void*)1;bool sc_suspended=false,sc_detaching=false,sc_fw_loaded=false;Handle*sc_ih=nullptr;Slot sc_mcu_wait[16];unsigned sc_intr_count=0;Queue sc_txmcuq,sc_rxmcuq;};
mwx_softc*current=nullptr;
void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t*out){*out=now+uint64_t(n)*scale;}
uint64_t mach_absolute_time(){return now;}
unsigned mwx_read(mwx_softc*,unsigned){assert(gateHeld);return 0;}
void mwx_intr(mwx_softc*sc){assert(gateHeld);++interrupts;++sc->sc_intr_count;if(mode==1 || (mode==3&&interrupts>=3))sc->sc_mcu_wait[targetSeq].mcu_m=(void*)1;}
int tsleep_nsec(void*,int,const char*,uint64_t slice){assert(!gateHeld);++sleeps;now+=slice;if(mode==2&&sleeps==1)current->sc_mcu_wait[targetSeq].mcu_m=(void*)1;return mode==4?EINTR:EWOULDBLOCK;}
void reset(){gates=interrupts=sleeps=mode=0;now=0;}
'''
post=r'''
int main(){
 Loop loop;Handle h;h.workloop=&loop;
 auto run=[&](int m){reset();mode=m;mwx_softc sc;sc.sc_ih=&h;current=&sc;return mwx_mcu_wait_ready(&sc,1);};
 // Bootstrap succeeds while fw_loaded is false, without a timer or an MSI.
 assert(run(1)==0&&interrupts==1&&sleeps==0&&gates==1);
 // A signal arriving during the wait slice is seen from the response slot.
 assert(run(2)==0&&sleeps==1);
 assert(run(3)==0&&interrupts==3&&sleeps==2);
 assert(run(0)==EWOULDBLOCK&&now==3000000000ull&&sleeps==300);
 assert(run(4)==EINTR&&sleeps==1);
 reset();mwx_softc sc;sc.sc_ih=&h;current=&sc;sc.sc_mcu_wait[1].mcu_m=(void*)1;
 assert(mwx_mcu_wait_ready(&sc,1)==0&&interrupts==0&&sleeps==0); // reply before sleep
 sc.sc_mcu_wait[1].mcu_m=nullptr;sc.sc_suspended=true;
 assert(mwx_mcu_wait_ready(&sc,1)==ENXIO&&interrupts==0);
 sc.sc_suspended=false;sc.sc_detaching=true;assert(mwx_mcu_wait_ready(&sc,1)==ENXIO);
 sc.sc_detaching=false;sc.sc_ih=nullptr;assert(mwx_mcu_wait_ready(&sc,1)==ENXIO);
 assert(mwx_mcu_wait_ready(nullptr,1)==EINVAL);
 assert(mwx_mcu_wait_ready(&sc,0)==EINVAL);
 assert(mwx_mcu_wait_ready(&sc,16)==EINVAL);
 puts("PASS actual MCU wait/action: pre-firmware replies, lost wakeups, gated polling, 3s deadline, interruption and unavailable device/slot guards.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+body+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'))
flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
