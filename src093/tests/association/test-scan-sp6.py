"""Exercise the actual firmware request builder and completion handler with mock MCU."""
from pathlib import Path
import os, re, shlex, subprocess
r = Path(__file__).resolve().parents[2]
s = (r/'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text(encoding='utf-8')
h = (r/'SimpleMtkWlan/hal_mwx/if_mwxreg.h').read_text(encoding='utf-8')
def structure(name):
    return re.search(r'struct '+name+r' \{.*?\} __packed;', h, re.S).group(0)
def section(a,b):
    i=s.index(a); return s[i:s.index(b,i)]
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include "../../include/MtkScanPlan.hpp"
#define AIRPORT_WCL
#define __packed __attribute__((packed))
#define IEEE80211_NWID_LEN 32
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_CHAN_MAX 255
#define MT76_HW_SCAN_IE_LEN 600
#define MT76_HW_SCAN_DONE_MAX_CHANNEL_NUM 64
#define MWX_FLAG_SCANNING 1
#define MWX_FLAG_BGSCAN 2
#define SCAN_FUNC_SPLIT_SCAN 0x20
#define MCU_CE_CMD_START_HW_SCAN 1
#define ETHER_ADDR_LEN 6
#define IEEE80211_S_SCAN 1
#define IEEE80211_S_RUN 4
#define htole16(x) (x)
#define le16toh(x) (x)
#define le32toh(x) (x)
#define MWX_DEV_LOG(...) ((void)0)
#define mtod(m,t) reinterpret_cast<t>((m)->bytes)
#define IEEE80211_IS_CHAN_2GHZ(c) ((c)->ic_freq<=14)
struct ieee80211_channel {unsigned ic_flags=0,ic_freq=0;};
struct ieee80211com {
 ieee80211_channel ic_channels[256];
 bool ic_wcl_scan_requested=false,ic_wcl_scan_restricted=false,ic_wcl_join_requested=false;
 uint8_t ic_wcl_scan_channels[32]={};unsigned ic_wcl_join_channel=0;int ic_state=IEEE80211_S_SCAN;int ic_if=0;
};
struct mwx_softc {ieee80211com sc_ic;int sc_flags=0;uint8_t sc_scan_seq_num=0;
 unsigned sc_scan_done_count=0,sc_scan_last_ieee80211_nodes=0,sc_rx_pkt_normal=0,sc_rx_fill_fail=0;int sc_scan_task;uint8_t sc_scan_completed_seq=0;bool sc_scan_completion_pending=false;};
struct mbuf {alignas(8) uint8_t bytes[4096];size_t length;};
int sends=0,frees=0,cancels=0,tasks=0,cancel_rc=0;void*systq=nullptr;
mbuf *mwx_mcu_alloc_msg(size_t n){auto m=new mbuf;m->length=n;memset(m->bytes,0xaa,sizeof(m->bytes));return m;}
void m_freem(mbuf*m){++frees;delete m;}
unsigned ieee80211_mhz2ieee(unsigned f,int){return f;}
size_t mbuf_len(mbuf*m){return m->length;}
int mwx_count_nodes(ieee80211com*){return 3;}
int mt7921_mcu_hw_scan_cancel(mwx_softc*sc){++cancels;if(!cancel_rc)sc->sc_flags=0;return cancel_rc;}
void task_add(void*,int*){++tasks;}
'''
structs='\n'.join(structure(n) for n in ['mt76_connac_mcu_scan_ssid','mt76_connac_mcu_scan_channel','mt76_connac_hw_scan_req','mt76_connac_hw_scan_done'])
mock=r'''
mt76_connac_hw_scan_req sent={};
int mwx_mcu_send_mbuf(mwx_softc*,int,mbuf*m,void*){++sends;memcpy(&sent,m->bytes,sizeof(sent));m_freem(m);return 0;}
'''
restart=section('\tcase IEEE80211_S_SCAN:\n\t\tif (nstate == ostate)', '\tdefault:\n\t\tbreak;')
restart='int ended=0;void ieee80211_end_scan(int*){++ended;}int splnet(){return 0;}void splx(int){}\nvoid restart(mwx_softc*sc){auto ic=&sc->sc_ic;int ostate=IEEE80211_S_SCAN,nstate=IEEE80211_S_SCAN,rv=0,s=0;switch(ostate){'+restart+'}}\n'
post=r'''
int main(){
 mwx_softc sc;for(unsigned ch=1;ch<=41;ch++) sc.sc_ic.ic_channels[ch]={1,ch};
 sc.sc_ic.ic_wcl_scan_requested=true;sc.sc_ic.ic_wcl_scan_restricted=true;
 sc.sc_ic.ic_wcl_scan_channels[1/8]|=1<<(1%8);sc.sc_ic.ic_wcl_scan_channels[36/8]|=1<<(36%8);
 assert(mt7921_mcu_hw_scan(&sc,0)==0&&sent.channels_num==2&&sent.ext_channels_num==0);
 assert(sent.channels[0].channel_num==1&&sent.channels[1].channel_num==36&&sent.timeout_value==240);
 assert(sent.scan_type==0&&sent.probe_req_num==0); // No active/DFS probing change.
 sc.sc_ic.ic_wcl_join_requested=true;sc.sc_ic.ic_wcl_join_channel=36;
 assert(mt7921_mcu_hw_scan(&sc,0)==0&&sent.channels_num==1&&sent.channels[0].channel_num==36&&sent.timeout_value==120);
 sc.sc_ic.ic_wcl_join_channel=0;sc.sc_ic.ic_wcl_scan_requested=false;
 assert(mt7921_mcu_hw_scan(&sc,0)==0&&sent.channels_num==32&&sent.ext_channels_num==9&&sent.timeout_value==4920);
 sc.sc_ic.ic_wcl_scan_requested=true;memset(sc.sc_ic.ic_wcl_scan_channels,0,32);
 int n=sends;assert(mt7921_mcu_hw_scan(&sc,0)==EINVAL&&sends==n&&!(sc.sc_flags&MWX_FLAG_SCANNING));
 assert(MtkScanPlan::joinChannel(0xd024)==36&&MtkScanPlan::joinChannel(0x1001)==1);
 assert(!MtkScanPlan::joinChannel(0xd001)&&!MtkScanPlan::joinChannel(0x1024)&&!MtkScanPlan::joinChannel(0x6024));
 assert(!MtkScanPlan::selected(sc.sc_ic.ic_wcl_scan_channels,false,256,0));
 mbuf event={};event.length=sizeof(mt76_connac_hw_scan_done);auto e=mtod(&event,mt76_connac_hw_scan_done*);
 sc.sc_flags=MWX_FLAG_SCANNING;sc.sc_scan_seq_num=40;e->seq_num=39;
 mt7921_mcu_scan_event(&sc,&event);assert(!cancels&&!tasks&&sc.sc_flags==MWX_FLAG_SCANNING);
 e->seq_num=40;event.length=0;mt7921_mcu_scan_event(&sc,&event);assert(!cancels&&!tasks);
 event.length=sizeof(*e);sc.sc_ic.ic_state=IEEE80211_S_RUN;
 mt7921_mcu_scan_event(&sc,&event);assert(!cancels&&!tasks); // Late foreground event cannot restart RUN.
 sc.sc_ic.ic_state=IEEE80211_S_SCAN;mt7921_mcu_scan_event(&sc,&event);assert(cancels==1&&tasks==1);
 mt7921_mcu_scan_event(&sc,&event);assert(cancels==1&&tasks==1); // Duplicate ignored.
 sc.sc_flags=MWX_FLAG_SCANNING|MWX_FLAG_BGSCAN;sc.sc_ic.ic_state=IEEE80211_S_RUN;
 mt7921_mcu_scan_event(&sc,&event);assert(cancels==2&&tasks==2); // Real background completion accepted.
 mwx_end_scan_task(&sc);assert(ended==1);mwx_end_scan_task(&sc);assert(ended==1);
 sc.sc_scan_completion_pending=true;sc.sc_scan_completed_seq=39;mwx_end_scan_task(&sc);assert(ended==1);
 sc.sc_scan_completed_seq=40;sc.sc_flags=MWX_FLAG_SCANNING;mwx_end_scan_task(&sc);assert(ended==1);
 sc.sc_scan_completion_pending=true;sc.sc_ic.ic_wcl_scan_requested=false;mt7921_mcu_hw_scan(&sc,0);assert(!sc.sc_scan_completion_pending);
 cancels=0;sc.sc_flags=MWX_FLAG_SCANNING;sc.sc_ic.ic_wcl_join_requested=false;
 restart(&sc);assert(cancels==0&&sc.sc_flags==MWX_FLAG_SCANNING);
 sc.sc_ic.ic_wcl_join_requested=true;sc.sc_ic.ic_wcl_join_channel=36;
 restart(&sc);assert(cancels==1&&sc.sc_flags==0);
 sc.sc_flags=MWX_FLAG_SCANNING;cancel_rc=1;restart(&sc);assert(cancels==2&&sc.sc_flags==MWX_FLAG_SCANNING);
 puts("PASS actual firmware request: subset, native target, full fallback, empty mask, bounds; completion: stale/short/duplicate/RUN ignored, current foreground/background accepted.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+structs+mock+section('int\nmt7921_mcu_hw_scan(', '\nint\nmt7921_mcu_hw_scan_cancel(')+section('void\nmt7921_mcu_scan_event(', '\nint\nmt7921_mcu_set_mac_enable(')+restart+section('void\nmwx_end_scan_task(', '\nvoid\nmt7921_mcu_scan_event(')+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
subprocess.run(shlex.split(os.environ.get('CXX','clang++'))+shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
