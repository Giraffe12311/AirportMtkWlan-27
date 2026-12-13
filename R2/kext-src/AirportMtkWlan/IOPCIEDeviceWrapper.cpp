// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  IOPCIEDeviceWrapper.cpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#include "IOPCIEDeviceWrapper.hpp"
#include "Apple80211.h"

#include "MtkMwx.hpp"
#include <pexpert/pexpert.h>   /* 0.6.47：mtkprobe 闸门 */

void smtw_log_init(void);
/* 0.6.53：NVRAM 面包屑（定义在 WCL/WCL.cpp），用于定位开机/挂死阶段 */
extern "C" void mtk_nv_mark(unsigned code);

#define super IOService
OSDefineMetaClassAndStructors(IOPCIEDeviceWrapper, IOService);

#define  PCI_MSI_FLAGS        2    /* Message Control */
#define  PCI_CAP_ID_MSI        0x05    /* Message Signalled Interrupts */
#define  PCI_MSIX_FLAGS        2    /* Message Control */
#define  PCI_CAP_ID_MSIX    0x11    /* MSI-X */
#define  PCI_MSIX_FLAGS_ENABLE    0x8000    /* MSI-X enable */
#define  PCI_MSI_FLAGS_ENABLE    0x0001    /* MSI feature enabled */

