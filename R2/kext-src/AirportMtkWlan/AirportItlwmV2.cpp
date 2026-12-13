// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  AirportItlwmV2.cpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#include "AirportItlwmV2.hpp"

/* 诊断构建：ml_at_interrupt_context 不导出给 kext，用本地桩（恒为 0=非中断上下文） */
static inline boolean_t mtk_ml_at_interrupt_context(void) { return 0; }
#define ml_at_interrupt_context mtk_ml_at_interrupt_context
#include <sys/_netstat.h>
#include <crypto/sha1.h>
#include <net80211/ieee80211_priv.h>
#include <net80211/ieee80211_var.h>

#include "AirportItlwmSkywalkInterface.hpp"
#include "IOPCIEDeviceWrapper.hpp"

/* 0.5.18：探针要 OSDynamicCast(IO80211VirtualInterface)，需要完整类型 */
#if __IO80211_TARGET >= __MAC_26_0
#include <Airport/macOS26/IO80211VirtualInterface.h>
#else
#include <Airport/IO80211VirtualInterface.h>

#endif

/* WCL.cpp：诊断记账与发布（热路径只写静态内存） */
extern "C" void mtk_diag_note_link(int up, unsigned long long t, unsigned long long lr);
/* 0.6.21：join 成功收尾的时刻 / 抑制计数，都在 WCL.cpp 里，只写静态内存 */
extern "C" unsigned long long mtk_tl_join_finish(void);
extern "C" void mtk_diag_note_mute(unsigned long long t);
extern "C" int mtk_hold_link;
/* 0.6.23：链路是否应当保持（join 成功后为 1，leave 后为 0） */
extern "C" int mtk_link_alive;
extern "C" int mtk_keep_abort;
extern "C" int mtk_dup_join;
extern "C" int mtk_474_inject;


#define super IO80211Controller
OSDefineMetaClassAndStructors(AirportItlwm, IO80211Controller);
OSDefineMetaClassAndStructors(CTimeout, OSObject)

IO80211WorkQueue *_fWorkloop;
IOCommandGate *_fCommandGate;

/* MtkLog.cpp: driver log buffer published on the PCI device. */
void smtw_log_publish(IOService *target);
void smtw_log_start_publisher(OSObject *owner, IOWorkLoop *wl, IOService *target);
void smtw_log_stop_publisher(void);

/*
 * 0.4.98：入口计数（定义在 MtkLog.cpp，由定时器发布到 PCI 设备）。
 * 这些属性挂在 controller 上可能也读不到，所以统一走全局变量。
 */
extern "C" {
extern unsigned long mtk_p_ioctl;
extern unsigned long mtk_p_ioctl_cmd;
extern unsigned long mtk_p_skw1, mtk_p_skw1_cmd, mtk_p_skw1_req, mtk_p_skw1_ret;
extern unsigned long mtk_p_skw2, mtk_p_skw2_cmd, mtk_p_skw2_req, mtk_p_skw2_ret;
extern unsigned long mtk_p_ioc254;
extern unsigned long mtk_p_ioc254_src;

/*
 * 0.5.14：接口/控制器入口账本。27 现在已经会取信道（wcl=1 wcllast=41），
 * 但一个扫描请求都不发；airportd 每 2 秒只在问 SSID / VIRTUAL_IF_ROLE，
 * 说明它卡在"这块接口能不能用"的判定上。这几个计数器就是用来确认
 * 它到底问了哪些入口、我们的返回值是什么。
 * 位定义见 MtkLog.cpp 的 MTK_P_RULE_* 注释。
 */
extern unsigned long mtk_p_rule_hits[16];
extern unsigned long mtk_p_rule_last[16];
extern unsigned long mtk_p_power_reqs, mtk_p_power_state, mtk_p_power_last;
extern uintptr_t mtk_p_gd8_after;

/* 与 MtkLog.cpp 的 enum 保持一致 */
enum {
    MTK_P_RULE_GETPOWER = 0,
    MTK_P_RULE_OPMODE   = 1,
    MTK_P_RULE_SSID     = 2,
    MTK_P_RULE_BSSID    = 3,
    MTK_P_RULE_VIFROLE  = 4
};

/*
 * 注意：必须是外部链接（不能 static / inline）。
 * 0.5.14 第一版写成 static inline，接口那个编译单元只留下 U _mtk_p_rule_hit，
 * 进 kxld 解析失败 → kext 整个装不进去（开机后 kmutil 里根本没有本驱动）。
 */
void mtk_p_rule_hit(int rule)
{
    if (rule >= 0 && rule < 16)
        __sync_fetch_and_add(&mtk_p_rule_hits[rule], 1UL);
}

void mtk_p_rule_result(int rule, unsigned long value)
{
    if (rule >= 0 && rule < 16)
        mtk_p_rule_last[rule] = value;
}

extern "C" void mtk_p_rule_set_power(unsigned long radios, unsigned long state)
{
    __sync_fetch_and_add(&mtk_p_power_reqs, 1UL);
    mtk_p_power_state = state;
    mtk_p_power_last = radios;
}

/* 供接口侧（AirportItlwmSkywalkInterface.cpp）调用；C++ 链接，勿加 extern "C" */
void mtk_p_rule_hit(int rule);
void mtk_p_rule_result(int rule, unsigned long value);
}

/*
 * 0.5.11：controller 侧 getProperty 账本。
 * 只把取不到的 key 报给接口那边的账本（AirportItlwmSkywalkInterface.cpp），
 * 由它统一决定"问满 3 次就当存在"。这里不改任何行为。
 */
extern "C" OSObject *mtk_prop_ctrl_gate(const char *key);
extern "C" bool mtk_key_is_gateway_pub(const void *k);

/*
 * 0.5.18：虚拟接口链路探针（纯只读，所有解引用前都做内核指针范围检查）
 *
 * 27 的 apple80211getVIRTUAL_IF_ROLE 会先把这个 interface 对象
 * OSDynamicCast 成 IO80211VirtualInterface，转不过去就 return 6，
 * airportd 那头就变成 -3903。而 27 的 IO80211Controller::attachInterface
 * 只有在 [iface+0x120]->[0x58] == 1（角色 infra）时才把接口登记进
 * controller 的 [0x120]->[0x188]。
 *
 * 这两条链各自卡在哪一步，看这一条属性就够了：
 *   csize  27 认为这个类该有多大（跟我们 new 出来的实际大小对比）
 *   sky    cast 到 IO80211SkywalkInterface 成功否（应该 1）
 *   vif    cast 到 IO80211VirtualInterface 成功否（27 期望 1）
 *   midIf  iface+0x120 那个中间对象；role 是它的 +0x58，vifp 是 +0x68
 *   midCtrl/reg  controller+0x120 以及里面 +0x188 登记的接口
 */
static inline bool mtkValidKptr(const void *p)
{
    uintptr_t v = (uintptr_t)p;
    return v >= 0xFFFFFF0000000000ULL && v < 0xFFFFFFFFFFF00000ULL && (v & 7) == 0;
}

static void mtkProbeVifChain(IOService *ctrl, IOService *ifc)
{
    if (!ctrl || !ifc)
        return;

    const OSMetaClass *mc = ifc->getMetaClass();
    unsigned int csize = mc ? mc->getClassSize() : 0;

    int isSky = OSDynamicCast(IO80211SkywalkInterface, ifc) ? 1 : 0;
    int isVif = OSDynamicCast(IO80211VirtualInterface, ifc) ? 1 : 0;

    void *midIf   = *(void **)((char *)ifc  + 0x120);
    void *midCtrl = *(void **)((char *)ctrl + 0x120);

    unsigned long role = 0, vifp = 0, reg = 0;
    if (mtkValidKptr(midIf)) {
        role = *(unsigned int *)((char *)midIf + 0x58);
        vifp = *(unsigned long *)((char *)midIf + 0x68);
    }
    if (mtkValidKptr(midCtrl))
        reg = *(unsigned long *)((char *)midCtrl + 0x188);

    char buf[256];
    snprintf(buf, sizeof(buf),
             "csize=%u sky=%d vif=%d midIf=0x%lx role=%lu vifp=0x%lx midCtrl=0x%lx reg=0x%lx",
             csize, isSky, isVif,
             (unsigned long)(uintptr_t)midIf, role, (unsigned long)vifp,
             (unsigned long)(uintptr_t)midCtrl, reg);
    ctrl->setProperty("SimpleMtkWlanVif", buf);
    XYLog("[SPV] %s\n", buf);
}

OSObject *AirportItlwm::getProperty(const char *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;
    if (mtk_key_is_gateway_pub(aKey))
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    return mtk_prop_ctrl_gate(aKey);
}

OSObject *AirportItlwm::getProperty(const OSSymbol *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;
    if (mtk_key_is_gateway_pub(aKey))
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    return mtk_prop_ctrl_gate(aKey->getCStringNoCopy());
}

OSObject *AirportItlwm::getProperty(const OSString *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;
    if (mtk_key_is_gateway_pub(aKey))
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    return mtk_prop_ctrl_gate(aKey->getCStringNoCopy());
}

/*
 * MTK27 阶段闸门（诊断用）
 *
 * 27 上带 -v 启动时，屏幕在 NVRM 接管控制台之后就基本不再刷新，驱动后面的
 * IOLog 看不到；一旦驱动在 start() 里卡死，屏幕和 OC 日志都拿不到证据。
 * 于是用 boot-arg "mtk_gate=N" 让 start() 在第 N 个危险步骤之前主动退出：
 * 系统能起来 = 卡点在这一步之后；起不来 = 卡点在这一步之前。
 * 不需要任何日志，只靠"能不能进系统"就能二分。
 */
/* Clears the brick-guard flag after a *clean* attach failure (see MtkMwx.cpp). */
extern "C" void mtk27_clear_crash(void);
#ifdef AIRPORT_WCL
extern "C" void mtk_wcl_report(IOService *target, int state, unsigned nodes);
extern "C" void mtk_wcl_power(int on);
#endif

extern "C" int mtk27_gate_level(void)
{
    static int cached = -2;    if (cached == -2) {
        int v = -1;
        cached = PE_parse_boot_argn("mtk_gate", &v, sizeof(v)) ? v : -1;
    }
    return cached;
}
#define mtk_gate_level() mtk27_gate_level()

#define MTK27_MARK(name) \
    IOLog("MTK27GATE: reached %s (gate=%d)\n", (name), mtk_gate_level())

#define MTK27_GATE(n, name)                                              \
    do {                                                                 \
        if (mtk_gate_level() == (n)) {                                   \
            IOLog("MTK27GATE: bail before %s (gate=%d)\n", (name), (int)(n)); \
            return false;                                                \
        }                                                                \
    } while (0)

// SleepProbe5: stage markers deliberately contain no credentials.
void AirportItlwm::traceStage(const char *stage)
{
    XYLog("[SP5] %s\n", stage);
    setProperty("SP5Stage", stage);
    if (strncmp(stage, "start:", 6) == 0)
        setProperty("SP5LastStartStage", stage);
    smtw_log_publish(pciNub);
}

void AirportItlwm::releaseAll()
{
    interfaceStartReady = false;
    if (fHalService && fHalService->attachProtected()) return;
    if (cleanupStarted) return;
    cleanupStarted = true;
    startupComplete = false;
    systemSleeping = true;
    traceStage("cleanup:begin");
#ifdef AIRPORT_WCL
    /* 主动撤销已注册到 I/O Kit 的 BSD 接口，阻止 Apple 配置线程在控制器
     * 释放后再 start() 该接口（IOSkywalkNetworkBSDClient::start 空解引用）。*/
    if (bsdInterface) {
        bsdInterface->terminate();
    }
#endif
    smtw_log_stop_publisher();
    // Cancel hardware producers before freeing HAL state or the gate.
    if (pollTimer) {
        pollTimer->disable();
        pollTimer->cancelTimeout();
        if (pollTimer->getWorkLoop())
            pollTimer->getWorkLoop()->removeEventSource(pollTimer);
        OSSafeReleaseNULL(pollTimer);
    }
    if (watchdogTimer) {
        watchdogTimer->disable();
        watchdogTimer->cancelTimeout();
        if (watchdogTimer->getWorkLoop())
            watchdogTimer->getWorkLoop()->removeEventSource(watchdogTimer);
        OSSafeReleaseNULL(watchdogTimer);
    }
    OSSafeReleaseNULL(fWatchdogWorkLoop);
    if (linkUpTimer) {
        linkUpTimer->disable();
        linkUpTimer->cancelTimeout();
        if (linkUpTimer->getWorkLoop())
            linkUpTimer->getWorkLoop()->removeEventSource(linkUpTimer);
        OSSafeReleaseNULL(linkUpTimer);
    }
    // The WCL interface borrows scanSource. Keep it alive through stopWCL().
    if (scanSource) {
        scanSource->disable();
        scanSource->cancelTimeout();
    }
#ifdef AIRPORT_WCL
    // A failed init() does not have a usable native interface expansion.
    if (fNetIf && interfaceInitialized)
        static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->stopWCL();
#endif
    if (scanSource) {
        if (scanSource->getWorkLoop())
            scanSource->getWorkLoop()->removeEventSource(scanSource);
        OSSafeReleaseNULL(scanSource);
    }
    if (fHalService && halAttached) {
        fHalService->detach(pciNub);
        halAttached = false;
    }
    if (fNetIf && nativeInterfaceAttached) {
        detachInterface(fNetIf, true);
        nativeInterfaceAttached = false;
    }
    if (fNetIf && skywalkAttached) {
        fNetIf->detach(this);
        skywalkAttached = false;
    }
    OSSafeReleaseNULL(fNetIf);
    interfaceInitialized = false;
#ifdef AIRPORT_WCL
    OSSafeReleaseNULL(driverFaultReporter);
    OSSafeReleaseNULL(driverCoreFaultReporter);
    OSSafeReleaseNULL(driverFaultStream);
    if (driverSnapshotsPipe && driverSnapshotsPipeStarted)
        driverSnapshotsPipe->CCPipe::stopPipe();
    if (driverDataPathPipe && driverDataPathPipeStarted)
        driverDataPathPipe->CCPipe::stopPipe();
    if (driverLogPipe && driverLogPipeStarted)
        driverLogPipe->CCPipe::stopPipe();
    driverSnapshotsPipeStarted = driverDataPathPipeStarted = driverLogPipeStarted = false;
    OSSafeReleaseNULL(driverLogger);
#else
    OSSafeReleaseNULL(driverFaultReporter);
#endif
    OSSafeReleaseNULL(driverLogPipe);
    OSSafeReleaseNULL(driverDataPathPipe);
    OSSafeReleaseNULL(driverSnapshotsPipe);
    unregistPM();
    if (fHalService) fHalService->unbindController();
    // probe() retains the wrapper's HAL; this is only our reference.
    OSSafeReleaseNULL(fHalService);
    if (_fCommandGate) {
        if (_fCommandGate->getWorkLoop())
            _fCommandGate->getWorkLoop()->removeEventSource(_fCommandGate);
        OSSafeReleaseNULL(_fCommandGate);
    }
    if (_fWorkloop && ownsWorkLoopReference) {
        _fWorkloop->release();
        ownsWorkLoopReference = false;
    }
    traceStage("cleanup:complete");
}

void AirportItlwm::
eventHandler(struct ieee80211com *ic, int msgCode, void *data)
{
    AirportItlwm *that = OSDynamicCast(AirportItlwm, ic->ic_ac.ac_if.controller);
#ifdef AIRPORT_WCL
    if (!that)
        return;
#endif
    IO80211SkywalkInterface *interface = that->fNetIf;
    if (!interface)
        return;
#ifdef AIRPORT_WCL
    static_cast<AirportItlwmSkywalkInterface *>(interface)->handleWCLEvent(msgCode, data);
#else
    switch (msgCode) {
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE:
            interface->postMessage(APPLE80211_M_ASSOC_DONE, NULL, 0, 0);
            break;
        case IEEE80211_EVT_STA_DEAUTH:
            interface->postMessage(APPLE80211_M_DEAUTH_RECEIVED, NULL, 0, 0);
            break;
        default:
            break;
    }
#endif
}


