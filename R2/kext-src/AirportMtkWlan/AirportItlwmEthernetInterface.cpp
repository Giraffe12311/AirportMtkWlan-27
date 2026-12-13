//
//  AirportItlwmEthernetInterface.cpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#include "AirportItlwmEthernetInterface.hpp"
#include "AirportItlwmV2.hpp"   /* 0.6.59：取 AirportItlwm::mtkInterfaceStartAllowed */
#include <pexpert/pexpert.h>
extern "C" void mtk_nv_mark(unsigned code);

#include <sys/_if_ether.h>
#include <net80211/ieee80211_var.h>
#ifdef AIRPORT_WCL
#include <IOKit/IOCommandGate.h>
extern IOCommandGate *_fCommandGate;
#endif

#define super IOEthernetInterface
OSDefineMetaClassAndStructors(AirportItlwmEthernetInterface, IOEthernetInterface);

/*
 * 0.6.59：en1（BSD 接口）同样继承 IOSkywalkNetworkBSDClient。它没有覆写 start，
 * 所以 panic(cpu N) 在 IOSkywalkNetworkBSDClient::start+0x31d 时，崩的可能就是
 * 它——其 provider(控制器) 的 +0xc8 内部锁在控制器 releaseAll/free 后会是 NULL。
 * 与 skywalk 接口同样加一道守卫：控制器正在拆除就拒绝启动。
 */
bool AirportItlwmEthernetInterface::start(IOService *provider)
{
    mtk_nv_mark(9050);
    int allow = 0;
    PE_parse_boot_argn("mtkallowstart", &allow, sizeof(allow));
    AirportItlwm *ctl = OSDynamicCast(AirportItlwm, this->getController());
    if (!allow && ctl != nullptr && !ctl->mtkInterfaceStartAllowed()) {
        XYLog("[SP57] en1 start refused: controller tearing down (avoid +0xc8 NULL panic)\n");
        mtk_nv_mark(9052);
        return false;
    }
    mtk_nv_mark(9051);
    return IOEthernetInterface::start(provider);
}

bool AirportItlwmEthernetInterface::
initWithSkywalkInterfaceAndProvider(IONetworkController *controller, IO80211SkywalkInterface *interface)
{
    bool ret = super::init(controller);
    if (ret)
        this->interface = interface;
    this->isAttach = false;
    return ret;
}

#ifdef AIRPORT_WCL
IOReturn AirportItlwmEthernetInterface::prepareBSDGated(OSObject *, void *arg0, void *, void *, void *)
{
    auto self = static_cast<AirportItlwmEthernetInterface *>(arg0);
    auto controller = OSDynamicCast(IO80211Controller, self->getController());
    auto queue = controller ? controller->getWorkQueue() : nullptr;
    if (!queue || !queue->inGate() || queue->onThread()) {
        return kIOReturnNotPermitted;
    }
    /* 0.4.77：role 由实例决定（主接口 0，AWDL 虚拟接口 6） */
    return self->interface->prepareBSDInterface(self->getIfnet(), self->vifRole);
}
#endif

#ifdef AIRPORT_WCL
/* 0.4.78：把失败点记到控制器的 ioreg 属性上（日志环会被看门狗刷掉） */
static inline void
ethDiag(IONetworkController *ctl, const char *key, UInt64 value)
{
    if (ctl)
        ((IOService *)ctl)->setProperty(key, value, 32);
}
#endif