static IOPMPowerState powerStateArray[2] =
{
    {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

static void pciMsiSetEnable(IOPCIDevice *device, UInt8 msiCap, int enable)
{
    UInt16 control;
    
    control = device->configRead16(msiCap + PCI_MSI_FLAGS);
    control &= ~PCI_MSI_FLAGS_ENABLE;
    if (enable)
        control |= PCI_MSI_FLAGS_ENABLE;
    device->configWrite16(msiCap + PCI_MSI_FLAGS, control);
}

static void pciMsiXClearAndSet(IOPCIDevice *device, UInt8 msixCap, UInt16 clear, UInt16 set)
{
    UInt16 ctrl;
    
    ctrl = device->configRead16(msixCap + PCI_MSIX_FLAGS);
    ctrl &= ~clear;
    ctrl |= set;
    device->configWrite16(msixCap + PCI_MSIX_FLAGS, ctrl);
}

extern IOWorkLoop *_fWorkloop;
static IOPCIEDeviceWrapper *workLoopOwner;

IOWorkLoop *IOPCIEDeviceWrapper::getWorkLoop() const
{
    return _fWorkloop;
}

IOService* IOPCIEDeviceWrapper::
probe(IOService *provider, SInt32 *score)
{
    smtw_log_init();
    mtk_nv_mark(9101);   /* probe 进入 */
    XYLog("%s\n", __PRETTY_FUNCTION__);
    /*
     * 0.6.47：probe 闸门（boot-arg mtkprobe=0）。
     *
     * 背景：这台机器是 A2X/Liberator 平台，`kmutil load` 拒绝为 x86_64
     * 建运行时集合（实测 "unsupported arch: x86_64 / Unsupported
     * collection kind"），所以**没有"运行时加载测试"这条路**，只能开机注入。
     * 而开机注入一旦在 probe 里挂住就是进不去系统。
     *
     * 这个闸门把风险切成两段：
     *   mtkprobe=0  kext 照常加载、注册表里能看到，但**一个字节都不碰硬件**
     *               （不 mwx_match、不开 MSI）。用来验证"加载本身"安不安全。
     *   mtkprobe=1  完整 probe（默认行为）。
     * 两段分开验，挂了也知道是加载期还是 probe 期。
     */
    {
        static int probeGate = -1;
        if (probeGate < 0) {
            int v = 1;
            probeGate = (PE_parse_boot_argn("mtkprobe", &v, sizeof(v)) && v == 0) ? 0 : 1;
            XYLog("[SP47] mtkprobe=%d\n", probeGate);
        }
        if (probeGate == 0) {
            XYLog("[SP47] probe skipped by boot-arg, hardware untouched\n");
            return NULL;
        }
    }
    bool isMatch = false;
    mtk_nv_mark(9102);   /* 即将 super::probe */
    super::probe(provider, score);
    mtk_nv_mark(9103);   /* super::probe 返回 */
    UInt8 msiCap;
    UInt8 msixCap;
    IOPCIDevice* device = OSDynamicCast(IOPCIDevice, provider);
    if (!device)
        return NULL;
    /* MediaTek MT792x HAL from SimpleMtkWlan instead of iwx/iwm/iwn. */
    mtk_nv_mark(9104);   /* 即将 mwx_match（碰硬件） */
    if (MtkMwx::mwx_match(device)) {
        isMatch = true;
        fHalService = new MtkMwx;
    }
    mtk_nv_mark(9105);   /* mwx_match 返回 */
    if (isMatch) {
        XYLog("%s Found\n", __FUNCTION__);
        /*
         * 0.6.55：mtknomsi=1 时不开启 MSI/MSI-X，退回传统 INTx。
         *
         * 目的：验证"点击网络约 40 秒后整机死"是否与 A2X 转译层的中断路径有关。
         * 本机是 A2X/Liberator 平台（boot-args: a2xcpus=32 a2xbootarm=1），
         * 内核里挂着 NetArm2x86IOAPIC(2 个)、A2XCPUInterruptController、
         * A2XACPIPlatformExpert。我们设备当前是 MSI 模式
         * （ioreg: IOPCIMSIMode=Yes, IOPCIMSIMessageControl=128）。
         * 若 MSI 向量在 A2X 的中断转发上处理不当，就可能出现
         * "无 panic、鼠标不动"的硬冻结。用 INTx 对照即可判定。
         *
         * 用 PE_parse_boot_argn（已用符号），不新增任何外部符号。
         */
        int noMsi = 0;
        PE_parse_boot_argn("mtknomsi", &noMsi, sizeof(noMsi));
        if (noMsi) {
            XYLog("%s mtknomsi=1: 跳过 MSI/MSI-X，使用传统 INTx\n", __FUNCTION__);
        } else {
            device->findPCICapability(PCI_CAP_ID_MSIX, &msixCap);
            if (msixCap)
                pciMsiXClearAndSet(device, msixCap, PCI_MSIX_FLAGS_ENABLE, 0);
            device->findPCICapability(PCI_CAP_ID_MSI, &msiCap);
            if (msiCap)
                pciMsiSetEnable(device, msiCap, 1);
            if (!msiCap && !msixCap) {
                XYLog("%s No MSI cap\n", __FUNCTION__);
                fHalService->release();
                fHalService = NULL;
                return NULL;
            }
        }
        this->pciNub = device;
        return this;
    }
    return NULL;
}

bool IOPCIEDeviceWrapper::
start(IOService *provider)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    mtk_nv_mark(9110);   /* start 进入 */
    IOPCIEDeviceWrapper *expected = nullptr;
    if (!__atomic_compare_exchange_n(&workLoopOwner, &expected, this, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
    ownedWorkLoop = IO80211WorkQueue::workQueue();
    _fWorkloop = static_cast<IO80211WorkQueue *>(ownedWorkLoop);
    if (!ownedWorkLoop) return false;
    if (!super::start(provider)) {
        return false;
    }
    mtk_nv_mark(9111);   /* super::start 返回 */
    IOLog("%s::super start succeed\n", getName());
    UInt8 builtIn = 0;
    setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));
    PMinit();
    registerPowerDriver(this, powerStateArray, 2);
    provider->joinPMtree(this);
    registerService();
    mtk_nv_mark(9112);   /* start 完成 */
    return true;
}

void IOPCIEDeviceWrapper::
stop(IOService *provider)
{
    XYLog("%s\n", __PRETTY_FUNCTION__);
    if (fHalService && fHalService->attachProtected()) return;
    PMstop();
    super::stop(provider);
}

IOReturn IOPCIEDeviceWrapper::
setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    return IOPMAckImplied;
}

// Controller probe retains its own HAL/workloop references.
void IOPCIEDeviceWrapper::free()
{
    OSSafeReleaseNULL(fHalService);
    if (__atomic_load_n(&workLoopOwner, __ATOMIC_ACQUIRE) == this) {
        if (_fWorkloop == ownedWorkLoop) _fWorkloop = nullptr;
        __atomic_store_n(&workLoopOwner, (IOPCIEDeviceWrapper *)nullptr, __ATOMIC_RELEASE);
    }
    OSSafeReleaseNULL(ownedWorkLoop);
    super::free();
}
