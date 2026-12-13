"""Execute production unbindController with reference-count mocks via ctypes."""
from pathlib import Path
import ctypes, os, re, shlex, subprocess, tempfile
r=Path(__file__).resolve().parents[2]
s=(r/'include/HAL/MtkHalService.cpp').read_text()
b=s.split('void MtkHalService::unbindController()\n{',1)[1].split('\n}',1)[0]
code='''struct Ref {int releases=0;void release(){++releases;}};
using IOEthernetController=Ref;using IOWorkLoop=Ref;using IOCommandGate=Ref;
struct MtkHalService {Ref *controller=nullptr,*mainWorkLoop=nullptr,*mainCommandGate=nullptr;void unbindController();};
'''+ 'void MtkHalService::unbindController(){'+b+'\n}\n'+'''
extern "C" int check(){
 for(int mask=0;mask<8;++mask){Ref c,w,g;MtkHalService h;
 h.controller=mask&1?&c:nullptr;h.mainWorkLoop=mask&2?&w:nullptr;h.mainCommandGate=mask&4?&g:nullptr;
 h.unbindController();h.unbindController();
 if(h.controller||h.mainWorkLoop||h.mainCommandGate)return 1;
 if(c.releases!=bool(mask&1)||w.releases!=bool(mask&2)||g.releases!=bool(mask&4))return 2;}
 return 0;}
'''
with tempfile.TemporaryDirectory(prefix='mtk-unbind-') as t:
 p=Path(t)/'t.cpp';p.write_text(code);lib=Path(t)/'t.dylib'
 cc=shlex.split(os.environ.get('CXX','clang++'));sdk=os.environ.get('SDKROOT','/Volumes/Tahoe/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk')
 subprocess.run(cc+['-std=c++17','-dynamiclib','-nostdlib','-isysroot',sdk,'-lSystem',str(p),'-o',str(lib)],check=True,timeout=30)
 d=ctypes.CDLL(str(lib));assert d.check()==0
print('PASS actual unbind: eight partial bindings, exactly-once release, repeated call safe')
