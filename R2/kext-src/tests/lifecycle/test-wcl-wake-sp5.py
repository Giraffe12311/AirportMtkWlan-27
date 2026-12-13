"""Extract actual WCL sleep/ready, deferral and completion code; test native handoff."""
from pathlib import Path
import os, shlex, subprocess

r=Path(__file__).resolve().parents[2]
s=(r/'AirportMtkWlan/WCL/WCL.cpp').read_text(encoding='utf-8')
def section(a,b):
    start=s.index(a);return s[start:s.index(b,start)]
pause=section('void AirportItlwmSkywalkInterface::pauseWCLForSleep()', '\nIOReturn AirportItlwmSkywalkInterface::stopWCLGated')
scan=section('void AirportItlwmSkywalkInterface::finishWCLScan(', '\nvoid AirportItlwmSkywalkInterface::completeWCLScan')
resume=section('void AirportItlwmSkywalkInterface::resumeWCLJoin()', '\nvoid AirportItlwmSkywalkInterface::finishWCLJoin')
finish=section('void AirportItlwmSkywalkInterface::finishWCLJoin(', '\nvoid AirportItlwmSkywalkInterface::wclJoinTimeout')
start=section('IOReturn AirportItlwmSkywalkInterface::startWCLJoin(', '    if (ic->ic_state == IEEE80211_S_RUN')
life=section('        case IEEE80211_EVT_DRIVER_RESET_BEGIN: {','        case IEEE80211_EVT_BEACON:')
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../../AirportMtkWlan/WCL/WCL.hpp"
using IOReturn=int;using UInt64=uint64_t;using UInt32=uint32_t;
constexpr int kIOReturnSuccess=0,kIOReturnAborted=1,kIOReturnOffline=2,kIOReturnUnsupported=3,kIOReturnBusy=4,kIOReturnNotReady=5;
constexpr int IFF_UP=1,IFF_RUNNING=2;
constexpr int IEEE80211_EVT_DRIVER_RESET_BEGIN=10,IEEE80211_EVT_DRIVER_STOPPED=11,IEEE80211_EVT_DRIVER_READY=12;
#define XYLog(...) ((void)0)
#define bzero(p,n) memset(p,0,n)
void explicit_bzero(void*p,size_t n){memset(p,0,n);}
struct Timer{int cancels=0,arms=0;void cancelTimeout(){++cancels;}void setTimeoutMS(int t){assert(t==30000);++arms;}};
struct ieee80211com{struct{int if_flags=IFF_UP|IFF_RUNNING;}ic_if;bool ic_wcl_mac_reconfig=false,ic_wcl_scan_requested=false,ic_wcl_scan_active=false,ic_wcl_join_requested=false,ic_wcl_enterprise=false;uint16_t ic_wcl_join_channel=0;uint8_t ic_psk[32]={};int ic_state=1;};
struct Hal{ieee80211com ic;ieee80211com*get80211Controller(){return &ic;}};
std::vector<int>events;int dispatched=0;
struct Instance{bool systemSleeping=false;void postMessage(void*,AirportWCL::Message msg,const void*p,size_t,bool){
 events.push_back(msg);if(msg==AirportWCL::LinkStatus)assert(((AirportWCL::LinkStatusEvent*)p)->inSleep==1);
}};
class AirportItlwmSkywalkInterface{
public:
 Instance object;Hal hardware;Timer t1,t2;Instance*instance=&object;Hal*fHalService=&hardware;Timer*joinTimer=&t1;Timer*scanSource=&t2;
 bool scanPending=false,scanCompleted=false,scanSkipCompletion=false,wclDriverReady=false,wclSleepPending=false,joinPending=false,joinDeferred=false,wclStopping=false,portAuthorized=false,assocNotified=false,firstBeaconNotified=false,wclLinkIndicated=false,wclBssValid=false;
 uint8_t joinBSSID[6]={},wclBssInfo[64]={},wclBeaconInfo[64]={};
 uint64_t lastWclScanMs=10;unsigned wclAssociatedBeacons=1,wclLqmBeacons=1,wclLqmReportedBeacons=1;
 AirportWCL::JoinRequest deferredJoin={},dispatchedJoin={};
 void pauseWCLForSleep();void finishWCLScan(IOReturn);void resumeWCLJoin();void finishWCLJoin(uint16_t,uint16_t,IOReturn);IOReturn startWCLJoin(AirportWCL::JoinRequest&);
 void life(int);void clearWCLPMKSA(){}void updateWCLLinkQuality(bool){}void setProperty(const char*,UInt64,int){}
};
'''
start+='''    dispatchedJoin = join;
    explicit_bzero(&join, sizeof(join));
    joinPending = true;
    ++dispatched;
    events.push_back(999);
    return kIOReturnSuccess;
}
'''
life='void AirportItlwmSkywalkInterface::life(int code) { auto ic = fHalService->get80211Controller(); switch(code) {\\n'.replace('\\n','\n')+life+'default: break;}}\\n'.replace('\\n','\n')
post=r'''
AirportWCL::JoinRequest request(bool personal=false){AirportWCL::JoinRequest j={};j.lowerAuth=1;j.ssidLength=4;memcpy(j.ssid,"test",4);j.bssid[0]=2;j.bssid[5]=7;if(personal){j.upperAuth=8;j.keyCipher=6;j.keyLength=32;memset(j.key,0xa5,32);}return j;}
bool zero(const void*p,size_t n){auto b=(const uint8_t*)p;for(size_t i=0;i<n;++i)if(b[i])return false;return true;}
int count(int e){int n=0;for(int v:events)n+=v==e;return n;}
int main(){
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;f.hardware.ic.ic_if.if_flags=IFF_UP;auto j=request();assert(f.startWCLJoin(j)==0&&f.joinDeferred&&f.joinPending&&dispatched==0&&zero(&j,sizeof(j)));
 f.life(IEEE80211_EVT_DRIVER_READY);assert(f.joinDeferred&&dispatched==0);f.hardware.ic.ic_if.if_flags|=IFF_RUNNING;f.life(IEEE80211_EVT_DRIVER_READY);assert(dispatched==1&&!f.joinDeferred&&f.joinPending&&zero(&f.deferredJoin,sizeof(f.deferredJoin)));
 f.life(IEEE80211_EVT_DRIVER_READY);assert(dispatched==1);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;auto j=request(true);assert(f.startWCLJoin(j)==0);f.scanPending=true;f.wclLinkIndicated=true;f.hardware.ic.ic_wcl_mac_reconfig=true;f.pauseWCLForSleep();assert(!f.joinPending&&!f.joinDeferred&&!f.scanPending&&!f.wclDriverReady&&f.wclSleepPending&&!f.hardware.ic.ic_wcl_mac_reconfig);assert(zero(&f.deferredJoin,sizeof(f.deferredJoin))&&f.lastWclScanMs==0&&dispatched==0);
 assert(count(AirportWCL::ScanDone)==1&&count(AirportWCL::ConnectComplete)==1&&count(AirportWCL::LinkStatus)==1);f.pauseWCLForSleep();assert(count(AirportWCL::ScanDone)==1&&count(AirportWCL::ConnectComplete)==1&&count(AirportWCL::LinkStatus)==1);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;f.hardware.ic.ic_wcl_mac_reconfig=true;auto j=request(true);assert(f.startWCLJoin(j)==0);f.life(IEEE80211_EVT_DRIVER_STOPPED);assert(f.joinDeferred&&f.deferredJoin.key[0]==0xa5&&count(AirportWCL::ConnectComplete)==0);f.life(IEEE80211_EVT_DRIVER_READY);assert(dispatched==1&&!f.joinDeferred&&!f.hardware.ic.ic_wcl_mac_reconfig&&f.dispatchedJoin.key[0]==0xa5);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;f.wclDriverReady=true;f.scanPending=true;auto j=request();assert(f.startWCLJoin(j)==0&&f.joinDeferred&&dispatched==0);f.finishWCLScan(0);assert(events.size()==2&&events[0]==AirportWCL::ScanDone&&events[1]==999&&dispatched==1);f.finishWCLScan(0);assert(dispatched==1);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;auto j=request(true);assert(f.startWCLJoin(j)==0);f.life(IEEE80211_EVT_DRIVER_STOPPED);assert(!f.joinPending&&!f.joinDeferred&&zero(&f.deferredJoin,sizeof(f.deferredJoin))&&count(AirportWCL::ConnectComplete)==1);f.life(IEEE80211_EVT_DRIVER_READY);assert(dispatched==0);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;auto first=request(true);assert(f.startWCLJoin(first)==0);auto duplicate=request();assert(f.startWCLJoin(duplicate)==kIOReturnBusy&&f.deferredJoin.key[0]==0xa5&&zero(&duplicate,sizeof(duplicate)));}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;auto j=request();j.lowerAuth=99;assert(f.startWCLJoin(j)==kIOReturnUnsupported&&!f.joinDeferred&&zero(&j,sizeof(j)));}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;auto j=request();assert(f.startWCLJoin(j)==0);f.wclDriverReady=true;f.instance->systemSleeping=true;f.resumeWCLJoin();assert(dispatched==0&&f.joinDeferred);f.instance->systemSleeping=false;f.wclStopping=true;f.resumeWCLJoin();assert(dispatched==0);}
 {events.clear();dispatched=0;AirportItlwmSkywalkInterface f;f.pauseWCLForSleep();f.wclDriverReady=true;f.resumeWCLJoin();assert(dispatched==0&&zero(&f.deferredJoin,sizeof(f.deferredJoin)));} // No cached old-network auto-connect.
 puts("PASS actual WCL sleep/ready and deferral: complete pending requests, invalidate stale scan/MAC state, preserve MAC-restart request, wait for running/scan completion, dispatch once, reject duplicates and wipe keys. No connection without a native request.");
}
'''
p=Path(__file__).with_suffix('.cpp');p.write_text(pre+pause+scan+resume+finish+start+life+post,encoding='utf-8')
exe=p.with_suffix('.exe' if os.name=='nt' else '')
cc=shlex.split(os.environ.get('CXX','clang++'));flags=shlex.split(os.environ.get('TEST_CXXFLAGS','-std=c++17 -fsanitize=address,undefined'))
subprocess.run(cc+flags+[str(p),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True,timeout=10)
