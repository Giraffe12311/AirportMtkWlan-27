#pragma once
// Reconstructed from x86_64 RTW89BridgeMtk. Field names are inferred.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
using U = uint64_t;
struct RTWBDma {
    IOBufferMemoryDescriptor *buffer;
    IODMACommand *command;
    U address, length, generation;
};
static_assert(sizeof(RTWBDma) == 40, "DMA slot");
class RTW89Bridge : public IOService {
    OSDeclareDefaultStructors(RTW89Bridge);
    static constexpr unsigned slots = 4096;
    IOPCIDevice *pci; // 0x88
    IODeviceMemory *bar;
    IOMapper *mapper;
    IOWorkLoop *loop;
    IOInterruptEventSource *irq;
    IOLock *lock, *irqLock;
    IOUserClient *owner; // 0xc0
    bool published;
    uint8_t mac[6];
    U interrupts, wakeGeneration;
    int msi; // 0xe0
    bool opened, master, armed, stopping;
    unsigned count;
    U bytes;
    RTWBDma *parked; // 0xf8
    unsigned parkedCount;
    U parkedBytes, generation, totalParked, totalReused, totalReleased;
    struct Range {
        unsigned offset, length;
    } protectedRanges[8]; // 0x130
    unsigned rangeCount;
    RTWBDma *active; // 0x178
    static void irqAction(OSObject *, IOInterruptEventSource *, int);
    void teardownLocked();
    void wakeWaiters();
    void releaseParkedLocked(bool);
    void releaseDma(RTWBDma *);
    bool parkLocked(RTWBDma *);
    bool reuseParkedLocked(U, RTWBDma *);
    void freeOneLocked(unsigned);

  public:
    static void *operator new(size_t);
    static void operator delete(void *, size_t);
    IOService *probe(IOService *, SInt32 *) override;
    bool start(IOService *) override;
    void stop(IOService *) override;
    void free() override;
    IOReturn clientAttach(IOUserClient *);
    void clientDetach(IOUserClient *);
    IOReturn publishMac(IOUserClient *, const U *);
    IOReturn info(U *);
    IOReturn cfgRead(U, U, U *);
    IOReturn cfgWrite(U, U, U);
    IOReturn busLead(U);
    IOReturn dmaAlloc(U, U *, U *, U *);
    IOReturn dmaFree(U);
    IOReturn irqArm(U);
    IOReturn irqWait(U, U, U *);
    IOReturn memoryFor(unsigned, unsigned *, IOMemoryDescriptor **);
};
class RTW89BridgeClient : public IOUserClient {
    OSDeclareDefaultStructors(RTW89BridgeClient);
    RTW89Bridge *bridge; // 0xd8
    bool attached;

  public:
    static void *operator new(size_t);
    static void operator delete(void *, size_t);
    bool initWithTask(task_t, void *, UInt32, OSDictionary *) override;
    bool start(IOService *) override;
    IOReturn clientClose() override;
    IOReturn clientDied() override;
    IOReturn clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) override;
    IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *,
                            OSObject *, void *) override;
};
static_assert(sizeof(RTW89Bridge) == 0x180, "service layout");
static_assert(sizeof(RTW89BridgeClient) == 0xe8, "client layout");
