//
//  IO80211VirtualInterface.h  —— macOS 26 (Tahoe) 重建
//
//  依据：本机 BootKernelExtensions.kc 实测
//    __ZTV23IO80211SkywalkInterface   vfuncs = 485
//    __ZTV23IO80211VirtualInterface   vfuncs = 506   (+21)
//    __ZTV19IO80211AWDLProtocol       vfuncs = 569   (+63, 全为 __cxa_pure_virtual)
//
//  本头只重建到 IO80211VirtualInterface 这一级，新增的 21 个槽先用
//  统一签名占位（槽位是位置敏感的，顺序必须与测得的 vtable 一致）：
//    - 槽 485..487   family 内实现（0xffffff8002234e44/4e68/4e88）
//    - 槽 488        纯虚（__cxa_pure_virtual 0xffffff8000ab59c0）
//    - 槽 489..504   一组 thunk（0x16 步长，0xffffff80022300dc 起）
//    - 槽 505        NULL
//
//  注意：占位签名只用于「先让对象存在、把 Apple 的调用记下来」，
//  真正的签名等实测到调用参数后再逐个补。
//

#ifndef _IO80211VIRTUALINTERFACE_H
#define _IO80211VIRTUALINTERFACE_H

#include <Airport/Apple80211.h>
#include "IO80211SkywalkInterface.h"

class IO80211Controller;
class IO80211VirtualInterface;

/* 槽位命中记录器（实现在 AirportItlwmAwdlVif.cpp） */
extern "C" void awdlvif_slot_hit(int idx, void *a, void *b, void *c, void *d);

#define AWDLVIF_SLOT(N)                                                        \
    virtual UInt64 _vifSlot##N(void *a = 0, void *b = 0, void *c = 0,          \
                               void *d = 0)                                    \
    {                                                                          \
        awdlvif_slot_hit(N, a, b, c, d);                                       \
        return 0;                                                              \
    }

class IO80211VirtualInterface : public IO80211SkywalkInterface {
    OSDeclareAbstractStructors(IO80211VirtualInterface)

public:
    /* 485 */
    AWDLVIF_SLOT(0)
    /* 486 */
    AWDLVIF_SLOT(1)
    /* 487 */
    AWDLVIF_SLOT(2)
    /* 488 —— Apple 侧是纯虚（createPeerManager 一类），必须由子类实现 */
    virtual void *createPeerManager(void) { return 0; }
    AWDLVIF_SLOT(4)
    AWDLVIF_SLOT(5)
    AWDLVIF_SLOT(6)
    AWDLVIF_SLOT(7)
    AWDLVIF_SLOT(8)
    AWDLVIF_SLOT(9)
    AWDLVIF_SLOT(10)
    AWDLVIF_SLOT(11)
    AWDLVIF_SLOT(12)
    AWDLVIF_SLOT(13)
    AWDLVIF_SLOT(14)
    AWDLVIF_SLOT(15)
    AWDLVIF_SLOT(16)
    AWDLVIF_SLOT(17)
    AWDLVIF_SLOT(18)
    AWDLVIF_SLOT(19)
    AWDLVIF_SLOT(20)

    /*
     * 数据布局：macOS 26 的 IO80211SkywalkInterface 为 0x128，
     * VirtualInterface 在 Sonoma 上多 8 字节；这里保守留 0x10 余量，
     * 由子类实际分配，尺寸偏大不会破坏 Apple 的访问。
     */
    char _vifPad[0x10];
};

#endif /* _IO80211VIRTUALINTERFACE_H */
