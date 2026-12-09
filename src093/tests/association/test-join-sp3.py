"""Run actual connection-state and bounded frame-diagnostic code with mocked I/O."""
from pathlib import Path
import os, shlex, subprocess

root=Path(__file__).resolve().parents[2]
source=(root/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
a=source.index('void\nmwx_newstate_task(void *ptr)')
state_fn=source[a:source.index('\nint\nmwx_bgscan(',a)]
a=source.index('static void\nmwx_join_frame_log(')
log_fn=source[a:source.index('\nint\nmwx_tx(',a)]

pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <string>
#include <vector>
enum ieee80211_state {IEEE80211_S_INIT,IEEE80211_S_SCAN,IEEE80211_S_AUTH,IEEE80211_S_ASSOC,IEEE80211_S_RUN};
constexpr int IEEE80211_M_MONITOR=7,IEEE80211_NODE_HT=1,IEEE80211_NODE_VHT=2;
constexpr int IEEE80211_CHAN_WIDTH_40=40,IEEE80211_CHAN_WIDTH_80=80,MCU_EXT_CMD_CHANNEL_SWITCH=8;
constexpr int MWX_FLAG_SCANNING=1;
const char*ieee80211_state_name[]={"INIT","SCAN","AUTH","ASSOC","RUN"};
#define DPRINTF(...) ((void)0)
#define le16toh(x) (x)
struct Channel{unsigned ic_center_freq1=0;};
struct Node{int ni_chw=0,ni_flags=0;unsigned ni_vhtcaps=0;struct{unsigned rx_mcs_map=0,tx_mcs_map=0;}ni_vht_mcsinfo;unsigned ni_htcaps=0,ni_ampdu_param=0;unsigned char ni_rxmcs[2]={};Channel*ni_chan;};
struct ieee80211com{ieee80211_state ic_state=IEEE80211_S_INIT;int ic_opmode=1;Node*ic_bss;};
struct mwx_softc{ieee80211com sc_ic;ieee80211_state sc_ns_state=IEEE80211_S_INIT;int sc_ns_arg=-1,sc_flags=0,sc_chw_valid=0;unsigned sc_join_frame_logs=0;void(*sc_newstate)(ieee80211com*,ieee80211_state,int);};
std::string lastlog;int resets=0,transitions=0,power_rc=0;std::vector<int>powers;
void record(mwx_softc*,const char*fmt,...){char b[1024];va_list args;va_start(args,fmt);vsnprintf(b,sizeof(b),fmt,args);va_end(args);lastlog=b;}
#define MWX_DEV_LOG record
int splnet(){return 0;}void splx(int){}
void mwx_reset(mwx_softc*){++resets;}
int mwx_mcu_set_deep_sleep(mwx_softc*,int ena){powers.push_back(ena);return power_rc;}
int mt7921_mcu_set_associated_bss(mwx_softc*,int){return 0;}
int mt7921_mac_sta_update(mwx_softc*,Node*,int,int){return 0;}
int mwx_scan(mwx_softc*){return 0;}
int mt7921_set_channel(mwx_softc*){return 0;}
void mt7921_mcu_hw_scan_cancel(mwx_softc*){}
int mt7921_mcu_set_chan_info(mwx_softc*,int){return 0;}
int mt7921_mcu_set_associated_peer(mwx_softc*){return 0;}
void mt7921_mcu_set_rts_thresh(mwx_softc*,int,int){}
void transition(ieee80211com*ic,ieee80211_state n,int){++transitions;ic->ic_state=n;}
struct mbuf{uint8_t bytes[32]={};size_t n=0;int fail=0;};
size_t mbuf_pkthdr_len(mbuf*m){return m->n;}
int mbuf_copydata(mbuf*m,size_t off,size_t n,void*out){assert(off+n<=m->n);if(m->fail)return 1;memcpy(out,m->bytes+off,n);return 0;}
'''
post=r'''
int main(){
 Channel ch;Node node;node.ni_chan=&ch;mwx_softc sc;sc.sc_ic.ic_bss=&node;sc.sc_newstate=transition;
 sc.sc_ns_state=IEEE80211_S_AUTH;mwx_newstate_task(&sc);assert(sc.sc_ic.ic_state==IEEE80211_S_AUTH&&powers.back()==0);
 sc.sc_ns_state=IEEE80211_S_ASSOC;mwx_newstate_task(&sc);assert(sc.sc_ic.ic_state==IEEE80211_S_ASSOC&&powers.back()==0&&transitions==2&&resets==0);
 for(int ena:powers)assert(ena==0); // AUTH -> ASSOC must never enable deep sleep.
 power_rc=35;sc.sc_ic.ic_state=IEEE80211_S_AUTH;mwx_newstate_task(&sc);assert(sc.sc_ic.ic_state==IEEE80211_S_AUTH&&resets==1&&transitions==2);
 mbuf m;m.n=30;m.bytes[0]=0xb0;m.bytes[26]=2;lastlog.clear();mwx_join_frame_log(&sc,&m,"RX");assert(lastlog.find("auth_seq=2 status=0")!=std::string::npos);
 m.bytes[0]=0x10;m.bytes[26]=17;m.bytes[28]=37;m.bytes[29]=0xc0;mwx_join_frame_log(&sc,&m,"RX");assert(lastlog.find("status=17 reason=-1 aid=37")!=std::string::npos);
 m.bytes[0]=0xc0;m.n=26;m.bytes[24]=7;mwx_join_frame_log(&sc,&m,"RX");assert(lastlog.find("reason=7")!=std::string::npos);
 m.bytes[0]=0xb0;m.n=24;mwx_join_frame_log(&sc,&m,"RX");assert(lastlog.find("auth_seq=-1 status=-1")!=std::string::npos);
 m.n=30;m.bytes[1]=0x40;mwx_join_frame_log(&sc,&m,"RX");assert(lastlog.find("auth_seq=-1 status=-1")!=std::string::npos);m.bytes[1]=0;
 unsigned count=sc.sc_join_frame_logs;
 m.n=23;mwx_join_frame_log(&sc,&m,"RX");assert(sc.sc_join_frame_logs==count);
 m.n=30;m.fail=1;mwx_join_frame_log(&sc,&m,"RX");assert(sc.sc_join_frame_logs==count);m.fail=0;
 m.bytes[0]=0x80;mwx_join_frame_log(&sc,&m,"RX");assert(sc.sc_join_frame_logs==count); // exclude scan beacon flood
 m.bytes[0]=8;mwx_join_frame_log(&sc,&m,"RX");assert(sc.sc_join_frame_logs==count); // exclude data payloads
 m.bytes[0]=0xb0;for(int i=0;i<100;i++)mwx_join_frame_log(&sc,&m,"TX");assert(sc.sc_join_frame_logs==64);
 puts("PASS actual state machine: AUTH/ASSOC keep full power; power failure prevents transition. Actual diagnostic: auth/assoc/reason decoding, short/protected/copy-error guards and 64-frame bound.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+state_fn+log_fn+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'))
flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
