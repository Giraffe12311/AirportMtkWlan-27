"""Execute actual HAL detach body for partial allocation states via ctypes."""
from pathlib import Path
import ctypes,os,shlex,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text()
body=s.split('MtkMwx::detach(IOPCIDevice *device)\n{',1)[1].split('\n}\n',1)[0]
code=r'''
#define NULL nullptr
#define MWX_LOG(...) ((void)0)
#define MXMARK(...) ((void)0)
#define IFF_RUNNING 1
#define MT_WFDMA0_HOST_INT_ENA 0
struct IOPCIDevice{void setBusMasterEnable(bool){}};struct ifnet{int if_flags=0;};
struct Soft{struct{ifnet ic_if;}sc_ic;bool sc_detaching=false,sc_net_attached=false;void*sc_reset_to=nullptr,*sc_nswq=nullptr,*sc_ih=nullptr;int sc_memh=0,sc_st=0,sc_mems=0;};
struct PCI{int pa_pc=0;};int ev[64],n;void event(int v){ev[n++]=v;}void*systq=(void*)1;
void taskq_destroy(void*p){if(p)event(8);}void taskq_quiesce(void*p){if(p)event(2);}
void timeout_del(void**p){if(*p)event(1);}void timeout_free(void**p){if(*p)event(4);*p=nullptr;}
void mwx_stop(ifnet*){event(3);}void pci_intr_disestablish(int,void*){event(5);}
void mwx_write(Soft*,int,int){event(6);}void mwx_dma_disable(Soft*,int){event(6);}
void ieee80211_ifdetach(ifnet*){event(7);}void mwx_txwi_free(Soft*){event(9);}void mwx_dma_free(Soft*){event(10);}
void bus_space_unmap(int,int,int){event(11);}void mwx_amsdu_flush(Soft*){event(13);}
struct MtkMwx{Soft*com;PCI*pci;bool taskQueueOwned=false;void releaseAll(){event(12);com=nullptr;pci=nullptr;}void detach(IOPCIDevice*);};
'''
code+='void MtkMwx::detach(IOPCIDevice*device){'+body+'\n}\n'
code+=r'''
int pos(int v){for(int i=0;i<n;++i)if(ev[i]==v)return i;return -1;}
extern "C" int check(){for(int mask=0;mask<64;++mask){n=0;Soft s;PCI p;MtkMwx h{&s,&p,true};
s.sc_memh=mask&1;s.sc_ih=mask&2?(void*)2:nullptr;s.sc_net_attached=mask&4;s.sc_ic.ic_if.if_flags=mask&8?1:0;
s.sc_reset_to=mask&16?(void*)3:nullptr;s.sc_nswq=mask&32?(void*)4:nullptr;
h.detach(nullptr);if(h.com||h.pci||h.taskQueueOwned)return 1;
if(pos(10)>pos(12)||pos(8)>pos(9))return 2;
if(bool(pos(4)>=0)!=bool(mask&16))return 3;
if(bool(pos(5)>=0)!=bool(mask&2))return 4;
if(bool(pos(7)>=0)!=bool(mask&4))return 5;
if(mask&1){if(pos(6)>pos(9)||pos(10)>pos(11))return 6;}
n=0;h.detach(nullptr);if(n!=1||ev[0]!=12)return 7;}
return 0;}
'''
with tempfile.TemporaryDirectory(prefix='mtk-detach-') as t:
 p=Path(t)/'t.cpp';p.write_text(code);lib=Path(t)/'t.dylib'
 cc=shlex.split(os.environ.get('CXX','clang++'));sdk=os.environ.get('SDKROOT','/Volumes/Tahoe/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk')
 subprocess.run(cc+['-std=c++17','-dynamiclib','-nostdlib','-isysroot',sdk,'-lSystem',str(p),'-o',str(lib)],check=True,timeout=30)
 d=ctypes.CDLL(str(lib));result=d.check();assert result==0,result
print('PASS actual detach: 64 partial/full resource combinations, repeated detach, IRQ/DMA-before-buffer release')
