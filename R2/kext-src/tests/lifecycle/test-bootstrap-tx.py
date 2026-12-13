"""Exercise the exact firmware TX backpressure loop added in SP5."""
from pathlib import Path
import os,shlex,subprocess
r=Path(__file__).resolve().parents[2]
s=(r/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
a=s.index('    clock_interval_to_deadline(3, kSecondScale, &enqueue_deadline);')
b=s.index('\tsplx(s);',a)+len('\tsplx(s);')
body=s[a:b]
pre=r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
constexpr int EBUSY=16,EWOULDBLOCK=35;
constexpr uint32_t kSecondScale=1000000000u;
#define MSEC_TO_NSEC(x) (uint64_t(x)*1000000)
#define MWX_DEV_LOG(...) ((void)0)
struct SC{};struct Q{int mq_wakeme=0;unsigned mq_regbase=0;};struct M{};
uint64_t now=0;int busy=0,attempts=0,rescues=0;
void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t*p){*p=now+uint64_t(n)*scale;}
uint64_t mach_absolute_time(){return now;}
int splnet(){return 0;}void splx(int){}
int mwx_dma_tx_enqueue(SC*,Q*,M*){++attempts;return attempts<=busy?EBUSY:0;}
void mwx_intr_rescue(SC*){++rescues;}
int tsleep_nsec(Q*,int,const char*,uint64_t n){now+=n;return EWOULDBLOCK;}
int actual(){SC state;SC*sc=&state;Q queue;Q*q=&queue;M mbuf;M*m=&mbuf;int cmd=0x10,s,rv;uint64_t enqueue_deadline;
'''
post=r'''
 return rv;}
int main(){
 busy=0;assert(actual()==0&&attempts==1&&rescues==0&&now==0);
 attempts=rescues=0;now=0;busy=2;assert(actual()==0&&attempts==3&&rescues==2&&now==20000000);
 attempts=rescues=0;now=0;busy=100000;assert(actual()==EWOULDBLOCK&&attempts==301&&now==3000000000ull);
 puts("PASS actual firmware TX loop: immediate send, lost-MSI backpressure recovery and bounded stalled-queue timeout.");}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+body+post,encoding='utf-8');exe=p.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'));flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