IOReturn AirportItlwmEthernetInterface::
attachToDataLinkLayer( IOOptionBits options, void *parameter )
{
    XYLog("%s\n", __FUNCTION__);
    char infName[IFNAMSIZ];
#ifdef AIRPORT_WCL
    IONetworkController *ctl = getController();
    ethDiag(ctl, "SP61DlEnter", 1);
    ethDiag(ctl, "SP66IsVirtual", isVirtual ? 1 : 0);

    bool subOk = setInterfaceSubType(3);
    ethDiag(ctl, "SP62SubTypeOk", subOk ? 1 : 0);
    if (!subOk && !isVirtual) {
        return kIOReturnNotReady;
    }
#endif
    IOReturn ret;
    if (isVirtual) {
        /*
         * 0.4.79：主接口走 super::（IOEthernetInterface）返回 kIOReturnInternalError
         * (0xE00002C9)。先试祖父类 IONetworkInterface 的实现，以区分错误发生在
         * 「以太网层」还是「通用 ifnet 挂接层」。
         */
        ethDiag(ctl, "SP68IfnetBefore", getIfnet() ? 1 : 0);
        ethDiag(ctl, "SP82Started", isInactive() ? 0 : 1);
        ethDiag(ctl, "SP83ProvIfnet",
                (getProvider() && OSDynamicCast(IONetworkInterface, getProvider()) &&
                 ((IONetworkInterface *)getProvider())->getIfnet()) ? 1 : 0);
        ret = IONetworkInterface::attachToDataLinkLayer(options, parameter);
        ethDiag(ctl, "SP69BaseRet", (UInt64)(int64_t)ret);
        ethDiag(ctl, "SP65IfnetBase", getIfnet() ? 1 : 0);
        if (ret != kIOReturnSuccess) {
            ret = super::attachToDataLinkLayer(options, parameter);
            ethDiag(ctl, "SP70EtherRet", (UInt64)(int64_t)ret);
        }
    } else {
        /* 0.4.81：同一函数里主接口的对照值，用来判断 ifnet 到底在哪一步产生 */
        ethDiag(ctl, "SP80MainIfnetBefore", getIfnet() ? 1 : 0);
        ethDiag(ctl, "SP85MainStarted", isInactive() ? 0 : 1);
        ret = super::attachToDataLinkLayer(options, parameter);
        ethDiag(ctl, "SP81MainSuperRet", (UInt64)(int64_t)ret);
        ethDiag(ctl, "SP84MainIfnetAfter", getIfnet() ? 1 : 0);
    }
#ifdef AIRPORT_WCL
    ethDiag(ctl, "SP63SuperRet", (UInt64)(int64_t)ret);
    ethDiag(ctl, "SP65IfnetAfter", getIfnet() ? 1 : 0);
#endif
    if (ret == kIOReturnSuccess && interface) {
        UInt8 builtIn = 0;
        IOEthernetAddress addr;
        interface->setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));
        snprintf(infName, sizeof(infName), "%s%u", ifnet_name(getIfnet()), ifnet_unit(getIfnet()));
        interface->setProperty("IOInterfaceName", OSString::withCString(infName));
        interface->setProperty(kIOInterfaceUnit, OSNumber::withNumber(ifnet_unit(getIfnet()), 8));
        interface->setProperty(kIOInterfaceNamePrefix, OSString::withCString(ifnet_name(getIfnet())));
        if (OSDynamicCast(IOEthernetController, getController())->getHardwareAddress(&addr) == kIOReturnSuccess)
            setProperty(kIOMACAddress,  (void *) &addr,
                        kIOEthernetAddressSize);
#ifdef AIRPORT_WCL
        ret = _fCommandGate ? _fCommandGate->runAction(prepareBSDGated, this) : kIOReturnNotReady;
        ethDiag(ctl, "SP64GatedRet", (UInt64)(int64_t)ret);
        if (ret != kIOReturnSuccess) {
            super::detachFromDataLinkLayer(options, parameter);
            isAttach = false;
            return ret;
        }
        isAttach = true;
        interface->registerService();
#else
        interface->registerService();
        interface->prepareBSDInterface(getIfnet(), 0);
#endif
//        ret = bpf_attach(getIfnet(), DLT_RAW, 0x48, &AirportItlwmEthernetInterface::bpfOutputPacket, &AirportItlwmEthernetInterface::bpfTap);
    }
#ifdef AIRPORT_WCL
    isAttach = ret == kIOReturnSuccess;
#else
    isAttach = true;
#endif
    return ret;
}

void AirportItlwmEthernetInterface::
detachFromDataLinkLayer(IOOptionBits options, void *parameter)
{
    super::detachFromDataLinkLayer(options, parameter);
    isAttach = false;
}

/**
 Add another hack to fake that the provider is IOSkywalkNetworkInterface, to avoid skywalkfamily instance cast panic.
 */
