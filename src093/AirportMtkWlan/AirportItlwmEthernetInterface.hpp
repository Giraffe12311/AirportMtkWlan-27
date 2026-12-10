//
//  AirportItlwmEthernetInterface.hpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//

#ifndef AirportItlwmEthernetInterface_hpp
#define AirportItlwmEthernetInterface_hpp

extern "C" {
#include <net/bpf.h>
}
#include "Airport/Apple80211.h"
#include <IOKit/IOLib.h>
#include <libkern/OSKextLib.h>
#include <sys/kernel_types.h>
#include <IOKit/network/IOEthernetInterface.h>

class AirportItlwmEthernetInterface : public IOEthernetInterface {
    OSDeclareDefaultStructors(AirportItlwmEthernetInterface)
    
public:
    virtual IOReturn attachToDataLinkLayer( IOOptionBits options,
                                            void *       parameter ) override;
    
    virtual void     detachFromDataLinkLayer( IOOptionBits options,
                                              void *       parameter ) override;
    
    virtual bool initWithSkywalkInterfaceAndProvider(IONetworkController *controller, IO80211SkywalkInterface *interface);
    /* 0.6.59：防止 en1 在控制器已释放后启动 → IOSkywalkNetworkBSDClient::start+0x31d 空指针 */
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    
    virtual bool setLinkState(IO80211LinkState state);
    
    static errno_t bpfOutputPacket(ifnet_t interface, u_int32_t data_link_type,
                                  mbuf_t packet);
    
    static errno_t bpfTap(ifnet_t interface, u_int32_t data_link_type,
                          bpf_tap_mode direction);
    
    virtual UInt32   inputPacket(
                                 mbuf_t          packet,
                                 UInt32          length  = 0,
                                 IOOptionBits    options = 0,
                                 void *          param   = 0 ) override;
    
    virtual IOService * getProvider( void ) const override;

    /*
     * 0.4.77：AWDL(AirLink) 虚拟接口支持。
     * vifRole     —— 传给 IO80211SkywalkInterface::prepareBSDInterface(ifnet, role) 的
     *                角色值。主接口一直是 0；虚拟接口传 6（AWDL），Apple 可能据此命名。
     * isVirtual   —— 标记这是第二个（虚拟）接口，configureInterface 里必须跳过
     *                ether_ifattach，否则会二次初始化共享的 80211com ifp。
     */
    UInt32 vifRole = 0;
    bool   isVirtual = false;

    /* setUnitNumber 在 IONetworkInterface 里是 protected，只有子类能调 */
    bool setVifUnit(UInt16 unit) { return this->setUnitNumber(unit); }

private:
#ifdef AIRPORT_WCL
    static IOReturn prepareBSDGated(OSObject *, void *, void *, void *, void *);
#endif
    IO80211SkywalkInterface *interface;
    bool isAttach;
};

#endif /* AirportItlwmEthernetInterface_hpp */
