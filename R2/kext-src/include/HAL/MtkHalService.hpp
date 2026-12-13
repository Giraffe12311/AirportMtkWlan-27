// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  MtkHalService.hpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/3/30.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*
* Copyright (C) 2020  钟先耀
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/

#ifndef MtkHalService_hpp
#define MtkHalService_hpp

#include <libkern/c++/OSObject.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>

#include "MtkDriverInfo.hpp"
#include "MtkAttachState.hpp"
#include "MtkDriverController.hpp"

#include <net80211/ieee80211_var.h>

class MtkHalService : public OSObject {
    OSDeclareAbstractStructors(MtkHalService)
    
public:
    
    MtkAttachState attachState;
    bool attachProtected() const {
        auto p = attachState.load();
        return p == MtkAttachState::Running || p == MtkAttachState::Abandoned;
    }
    void unbindController();
    virtual bool attach(IOPCIDevice *device) = 0;
    
    virtual void detach(IOPCIDevice *device) = 0;
    
    virtual IOReturn enable(IONetworkInterface *interface) = 0;
    
    virtual IOReturn disable(IONetworkInterface *interface) = 0;

    // SleepProbe5: drain workers outside the network workloop gate.
    virtual void drainForSleep() {}
    virtual IOReturn suspendHardware() { return kIOReturnUnsupported; }
    virtual IOReturn resumeHardware() { return kIOReturnUnsupported; }
    /*
     * A failed resumeHardware() used to leave the device marked suspended,
     * which makes enable() refuse from then on: the interface stayed offline
     * until reboot and a manual Wi-Fi power cycle could not recover it.
     * abandonResume() hands the HAL back a clean, un-suspended state so the
     * ordinary bring-up path (preinit + firmware download) can rebuild the
     * device after a wake that could not restore its context.
     */
    virtual void abandonResume() {}
    /* Why the last resumeHardware() call failed (0 = success). */
    virtual UInt32 resumeFailReason() { return 0; }
    virtual void pollInterrupts() {}
    
    virtual struct ieee80211com *get80211Controller() = 0;

    /* 0.4.83 AWDL 射频探针：切信道再切回，返回两次耗时（微秒）。默认不支持。 */
    virtual int awdlHopProbe(uint32_t, uint64_t *, uint64_t *, int *, int *) { return -100; }
    /* 0.4.90：固件 ROC（remain-on-channel）探针 —— 跳频计时交给固件，主机只发一次配置 */
    virtual int awdlRocAcquire(uint32_t, uint32_t, uint32_t) { return -100; }
    virtual int awdlRocAbort(uint32_t) { return -100; }
    virtual uint64_t awdlRocRxBytes(void) { return 0; }
#ifdef AIRPORT_WCL
    virtual IOReturn setScanHomeAwayTime(uint32_t) { return kIOReturnUnsupported; }
#endif
    
    virtual MtkDriverInfo *getDriverInfo() = 0;
    
    virtual MtkDriverController *getDriverController() = 0;
    
    virtual void free() override;

public:
    virtual bool initWithController(IOEthernetController *controller, IOWorkLoop *workloop, IOCommandGate *commandGate);
    
protected:
    
    int tsleep_nsec(void *ident, int priority, const char *wmesg, uint64_t timo);
    
    void wakeupOn(void* ident);
    
    IOEthernetController *getController();
    
    IOCommandGate *getMainCommandGate();
    
    IOWorkLoop *getMainWorkLoop();
    
private:
    IOEthernetController *controller = nullptr;
    IOCommandGate *mainCommandGate = nullptr;
    IOWorkLoop *mainWorkLoop = nullptr;

    lck_grp_t *inner_gp;
    lck_grp_attr_t *inner_gp_attr;
    lck_attr_t *inner_attr;
    lck_mtx_t *inner_lock;
};

#endif /* MtkHalService_hpp */