IOService *AirportItlwmEthernetInterface::
getProvider() const
{
    return isAttach ? this->interface : super::getProvider();
}

errno_t AirportItlwmEthernetInterface::
bpfOutputPacket(ifnet_t interface, u_int32_t data_link_type, mbuf_t packet)
{
    XYLog("%s data_link_type: %d\n", __FUNCTION__, data_link_type);
    AirportItlwmEthernetInterface *networkInterface = (AirportItlwmEthernetInterface *)ifnet_softc(interface);
    return networkInterface->enqueueOutputPacket(packet);
}

errno_t AirportItlwmEthernetInterface::
bpfTap(ifnet_t interface, u_int32_t data_link_type, bpf_tap_mode direction)
{
    XYLog("%s data_link_type: %d direction: %d\n", __FUNCTION__, data_link_type, direction);
    return 0;
}

bool AirportItlwmEthernetInterface::
setLinkState(IO80211LinkState state)
{
    if (state == kIO80211NetworkLinkUp) {
        ifnet_set_flags(getIfnet(), ifnet_flags(getIfnet()) | (IFF_UP | IFF_RUNNING), (IFF_UP | IFF_RUNNING));
    } else {
        ifnet_set_flags(getIfnet(), ifnet_flags(getIfnet()) & ~(IFF_UP | IFF_RUNNING), 0);
    }
    return true;
}

extern const char* hexdump(uint8_t *buf, size_t len);

#ifdef AIRPORT_WCL
static mbuf_t normalizeInputPacket(mbuf_t packet, UInt32 length)
{
    const size_t packetLength = length ? length : mbuf_pkthdr_len(packet);
    if (!(mbuf_flags(packet) & MBUF_PKTHDR) || packetLength < ETHER_HDR_LEN) {
        mbuf_freem(packet);
        return NULL;
    }
    if (!mbuf_next(packet) && mbuf_len(packet) >= packetLength)
        return packet;

    unsigned int maxChunks = 1;
    mbuf_t linear = NULL;
    if (mbuf_allocpacket(MBUF_DONTWAIT, packetLength + ETHER_ALIGN, &maxChunks, &linear)) {
        mbuf_freem(packet);
        return NULL;
    }
    UInt8 *data = static_cast<UInt8 *>(mbuf_data(linear)) + ETHER_ALIGN;
    if (mbuf_copydata(packet, 0, packetLength, data) ||
        mbuf_copy_pkthdr(linear, packet) ||
        mbuf_setdata(linear, data, packetLength)) {
        mbuf_freem(linear);
        mbuf_freem(packet);
        return NULL;
    }
    mbuf_pkthdr_setlen(linear, packetLength);
    mbuf_pkthdr_setheader(linear, NULL);
    mbuf_freem(packet);
    return linear;
}
#endif

UInt32 AirportItlwmEthernetInterface::
inputPacket(mbuf_t packet, UInt32 length, IOOptionBits options, void *param)
{
#ifdef AIRPORT_WCL
    if (!packet)
        return 0;
    if (!getIfnet()) {
        mbuf_freem(packet);
        return 0;
    }
    const bool directInput = param == packet;
    packet = normalizeInputPacket(packet, length);
    if (!packet) {
        IONetworkData *data = getParameter(kIONetworkStatsKey);
        IONetworkStats *stats = data ? (IONetworkStats *)data->getBuffer() : NULL;
        if (stats)
            stats->inputErrors++;
        return 0;
    }
    if (directInput)
        param = packet;
#endif
#ifndef AIRPORT_WCL
    ether_header_t *eh;
    size_t len = mbuf_len(packet);
    
    eh = (ether_header_t *)mbuf_data(packet);

    if (len >= sizeof(ether_header_t) && eh->ether_type == htons(ETHERTYPE_PAE)) { // EAPOL packet
        const char* dump = hexdump((uint8_t*)mbuf_data(packet), len);
        XYLog("input EAPOL packet, len: %zu, data: %s\n", len, dump ? dump : "Failed to allocate memory");
        if (dump)
            IOFree((void*)dump, 3 * len + 1);
    }
#endif
    return IOEthernetInterface::inputPacket(packet, length, options, param);
}
