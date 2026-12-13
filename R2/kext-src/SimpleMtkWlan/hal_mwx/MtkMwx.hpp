// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  MtkMwx.hpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/5/17.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*
 * MediaTek MT7922 HAL for SimpleMtkWlan.
 *
 * The driver body is ported from OpenBSD if_mwx.  This header only exposes
 * the SimpleMtkWlan HAL boundary; OpenBSD driver internals stay in MtkMwx.cpp.
 */

#ifndef MtkMwx_hpp
#define MtkMwx_hpp

#include <compat.h>
#include <HAL/MtkHalService.hpp>
#include <HAL/MtkDriverInfo.hpp>
#include <HAL/MtkDriverController.hpp>

struct mwx_softc;
struct pci_attach_args;

/*
 * Runtime tunables, set through the "SMTWTune" property of the
 * SimpleMtkWlan service (see SimpleMtkWlan::setProperties). They take
 * effect on the next association.
 */
struct smtw_tune_t {
	int ht;		/* advertise 802.11n (HT20) */
	int ba;		/* accept RX Block Ack agreements (A-MPDU RX) */
	int vht;	/* advertise 802.11ac (VHT), needs bw=80 */
	int bw;		/* max channel width to advertise: 20, 40, 80 or 160 MHz */
	int txba;	/* request TX Block Ack (A-MPDU TX) */
	int sndq;	/* if_snd length in packets (applies immediately) */
	int txs;	/* TX status report every N frames, 0 = none (immediate) */
	/*
	 * RX slot size on the data ring: 2048 (default, upstream mt76
	 * layout), 4096 or 8192. Applied when the DMA rings are allocated,
	 * i.e. at driver load - changing it needs a reload, not just a
	 * reassociation.
	 */
	int rxbuf;
	/*
	 * Advertise 802.11ax (HE). net80211 decides whether the interface can
	 * do HE from IEEE80211_F_HEON while it builds the channel list, i.e.
	 * once at attach, so this only takes effect after a reload/reboot.
	 * Boot arg smtw_he=0 switches it back off without rebuilding.
	 */
	int he;
};
extern struct smtw_tune_t smtw_tune;

/* ni_rssi = dBm - MWX_MIN_DBM, see mwx_dbm_to_rssi() (IWM_MIN_DBM in itlwm). */
#define MWX_MIN_DBM	(-100)
struct ieee80211com;
void smtw_request_reassoc(struct ieee80211com *);

class MtkMwx : public MtkHalService, MtkDriverInfo, MtkDriverController {
    OSDeclareDefaultStructors(MtkMwx)

public:
    bool attach(IOPCIDevice *device) override;
    void detach(IOPCIDevice *device) override;
    IOReturn enable(IONetworkInterface *interface) override;
    IOReturn disable(IONetworkInterface *interface) override;
    void drainForSleep() override;
    IOReturn suspendHardware() override;
    IOReturn resumeHardware() override;
    void abandonResume() override;
    UInt32 resumeFailReason() override { return lastResumeFail; }
    void pollInterrupts() override;
    struct ieee80211com *get80211Controller() override;
#ifdef AIRPORT_WCL
    /* As ItlIwm: remembered for scan timing requested by airportd. */
    IOReturn setScanHomeAwayTime(uint32_t milliseconds) override {
        get80211Controller()->ic_wcl_scan_away_time_ms = milliseconds;
        return kIOReturnSuccess;
    }
#endif
    MtkDriverInfo *getDriverInfo() override;
    MtkDriverController *getDriverController() override;
    void free() override;

    const char *getFirmwareVersion() override;
    int16_t getBSSNoise() override;
    bool is5GBandSupport() override;
    int getTxNSS() override;
    const char *getFirmwareName() override;
    UInt32 supportedFeatures() override;
    const char *getFirmwareCountryCode() override;
    uint32_t getTxQueueSize() override;

    void clearScanningFlags() override;
    IOReturn setMulticastList(IOEthernetAddress *addr, int count) override;

    static bool mwx_match(IOPCIDevice *device);

    /*
     * 真正的 attach 主体（malloc / taskq_init / getMainWorkLoop /
     * mwx_attach）。只允许从 MtkMwx::attach() 里启动的工作线程调用：
     * 这一段在 27 上可能整段卡死，必须整体处在 "有界等待" 之内。
     */
    bool mtkAttachBody(IOPCIDevice *device);
    IOPCIDevice *workerDevice = nullptr;
    IOService *workerProvider = nullptr;

    IOEthernetController *mwxController();
    int mwxSleepNsec(void *ident, int priority, const char *wmesg, uint64_t timo);
    void mwxWakeup(void *ident);

    /*
     * 0.4.83 AWDL 射频可行性探针。
     * 把空口切到 freq（MHz）对应的信道、再切回原信道，分别计时。
     * 返回 0 = 测到；-1..-5 = 前置条件不满足（无 softc / 未关联 / 找不到该信道等）。
     * 这是"能不能做 AWDL"的生死线：AWDL 存在窗口只有 16 TU ≈ 16.4 ms。
     */
    int awdlHopProbe(uint32_t freq, uint64_t *usTo, uint64_t *usBack,
                     int *rvTo, int *rvBack) override;

    /* 0.4.90 固件 ROC（remain-on-channel）：跳频计时交给固件 */
    int awdlRocAcquire(uint32_t freq, uint32_t durationMs, uint32_t token);
    int awdlRocAbort(uint32_t token);
    uint64_t awdlRocRxBytes(void);

private:
    void releaseAll();
    /* Set by every resumeHardware() failure branch, read back by the PM layer. */
    UInt32 lastResumeFail = 0;

    bool taskQueueOwned;
    struct mwx_softc *com;
    struct pci_attach_args *pci;
};

#endif /* MtkMwx_hpp */