void AirportItlwm::watchdogAction(IOTimerEventSource *timer)
{
    if (!startupComplete || systemSleeping || !halAttached || !fHalService)
        return;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    if (ifp->if_watchdog) (*ifp->if_watchdog)(ifp);
    /*
     * 关键修复：watchdogAction 运行在 _fWorkloop 闸门锁内！
     * 严禁在此调用 smtw_log_publish() / mtk_wcl_report() 做 setProperty()，
     * 否则会与 IORegistry / airportd 形成 ABBA 死锁。
     * 属性发布已统一交由 MtkLog.cpp 的独立私有 IOWorkLoop 处理。
     */
#ifdef AIRPORT_WCL
    /*
     * airportd never asks for a scan on 27, so announce the driver's own
     * background scan from here; finishWCLScan rate limits the event.
     */
    if (fNetIf) {
        auto skywalk = static_cast<AirportItlwmSkywalkInterface *>(fNetIf);
        /*
         * 0.6.50：boot-arg mtkfake603=N（秒）时，周期性走一遍 603 路径，
         * 让"点网络就冻"变成"到点就冻"，二分只靠改 boot-arg、不必点击。
         */
        {
            extern int mtkFake603();
            static unsigned fakeTick;
            int period = mtkFake603();
            if (period > 0 && ++fakeTick >= (unsigned)period) {
                fakeTick = 0;
                XYLog("[SP50] watchdog fake 603\n");
                skywalk->mtkFakeScanAbort();
            }
        }
        /* 0.5.23：agent 是 27 在上电之后挂上去的，可能被重建，每秒复查一次。 */
        skywalk->mtkMaybeDetachWCL();
        skywalk->notifyBackgroundWCLScan();
        skywalk->reannounceWCLDriver();
    }
#endif

    watchdogTimer->setTimeoutMS(kWatchDogTimerPeriod);
}

void AirportItlwm::fakeScanDone(OSObject *owner, IOTimerEventSource *sender)
{
#ifndef AIRPORT_WCL
    UInt32 msg = 0;
#endif
    AirportItlwm *that = (AirportItlwm *)owner;
#ifdef AIRPORT_WCL
    if (that->fNetIf)
        static_cast<AirportItlwmSkywalkInterface *>(that->fNetIf)->completeWCLScan();
#else
    that->fNetIf->postMessage(APPLE80211_M_SCAN_DONE, &msg, 4, 0);
#endif
}

bool AirportItlwm::init(OSDictionary *properties)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    bool ret = super::init(properties);
    fNetIf = nullptr;
    fHalService = nullptr;
    pciNub = nullptr;
    watchdogTimer = scanSource = pollTimer = nullptr;
    linkUpTimer = nullptr;
    fWatchdogWorkLoop = nullptr;
    bsdInterface = nullptr;
    powerOnThreadCall = powerOffThreadCall = nullptr;
    pmPolicyMaker = nullptr;
    driverLogPipe = driverDataPathPipe = driverSnapshotsPipe = nullptr;
#ifdef AIRPORT_WCL
    driverLogger = nullptr;
    driverFaultStream = nullptr;
    driverCoreFaultReporter = nullptr;
#endif
    driverFaultReporter = nullptr;
    halAttached = interfaceInitialized = skywalkAttached = nativeInterfaceAttached = false;
    interfaceStartReady = false;
    cleanupStarted = systemSleeping = sleepWasUp = startupComplete = false;
    ownsWorkLoopReference = false;
    awdlSyncEnable = true;
    power_state = 0;
    memset(geo_location_cc, 0, sizeof(geo_location_cc));
    return ret;
}

IOService* AirportItlwm::probe(IOService *provider, SInt32 *score)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    IOPCIEDeviceWrapper *wrapper = OSDynamicCast(IOPCIEDeviceWrapper, provider);
    if (!wrapper) {
        XYLog("%s Not a IOPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    pciNub = wrapper->pciNub;
    fHalService = wrapper->fHalService;
    if (!pciNub || !fHalService) {
        XYLog("%s Not a valid IOPCIEDeviceWrapper instance\n", __FUNCTION__);
        return NULL;
    }
    fHalService->retain();
    if (_fWorkloop) {
        _fWorkloop->retain();
        ownsWorkLoopReference = true;
    }
    return super::probe(provider, score);
}

#define LOWER32(x)  ((uint64_t)(x) & 0xffffffff)
#define HIGHER32(x) ((uint64_t)(x) >> 32)

bool AirportItlwm::
initCCLogs()
{
    CCPipeOptions driverLogOptions = { 0 };
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 1;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "Itlwm_Logs", sizeof(driverLogOptions.file_name));
    snprintf(driverLogOptions.name, sizeof(driverLogOptions.name), "wlan%d", 0);
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = 0x1000000;
    driverLogOptions.pad10 = 2;
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverLogPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "DriverLogs", &driverLogOptions);
    XYLog("%s driverLogPipeRet %d\n", __FUNCTION__, driverLogPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverLogPipe || !getWorkLoop())
        return false;
    // The factory only initializes the pipe. startPipe creates its event sources.
    // Qualify the native method: do not dispatch through the legacy CCPipe header.
    driverLogPipeStarted = driverLogPipe->CCPipe::startPipe();
    if (!driverLogPipeStarted)
        return false;
    CCStreamOptions loggerOptions = {};
    CCStream *logger = CCStream::withPipeAndName(driverLogPipe, "AirportItlwm", &loggerOptions);
    driverLogger = OSDynamicCast(CCLogStream, logger);
    if (!driverLogger) {
        OSSafeReleaseNULL(logger);
        return false;
    }
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0;
    driverLogOptions.log_data_type = 0;
    driverLogOptions.pipe_size = 0x200000;
    driverLogOptions.min_log_size_notify = 0xccccc;
    driverLogOptions.notify_threshold = 1000;
    strlcpy(driverLogOptions.file_name, "AppleBCMWLAN_Datapath", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pad9 = HIGHER32(0x202800000);
    driverLogOptions.pad10 = LOWER32(0x202800000);
    driverLogOptions.file_options = 0;
    driverLogOptions.log_policy = 0;
    driverDataPathPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "DatapathEvents", &driverLogOptions);
    XYLog("%s driverDataPathPipeRet %d\n", __FUNCTION__, driverDataPathPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverDataPathPipe)
        return false;
    driverDataPathPipeStarted = driverDataPathPipe->CCPipe::startPipe();
    if (!driverDataPathPipeStarted)
        return false;
#endif

    memset(&driverLogOptions, 0, sizeof(driverLogOptions));
    driverLogOptions.pipe_type = 0x200000001;
    driverLogOptions.log_data_type = 2;
    strlcpy(driverLogOptions.file_name, "StateSnapshots", sizeof(driverLogOptions.file_name));
    strlcpy(driverLogOptions.name, "0", sizeof(driverLogOptions.name));
    strlcpy(driverLogOptions.directory_name, "WiFi", sizeof(driverLogOptions.directory_name));
    driverLogOptions.pipe_size = 128;
    driverSnapshotsPipe = CCPipe::withOwnerNameCapacity(this, "com.zxystd.AirportItlwm", "StateSnapshots", &driverLogOptions);
    XYLog("%s driverSnapshotsPipeRet %d\n", __FUNCTION__, driverSnapshotsPipe != NULL);
#ifdef AIRPORT_WCL
    if (!driverSnapshotsPipe)
        return false;
    driverSnapshotsPipeStarted = driverSnapshotsPipe->CCPipe::startPipe();
    if (!driverSnapshotsPipeStarted)
        return false;
#endif

    CCStreamOptions faultReportOptions = { 0 };
    faultReportOptions.stream_type = 1;
    faultReportOptions.console_level = 0xFFFFFFFFFFFFFFFF;
#ifdef AIRPORT_WCL
    driverFaultStream = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
    CCDataStream *dataStream = OSDynamicCast(CCDataStream, driverFaultStream);
    if (!dataStream || !_fWorkloop) {
        return false;
    }
    driverCoreFaultReporter = CCFaultReporter::withStreamWorkloop(dataStream, _fWorkloop);
    if (!driverCoreFaultReporter) {
        return false;
    }
    driverFaultReporter = IO80211FaultReporter::allocWithParams(driverCoreFaultReporter);
    if (!OSDynamicCast(CommonFaultReporter, driverFaultReporter)) {
        return false;
    }
#else
    driverFaultReporter = CCStream::withPipeAndName(driverSnapshotsPipe, "FaultReporter", &faultReportOptions);
#endif
    XYLog("%s driverFaultReporterRet %d\n", __FUNCTION__, driverFaultReporter != NULL);
    return driverLogPipe && driverDataPathPipe && driverSnapshotsPipe && driverFaultReporter;
}

/*
 * Publish the driver log on the PCI device whether start succeeds or not,
 * so a failed bring-up can still be read with ioreg (tools/mtklog.sh).
 */
/* ============ 0.4.75 AWDL 探针：第二 Skywalk 接口完整流程 ============
 * 复盘 0.4.69：当时该方案已走通 init/角色/attach（setInterfaceRole(6) 返回 "AirLink"），
 * 却因把 attachInterface 的 bool 返回值误判为 IOReturn 而在中途放弃。
 * 本版补齐：attach → attachInterface(bool) → initRegistrationInfo →
 * mExpansionData 两个 RegistrationInfo → start，全部按主接口的流程。
 * 触发时机：开机 20s 后（避开驱动未就绪）。
 */
static AirportItlwmSkywalkInterface *g_awdlIf = nullptr;
static IOTimerEventSource *g_awdlTimer = nullptr;
static AirportItlwm *g_awdlDrv = nullptr;
static AirportItlwmEthernetInterface *g_awdlEth = nullptr;   /* 0.4.77：BSD 侧封装，保活 */

/* 0.4.77：是否由驱动自己创建 AWDL 的 BSD 接口（smtw_awdlbsd=0 可关） */
static bool
awdlBsdEnabled()
{
    static int cached = -1;
    if (cached < 0) {
        int v = 0;
        /*
         * 0.4.82：默认关闭。
         * 0.4.77~0.4.81 的 BSD 接口创建虽然全部失败，但会扰动 BSD 命名分配
         * （实测把 Wi-Fi 从 en0 顶成 en3，并多出一个重复的 Wi-Fi 服务）。
         * 需要继续实验时用 boot-arg `smtw_awdlbsd=1` 显式打开。
         */
        if (!PE_parse_boot_argn("smtw_awdlbsd", &v, sizeof(v)))
            v = 0;
        cached = v;
    }
    return cached != 0;
}

struct AwdlBsdJob {
    AirportItlwm *drv;
    IO80211SkywalkInterface *ifc;
};

/* 0.4.89：Apple 侧登记的虚拟接口对象，必须保活 */
static IO80211VirtualInterface *g_awdlVif = nullptr;

static void
awdlBsdThread(void *arg)
{
    AwdlBsdJob *job = (AwdlBsdJob *)arg;
    if (job) {
        if (job->drv && job->ifc) {
            AirportItlwmEthernetInterface *eth = nullptr;
            job->drv->createAwdlBsdInterface(job->ifc, &eth);
            g_awdlEth = eth;                         /* 保活 */
        }
        IOFree(job, sizeof(*job));
    }
}

/*
 * 0.4.76：Apple 导出的虚拟接口 BSD 创建函数（ioctl 处理器内部真正干活的那个）。
 * 原型见反汇编：IOReturn apple80211setVIRTUAL_IF_CREATE(IO80211SkywalkInterface*,
 * apple80211_virt_if_create_data*)。Skywalk 接口建好后调它，Apple 负责：
 * 校验 role → 调驱动的 setVIRTUAL_IF_CREATE → 创建并命名 BSD 接口（"awdl0"/"AirLink"）。
 */
extern IOReturn apple80211setVIRTUAL_IF_CREATE(IO80211SkywalkInterface *,
                                               struct apple80211_virt_if_create_data *);

