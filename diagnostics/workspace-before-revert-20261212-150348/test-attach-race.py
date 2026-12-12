"""Execute actual atomic state transitions via ctypes; no adapter/EFI needed."""
from pathlib import Path
import ctypes, os, shlex, subprocess, tempfile, threading
root=Path(__file__).resolve().parents[2]
h=root/'include/HAL/MtkAttachState.hpp'
code='inline void* operator new(__SIZE_TYPE__,void*p){return p;}\n#include "'+str(h)+'"\n'
code+='''extern "C" {
void start(void*p){new(p) MtkAttachState(); ((MtkAttachState*)p)->begin();}
int finish(void*p){return ((MtkAttachState*)p)->finish(true);}
int abandon(void*p){return ((MtkAttachState*)p)->abandon();}
int phase(void*p){return ((MtkAttachState*)p)->load();}
}'''
with tempfile.TemporaryDirectory(prefix='mtk-race-') as t:
 p=Path(t)/'test.cpp';p.write_text(code);lib=Path(t)/'test.dylib'
 cc=shlex.split(os.environ.get('CXX','clang++'))
 sdk=os.environ.get('SDKROOT','/Volumes/Tahoe/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk')
 subprocess.run(cc+['-std=c++17','-dynamiclib','-nostdlib','-isysroot',sdk,'-lSystem',str(p),'-o',str(lib)],check=True,timeout=30)
 d=ctypes.CDLL(str(lib))
 for n in ('start','finish','abandon','phase'):getattr(d,n).argtypes=[ctypes.c_void_p]
 wins=[0,0]
 for i in range(1000):
  state=ctypes.c_int();d.start(ctypes.byref(state));barrier=threading.Barrier(3);r=[None,None]
  def worker(idx,fn):
   barrier.wait();r[idx]=fn(ctypes.byref(state))
  a=threading.Thread(target=worker,args=(0,d.finish));b=threading.Thread(target=worker,args=(1,d.abandon))
  a.start();b.start();barrier.wait();a.join(2);b.join(2)
  assert not a.is_alive() and not b.is_alive()
  assert sum(r)==1,r
  assert d.phase(ctypes.byref(state))==(2 if r[0] else 4)
  assert d.finish(ctypes.byref(state))==0 and d.abandon(ctypes.byref(state))==0
  wins[0]+=r[0];wins[1]+=r[1]
 print('PASS 1000 actual finish/timeout races: one winner, immutable terminal state; wins=',wins)
