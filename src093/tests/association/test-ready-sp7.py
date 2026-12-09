"""Execute actual SP7 readiness and link callbacks in both beacon/port orders."""
from pathlib import Path
import os,shlex,subprocess
r=Path(__file__).resolve().parents[2]
s=(r/'AirportMtkWlan/WCL/WCL.cpp').read_text(encoding='utf-8')
def section(a,b):
    i=s.index(a);return s[i:s.index(b,i)]
ready=section('void AirportItlwmSkywalkInterface::completeWCLJoinIfReady()', '\nvoid AirportItlwmSkywalkInterface::handleWCLEvent(')
link=section('void AirportItlwmSkywalkInterface::handleWCLLink(bool up)', '\n// SP7:')
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../../AirportMtkWlan/WCL/WCL.hpp"
#define XYLog(...) ((void)0)
constexpr int IEEE80211_S_ASSOC=3,IEEE80211_S_RUN=4,kIOReturnSuccess=0;
constexpr int IEEE80211_F_RSNON=1,IEEE80211_F_WEPON=2;
struct IC{int ic_state=IEEE80211_S_ASSOC;unsigned ic_flags=0;};
struct Hal{IC ic;IC*get80211Controller(){return &ic;}};
std::vector<int> messages;bool abortOnLink=false;
struct Instance{void postMessage(void*,AirportWCL::Message,const void*,size_t,bool);};
class AirportItlwmSkywalkInterface {
public:
 Hal hal;Hal*fHalService=&hal;Instance i;Instance*instance=&i;
 bool wclStopping=false,joinPending=true,assocNotified=true,portAuthorized=false,wclBssValid=true,firstBeaconNotified=false,wclLinkIndicated=false;
 uint32_t wclAssociatedBeacons=0;uint8_t joinBSSID[6]={1,2,3,4,5,6};int finished=0;
 void completeWCLJoinIfReady();void handleWCLLink(bool);
 void finishWCLJoin(int status,int,int rc){assert(!status&&!rc);++finished;joinPending=false;messages.push_back(AirportWCL::ConnectComplete);}
 void updateWCLLinkQuality(bool){}
};
void Instance::postMessage(void*owner,AirportWCL::Message msg,const void*data,size_t,bool){
 messages.push_back(msg);
 if(msg==AirportWCL::LinkStatus&&static_cast<const AirportWCL::LinkStatusEvent*>(data)->up&&abortOnLink)
  static_cast<AirportItlwmSkywalkInterface*>(owner)->joinPending=false;
}
void success(){assert((messages==std::vector<int>{AirportWCL::LinkStatus,AirportWCL::FirstBeacon,AirportWCL::ConnectComplete}));}
'''
post=r'''
int main(){
 {messages.clear();AirportItlwmSkywalkInterface f;
  f.wclAssociatedBeacons=1;f.completeWCLJoinIfReady();assert(messages.empty()&&!f.firstBeaconNotified);
  f.hal.ic.ic_state=IEEE80211_S_RUN;f.handleWCLLink(true);success();assert(f.finished==1);
  f.handleWCLLink(true);f.completeWCLJoinIfReady();assert(messages.size()==3&&f.finished==1);}
 {messages.clear();AirportItlwmSkywalkInterface f;f.hal.ic.ic_state=IEEE80211_S_RUN;
  f.handleWCLLink(true);assert(messages.empty()); // A port alone / probe response is not a real beacon.
  f.wclAssociatedBeacons=1;f.completeWCLJoinIfReady();success();}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclAssociatedBeacons=1;
  f.handleWCLLink(true);assert(messages.empty()); // Even an early UP callback must wait for RUN.
  f.hal.ic.ic_state=IEEE80211_S_RUN;f.completeWCLJoinIfReady();success();}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclAssociatedBeacons=1;f.completeWCLJoinIfReady();
  f.joinPending=false;f.hal.ic.ic_state=IEEE80211_S_RUN;f.handleWCLLink(true);assert(messages.empty()&&!f.finished);}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclAssociatedBeacons=1;f.hal.ic.ic_state=IEEE80211_S_RUN;
  f.assocNotified=false;f.handleWCLLink(true);assert(messages.empty());f.assocNotified=true;
  f.wclBssValid=false;f.completeWCLJoinIfReady();assert(messages.empty());f.wclBssValid=true;
  f.wclStopping=true;f.completeWCLJoinIfReady();assert(messages.empty());}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclAssociatedBeacons=1;f.hal.ic.ic_state=IEEE80211_S_RUN;
  abortOnLink=true;f.handleWCLLink(true);assert(messages.size()==1&&messages[0]==AirportWCL::LinkStatus&&!f.finished);abortOnLink=false;}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclLinkIndicated=true;f.handleWCLLink(false);
  assert(!f.portAuthorized&&!f.wclLinkIndicated&&!f.wclBssValid&&messages.size()==1);}
 {messages.clear();AirportItlwmSkywalkInterface f;f.wclAssociatedBeacons=1;f.hal.ic.ic_flags=IEEE80211_F_RSNON;
  f.completeWCLJoinIfReady();assert(messages.empty()); // Protected networks also require real RUN.
  f.hal.ic.ic_state=IEEE80211_S_RUN;f.completeWCLJoinIfReady();assert(messages.size()==2&&!f.finished);
  f.handleWCLLink(true);success();assert(f.finished==1);}
 puts("PASS actual readiness/link callbacks: beacon-before-RUN, port-before-beacon, early UP, real-frame requirement, exact event order/once, native cancel, invalid BSS/association/stop and link down.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+ready+link+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
subprocess.run(shlex.split(os.environ.get('CXX','clang++'))+shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