static void
awdlSecondIfTimerFired(OSObject *, IOTimerEventSource *)
{
    AirportItlwm *drv = g_awdlDrv;
    if (!drv)
        return;
    auto setStage = [&](uint64_t s) { drv->setProperty("SP51Stage", s, 32); };

    AirportItlwmSkywalkInterface *ifc = new AirportItlwmSkywalkInterface;
    if (!ifc || !ifc->initAwdlProbe(drv)) {
        setStage(1);
        if (ifc) { ifc->release(); }
        return;
    }
    OSString *name = ifc->setInterfaceRole(6);      /* role 6 → Apple 命名 "AirLink" */
    ifc->setInterfaceId(2);
    if (name)
        drv->setProperty("SP52Name", name);

    if (!ifc->attach(drv)) {
        setStage(2);                                 /* IOService::attach 失败 */
        return;
    }
    if (!drv->attachInterface(ifc, drv)) {           /* 返回 bool！ */
        setStage(3);                                 /* attachInterface 失败 */
        return;
    }
    struct IOSkywalkEthernetInterface::RegistrationInfo ri;
    memset(&ri, 0, sizeof(ri));
    if (!ifc->initRegistrationInfo(&ri, 1, sizeof(ri))) {
        setStage(4);
        return;
    }
    ifc->mExpansionData->fRegistrationInfo =
        (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    ifc->mExpansionData2->fRegistrationInfo =
        (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
    if (!ifc->mExpansionData->fRegistrationInfo || !ifc->mExpansionData2->fRegistrationInfo) {
        setStage(5);
        return;
    }
    memcpy(ifc->mExpansionData->fRegistrationInfo, &ri, sizeof(ri));
    memcpy(ifc->mExpansionData2->fRegistrationInfo, &ri, sizeof(ri));
    if (!ifc->start(drv)) {
        setStage(6);                                 /* start 失败 */
        return;
    }
    g_awdlIf = ifc;                                  /* 保活 */
    setStage(0);                                     /* Skywalk 全流程成功 */

    /*
     * ============ 0.4.89：把虚拟接口登记进 Apple 的虚拟接口表 ============
     *
     * 0.4.88 的现场数据否掉了"Apple 主动要接口"的假设：
     *   SP6ACviRole / SP6BCviMac 全空 → IO80211Controller::createVirtualInterface
     *   从来没被 Apple 调用过；一直是驱动自己在调 apple80211setVIRTUAL_IF_CREATE。
     *   airportd 那句 "Failed to match cached interface (role=awdl)" 也印证了：
     *   它在**自己缓存的接口表**里找不到 role=awdl 的条目。
     *
     * 所以必须由驱动调用 attachVirtualInterface()：
     *   IO80211Controller::attachVirtualInterface(IO80211VirtualInterface **,
     *                                            ether_addr *, UInt role, bool)
     * 让 Apple 建出 IO80211VirtualInterface（: IOService，纯登记对象，
     * 与 IOSkywalkEthernetInterface 是两套东西），角色表里有了 awdl，
     * airportd 才可能匹配上，随后才会走到 BSD 创建。
     *
     * MAC 用派生地址（本地管理位置 1 + 末字节异或），避免和主接口撞身份。
     */
    {
        IOEthernetAddress ea3;
        if (drv->getHardwareAddress(&ea3) == kIOReturnSuccess) {
            ether_addr vm;
            memcpy(&vm, &ea3, 6);
            ((uint8_t *)&vm)[0] |= 0x02;
            ((uint8_t *)&vm)[5] ^= 0x02;

            IO80211VirtualInterface *vif = nullptr;
            bool ok = drv->attachVirtualInterface(&vif, &vm, 6, true);
            drv->setProperty("SP6CAttach", (UInt64)(ok ? 1 : 2), 8);
            drv->setProperty("SP6DVifPtr", (UInt64)(uintptr_t)vif, 64);
            if (ok && vif != nullptr)
                g_awdlVif = vif;            /* 保活 */

            if (!ok || vif == nullptr) {
                /* 退一步：先自己 create 再 attach（Apple 可能要求入参非空） */
                IO80211VirtualInterface *v2 = drv->createVirtualInterface(&vm, 6);
                drv->setProperty("SP6EVif2Ptr", (UInt64)(uintptr_t)v2, 64);
                if (v2 != nullptr) {
                    bool ok2 = drv->attachVirtualInterface(&v2, &vm, 6, true);
                    drv->setProperty("SP6FAttach2", (UInt64)(ok2 ? 1 : 2), 8);
                    if (ok2 && v2 != nullptr)
                        g_awdlVif = v2;
                }
            }
        }
    }

    /* 0.4.76：调用 Apple 的 BSD 创建函数，让接口真正出现在系统里 */
    struct apple80211_virt_if_create_data cd;
    memset(&cd, 0, sizeof(cd));
    cd.version = 1;
    IOEthernetAddress ea2;
    if (drv->getHardwareAddress(&ea2) == kIOReturnSuccess) {
        memcpy(cd.mac, &ea2, 6);
        /*
         * 0.4.88：虚拟接口必须用**独立的 MAC**。
         *
         * 0.4.87 直接用主接口 MAC，结果 Apple 收到同名同 MAC 的请求后
         * 判定为"第二块 Wi-Fi 卡"：系统里冒出「Wi-Fi 2」，真 Wi-Fi 的
         * BSD 号被挤到 en3，awdl0 反而没建出来。
         *
         * 苹果自己的 awdl0 用的是派生地址。我们照同样思路：
         *   1. 置本地管理位（bit1 of 第一字节）
         *   2. 末字节异或 0x02，保证与主接口 MAC 不同
         * 这样它在系统里是一个合法但独立的身份，不会和主接口抢命名。
         */
        cd.mac[0] |= 0x02;
        cd.mac[5] ^= 0x02;
    }
    cd.role = 6;                                     /* AWDL / AirLink */
    IOReturn r = apple80211setVIRTUAL_IF_CREATE(ifc, &cd);
    drv->setProperty("SP53BsdIoctl", (UInt64)(int64_t)r, 32);
    char nm[IFNAMSIZ + 1];
    memcpy(nm, cd.bsd_name, IFNAMSIZ);
    nm[IFNAMSIZ] = 0;
    if (nm[0])
        drv->setProperty("SP54BsdName", nm);

    /*
     * ============ 0.4.77：驱动自己创建 BSD 接口 ============
     * 0.4.76 证明 apple80211setVIRTUAL_IF_CREATE 只做「校验 + 转调驱动的
     * setVIRTUAL_IF_CREATE」，bsd_name 是驱动要回填的输出字段 —— 也就是说
     * BSD ifnet 必须由驱动创建，和主接口 en0 同样的路径：
     *   new AirportItlwmEthernetInterface
     *     → initWithSkywalkInterfaceAndProvider(controller, awdlSkywalkIf)
     *     → IONetworkController::attachInterface(&ni, false)
     *     → registerService()  ← 触发 attachToDataLinkLayer → ifnet 创建
     * 接口对象同时标 isVirtual=true，让 configureInterface 跳过 ether_ifattach。
     * 失败仅记录，绝不影响主接口。
     */
    if (!awdlBsdEnabled()) {
        drv->setProperty("SP58BsdStage", (UInt64)0xEE, 32);
        return;
    }
    /*
     * 必须换线程：AirportItlwmEthernetInterface::prepareBSDGated 里的门检查是
     *   !queue->inGate() || queue->onThread()  → kIOReturnNotPermitted
     * 定时器回调跑在 workloop 线程上（onThread()==true）一定失败；
     * IOCommandGate::runAction 从外部线程调用时是「持门就地执行」，两个条件都满足。
     * 主接口 start() 能成也是因为它跑在 IOKit 的线程上，不在 workloop 上。
     */
    struct AwdlBsdJob *job = (struct AwdlBsdJob *)IOMalloc(sizeof(struct AwdlBsdJob));
    if (!job) {
        drv->setProperty("SP58BsdStage", (UInt64)0xDD, 32);
        return;
    }
    job->drv = drv;
    job->ifc = ifc;
    if (!IOCreateThread(awdlBsdThread, job)) {
        drv->setProperty("SP58BsdStage", (UInt64)0xDE, 32);
        IOFree(job, sizeof(struct AwdlBsdJob));
    }
}

bool AirportItlwm::
createAwdlBsdInterface(IO80211SkywalkInterface *skywalkIf,
                       AirportItlwmEthernetInterface **outEth)
{
    if (outEth)
        *outEth = nullptr;
    if (!skywalkIf)
        return false;

    /*
     * 0.4.80：一次开机试三种组合（每次失败只重启一次，信息量翻三倍）
     *   V0：unit 不指定、由我们调 registerService（0.4.79 的做法）
     *   V1：unit 指定为 3（怀疑默认 unit=0 与 en0 撞名 → ifnet_attach 失败）
     *   V2：doRegister=true，让控制器自己 registerService
     * 结果写进 SP71V0 / SP71V1 / SP71V2：1=拿到 ifnet，2=attach 成功但无 ifnet，3=attach 失败
     */
    static const UInt16 kVariantUnit[3] = {0, 3, 0};
    AirportItlwmEthernetInterface *good = nullptr;

    for (int v = 0; v < 3; v++) {
        pendingVirtualIf = skywalkIf;
        pendingUnit      = kVariantUnit[v];
        IONetworkInterface *ni = nullptr;
        bool att = IONetworkController::attachInterface(&ni, v == 2);
        pendingVirtualIf = nullptr;
        pendingUnit      = 0;

        AirportItlwmEthernetInterface *eth =
            att ? OSDynamicCast(AirportItlwmEthernetInterface, ni) : nullptr;
        if (!eth) {
            setProperty(v == 0 ? "SP71V0" : (v == 1 ? "SP71V1" : "SP71V2"),
                        (UInt64)3, 8);
            continue;
        }
        if (v != 2)
            eth->registerService();                  /* 触发 attachToDataLinkLayer */
        ifnet_t ifp = eth->getIfnet();
        setProperty(v == 0 ? "SP71V0" : (v == 1 ? "SP71V1" : "SP71V2"),
                    (UInt64)(ifp ? 1 : 2), 8);
        if (ifp && !good) {
            good = eth;
            const char *pfx = ifnet_name(ifp);
            setProperty("SP56IfName", OSString::withCString(pfx ? pfx : "?"));
            setProperty("SP57IfUnit", (UInt64)ifnet_unit(ifp), 32);
            char full[IFNAMSIZ];
            snprintf(full, sizeof(full), "%s%d", pfx ? pfx : "?", ifnet_unit(ifp));
            setProperty("SP59IfFull", OSString::withCString(full));
            setProperty("SP73WinVariant", (UInt64)v, 8);
        }
    }

    setProperty("SP58BsdStage", (UInt64)(good ? 0 : 4), 32);
    if (outEth)
        *outEth = good;
    return good != nullptr;
}

void
timer_call_awdl_setup(AirportItlwm *drv)
{
    /*
     * 0.6.63：**默认不再创建 AWDL 探测接口**。
     *
     * 证据：两次开机 panic 的 uptime 都是 ~20.0-20.4 秒，而这里正是
     * 20 秒后触发 awdlSecondIfTimerFired 的定时器 —— 它会 new 一个
     * AirportItlwmSkywalkInterface(轻量 init)、attachInterface，再调
     * apple80211setVIRTUAL_IF_CREATE 让 Apple 创建虚拟接口。
     * Apple 的 IOSkywalkNetworkVirtualInterface 随后被 config 线程
     * startCandidate，而它的 provider+0xc8 尚未建立 → 空指针 panic
     * （IOSkywalkNetworkBSDClient::start+0x31d，CR2=0）。
     *
     * AWDL 只服务 AirDrop/AirPlay，与基础 Wi-Fi 无关。默认关掉可消除这条
     * 随机 panic；需要 AWDL 时用 boot-arg `mtkawdl=1` 打开做实验。
     */
    int awdlOn = 0;
    (void)PE_parse_boot_argn("mtkawdl", &awdlOn, sizeof(awdlOn));
    if (!awdlOn) {
        drv->setProperty("SP51Stage", (UInt64)0xA0D10FF, 32);   /* AWDL off */
        return;
    }
    g_awdlDrv = drv;            /* 驱动生命周期长于 20s，不额外 retain */
    g_awdlTimer = IOTimerEventSource::timerEventSource(drv, awdlSecondIfTimerFired);
    if (!g_awdlTimer) {
        drv->setProperty("SP51Stage", (UInt64)0xDEAD, 32);
        return;
    }
    if (_fWorkloop)
        _fWorkloop->addEventSource(g_awdlTimer);
    g_awdlTimer->setTimeoutMS(20000);
}

/* ============ 0.4.83 AWDL 射频可行性探针 ============
 * 目的：量「关联状态下切一次信道要多久」。
 * AWDL 的存在窗口是 16 TU ≈ 16.4 ms，网卡必须在窗口期内跳到 social channel
 * （6/44/149）收发未关联帧再跳回来。往返 ≤10 ms 才有戏，否则这条路直接否掉。
 * 默认关闭，boot-arg `smtw_awdlhop=1` 打开；开机 60 秒后执行一次，8 秒后复查状态。
 */
static IOTimerEventSource *g_hopTimer = nullptr;
static IOTimerEventSource *g_hopCheckTimer = nullptr;

static bool
awdlHopEnabled()
{
    static int cached = -1;
    if (cached < 0) {
        int v = 0;
        if (!PE_parse_boot_argn("smtw_awdlhop", &v, sizeof(v)))
            v = 0;
        cached = v;
    }
    return cached != 0;
}

static void
awdlHopCheckFired(OSObject *, IOTimerEventSource *)
{
    AirportItlwm *drv = g_awdlDrv;
    if (!drv)
        return;
    struct ieee80211com *ic = drv->fHalService->get80211Controller();
    drv->setProperty("SP78StateAfter", (UInt64)ic->ic_state, 32);
    drv->setProperty("SP81BssAlive", (UInt64)(ic->ic_bss ? 1 : 0), 8);
    drv->setProperty("SP82RssiAfter",
        (UInt64)(int64_t)(ic->ic_bss && ic->ic_bss->ni_rssi ?
                          (int)ic->ic_bss->ni_rssi : 0), 32);
}

/*
 * 0.4.85：多点采样。0.4.84 只跳一次，结果不可信 ——
 *   mwx_mcu_wait_ready() 是 10 ms 粒度的 tsleep 轮询，所以任何"跳回来 12.4 ms"
 *   其实只说明固件在第一个 10 ms 片内就回了，真实射频时间被量化掉了；
 *   而"跳出去 478 ms"是固件延迟应答（≈47 个轮询片），不是射频慢。
 *   单样本 + 10 ms 量化 = 测不出真相，必须多跳几次看稳态。
 */
static const uint32_t g_hopTargets[] = { 5220, 5745, 2437, 5220, 5745, 2437 };
static const int g_hopTargetCount = (int)(sizeof(g_hopTargets) / sizeof(g_hopTargets[0]));
static const char *g_hopKeyOut[]  = { "SPH0Out",  "SPH1Out",  "SPH2Out",
                                     "SPH3Out",  "SPH4Out",  "SPH5Out" };
static const char *g_hopKeyBack[] = { "SPH0Back", "SPH1Back", "SPH2Back",
                                     "SPH3Back", "SPH4Back", "SPH5Back" };
static const char *g_hopKeyRc[]   = { "SPH0Rc",   "SPH1Rc",   "SPH2Rc",
                                     "SPH3Rc",   "SPH4Rc",   "SPH5Rc" };
static int g_hopIdx = 0;

static void
awdlHopProbeFired(OSObject *, IOTimerEventSource *)
{
    AirportItlwm *drv = g_awdlDrv;
    if (!drv)
        return;
    struct ieee80211com *ic = drv->fHalService->get80211Controller();

    if (g_hopIdx < 0 || g_hopIdx >= g_hopTargetCount)
        return;

    const uint32_t target = g_hopTargets[g_hopIdx];
    const int idx = g_hopIdx;

    drv->setProperty("SP79StateBefore", (UInt64)ic->ic_state, 32);
    drv->setProperty("SP80ChanFreq",
        (UInt64)((ic->ic_bss && ic->ic_bss->ni_chan) ?
                 ic->ic_bss->ni_chan->ic_freq : 0), 32);
    drv->setProperty("SP86HopTarget", (UInt64)target, 32);
    drv->setProperty("SP87HopIdx", (UInt64)idx, 8);

    uint64_t usTo = 0, usBack = 0;
    int rv1 = 0, rv2 = 0;
    int rc = drv->fHalService->awdlHopProbe(target, &usTo, &usBack, &rv1, &rv2);

    /* 每个样本三个属性：SPH<idx>Out / SPH<idx>Back / SPH<idx>Rc
     * 名字用静态表，避免在核心里用 snprintf。 */
    drv->setProperty(g_hopKeyOut[idx], usTo, 32);
    drv->setProperty(g_hopKeyBack[idx], usBack, 32);
    drv->setProperty(g_hopKeyRc[idx], (UInt64)(int64_t)rc, 32);

    drv->setProperty("SP74HopRc", (UInt64)(int64_t)rc, 32);
    drv->setProperty("SP75HopToUs", usTo, 32);
    drv->setProperty("SP76HopBackUs", usBack, 32);
    drv->setProperty("SP77HopRv",
        (UInt64)(((rv1 & 0xff) << 8) | (rv2 & 0xff)), 32);
    drv->setProperty("SP88HopDone", (UInt64)(idx + 1), 8);

    g_hopIdx = idx + 1;

    if (rc == 0 && g_hopIdx == 1) {
        /* 第一次跳完，8 秒后看关联还在不在
         * 注意 addEventSource 返回 IOReturn，成功是 kIOReturnSuccess(0)，
         * 不能写 if (!addEventSource(...)) —— 那样成功也被当成失败。 */
        if (g_hopCheckTimer) {
            if (_fWorkloop->addEventSource(g_hopCheckTimer) != kIOReturnSuccess)
                g_hopCheckTimer = nullptr;
            else
                g_hopCheckTimer->setTimeoutMS(8000);
        }
    }

    if (g_hopIdx < g_hopTargetCount && g_hopTimer) {
        /* 3 秒后再跳下一个目标，留出固件/AP 恢复时间 */
        g_hopTimer->setTimeoutMS(3000);
    }
}

/*
 * 0.4.86：Apple 私有 AWDL 调度接口的探针实现。
 *
 * 结构体 apple80211_awdl_sync_channel_sequence 前 16 字节布局（已核对头文件）：
 *   0..3  version
 *   4     pad1
 *   5     length
 *   6     encoding
 *   7     step_count
 *   8     duplicate_count
 *   9     fill_channel
 *   10..15 pad2[6]
 * 之后是 seqs[]，每项 apple80211_channel_sequence（信道 + 停留时长）。
 *
 * 我们只取头部两个 64 位字，不碰 seqs[]，避免结构体不完整带来的越界风险。
 * SP96SeqW0 / SP97SeqW1 有值就说明苹果栈确实把这套调度交给了驱动；
 * 只有走到这一步，讨论"用固件 ROC 按窗口跳"才有意义。
 */
void
AirportItlwm::setChannelSequenceList(apple80211_awdl_sync_channel_sequence *seq)
{
    static uint32_t calls = 0;
    calls++;
    setProperty("SP95SeqCalls", (UInt64)calls, 32);

    if (seq == nullptr) {
        setProperty("SP96SeqW0", (UInt64)0xFFFFFFFFFFFFFFFFULL, 64);
        return;
    }
    const uint64_t *w = (const uint64_t *)seq;
    setProperty("SP96SeqW0", (UInt64)w[0], 64);
    setProperty("SP97SeqW1", (UInt64)w[1], 64);

    /* 解码：step_count = 第 7 字节，encoding = 第 6 字节 */
    const uint8_t *b = (const uint8_t *)seq;
    setProperty("SP98StepCount", (UInt64)b[7], 8);
    setProperty("SP99SeqEnc", (UInt64)b[6], 8);

    /* 第一段（seqs 从偏移 16 开始）：我们只读前 8 字节做参照 */
    setProperty("SP9AW0", (UInt64)w[2], 64);

    XYLog("[AWDL] setChannelSequenceList 被调用 #%u steps=%u enc=%u\n",
          calls, b[7], b[6]);
}

/* ============ 0.4.90 固件 ROC 探针 ============
 * 目标：测"固件自己按时跳走、自己跳回"时的真实驻留。
 *
 * 手法（全程不阻塞 workloop，靠定时器分段推进）：
 *   P0 记 RX 字节 → 发 ROC(ch44, 200ms) → 60ms 后
 *   P1 记 RX 字节（此时应已离开家信道）→ 200ms 后
 *   P2 记 RX 字节 → 发 ROC ABORT → 100ms 后
 *   P3 记 RX 字节（应恢复收包）
 *
 * 判读：
 *   P1-P0 和 P2-P1 都接近 0（家信道收不到包）→ 固件确实离开了家信道
 *   P3-P2 明显变大 → abort 后回到了家信道，链路正常
 *   如果 P1-P0 跟平时一样大 → 固件根本没理这条 ROC 命令（命令号/结构不对）
 */
static IOTimerEventSource *g_rocTimer = nullptr;
static int g_rocPhase = 0;
static uint64_t g_rocB[4] = {0, 0, 0, 0};
static int g_rocRc[2] = {0, 0};
static int g_rocRounds = 0;      /* 已跑轮次 */
static bool g_rocValid = false;  /* 是否已拿到"有流量"的有效样本 */
#define ROC_MIN_FRAMES 20        /* 首个 100ms 窗口至少 20 帧才算有负载 */

static bool
awdlRocEnabled()
{
    static int cached = -1;
    if (cached < 0) {
        int v = 0;
        if (!PE_parse_boot_argn("smtw_roc", &v, sizeof(v)))
            v = 0;
        cached = v;
    }
    return cached != 0;
}

static void
awdlRocProbeFired(OSObject *, IOTimerEventSource *)
{
    AirportItlwm *drv = g_awdlDrv;
    if (!drv)
        return;
    struct ieee80211com *ic = drv->fHalService->get80211Controller();
    MtkHalService *hal = drv->fHalService;

    switch (g_rocPhase) {
    case 0:
        g_rocB[0] = hal->awdlRocRxBytes();
        drv->setProperty("SP7BStateBefore", (UInt64)ic->ic_state, 32);
        g_rocRc[0] = hal->awdlRocAcquire(5220, 300, 1);
        drv->setProperty("SP7BRocAcqRc", (UInt64)(int64_t)g_rocRc[0], 32);
        g_rocPhase = 1;
        g_rocTimer->setTimeoutMS(100);
        return;

    case 1:
        g_rocB[1] = hal->awdlRocRxBytes();
        g_rocPhase = 2;
        g_rocTimer->setTimeoutMS(300);
        return;

    case 2:
        g_rocB[2] = hal->awdlRocRxBytes();
        g_rocRc[1] = hal->awdlRocAbort(1);
        drv->setProperty("SP7CRocAbtRc", (UInt64)(int64_t)g_rocRc[1], 32);
        g_rocPhase = 3;
        g_rocTimer->setTimeoutMS(150);
        return;

    case 3:
        g_rocB[3] = hal->awdlRocRxBytes();
        g_rocRounds++;
        drv->setProperty("SP7KRounds", (UInt64)g_rocRounds, 32);
        {
            uint64_t load = g_rocB[1] - g_rocB[0];   /* 首个窗口的帧数 */
            drv->setProperty("SP7LLoad", load, 64);
            if (load < ROC_MIN_FRAMES) {
                /*
                 * 0.4.93：这一轮没有真实下行流量，结论无效。
                 * 不发布结果，45 秒后重来 —— 用户只要在这段时间里开着下载，
                 * 总有一轮会命中，不必再卡秒数。
                 */
                drv->setProperty("SP7KValid", (UInt64)2, 8);   /* 2 = 因无流量作废 */
                g_rocB[0] = g_rocB[1] = g_rocB[2] = g_rocB[3] = 0;
                g_rocPhase = 0;
                if (g_rocRounds < 12 && g_rocTimer) {
                    g_rocTimer->setTimeoutMS(45000);
                }
                return;
            }
            drv->setProperty("SP7KValid", (UInt64)1, 8);       /* 1 = 有效样本 */
            g_rocValid = true;
        }
        drv->setProperty("SP7DBytes0", g_rocB[0], 64);
        drv->setProperty("SP7DBytes1", g_rocB[1], 64);
        drv->setProperty("SP7DBytes2", g_rocB[2], 64);
        drv->setProperty("SP7DBytes3", g_rocB[3], 64);
        drv->setProperty("SP7EGap1", g_rocB[1] - g_rocB[0], 64);   /* 60ms 窗口内收到多少 */
        drv->setProperty("SP7FGap2", g_rocB[2] - g_rocB[1], 64);   /* 200ms 窗口内收到多少 */
        drv->setProperty("SP7HBack", g_rocB[3] - g_rocB[2], 64);   /* abort 后 100ms 内收到多少 */
        drv->setProperty("SP7IStateAfter", (UInt64)ic->ic_state, 32);
        drv->setProperty("SP7JDone", (UInt64)1, 8);
        g_rocPhase = 9;
        return;

    default:
        return;
    }
}

void
timer_call_awdl_roc(AirportItlwm *drv)
{
    g_awdlDrv = drv;
    g_rocPhase = 0;
    if (!_fWorkloop) {
        drv->setProperty("SP7BRocAcqRc", (UInt64)0xDEA0, 32);
        return;
    }
    g_rocTimer = IOTimerEventSource::timerEventSource(drv, awdlRocProbeFired);
    if (!g_rocTimer) {
        drv->setProperty("SP7BRocAcqRc", (UInt64)0xDEAD, 32);
        return;
    }
    if (_fWorkloop->addEventSource(g_rocTimer) != kIOReturnSuccess) {
        drv->setProperty("SP7BRocAcqRc", (UInt64)0xDEAF, 32);
        return;
    }
    /*
     * 0.4.92：延到 90 秒，给用户留出"先开持续 ping 再触发"的时间。
     * 0.4.91 的教训：家里流量是稀疏的（~12KB/s），"窗口内 0 帧"既可能是
     * 固件真的离开了信道，也可能只是没包可收 —— 两者无法区分。
     * 必须让空口上有持续下行流量（ping 网关 每 20ms 一个），0 帧才有含义。
     */
    g_rocTimer->setTimeoutMS(90000);
    drv->setProperty("SP7AArmed", (UInt64)1, 8);
}

void
timer_call_awdl_hop(AirportItlwm *drv)
{
    g_awdlDrv = drv;
    g_hopIdx = 0;
    if (!_fWorkloop) {
        drv->setProperty("SP74HopRc", (UInt64)0xDEA0, 32);
        return;
    }
    g_hopTimer = IOTimerEventSource::timerEventSource(drv, awdlHopProbeFired);
    if (!g_hopTimer) {
        drv->setProperty("SP74HopRc", (UInt64)0xDEAD, 32);
        return;
    }
    g_hopCheckTimer = IOTimerEventSource::timerEventSource(drv, awdlHopCheckFired);
    if (!g_hopCheckTimer)
        drv->setProperty("SP74HopRc", (UInt64)0xDEAE, 32);

    /* addEventSource 返回 IOReturn，成功是 kIOReturnSuccess(0)。
     * 0.4.83 误用 if (!addEventSource(...))，成功被当成失败直接 return，
     * 60000ms 的定时器从未装上 —— SP74HopRc=0xDEAF 就是这么来的。 */
    if (_fWorkloop->addEventSource(g_hopTimer) != kIOReturnSuccess) {
        drv->setProperty("SP74HopRc", (UInt64)0xDEAF, 32);
        return;
    }
    g_hopTimer->setTimeoutMS(60000);
    drv->setProperty("SP73Armed", (UInt64)1, 8);
}

bool AirportItlwm::start(IOService *provider)
{
    MTK27_MARK("start-entry");
    MTK27_GATE(0, "start-entry");
    bool ok = startImpl(provider);
    MTK27_MARK(ok ? "start-return-ok" : "start-return-fail");
#ifdef AIRPORT_WCL
    /*
     * 0.5.83：界面对象建好之后立刻装 updateBss 的补丁。必须早于任何
     * LINK_UP —— updateBss 是 27 在链路起来当刻调的，晚一步就白改。
     */
    if (ok && fNetIf != nullptr)
        static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->mtkPatchUpdateBss();
#endif
    XYLog("AirportMtkWlan start %s\n", ok ? "succeeded" : "FAILED");
    if (fHalService && fHalService->attachProtected()) return false;
    smtw_log_publish(provider ? provider->getProvider() : NULL);
    if (ok)
        smtw_log_start_publisher(this, getWorkLoop(), provider->getProvider());
    return ok;
}

bool AirportItlwm::startImpl(IOService *provider)
{
#if __IO80211_TARGET == __MAC_15_2
    if (version_major != 24 || version_minor < 2)
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
#endif
    XYLog("%s\n", __PRETTY_FUNCTION__);
    struct IOSkywalkEthernetInterface::RegistrationInfo registInfo;
    int boot_value = 0;

    traceStage("start:SleepProbe5-0.1.5 begin");
    setProperty("SP5Build", "SleepProbe5-0.1.5");
    int pollMS = 10;
    PE_parse_boot_argn("mtk_poll_ms", &pollMS, sizeof(pollMS));
    /*
     * 0.6.22：把 mtkholdlink 的解析挪到这里（startImpl 一开头，和 mtk_poll_ms
     * 同一个位置），之后 setLinkStatus 里只读全局，不做任何解析。
     */
    {
        int hv = 1;
        mtk_hold_link = PE_parse_boot_argn("mtkholdlink", &hv, sizeof(hv)) ? hv : 1;
        int kv = 1;
        mtk_keep_abort = PE_parse_boot_argn("mtkkeeponabort", &kv, sizeof(kv)) ? kv : 1;
        int dv = 1;
        mtk_dup_join = PE_parse_boot_argn("mtkdupjoin", &dv, sizeof(dv)) ? dv : 1;
        int iv = 1;
        mtk_474_inject = PE_parse_boot_argn("mtk474inject", &iv, sizeof(iv)) ? iv : 1;
    }
    pollIntervalMS = pollMS == 0 ? 0 : (UInt32)(pollMS < 5 ? 5 : (pollMS > 1000 ? 1000 : pollMS));
    UInt8 builtIn = 0;
    setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));
    setProperty("DriverKitDriver", kOSBooleanFalse);
    MTK27_MARK("before-ccLogs");
    MTK27_GATE(1, "initCCLogs");
#ifdef AIRPORT_WCL
    traceStage("start:corecapture");
    if (!initCCLogs()) {
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
#endif
    MTK27_MARK("before-super-start");
    MTK27_GATE(2, "super::start");
    traceStage("start:super");
    if (!super::start(provider)) {
#ifdef AIRPORT_WCL
        releaseAll();
#endif
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    MTK27_MARK("before-busmaster");
    MTK27_GATE(3, "pci busmaster");
    pciNub->setBusMasterEnable(true);
    pciNub->setIOEnable(true);
    pciNub->setMemoryEnable(true);
    pciNub->configWrite8(0x41, 0);
    if (pciNub->requestPowerDomainState(kIOPMPowerOn,
                                        (IOPowerConnection *) getParentEntry(gIOPowerPlane), IOPMLowestState) != IOPMNoErr) {
        super::stop(provider);
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    MTK27_MARK("before-pci-pm");
    MTK27_GATE(4, "initPCIPowerManagement");
    if (initPCIPowerManagment(pciNub) == false) {
        super::stop(pciNub);
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    if (_fWorkloop == NULL) {
        XYLog("No _fWorkloop!!\n");
        super::stop(pciNub);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    MTK27_MARK("before-commandgate");
    MTK27_GATE(5, "commandGate/mediums");
    traceStage("start:gate");
    _fCommandGate = IOCommandGate::commandGate(this, (IOCommandGate::Action)AirportItlwm::tsleepHandler);
    if (_fCommandGate == 0) {
        XYLog("No command gate!!\n");
        super::stop(pciNub);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    _fWorkloop->addEventSource(_fCommandGate);
    const IONetworkMedium *primaryMedium;
    if (!createMediumTables(&primaryMedium) ||
        !setCurrentMedium(primaryMedium) || !setSelectedMedium(primaryMedium)) {
        XYLog("setup medium fail\n");
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    MTK27_MARK("before-hal-controller");
    MTK27_GATE(6, "hal initWithController");
    traceStage("start:hal-controller");
    if (!fHalService->initWithController(this, _fWorkloop, _fCommandGate)) {
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    if (!fHalService->get80211Controller()) {
        super::stop(provider);
        releaseAll();
        return false;
    }
    fHalService->get80211Controller()->ic_event_handler = eventHandler;

    if (PE_parse_boot_argn("-novht", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOVHT;
    if (PE_parse_boot_argn("-noht40", &boot_value, sizeof(boot_value)))
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_NOHT40;

#ifdef AIRPORT_WCL
    int he_enabled = 0;
    if (PE_parse_boot_argn("itlwm_he", &he_enabled, sizeof(he_enabled)) && he_enabled == 1)
        fHalService->get80211Controller()->ic_userflags |= IEEE80211_F_HEON;
#endif

    MTK27_MARK("before-hal-attach");
    MTK27_GATE(7, "hal attach (firmware)");
    traceStage("start:hal-attach");
    if (!fHalService->attach(pciNub)) {
        XYLog("attach fail\n");
        if (fHalService->attachProtected()) return false;
        mtk27_clear_crash();          /* clean failure: do not skip next boot */
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    halAttached = true;
    MTK27_MARK("after-hal-attach");
    MTK27_GATE(8, "watchdog setup");
    // Same serialization domain as IOInterruptEventSource and pollTimer.
    fWatchdogWorkLoop = _fWorkloop;
    if (fWatchdogWorkLoop) fWatchdogWorkLoop->retain();
    if (fWatchdogWorkLoop == NULL) {
        XYLog("init watchdog workloop fail\n");
        fHalService->detach(pciNub);
        halAttached = false;
        super::stop(pciNub);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    watchdogTimer = IOTimerEventSource::timerEventSource(this, OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportItlwm::watchdogAction));
    if (!watchdogTimer) {
        XYLog("init watchdog fail\n");
        fHalService->detach(pciNub);
        halAttached = false;
        super::stop(pciNub);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    fWatchdogWorkLoop->addEventSource(watchdogTimer);
    scanSource = IOTimerEventSource::timerEventSource(this, &fakeScanDone);
#ifdef AIRPORT_WCL
    if (!scanSource || _fWorkloop->addEventSource(scanSource) != kIOReturnSuccess) {
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
#else
    _fWorkloop->addEventSource(scanSource);
#endif
    scanSource->enable();

    /* 0.5.59：延迟 link up 专用定时器（与 scanSource 同一 workloop） */
    linkUpTimer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportItlwm::linkUpTimerAction));
    if (linkUpTimer)
        _fWorkloop->addEventSource(linkUpTimer);
    else
        XYLog("[SP59] link up timer alloc failed\n");

    MTK27_MARK("before-netif-alloc");
    MTK27_GATE(9, "skywalk interface init");
    traceStage("start:native-interface-init");
    fNetIf = new AirportItlwmSkywalkInterface;
#ifdef AIRPORT_WCL
    if (!fNetIf || !static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->init(this)) {
#else
    if (!fNetIf->init(this)) {
#endif
        XYLog("Skywalk interface init fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    interfaceInitialized = true;
    fNetIf->setInterfaceRole(1);
    fNetIf->setInterfaceId(1);

#ifndef AIRPORT_WCL
    traceStage("start:corecapture");
    if (!initCCLogs()) {
        XYLog("CCLog init fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
#endif
    MTK27_MARK("before-netif-attach");
    MTK27_GATE(10, "fNetIf attach");
    if (!fNetIf->attach(this)) {
        XYLog("attach to service fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    skywalkAttached = true;
    MTK27_MARK("before-attachInterface");
    MTK27_GATE(11, "attachInterface(skywalk)");
    if (!attachInterface(fNetIf, this)) {
        XYLog("attach to interface fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    nativeInterfaceAttached = true;
    mtkProbeVifChain(this, fNetIf);
    MTK27_MARK("before-bsd-interface");
    MTK27_GATE(12, "IONetworkController attachInterface(bsd)");
    traceStage("start:bsd-interface");
    if (!IONetworkController::attachInterface((IONetworkInterface **)&bsdInterface,
#ifdef AIRPORT_WCL
                                             false
#else
                                             true
#endif
                                             )) {
        XYLog("attach to IONetworkController interface fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    memset(&registInfo, 0, sizeof(registInfo));
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        XYLog("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
#ifdef AIRPORT_WCL
    fNetIf->mExpansionData->fRegistrationInfo = (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo = (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
    if (!fNetIf->mExpansionData->fRegistrationInfo || !fNetIf->mExpansionData2->fRegistrationInfo) {
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registInfo, sizeof(registInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registInfo, sizeof(registInfo));
    /*
     * 0.6.38：把"启动时推迟 BSD attach"变成可关闭项。
     *
     * 原来无条件 deferBSDAttach(true)，意味着 start() 阶段不让 Skywalk 层
     * 把 netif 挂到 BSD ifnet 上，等"以后"再挂 —— 但代码里从来没有第二处
     * 取消推迟。IORegistry 上因此长期挂着 IODeferBSDAttach = Yes。
     *
     * 本版默认仍按旧行为在启动时推迟（避免 start() 早期就挂 BSD 造成冲突），
     * 真正的"取消推迟"放到链路起来那一刻做（见 mtkFinishBSDAttach）。
     * mtkdefer=0 可让启动时就不推迟，用于对照实验。
     */
    if (fNetIf->getInterfaceRole() == 1) {
        int wantEarlyDefer = 1;
        (void)PE_parse_boot_argn("mtkdefer", &wantEarlyDefer, sizeof(wantEarlyDefer));
        fNetIf->deferBSDAttach(wantEarlyDefer > 0);
        setProperty("SP74DeferEarly", (UInt64)(wantEarlyDefer > 0 ? 1 : 0), 32);
    }
    MTK27_MARK("before-netif-start");
    MTK27_GATE(13, "fNetIf->start");
    traceStage("start:native-interface-start");
    interfaceStartReady = true;
    if (!fNetIf->start(this)) {
        interfaceStartReady = false;
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }

    /*
     * ============ 0.4.74 AWDL 探针：延迟创建（20s）============
     * 0.4.73 实测：role=7 过了第一道门，但 vif init 仍返回 false。
     * 新假设：我们在 start() 内部调用太早——此时 BSD 接口尚未挂完、
     * dataLinkLayerAttachComplete 未发出。真 Mac 上 airportd 是开机十几秒后才来。
     * 改为 20 秒后在 workloop 里重试，并对比 attachVirtualInterface 的第 4 参数
     * false / true 两种组合（SP49 / SP50 分别记录结果指针）。
     */
    if (mwx_awdl_probe(nullptr)) {
        timer_call_awdl_setup(this);
    }

    /*
     * 0.4.83：AWDL 射频可行性探针（默认关，boot-arg smtw_awdlhop=1 才启用）。
     * 开机 60 秒后跳一次信道并计时 —— 这是"能不能做 AWDL"的生死线。
     */
    if (awdlHopEnabled()) {
        timer_call_awdl_hop(this);
    }

    /* 0.4.90：固件 ROC 探针（boot-arg smtw_roc=1 才启用） */
    if (awdlRocEnabled()) {
        timer_call_awdl_roc(this);
    }

#else
    if (!fNetIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        XYLog("initRegistrationInfo fail\n");
        super::stop(provider);
        releaseAll();
        XYLog("[SP5] START FAIL line=%u\n", __LINE__);
        setProperty("SP5FailureLine", (UInt64)__LINE__, 32);
        return false;
    }
    fNetIf->mExpansionData->fRegistrationInfo = (struct IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkNetworkInterface::RegistrationInfo));
    fNetIf->mExpansionData2->fRegistrationInfo = (struct IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(sizeof(struct IOSkywalkEthernetInterface::RegistrationInfo));
    memcpy(fNetIf->mExpansionData->fRegistrationInfo, &registInfo, sizeof(registInfo));
    memcpy(fNetIf->mExpansionData2->fRegistrationInfo, &registInfo, sizeof(registInfo));
    if (fNetIf->getInterfaceRole() == 1)
        fNetIf->deferBSDAttach(true);
    interfaceStartReady = true;
    if (!fNetIf->start(this)) {
        interfaceStartReady = false;
        super::stop(provider);
        releaseAll();
        return false;
    }

#endif
    setLinkStatus(kIONetworkLinkValid);
    if (TAILQ_EMPTY(&fHalService->get80211Controller()->ic_ess))
        fHalService->get80211Controller()->ic_flags |= IEEE80211_F_AUTO_JOIN;
    /* 先置 startupComplete，再 registerService：保证接口被配置线程看到时
     * 控制器已完成初始化，避免 IOSkywalkNetworkBSDClient::start 解引用空锁。*/
    startupComplete = true;
#ifdef AIRPORT_WCL
    bsdInterface->registerService();
#endif
    if (pollIntervalMS) {
        pollTimer = IOTimerEventSource::timerEventSource(this,
            OSMemberFunctionCast(IOTimerEventSource::Action, this, &AirportItlwm::pollAction));
        if (pollTimer && _fWorkloop->addEventSource(pollTimer) == kIOReturnSuccess) {
            pollTimer->setTimeoutMS(pollIntervalMS);
        } else {
            OSSafeReleaseNULL(pollTimer);
            XYLog("[SP5] optional poll timer unavailable; IRQ-only mode\n");
        }
    }
    MTK27_MARK("before-final-registerService");
    MTK27_GATE(14, "final registerService");
    traceStage("start:ready");
    registerService();
    return true;
}

void AirportItlwm::stop(IOService *provider)
{
    interfaceStartReady = false;
    startupComplete = false;
    if (fHalService && fHalService->attachProtected()) return;
    traceStage("stop:begin");
    super::stop(provider);
    releaseAll();
}

void AirportItlwm::free()
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    if (fHalService != NULL) {
        fHalService->release();
        fHalService = NULL;
    }
    if (syncFrameTemplate != NULL && syncFrameTemplateLength > 0) {
        IOFree(syncFrameTemplate, syncFrameTemplateLength);
        syncFrameTemplateLength = 0;
        syncFrameTemplate = NULL;
    }
    if (roamProfile != NULL) {
        IOFree(roamProfile, sizeof(struct apple80211_roam_profile_band_data));
        roamProfile = NULL;
    }
    if (btcProfile != NULL) {
        IOFree(btcProfile, sizeof(struct apple80211_btc_profiles_data));
        btcProfile = NULL;
    }
    super::free();
}

bool AirportItlwm::createWorkQueue()
{
    XYLog("%s %d\n", __FUNCTION__, _fWorkloop != 0);
    return _fWorkloop != 0;
}

#ifdef AIRPORT_WCL
IOWorkLoop *AirportItlwm::getWorkLoop() const
{
    return _fWorkloop;
}
#endif

IO80211WorkQueue *AirportItlwm::getWorkQueue()
#ifdef AIRPORT_WCL
const
#endif
{
    return _fWorkloop;
}

#ifdef AIRPORT_WCL
CommonFaultReporter *AirportItlwm::getFaultReporterFromDriver()
#else
void *AirportItlwm::getFaultReporterFromDriver()
#endif
{
    return driverFaultReporter;
}

IOReturn AirportItlwm::enable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
#ifdef AIRPORT_WCL
    mtk_wcl_power(1);
#endif
    super::enable(netif);
    _fCommandGate->enable();
    if (power_state)
        enableAdapter(bsdInterface);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::disable(IO80211SkywalkInterface *netif)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
#ifdef AIRPORT_WCL
    mtk_wcl_power(0);
#endif
    super::disable(netif);
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

bool AirportItlwm::configureInterface(IONetworkInterface *netif)
{
    IONetworkData *nd;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;

    /*
     * 0.4.77：虚拟接口（AWDL/AirLink）不共享主接口的 80211com ifp。
     * 「虚拟接口」与 en0 共用同一个 ieee80211com，若这里再跑一次
     * ether_ifattach(ifp, ...) 会把同一个 ifnet 二次绑定到另一个
     * IOEthernetInterface 上 —— 轻则统计错乱，重则 panic。
     * 只做父类处理然后返回。
     */
    AirportItlwmEthernetInterface *veth =
        OSDynamicCast(AirportItlwmEthernetInterface, netif);
    if (veth && veth->isVirtual) {
        setProperty("SP60CfgVirtual", (UInt64)1, 8);
        return super::configureInterface(netif);
    }

    if (super::configureInterface(netif) == false) {
        XYLog("super failed\n");
        return false;
    }

    nd = netif->getParameter(kIONetworkStatsKey);
    if (!nd || !(fpNetStats = (IONetworkStats *)nd->getBuffer())) {
        XYLog("network statistics buffer unavailable?\n");
        return false;
    }
    ifp->netStat = fpNetStats;
    ether_ifattach(ifp, OSDynamicCast(IOEthernetInterface, netif));
    fpNetStats->collisions = 0;
#ifdef __PRIVATE_SPI__
#ifdef AIRPORT_WCL
    if (netif->configureOutputPullModel(fHalService->getDriverInfo()->getTxQueueSize(),
        kIONetworkWorkLoopSynchronous, 0,
        IOEthernetInterface::kOutputPacketSchedulingModelNormal, 0) != kIOReturnSuccess)
        return false;
#else
    netif->configureOutputPullModel(fHalService->getDriverInfo()->getTxQueueSize(), 0, 0, IOEthernetInterface::kOutputPacketSchedulingModelNormal, 0);
#endif
#endif

    return true;
}

IONetworkInterface *AirportItlwm::createInterface()
{
    AirportItlwmEthernetInterface *netif = new AirportItlwmEthernetInterface;
    if (!netif)
        return NULL;
    /*
     * 0.4.77：pendingVirtualIf 非空时，说明这次 attachInterface 是在为
     * AWDL(AirLink) 虚拟接口造 BSD 封装，包的是那个 Skywalk 对象而不是 fNetIf。
     */
    IO80211SkywalkInterface *swIf = pendingVirtualIf ? pendingVirtualIf : fNetIf;
    if (!netif->initWithSkywalkInterfaceAndProvider(this, swIf)) {
        netif->release();
        return NULL;
    }
    if (pendingVirtualIf) {
        netif->isVirtual = true;
        netif->vifRole   = 6;
        if (pendingUnit) {
            bool okUnit = netif->setVifUnit(pendingUnit);
            this->setProperty("SP72UnitOk", (UInt64)(okUnit ? pendingUnit : 0xFFFF), 32);
        }
    }
    return netif;
}

bool AirportItlwm::createMediumTables(const IONetworkMedium **primary)
{
    IONetworkMedium    *medium;

    OSDictionary *mediumDict = OSDictionary::withCapacity(2);
    if (mediumDict == NULL) {
        XYLog("Cannot allocate OSDictionary\n");
        return false;
    }

    medium = IONetworkMedium::medium(kIOMediumIEEE80211, 54000000);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();
    if (primary) {
        *primary = medium;
    }
    medium = IONetworkMedium::medium(kIOMediumIEEE80211None, 0);
    IONetworkMedium::addMedium(mediumDict, medium);
    medium->release();

    bool result = publishMediumDictionary(mediumDict);
    if (!result) {
        XYLog("Cannot publish medium dictionary!\n");
    }

    mediumDict->release();
    return result;
}

IOReturn AirportItlwm::selectMedium(const IONetworkMedium *medium) {
    setSelectedMedium(medium);
    return kIOReturnSuccess;
}

bool AirportItlwm::
setLinkStatus(UInt32 status, const IONetworkMedium * activeMedium, UInt64 speed, OSData * data)
{
    struct _ifnet *ifq = &fHalService->get80211Controller()->ic_ac.ac_if;
    if (status == currentStatus) {
        return true;
    }
    /*
     * 0.6.21：抑制"join 刚完成时被按下去的链路"。
     *
     * 实测（0.6.20，同一次开机内）：
     *   [SP78] 0x1 -> 0x3 lr=0xffffff8016b241d7   ← up，来自本 kext
     *   [SP77] setWCL_LINK_STATE_UPDATE #2 b=0000000000000000 0101aaaa00000000
     *   [SP78] 0x3 -> 0x1 lr=0xffffff8013868691   ← down，lr 落在 Apple 映像
     * 两点相差 -50.4MB（锚点 0xffffff8016ac7e30），确认不是我们打下去的；
     * 且 [SP58] bssget rc=0x0 len=2116 已经成功、state=4 port=1，
     * 也就是说这一刀落下时链路本身是好的。
     *
     * 474 槽在 __MAC_26_0 目标下直接进 Apple 自己的实现，无法在那里拦，
     * 但它最终调用的就是我们这个覆写 —— 这里是唯一能拦的位置。
     *
     * 只在"join 成功收尾后 2.5 秒内"生效（平时 f=0，开机早期完全不受影响），
     * 超过这个窗口的 down 一律照原样执行，避免掩盖真正的断开。
     * boot-arg `mtkholdlink=0` 可整体关掉。
     */
    if (!(status & kIONetworkLinkActive)) {
        /*
         * 0.6.22：先判断 fAt（开机时恒为 0，一次调用就返回），
         * 只有真正在窗口内才读全局和取时间 —— 开机路径上不新增任何调用。
         */
        const unsigned long long fAt = mtk_tl_join_finish();
        const unsigned long long now = fAt ? (unsigned long long)airport_up_time() : 0;
        /*
         * 0.6.23：不再只看 join 后 2.5 秒。
         *
         * 实测（0.6.22）：join 在 148634 收尾，四次 down 全被窗口拦住，
         * en1 显示 active —— 但核心在 360296 才发 abort，abort -> leave ->
         * ic_state=1(INIT)，链路变空壳：RX 还能收 BSS 的组播，而 mwx_start
         * 因为 state!=RUN 把所有数据帧静默丢掉（DHCP 的 5 个 DISCOVER 一个
         * 都没上过天，网关 ARP 也不应答）。
         *
         * 所以判据改成"链路应当保持"：join 成功过（fAt!=0）、没有被主动
         * leave（mtk_link_alive=1）、且协议层确实在 RUN。三者同时成立时，
         * 任何 down 都是 27 在回收 join 任务，拦下。
         * 用户自己关 Wi-Fi / 主动断开走 leaveWCLNetwork，会把
         * mtk_link_alive 清 0、ic_state 也会离开 RUN，那时 down 照原样执行。
         */
        auto icc = (fAt != 0 && mtk_link_alive > 0 && fHalService)
                       ? fHalService->get80211Controller() : nullptr;
        const bool inRun = (icc && icc->ic_state == IEEE80211_S_RUN);
        const bool win = (fAt != 0 && mtk_hold_link > 0 && now >= fAt && (now - fAt) <= 2500ULL);
        const bool alive = (fAt != 0 && mtk_hold_link > 0 && mtk_link_alive > 0 && inRun);
        if (win || alive) {
            mtk_diag_note_mute(now);
            XYLog("[SP81] suppress link-down f=%llu now=%llu d=%llu alive=%d run=%d lr=%p\n",
                  fAt, now, now - fAt, mtk_link_alive, (int)inRun,
                  __builtin_return_address(0));
            return true;
        }
    }
    /*
     * 0.6.16：链路状态每次翻转都留痕，带返回地址。
     *
     * 0.6.15 那轮里，一次 link down 出现在 bssget 成功之后、native leave
     * 之前，而协议层自己的 LINK_STATE_IS_DOWN 更晚 —— 需要分清这次 down
     * 是 Apple 的基类调进来的（lr 落在 Apple 的映像里），还是我们自己的
     * 某条路径打的（lr 落在本 kext 内）。
     */
    XYLog("[SP78] core setLinkStatus 0x%x -> 0x%x lr=%p\n",
          (unsigned)currentStatus, (unsigned)status, __builtin_return_address(0));
    setProperty("SP78Last", (UInt64)status, 32);
    /*
     * 0.6.18：属性改由 5 秒发布器落地，这里只累加静态计数/时刻。
     * 0.6.17 在这条路径上直接写属性（含 snprintf 拼串的字符串版），
     * 命令闸门上下文里做 OSString 分配 → 开机早期静默死锁。
     */
    mtk_diag_note_link((status & kIONetworkLinkActive) ? 1 : 0,
                       (unsigned long long)airport_up_time(),
                       (unsigned long long)(uintptr_t)__builtin_return_address(0));
    bool ret = super::setLinkStatus(status, activeMedium, speed, data);
    currentStatus = status;
    if (fNetIf) {
        if (status & kIONetworkLinkActive) {
#ifdef __PRIVATE_SPI__
            bsdInterface->startOutputThread();
#endif
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkUp, (void *)0);
//            fNetIf->setLinkQualityMetric(100);
        } else if (!(status & kIONetworkLinkNoNetworkChange)) {
#ifdef __PRIVATE_SPI__
            bsdInterface->stopOutputThread();
            bsdInterface->flushOutputQueue();
#endif
            ifq_flush(&ifq->if_snd);
            mq_purge(&fHalService->get80211Controller()->ic_mgtq);
            getCommandGate()->runAction(setLinkStateGated, (void *)kIO80211NetworkLinkDown, (void *)fHalService->get80211Controller()->ic_deauth_reason);
        }
    }
    return ret;
}

/*
 * 0.6.37：Skywalk 侧链路状态上报（本次唯一的功能改动）
 *
 * 问题：WCL 分支的 link up/down 只调了 bsdInterface->setLinkState()，
 * 它走的是传统 IOEthernetInterface 路径，只设 ifnet flags 的
 * IFF_UP | IFF_RUNNING。所以 `ifconfig en1` 看得见 RUNNING，但
 * configd 的 IPMonitor 读的是 Skywalk 上报的链路状态，那个一直是 down。
 *
 * 实测后果（0.6.36 + 手动关联）：
 *   ifconfig en1        -> flags=8863 含 RUNNING、status: active
 *   State:/.../en1/Link -> Active : TRUE
 *   scutil --nwi        -> No IPv4 states found        ← 就是这里
 *   Global/IPv4         -> 不生成
 *   resolver #1         -> 空 -> 拔掉手机后 DNS 全断
 *
 * 而非 WCL 分支（原版 itlwm）一直有 reportLinkStatus(3, 0x80) /
 * reportLinkStatus(1, 0) 这两句 —— WCL 分支漏了。本函数补上。
 *
 * boot-arg mtkrls=0 可关闭，回到 0.6.36 的行为。
 */
static void
mtkReportLinkStatus(AirportItlwm *that, bool up)
{
    if (!that || !that->fNetIf)
        return;

    int want = 1;
    (void)PE_parse_boot_argn("mtkrls", &want, sizeof(want));
    if (want <= 0)
        return;

    const unsigned int st = up ? 3u : 1u;      /* 3 = Valid | Active */
    const unsigned int md = up ? 0x80u : 0u;   /* 与 #else 分支保持一致 */

    that->fNetIf->reportLinkStatus(st, md);

    static unsigned long rls_n;
    rls_n++;
    that->setProperty("SP73RlsN", (UInt64)rls_n, 32);
    that->setProperty("SP73RlsV", (UInt64)st, 32);
    XYLog("[SP73] reportLinkStatus #%lu st=%u md=0x%x\n", rls_n, st, md);
}

/*
 * 0.6.38：链路起来时取消 BSD attach 的推迟（本次唯一的功能改动）
 *
 * 依据：
 *   - IORegistry 上 AirportItlwmSkywalkInterface 长期带 IODeferBSDAttach = Yes，
 *     而全工程只有 deferBSDAttach(true)，没有任何一处 false。
 *   - 现状是：ifconfig en1 有地址、status: active，DHCP 也真跑通
 *     （DHCPACK 来自 192.0.2.1，租约里带 DNS 192.0.2.53/198.51.100.53），
 *     configd 甚至已经发布 State:/Network/Service/<Wi-Fi>/IPv4 与 /DNS，
 *     但 State:/Network/Global/IPv4 始终不生成 → 没有主服务 → 解析器空。
 *   - 也就是说"地址层全通、服务层不认"，缺的正是 netif ↔ BSD ifnet 那一步关联。
 *
 * 本函数只做三件事：
 *   1) 读一次 mExpansionData->fBSDInterface，与 itlwm 的伪 ifnet 比对（只读诊断）；
 *   2) 调 fNetIf->deferBSDAttach(false)，让 Skywalk 层把挂接补完；
 *   3) 记账 SP74*，方便事后判断到底走到了哪一步。
 *
 * 跑在工作循环线程、不在命令闸门内（与 setLinkState / reportLinkStatus 同级安全）。
 * boot-arg mtknodefer=0 可整体关闭，回到 0.6.37 的行为。
 */
static void
mtkFinishBSDAttach(AirportItlwm *that)
{
    if (!that || !that->fNetIf)
        return;

    int want = 1;
    (void)PE_parse_boot_argn("mtknodefer", &want, sizeof(want));
    if (want <= 0)
        return;

    void *bsd = nullptr;
    if (that->fNetIf->mExpansionData)
        bsd = reinterpret_cast<void *>(that->fNetIf->mExpansionData->fBSDInterface);

    void *fake = nullptr;
    if (that->fHalService) {
        struct ieee80211com *icc = that->fHalService->get80211Controller();
        if (icc)
            fake = reinterpret_cast<void *>(&icc->ic_ac.ac_if);
    }

    that->setProperty("SP74BsdIf", (UInt64)(uintptr_t)bsd, 64);
    that->setProperty("SP74FakeIf", (UInt64)(uintptr_t)fake, 64);
    that->setProperty("SP74Same", (UInt64)((bsd && bsd == fake) ? 1 : 0), 32);

    static unsigned long nd_n;
    nd_n++;
    that->fNetIf->deferBSDAttach(false);
    that->setProperty("SP74NoDeferN", (UInt64)nd_n, 32);
    XYLog("[SP74] deferBSDAttach(false) #%lu bsd=%p fake=%p same=%d\n",
          nd_n, bsd, fake, (bsd && bsd == fake) ? 1 : 0);
}

IOReturn AirportItlwm::
setLinkStateGated(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    AirportItlwm *that = OSDynamicCast(AirportItlwm, target);
#ifdef AIRPORT_WCL
    const bool up = (IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp;

    /*
     * 0.5.59：LINK_UP 必须先让 WCL 把 join 收完。
     *
     * 27 的 NET_MANAGER 一收到 LINK_UP 就 sync 调 updateBss()，从 WCL 内部的
     * current BSS 取 bssid；join 没走完时那是 null → "Bssid address is null"
     * → 自己主动断链（enhancedDisassocReason=10）。所以：
     *   1) 先把 LinkStatus / FirstBeacon / ConnectComplete 塞进 PostOffice（handleWCLLink）
     *   2) 300ms 后再告诉接口层 link up
     */
    if (up) {
        static_cast<AirportItlwmSkywalkInterface *>(that->fNetIf)->handleWCLLink(true);
        if (that->linkUpTimer) {
            that->linkUpTimer->setTimeoutMS(300);
            XYLog("[SP59] link up deferred 300ms (join not yet complete in WCL)\n");
        } else {
            that->bsdInterface->setLinkState(kIO80211NetworkLinkUp);
            mtkReportLinkStatus(that, true);
        }
        return kIOReturnSuccess;
    }

    if (that->linkUpTimer)
        that->linkUpTimer->cancelTimeout();
    that->bsdInterface->setLinkState(kIO80211NetworkLinkDown);
    mtkReportLinkStatus(that, false);
    static_cast<AirportItlwmSkywalkInterface *>(that->fNetIf)->handleWCLLink(false);
    XYLog("[SP59] link down (timer cancelled)\n");
    return kIOReturnSuccess;
#else
    IOReturn ret = that->fNetIf->setLinkState((IO80211LinkState)(uint64_t)arg0, (unsigned int)(uint64_t)arg1);
    that->fNetIf->setRunningState((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp);
    that->fNetIf->postMessage(APPLE80211_M_LINK_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_BSSID_CHANGED, NULL, 0, false);
    that->fNetIf->postMessage(APPLE80211_M_SSID_CHANGED, NULL, 0, false);
    if ((IO80211LinkState)(uint64_t)arg0 == kIO80211NetworkLinkUp) {
        that->fNetIf->reportLinkStatus(3, 0x80);
    } else {
        that->fNetIf->reportLinkStatus(1, 0);
    }
        that->bsdInterface->setLinkState((IO80211LinkState)(uint64_t)arg0);
    return ret;
#endif
}

/* 0.5.59：延迟的 link up 落地（在 command gate 里串行执行） */
IOReturn AirportItlwm::
linkUpGated(OSObject *target, void *arg0, void *arg1, void *arg2, void *arg3)
{
    AirportItlwm *that = OSDynamicCast(AirportItlwm, target);
    if (that && that->bsdInterface) {
        that->bsdInterface->setLinkState(kIO80211NetworkLinkUp);
        XYLog("[SP59] deferred link up applied\n");
    }
    return kIOReturnSuccess;
}

/*
 * 0.6.35：内核链路对象只读探针。
 *
 * IO80211Family 的 linkUp 子函数（静态 0x1e898be，由 0x1e8c2dc 调用）以 self
 * 为基准走这几条链，任何一条为空就整段跳过，结果就是"驱动 RUN、系统说未关联"：
 *
 *   self+0x20 → +0x8 → +0x10 → *        "当前 BSS / 网络记录"（1f84afd 处读的就是它）
 *   self+0x20 → +0x8 → +0x18 → *        peer
 *   self+0x20 → +0x28 → +0x10 → +0x48   一个字节，取反后当参数传下去
 *   self+0x20 → +0x40                   传给"beacon → 网络记录"转换函数(0x205662c)的对象
 *   self+0x20 → +0x78 (0x38 字节)       getBssInfo(0x1b2) 填的那块记录
 *
 * 只读：每个指针先过"内核区间 + 8 字节对齐"两道闸，任一环不合规就停止下钻；
 * 不写任何内核内存、不做分配，只在本定时器线程（工作循环，非命令闸门）执行。
 */
static inline bool mtkDumpObjOk(const void *p)
{
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    return v >= 0xffffff8000000000ULL && v < 0xffffffff00000000ULL && (v & 7u) == 0;
}

static inline uintptr_t mtkDumpQ(const void *p, unsigned off)
{
    return *reinterpret_cast<const uintptr_t *>(
        reinterpret_cast<const uint8_t *>(p) + off);
}

static void mtkLinkChainDump(void *self, IOService *owner)
{
    if (self == nullptr || owner == nullptr || !mtkDumpObjOk(self))
        return;
    static unsigned long dmpN;
    if (dmpN >= 4)
        return;
    dmpN++;

    char db[640];
    int dn = 0;
#define MTKD(...) do { \
        if (dn < static_cast<int>(sizeof(db)) - 128) \
            dn += snprintf(db + dn, sizeof(db) - dn, __VA_ARGS__); \
    } while (0)

    uintptr_t c = mtkDumpQ(self, 0x20);
    MTKD("n=%lu self=%lx c=%lx", dmpN,
         (unsigned long)reinterpret_cast<uintptr_t>(self), (unsigned long)c);

    if (mtkDumpObjOk(reinterpret_cast<void *>(c))) {
        uintptr_t c8  = mtkDumpQ(reinterpret_cast<void *>(c), 0x8);
        uintptr_t c28 = mtkDumpQ(reinterpret_cast<void *>(c), 0x28);
        uintptr_t c40 = mtkDumpQ(reinterpret_cast<void *>(c), 0x40);
        uintptr_t c70 = mtkDumpQ(reinterpret_cast<void *>(c), 0x70);
        MTKD(" 8=%lx 28=%lx 40=%lx 70=%lx", (unsigned long)c8,
             (unsigned long)c28, (unsigned long)c40, (unsigned long)c70);

        if (mtkDumpObjOk(reinterpret_cast<void *>(c8))) {
            uintptr_t p10 = mtkDumpQ(reinterpret_cast<void *>(c8), 0x10);
            uintptr_t p18 = mtkDumpQ(reinterpret_cast<void *>(c8), 0x18);
            MTKD(" 10=%lx 18=%lx", (unsigned long)p10, (unsigned long)p18);
            if (mtkDumpObjOk(reinterpret_cast<void *>(p10))) {
                uintptr_t rec = mtkDumpQ(reinterpret_cast<void *>(p10), 0x0);
                MTKD(" rec=%lx", (unsigned long)rec);
                if (mtkDumpObjOk(reinterpret_cast<void *>(rec))) {
                    MTKD(" rechdr=");
                    for (int i = 0; i < 4; i++)
                        MTKD("%lx,", (unsigned long)mtkDumpQ(
                                 reinterpret_cast<void *>(rec), unsigned(i) * 8));
                }
            }
        }
        if (mtkDumpObjOk(reinterpret_cast<void *>(c28))) {
            uintptr_t q10 = mtkDumpQ(reinterpret_cast<void *>(c28), 0x10);
            MTKD(" 28.10=%lx", (unsigned long)q10);
            if (mtkDumpObjOk(reinterpret_cast<void *>(q10)))
                MTKD(" b48=%02x",
                     static_cast<unsigned>(*reinterpret_cast<uint8_t *>(q10 + 0x48)));
        }
        MTKD(" r78=");
        for (unsigned i = 0; i < 0x38; i += 8)
            MTKD("%lx,", (unsigned long)mtkDumpQ(reinterpret_cast<void *>(c + 0x78), i));
    }
#undef MTKD

    OSString *str = OSString::withCString(db);
    if (str != nullptr) {
        owner->setProperty("SPd1", str);
        str->release();
    }
}

void AirportItlwm::linkUpTimerAction(IOTimerEventSource *timer)
{
    /*
     * 0.5.72：先推 Apple 的链路状态，再改 ifnet 标志。
     *
     * 这一段跑在工作循环线程、**不在**命令闸门里（定时器动作不进闸门），
     * 所以可以安全地调用 IO80211InfraInterface::setLinkState —— 它会
     *   1) 写 [[iface+0x128]+8] = 2（linkState() 的返回值）
     *   2) 同步把 LINK_CHANGED 投给 WCL，NET_MANAGER 才走 LINK_UP
     * 之前在 WCL 事件的闸门里同步调它 → 自己等自己 → 0.5.61 开不了机。
     */
    if (fNetIf) {
        /*
         * 0.6.33：先把"当前 BSS"登记进基类，再报 link up。
         *
         * 内核侧所有关联相关 ioctl（SSID / BSSID / CURRENT_NETWORK / NOISE）
         * 一律返回 0xe0822403，是因为基类那份"当前 BSS"记录为空。我们唯一
         * 的登记点 setCurrentApAddress() 原本写在
         *   #if __IO80211_TARGET == __MAC_15_2
         * 分支里，27 构建根本不编译 → 记录从来没被填过。
         * （27 的 SDK 头把这个虚函数改名叫 setCurrentBssid，槽位不变；我们
         *  这套 ABI 头走的是 26 的名字，所以这里叫 setCurrentApAddress。）
         *
         * 本函数跑在工作循环线程、不在命令闸门内（0.5.72 已验证），
         * 所以这里同步调用基类 setter 是安全的。boot-arg mtkcbssid=0 可关闭。
         */
        int wantCb = 1;
        (void)PE_parse_boot_argn("mtkcbssid", &wantCb, sizeof(wantCb));
        struct ieee80211com *icc = fHalService ? fHalService->get80211Controller() : NULL;
        if (wantCb > 0 && icc && icc->ic_bss) {
            uint8_t *b = icc->ic_bss->ni_bssid;
            if (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]) {
                fNetIf->setCurrentApAddress(reinterpret_cast<ether_addr *>(b));
                static unsigned long cb_n;
                cb_n++;
                setProperty("SP99CbssN", (UInt64)cb_n, 32);
                setProperty("SP99CbssB",
                            (UInt64)(((uint64_t)b[0] << 40) | ((uint64_t)b[1] << 32) |
                                     ((uint64_t)b[2] << 24) | ((uint64_t)b[3] << 16) |
                                     ((uint64_t)b[4] << 8) | (uint64_t)b[5]), 64);
                XYLog("[SP99] setCurrentApAddress n=%lu %02x:%02x:%02x:%02x:%02x:%02x\n",
                      cb_n, b[0], b[1], b[2], b[3], b[4], b[5]);
            }
        }
        /* 0.6.38：先让 Skywalk 层补完 BSD 挂接，再报 link up。 */
        mtkFinishBSDAttach(this);
        bool ok = fNetIf->setLinkState(kIO80211NetworkLinkUp, 0, false, 0, 0);
        setProperty("SP72Link", (UInt64)(ok ? 1 : 0), 32);
        setProperty("SP72Ls", (UInt64)(unsigned)fNetIf->linkState(), 32);
        /*
         * 0.6.37：Skywalk 侧链路状态上报。
         * 放在这里 —— 本函数跑在工作循环线程、不在命令闸门内（0.5.72 已验证），
         * 与上面 setCurrentApAddress / setLinkState 同一安全级别。
         * 若放到 linkUpGated 里会多一次闸门内同步调用，没必要。
         */
        mtkReportLinkStatus(this, true);
        /* 0.6.35：只读探针。放在 setLinkState 之后，此时内核已走完 linkUp。 */
        int wantDump = 1;
        (void)PE_parse_boot_argn("mtkdump", &wantDump, sizeof(wantDump));
        if (wantDump > 0)
            mtkLinkChainDump((void *)fNetIf, this);
    }
    IOCommandGate *gate = getCommandGate();
    if (gate)
        gate->runAction(linkUpGated, this, nullptr, nullptr, nullptr);
}

/* 0.5.72：只排定时器，不在这里做任何会碰闸门/同步投递的事。 */
void AirportItlwm::deferLinkUp(unsigned ms)
{
    if (linkUpTimer)
        linkUpTimer->setTimeoutMS(ms ? ms : 300);
}

#ifdef __PRIVATE_SPI__
IOReturn AirportItlwm::outputStart(IONetworkInterface *interface, IOOptionBits options)
{
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    mbuf_t m = NULL;
#ifdef AIRPORT_WCL
    if (!ifp->if_snd.queue)
        return kIOReturnNoResources;
    if (!ifq_empty(&ifp->if_snd))
        (*ifp->if_start)(ifp);
    const uint32_t capacity = ifp->if_snd.queue->getCapacity();
    const uint32_t queued = ifq_len(&ifp->if_snd);
    if (ifq_is_oactive(&ifp->if_snd) || queued >= capacity)
        return kIOReturnNoResources;
    const uint32_t count = MIN(32U, capacity - queued);
    if (interface->dequeueOutputPackets(count, &m) != kIOReturnSuccess || !m)
        return kIOReturnSuccess;
    while (m) {
        mbuf_t next = mbuf_nextpkt(m);
        mbuf_setnextpkt(m, NULL);
        enqueuePacket(m);
        m = next;
    }
    (*ifp->if_start)(ifp);
    if (ifq_is_oactive(&ifp->if_snd))
        return kIOReturnNoResources;
    return kIOReturnSuccess;
#else
    if (ifq_is_oactive(&ifp->if_snd))
        return kIOReturnNoResources;
    while (kIOReturnSuccess == interface->dequeueOutputPackets(1, &m)) {
        if (outputPacket(m, NULL)!= kIOReturnOutputSuccess ||
            ifq_is_oactive(&ifp->if_snd))
            return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
#endif
}

IOReturn AirportItlwm::networkInterfaceNotification(
                    IONetworkInterface * interface,
                    uint32_t              type,
                    void *                  argument )
{
    XYLog("%s\n", __FUNCTION__);
    return kIOReturnSuccess;
}
#endif

extern const char* hexdump(uint8_t *buf, size_t len);

#ifdef AIRPORT_WCL
UInt32 AirportItlwm::outputPacket(mbuf_t m, void *param)
{
    IOReturn status = _fCommandGate ? _fCommandGate->runAction(outputPacketGated, m) : kIOReturnNotReady;
    if (status != kIOReturnOutputSuccess && status != kIOReturnOutputDropped) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    return status;
}

IOReturn AirportItlwm::outputPacketGated(OSObject *owner, void *arg0, void *, void *, void *)
{
    auto self = static_cast<AirportItlwm *>(owner);
    UInt32 status = self->enqueuePacket(static_cast<mbuf_t>(arg0));
    auto ifp = &self->fHalService->get80211Controller()->ic_ac.ac_if;
    if (ifp->if_snd.queue)
        (*ifp->if_start)(ifp);
    return status;
}

UInt32 AirportItlwm::enqueuePacket(mbuf_t m)
{
    auto ic = fHalService->get80211Controller();
    auto ifp = &ic->ic_ac.ac_if;
    if (ic->ic_state == IEEE80211_S_RUN && ifp->if_snd.queue &&
        m && mbuf_type(m) != MBUF_TYPE_FREE && (mbuf_flags(m) & MBUF_PKTHDR) &&
        ifp->if_snd.queue->lockEnqueue(m))
        return kIOReturnOutputSuccess;
    if (ifp->netStat)
        ++ifp->netStat->outputErrors;
    if (m && mbuf_type(m) != MBUF_TYPE_FREE)
        freePacket(m);
    return kIOReturnOutputDropped;
}
#else
UInt32 AirportItlwm::outputPacket(mbuf_t m, void *param)
{
//    XYLog("%s\n", __FUNCTION__);
    IOReturn ret = kIOReturnOutputSuccess;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    
    if (fHalService->get80211Controller()->ic_state != IEEE80211_S_RUN || ifp->if_snd.queue == NULL) {
        if (m && mbuf_type(m) != MBUF_TYPE_FREE)
            freePacket(m);
        return kIOReturnOutputDropped;
    }
    if (m == NULL) {
        XYLog("%s m==NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    if (!(mbuf_flags(m) & MBUF_PKTHDR) ){
        XYLog("%s pkthdr is NULL!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    if (mbuf_type(m) == MBUF_TYPE_FREE) {
        XYLog("%s mbuf is FREE!!\n", __FUNCTION__);
        ifp->netStat->outputErrors++;
        ret = kIOReturnOutputDropped;
    }
    size_t len = mbuf_len(m);
    ether_header_t *eh = (ether_header_t *)mbuf_data(m);
    if (len >= sizeof(ether_header_t) && eh->ether_type == htons(ETHERTYPE_PAE)) { // EAPOL packet
        const char* dump = hexdump((uint8_t*)mbuf_data(m), len);
        XYLog("output EAPOL packet, len: %zu, data: %s\n", len, dump ? dump : "Failed to allocate memory");
        if (dump)
            IOFree((void*)dump, 3 * len + 1);
    }
    if (!ifp->if_snd.queue->lockEnqueue(m)) {
        freePacket(m);
        ret = kIOReturnOutputDropped;
    }
    (*ifp->if_start)(ifp);
    return ret;
}
#endif

const OSString * AirportItlwm::newVendorString() const
{
    return OSString::withCString("Apple");
}

const OSString * AirportItlwm::newModelString() const
{
    return OSString::withCString(fHalService->getDriverInfo()->getFirmwareName());
}

IOReturn AirportItlwm::getHardwareAddress(IOEthernetAddress *addrP)
{
    if (IEEE80211_ADDR_EQ(etheranyaddr, fHalService->get80211Controller()->ic_myaddr))
        return kIOReturnError;
    else {
        IEEE80211_ADDR_COPY(addrP, fHalService->get80211Controller()->ic_myaddr);
        return kIOReturnSuccess;
    }
}

IOReturn AirportItlwm::setHardwareAddress(const void *addrP, UInt32 addrBytes)
{
    if (!fNetIf || !addrP)
        return kIOReturnError;
    if (addrBytes != IEEE80211_ADDR_LEN)
        return kIOReturnBadArgument;

    /*
     * macOS 的「私有 Wi-Fi 地址」由 WCL 下发，界面里每个网络一份随机 MAC，
     * 并且会在驱动就绪、每次扫描之后反复重放同一个请求。
     *
     * 0.1.7 曾经完整实现过它：改 BSD 地址 + 改固件地址，接口在运行时还要
     * disable/enable 让 HAL 带着新 MAC 重启。问题在于 MT7922 上这次重启
     * 永远回不来，现场日志（2026-10-28 00:35 那次开机）很清楚：
     *
     *   WCL lifecycle ready=0 mac_reconfig=1
     *   mwx0: associated BSS enable=0 channel=36
     *   mwx0: HAL disable complete
     *   mwx0: hardware init recovery dma reset start
     *   mwx0: command 46ed timeout          <- MCU MAC_ENABLE 无人应答
     *   mwx0: GET_NIC_CAPAB response size error
     *   mwx0: HAL enable done mwx_init=35
     *
     * 结果是网卡停在 READY 之外，join 被无限推迟；而且每次开机都会重演，
     * 因为 macOS 一开机就把随机地址推下来。热重启救不回来，只能冷断电。
     *
     * 所以退回最保守的做法：请求的地址和当前不一致时不改任何东西，直接
     * 报成功——wcl 不会重试，固件也就不会被拖着重启。
     * 代价是私有地址不生效，网卡始终使用自己的硬件 MAC。
     */
    auto ic = fHalService->get80211Controller();
    const UInt8 *requested = static_cast<const UInt8 *>(addrP);
    if (IEEE80211_ADDR_EQ(requested, ic->ic_myaddr))
        return kIOReturnSuccess;

    XYLog("[SP13] setHardwareAddress: keep hw %02x:%02x:%02x:%02x:%02x:%02x "
          "(private %02x:%02x:%02x:%02x:%02x:%02x refused, fw restart wedges MCU)\n",
          ic->ic_myaddr[0], ic->ic_myaddr[1], ic->ic_myaddr[2],
          ic->ic_myaddr[3], ic->ic_myaddr[4], ic->ic_myaddr[5],
          requested[0], requested[1], requested[2],
          requested[3], requested[4], requested[5]);
    return kIOReturnSuccess;
}

UInt32 AirportItlwm::getFeatures() const
{
    return fHalService->getDriverInfo()->supportedFeatures();
}

IOReturn AirportItlwm::setPromiscuousMode(IOEnetPromiscuousMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::setMulticastMode(IOEnetMulticastMode mode)
{
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::setMulticastList(IOEthernetAddress* addr, UInt32 len)
{
    return fHalService->getDriverController()->setMulticastList(addr, len);
}

IOReturn AirportItlwm::getPacketFilters(const OSSymbol *group, UInt32 *filters) const
{
    IOReturn    rtn = kIOReturnSuccess;
    if (group == gIOEthernetWakeOnLANFilterGroup && magicPacketSupported)
        *filters = kIOEthernetWakeOnMagicPacket;
    else if (group == gIONetworkFilterGroup)
        *filters = kIOPacketFilterMulticast | kIOPacketFilterPromiscuous;
    else
        rtn = IOEthernetController::getPacketFilters(group, filters);
    return rtn;
}

SInt32 AirportItlwm::
enableFeature(IO80211FeatureCode code, void *data)
{
    if (code == kIO80211Feature80211n) {
        return 0;
    }
    return 102;
}

bool AirportItlwm::getLogPipes(CCPipe**logPipe, CCPipe**eventPipe, CCPipe**snapshotsPipe)
{
    bool ret = false;
    if (logPipe) {
        *logPipe = driverLogPipe;
        ret = true;
    }
    if (eventPipe) {
        *eventPipe = driverDataPathPipe;
        ret = true;
    }
    if (snapshotsPipe) {
        *snapshotsPipe = driverSnapshotsPipe;
        ret = true;
    }
    return ret;
}

#define APPLE80211_CAPA_AWDL_FEATURE_AUTO_UNLOCK    0x00000004
#define APPLE80211_CAPA_AWDL_FEATURE_WOW            0x00000080

/* 0.4.71：见 AirportItlwmV2.hpp 内注释。转发到 Apple 导出的真正实现。
 * 0.4.72：改用持久 ioreg 属性（XYLog 环会被 MonitorTimer 5s 日志刷掉）。 */
static UInt32 s_cviCalls = 0;
IO80211VirtualInterface *AirportItlwm::
createVirtualInterface(ether_addr *mac, UInt role)
{
    s_cviCalls++;
    IO80211VirtualInterface *vif = IO80211Controller::createVirtualInterface(mac, role);
    setProperty("SP47CviCalls", (UInt64)s_cviCalls, 32);
    setProperty("SP48CviResult", (UInt64)(uintptr_t)vif, 64);
    /* 0.4.88：看 Apple 到底拿什么参数来要虚拟接口（role 是否 6、MAC 是否派生） */
    setProperty("SP6ACviRole", (UInt64)role, 32);
    if (mac) {
        UInt64 m = 0;
        for (int i = 0; i < 6; i++)
            m = (m << 8) | ((const uint8_t *)mac)[i];
        setProperty("SP6BCviMac", m, 64);
    }
    return vif;
}

IOReturn AirportItlwm::
getCARD_CAPABILITIES(OSObject *object,
                                     struct apple80211_capability_data *cd)
{
    uint32_t caps = fHalService->get80211Controller()->ic_caps;
    memset(cd, 0, sizeof(struct apple80211_capability_data));

    if (caps & IEEE80211_C_WEP)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_WEP;
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[0] |= 1 << APPLE80211_CAP_TKIP | 1 << APPLE80211_CAP_AES_CCM;
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_PMGT)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_PMGT;
    // if (caps & IEEE80211_C_IBSS)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_IBSS;
    // if (caps & IEEE80211_C_HOSTAP)
    //     cd->capabilities[0] |= 1 << APPLE80211_CAP_HOSTAP;
    // AES not enabled, like on Apple cards

    if (caps & IEEE80211_C_SHSLOT)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHSLOT - 8);
    if (caps & IEEE80211_C_SHPREAMBLE)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_SHPREAMBLE - 8);
    if (caps & IEEE80211_C_RSN)
        cd->capabilities[1] |= 1 << (APPLE80211_CAP_WPA1 - 8) | 1 << (APPLE80211_CAP_WPA2 - 8) | 1 << (APPLE80211_CAP_TKIPMIC - 8);
    // Disable not implemented capabilities
    // if (caps & IEEE80211_C_TXPMGT)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_TXPMGT - 8);
    // if (caps & IEEE80211_C_MONITOR)
    //     cd->capabilities[1] |= 1 << (APPLE80211_CAP_MONITOR - 8);
    // WPA not enabled, like on Apple cards

    cd->version = APPLE80211_VERSION;
#ifdef AIRPORT_WCL
    // WPA2 can use TKIP for group traffic even when unicast uses CCMP.
    // net80211 handles TKIP/MIC in software; hiding it makes Apple80211
    // reject these networks before it submits an association request.
    cd->capabilities[0] = (caps & IEEE80211_C_RSN) ?
        (1 << APPLE80211_CAP_AES_CCM) | (1 << APPLE80211_CAP_TKIP) : 0;
    cd->capabilities[1] &= ~(1 << (APPLE80211_CAP_WPA1 - 8));
    cd->capabilities[5] = 0x40; // Scan completion events.
    cd->capabilities[2] = (1 << (APPLE80211_CAP_WME - 16)) |
        (1 << (APPLE80211_CAP_SHORT_GI_40MHZ - 16)) |
        (1 << (APPLE80211_CAP_SHORT_GI_20MHZ - 16));
    // Tahoe WCLDeviceConfiguration::isHeSupported reads byte 17, bit 7.
    // WCL uses this capability together with the BSS HE IE for PHY reporting.
    if (caps & IEEE80211_C_HE)
        cd->capabilities[17] |= 0x80;
        /* 0.4.68 AWDL 探针：按 boot-arg 掩码打开 capabilities[6] 里的候选位（默认 0x08） */
        {
            uint32_t capMask = 0;
            if (mwx_awdl_probe(&capMask) && capMask) {
                cd->capabilities[6] |= (uint8_t)capMask;
                this->setProperty("SP43CapB6", (UInt64)cd->capabilities[6], 8);
            }
        }
#else
    cd->capabilities[2] = 0xFF; // BURST, WME, SHORT_GI_40MHZ, SHORT_GI_20MHZ, WOW, TSN, ?, ?
    cd->capabilities[3] = 0x2B;
    cd->capabilities[5] = 0x40;
    cd->capabilities[6] = (
//                           1 |    //MFP capable
                           0x8 |
                           0x4 |
                           0x80
                           );
    *(uint16_t *)&cd->capabilities[8] = 0x201;
//
//    cd->capabilities[2] |= 0x10;
//    cd->capabilities[5] |= 0x1;
//
//    cd->capabilities[2] |= 0x2;
//
//    cd->capabilities[3] |= 0x20;
//
//    cd->capabilities[0] |= 0x80;
//
//    cd->capabilities[3] |= 0x80;
//    cd->capabilities[4] |= 0x4;
//
//    cd->capabilities[4] |= 0x1;
//    cd->capabilities[3] |= 0x1;
//    cd->capabilities[6] |= 0x8;
//
//    cd->capabilities[3] |= 3;
//    cd->capabilities[4] |= 2;
//    cd->capabilities[6] |= 0x10;
//    cd->capabilities[5] |= 0x20;
//    cd->capabilities[5] |= 0x80;
//
//    if (cd->capabilities[6] & 0x20) {
//        cd->capabilities[2] |= 8;
//    }
//    cd->capabilities[5] |= 8;
//    cd->capabilities[8] |= 2;
//
//    cd->capabilities[11] |= (2 | 4 | 8 | 0x10 | 0x20 | 0x40 | 0x80);

#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getDRIVER_VERSION(OSObject *object,
                                  struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    snprintf(hv->string, sizeof(hv->string), "itlwm: %s%s fw: %s", ITLWM_VERSION, GIT_COMMIT, fHalService->getDriverInfo()->getFirmwareVersion());
    hv->string_len = strlen(hv->string);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getHARDWARE_VERSION(OSObject *object,
                                    struct apple80211_version_data *hv)
{
    if (!hv)
        return kIOReturnError;
    hv->version = APPLE80211_VERSION;
    strncpy(hv->string, fHalService->getDriverInfo()->getFirmwareVersion(), sizeof(hv->string));
    hv->string_len = strlen(fHalService->getDriverInfo()->getFirmwareVersion());
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getCOUNTRY_CODE(OSObject *object,
                                struct apple80211_country_code_data *cd)
{
    char user_override_cc[3];
    const char *cc_fw = fHalService->getDriverInfo()->getFirmwareCountryCode();

    if (!cd)
        return kIOReturnError;
    cd->version = APPLE80211_VERSION;
    memset(user_override_cc, 0, sizeof(user_override_cc));
    PE_parse_boot_argn("itlwm_cc", user_override_cc, 3);
    /* user_override_cc > firmware_cc > geo_location_cc */
    const char *src = cc_fw;
    if (cc_fw[0] == 'Z' && cc_fw[1] == 'Z' && geo_location_cc[0])
        src = geo_location_cc;
    /*
     * 0.5.34：固件给不出有效的监管域时（空 / ZZ / 00），27 会把
     * IO80211CountryCode 记成 "00"，于是 2.4GHz 全部按"未授权"处理，
     * 关联请求根本不会下来。这里兜底给一个真实存在的国家码。
     */
    if (user_override_cc[0])
        src = user_override_cc;
    if (!src || src[0] == 0 ||
        (src[0] == 'Z' && src[1] == 'Z') ||
        (src[0] == '0' && src[1] == '0'))
        src = "CN";
    memset(cd->cc, 0, sizeof(cd->cc));
    memcpy(cd->cc, src, 2);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
setCOUNTRY_CODE(OSObject *object, struct apple80211_country_code_data *data)
{
#ifdef AIRPORT_WCL
    if (!data)
        return kIOReturnBadArgument;
    if (data->cc[0] != 'x' && data->cc[0] != 'X' &&
        memcmp(geo_location_cc, data->cc, sizeof(geo_location_cc)) != 0) {
        memcpy(geo_location_cc, data->cc, sizeof(geo_location_cc));
        if (fNetIf)
            static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->handleWCLEvent(
                IEEE80211_EVT_COUNTRY_CODE_UPDATE, nullptr);
    }
#else
    XYLog("%s cc=%s\n", __FUNCTION__, data->cc);
    if (data && data->cc[0] != 120 && data->cc[0] != 88) {
        memcpy(geo_location_cc, data->cc, sizeof(geo_location_cc));
        fNetIf->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, NULL, 0, 0);
    }
#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
getPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
    if (!pd)
        return kIOReturnError;
    mtk_p_rule_hit(MTK_P_RULE_GETPOWER);
    /*
     * 0.5.15：mtkfakeon=1 时对外报"已上电"，但硬件不做任何动作。
     * 用来验证 27 是不是只要看到 Power=On 才肯往扫描走。
     */
    {
        int fakeon = 0;
        if (PE_parse_boot_argn("mtkfakeon", &fakeon, sizeof(fakeon)) && fakeon != 0)
            power_state = 1;
    }
    pd->version = APPLE80211_VERSION;
    pd->num_radios = 4;
    pd->power_state[0] = power_state;
    pd->power_state[1] = power_state;
    pd->power_state[2] = power_state;
    pd->power_state[3] = power_state;
    mtk_p_rule_result(MTK_P_RULE_GETPOWER, (unsigned long)power_state);
    return kIOReturnSuccess;
}

IOReturn AirportItlwm::
setPOWER(OSObject *object,
                         struct apple80211_power_data *pd)
{
#ifdef AIRPORT_WCL
    if (!pd)
        return kIOReturnError;
    mtk_p_rule_set_power(pd->num_radios, pd->power_state[0]);
    IOLog("itlwm: setPOWER: num_radios[%d]  power_state(0:%u  1:%u  2:%u  3:%u)\n", pd->num_radios, pd->power_state[0], pd->power_state[1], pd->power_state[2], pd->power_state[3]);
    if (pd->num_radios > 0) {
        /*
         * 0.5.20：默认走**真实电源控制**（enableAdapter / disableAdapter）。
         *
         * 0.5.15 曾把默认改成"只记账、不碰硬件"，理由是 0.5.14 里 27 调了
         * 一次 setPOWER 之后连着三次开机冻死。后来取证推翻了那个归因：
         * 冻死是 audiomxd 在 5 秒内写了 98 万行日志顶死 logd，与这条电源
         * 路径无关（见 2026-11-19 18:54 的现场）。
         *
         * 而"不碰硬件"的代价是肉眼可见的：27 要求上电（st=1），我们照旧
         * 对外报 Off（getpow=40/0），于是 IO80211Family 记
         * isDriverAvailable=0，除了 POWER 之外每个 ioctl 都返回 6
         * （OP_MODE / VIRTUAL_IF_ROLE / SUPPORTED_CHANNELS 全是 FAIL:6），
         * 连我们自己的 getVIRTUAL_IF_ROLE 覆写都一次没被调用过。
         *
         * 想回到旧的"只记账"基线：boot-arg mtknopwr=1。
         */
        int nopwr = 0;
        int noop  = 0;
        int fakeon = 0;
        if (PE_parse_boot_argn("mtknopwr", &noop, sizeof(noop)) && noop != 0)
            nopwr = 1;
        if (PE_parse_boot_argn("mtkfakeon", &fakeon, sizeof(fakeon)) && fakeon != 0)
            fakeon = 1;
        if (nopwr != 0) {
            if (fakeon)
                power_state = pd->power_state[0];
            IOLog("itlwm: setPOWER state=%u (hardware untouched; fakeon=%d; mtknopwr=1)\n",
                  pd->power_state[0], fakeon);
            return kIOReturnSuccess;
        }
        bool isRunning = (fHalService->get80211Controller()->ic_ac.ac_if.if_flags & IFF_RUNNING) != 0;
        if (pd->power_state[0] == 0) {
            fHalService->get80211Controller()->ic_wcl_mac_reconfig = false;
            changePowerStateToPriv(kPowerStateOff);
            if (fHalService->get80211Controller()->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING)) {
                net80211_ifstats(fHalService->get80211Controller());
                disableAdapter(bsdInterface);
            }
        } else {
            power_state = pd->power_state[0];
            changePowerStateToPriv(kPowerStateOn);
            if (!isRunning) {
                IOReturn er = enableAdapter(bsdInterface);
                IOLog("itlwm: setPOWER enableAdapter -> 0x%x\n", (unsigned)er);
                if (er != kIOReturnSuccess)
                    power_state = 0;
            }
        }
        if (pd->power_state[0] == 0)
            power_state = 0;
        /*
         * 0.5.20 诊断：27 会在某个时刻给 iface->[0x120]->[0xd8] 挂一个
         * WCL 派发对象，routeIoctlToWcl() 就是从这个位置取 agent 的。
         * 这里记下"上电那一刻它有没有"，用来判断 ioctl 是不是被转走了。
         */
        mtk_p_gd8_after = 0;
        if (bsdInterface) {
            uintptr_t glue = *reinterpret_cast<uintptr_t *>(
                reinterpret_cast<char *>(bsdInterface) + 0x120);
            if (glue >= 0xffffff8000000000ULL && glue < 0xffffff8020000000ULL)
                mtk_p_gd8_after = *reinterpret_cast<uintptr_t *>(glue + 0xd8);
        }
        IOLog("itlwm: setPOWER done state=%u gd8=%p\n",
              pd->power_state[0], (void *)mtk_p_gd8_after);
        /*
         * 0.5.23：摘 WCL 派发对象的动作放在 watchdog 里做（bsdInterface 是
         * EthernetInterface 包装层，不能直接当 SkywalkInterface 用）。
         */
    }

    return kIOReturnSuccess;
#else
    if (!pd)
        return kIOReturnError;
    IOLog("itlwm: setPOWER: num_radios[%d]  power_state(0:%u  1:%u  2:%u  3:%u)\n", pd->num_radios, pd->power_state[0], pd->power_state[1], pd->power_state[2], pd->power_state[3]);
    if (pd->num_radios > 0) {
        bool isRunning = (fHalService->get80211Controller()->ic_ac.ac_if.if_flags & (IFF_UP | IFF_RUNNING)) != 0;
        if (pd->power_state[0] == 0) {
            changePowerStateToPriv(1);
            if (isRunning) {
                net80211_ifstats(fHalService->get80211Controller());
                disableAdapter(bsdInterface);
            }
        } else {
            changePowerStateToPriv(2);
            if (!isRunning)
                enableAdapter(bsdInterface);
        }
        power_state = (pd->power_state[0]);
    }

    return kIOReturnSuccess;
#endif
}

SInt32 AirportItlwm::apple80211_ioctl(IO80211SkywalkInterface *interface,unsigned long cmd,void *data, bool b1, bool b2)
{
    /*
     * 0.4.96 探针（A 路线判定）：27 是否还走 legacy controller ioctl 通道。
     * 0.4.98：改成写全局变量。0.4.96 把计数挂在接口对象属性上，而那个对象
     * 不在 IORegistry 树里，属性读不到 —— 因此“legacy 从未被调用”的结论作废。
     */
    ++mtk_p_ioctl;
    mtk_p_ioctl_cmd = (unsigned long)cmd;
    if (cmd == 254) {
        ++mtk_p_ioc254;
        mtk_p_ioc254_src |= 1;
        XYLog("[MTK254] legacy apple80211_ioctl got HW_SUPPORTED_CHANNELS b1=%d b2=%d data=%p\n",
              b1, b2, data);
    }
    if (!ml_at_interrupt_context())
        XYLog("%s cmd: %s b1: %d b2: %d\n", __FUNCTION__, convertApple80211IOCTLToString((unsigned int)cmd), b1, b2);
#ifdef AIRPORT_WCL
    return kIOReturnUnsupported;
#else
    return super::apple80211_ioctl(interface, cmd, data, b1, b2);
#endif
}

SInt32 AirportItlwm::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data)
{
    SInt32 ret = kIOReturnUnsupported;
    ++mtk_p_skw1;
    mtk_p_skw1_cmd = (unsigned long)cmd;
    mtk_p_skw1_req = (unsigned long)request;
    mtk_p_skw1_ret = (unsigned long)(unsigned int)ret;
    if (cmd == 254) {
        ++mtk_p_ioc254;
        mtk_p_ioc254_src |= 2;
        XYLog("[MTK254] SkywalkRequest#1 got HW_SUPPORTED_CHANNELS request=%u data=%p\n",
              request, data);
    }
    if (!ml_at_interrupt_context())
        XYLog("%s 1 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return ret;
}

SInt32 AirportItlwm::apple80211SkywalkRequest(UInt request,int cmd,IO80211SkywalkInterface *interface,void *data,void *)
{
    SInt32 ret = kIOReturnUnsupported;
    ++mtk_p_skw2;
    mtk_p_skw2_cmd = (unsigned long)cmd;
    mtk_p_skw2_req = (unsigned long)request;
    mtk_p_skw2_ret = (unsigned long)(unsigned int)ret;
    if (cmd == 254) {
        ++mtk_p_ioc254;
        mtk_p_ioc254_src |= 4;
        XYLog("[MTK254] SkywalkRequest#2 got HW_SUPPORTED_CHANNELS request=%u data=%p\n",
              request, data);
    }
    if (!ml_at_interrupt_context())
        XYLog("%s 2 cmd: %s request: %d\n", __FUNCTION__, convertApple80211IOCTLToString(cmd), request);
    return ret;
}

IOReturn AirportItlwm::enableAdapter(IONetworkInterface *netif)
{
    if (systemSleeping || cleanupStarted || !halAttached || !fHalService)
        return kIOReturnNotReady;
#ifdef AIRPORT_WCL
    IOReturn status = fHalService->enable(netif);
    if (status != kIOReturnSuccess)
        return status;
#else
    fHalService->enable(netif);
#endif
    if (watchdogTimer && !systemSleeping) {
        int nodog = 0;
        if (PE_parse_boot_argn("mtknodog", &nodog, sizeof(nodog)) && nodog != 0) {
            IOLog("itlwm: enableAdapter: mtknodog, watchdog left off\n");
        } else {
            watchdogTimer->enable();
            watchdogTimer->setTimeoutMS(kWatchDogTimerPeriod);
        }
    }
    return kIOReturnSuccess;
}

void AirportItlwm::disableAdapter(IONetworkInterface *netif)
{
    if (watchdogTimer) { watchdogTimer->disable(); watchdogTimer->cancelTimeout(); }
    if (fHalService && halAttached) fHalService->disable(netif);
}

IOReturn AirportItlwm::
tsleepHandler(OSObject* owner, void* arg0, void* arg1, void* arg2, void* arg3)
{
    AirportItlwm* dev = OSDynamicCast(AirportItlwm, owner);
    if (dev == 0)
        return kIOReturnError;

    if (arg1 == 0) {
        if (_fCommandGate->commandSleep(arg0, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    } else {
        AbsoluteTime deadline;
        clock_interval_to_deadline((*(int*)arg1), kNanosecondScale, reinterpret_cast<uint64_t*> (&deadline));
        if (_fCommandGate->commandSleep(arg0, deadline, THREAD_INTERRUPTIBLE) == THREAD_AWAKENED)
            return kIOReturnSuccess;
        else
            return kIOReturnTimeout;
    }
}

bool AirportItlwm::initPCIPowerManagment(IOPCIDevice *provider)
{
    UInt16 reg16;

    reg16 = provider->configRead16(kIOPCIConfigCommand);

    reg16 |= ( kIOPCICommandBusMaster       |
               kIOPCICommandMemorySpace     |
               kIOPCICommandMemWrInvalidate );

    reg16 &= ~kIOPCICommandIOSpace;  // disable I/O space

    provider->configWrite16( kIOPCIConfigCommand, reg16 );
    provider->findPCICapability(kIOPCIPowerManagementCapability,
                                &pmPCICapPtr);
    if (pmPCICapPtr) {
        UInt16 pciPMCReg = provider->configRead32( pmPCICapPtr ) >> 16;
        if (pciPMCReg & kPCIPMCPMESupportFromD3Cold)
            magicPacketSupported = true;
        provider->configWrite16((pmPCICapPtr + 4), 0x8000 );
        IOSleep(10);
    }
    return true;
}

static IOPMPowerState powerStateArray[kPowerStateCount] =
{
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

void AirportItlwm::unregistPM()
{
    if (powerOffThreadCall) {
        thread_call_free(powerOffThreadCall);
        powerOffThreadCall = NULL;
    }
    if (powerOnThreadCall) {
        thread_call_free(powerOnThreadCall);
        powerOnThreadCall = NULL;
    }
}

IOReturn AirportItlwm::setPowerState(unsigned long powerStateOrdinal, IOService *policyMaker)
{
    IOReturn result = IOPMAckImplied;

    // The superclass registers PM before HAL/interface construction is done.
    if (!startupComplete || cleanupStarted)
        return result;

    if (pmPowerState == powerStateOrdinal)
        return result;
    switch (powerStateOrdinal) {
        case kPowerStateOff:
            if (powerOffThreadCall) {
                retain();
                if (thread_call_enter(powerOffThreadCall))
                    release();
                result = 30000000;
            }
            break;
        case kPowerStateOn:
            if (powerOnThreadCall) {
                retain();
                if (thread_call_enter(powerOnThreadCall))
                    release();
                result = 30000000;
            }
            break;

        default:
            break;
    }
    return result;
}

IOReturn AirportItlwm::setWakeOnMagicPacket(bool active)
{
    magicPacketEnabled = active;
    return kIOReturnSuccess;
}

static void handleSetPowerStateOff(thread_call_param_t param0,
                             thread_call_param_t param1)
{
    AirportItlwm *self = (AirportItlwm *)param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            static_cast<AirportItlwm *>(owner)->prepareForSleep();
            return kIOReturnSuccess;
        });
        if (self->fHalService) self->fHalService->drainForSleep();
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOff,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOff();
        self->release();
    }
}

static void handleSetPowerStateOn(thread_call_param_t param0,
                            thread_call_param_t param1)
{
    AirportItlwm *self = (AirportItlwm *) param0;

    if (param1 == 0)
    {
        self->getCommandGate()->runAction((IOCommandGate::Action)
                                           handleSetPowerStateOn,
                                           (void *) 1);
    }
    else
    {
        self->setPowerStateOn();
        self->release();
    }
}

IOReturn AirportItlwm::registerWithPolicyMaker(IOService *policyMaker)
{
    IOReturn ret;

    pmPowerState = kPowerStateOn;
    pmPolicyMaker = policyMaker;

    powerOffThreadCall = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOff,
                                            (thread_call_param_t)this);
    powerOnThreadCall  = thread_call_allocate(
                                            (thread_call_func_t)handleSetPowerStateOn,
                                              (thread_call_param_t)this);
    ret = pmPolicyMaker->registerPowerDriver(this,
                                             powerStateArray,
                                             kPowerStateCount);
    return ret;
}

void AirportItlwm::pollAction(IOTimerEventSource *timer)
{
    if (cleanupStarted || !startupComplete || !halAttached || !fHalService)
        return;
    // During queue drain, MCU replies still need service. suspendHardware()
    // closes this last producer before acknowledging the power transition.
    if (pmPowerState == kPowerStateOn) {
        fHalService->pollInterrupts();
        timer->setTimeoutMS(pollIntervalMS);
    }
}

void AirportItlwm::prepareForSleep()
{
    if (systemSleeping || !halAttached || !fHalService) return;
    traceStage("pm:prepare-begin");
    systemSleeping = true;
    struct _ifnet *ifp = &fHalService->get80211Controller()->ic_ac.ac_if;
    sleepWasUp = (ifp->if_flags & IFF_UP) != 0;
    if (watchdogTimer) { watchdogTimer->disable(); watchdogTimer->cancelTimeout(); }
    if (scanSource) scanSource->cancelTimeout();
#ifdef AIRPORT_WCL
    if (fNetIf && interfaceInitialized)
        static_cast<AirportItlwmSkywalkInterface *>(fNetIf)->pauseWCLForSleep();
#endif
    traceStage("pm:workers-draining");
}

void AirportItlwm::setPowerStateOff()
{
    traceStage("pm:disable-adapter");
    if (halAttached && fHalService) disableAdapter(bsdInterface);
    if (pollTimer) { pollTimer->disable(); pollTimer->cancelTimeout(); }
    IOReturn r = halAttached && fHalService ? fHalService->suspendHardware() : kIOReturnNotReady;
    XYLog("[SP5] suspendHardware result=0x%x\n", r);
    setProperty("SP5SuspendResult", (UInt64)(UInt32)r, 32);
    pmPowerState = kPowerStateOff;
    traceStage("pm:suspended");
    if (pmPolicyMaker) pmPolicyMaker->acknowledgeSetPowerState();
}

void AirportItlwm::setPowerStateOn()
{
    traceStage("pm:resume-begin");
    IOReturn r = halAttached && fHalService ? fHalService->resumeHardware() : kIOReturnNotReady;
    XYLog("[SP5] resumeHardware result=0x%x\n", r);
    setProperty("SP5ResumeResult", (UInt64)(UInt32)r, 32);
    pmPowerState = kPowerStateOn;
    if (r == kIOReturnSuccess) {
        systemSleeping = false;
        if (pollTimer) { pollTimer->enable(); pollTimer->setTimeoutMS(pollIntervalMS); }
        if (sleepWasUp) {
            traceStage("pm:adapter-restart");
            r = enableAdapter(bsdInterface);
            XYLog("[SP5] adapter restart result=0x%x\n", r);
        }
    } else {
        /*
         * A wake that cannot restore the device context used to leave Wi-Fi
         * offline until the next reboot: the HAL stayed marked suspended, so
         * enable() refused from then on and even a manual Wi-Fi power cycle
         * could not recover. Hand the device back and let the ordinary
         * bring-up path (preinit, WFSYS reset, firmware download) rebuild it.
         */
        UInt32 reason = fHalService ? fHalService->resumeFailReason() : 0;
        setProperty("SP5ResumeFailReason", (UInt64)reason, 32);
        XYLog("[SP5] resume failed reason=%u; rebuilding device\n", reason);
        if (fHalService) fHalService->abandonResume();
        systemSleeping = false;
        if (pollTimer) { pollTimer->enable(); pollTimer->setTimeoutMS(pollIntervalMS); }
        if (sleepWasUp) {
            traceStage("pm:rebuild-after-wake");
            r = enableAdapter(bsdInterface);
            XYLog("[SP5] wake rebuild result=0x%x\n", r);
        }
    }
    // A lost firmware/DMA context leaves Wi-Fi offline, not a forced reset
    // of unknown rings. Preserve the result and let the system finish waking.
    traceStage(r == kIOReturnSuccess ? "pm:resumed" : "pm:resume-failed-offline");
    if (pmPolicyMaker) pmPolicyMaker->acknowledgeSetPowerState();
}
