#include "RTW89Bridge.hpp"
extern "C" void __bzero(void *, size_t);
OSDefineMetaClassAndStructors(RTW89Bridge, IOService);
OSDefineMetaClassAndStructors(RTW89BridgeClient, IOUserClient);

// Local helper to express the paired lock/unlock paths.
namespace {
struct Guard {
    IOLock *l;
    explicit Guard(IOLock *p) : l(p) { IOLockLock(l); }
    ~Guard() { IOLockUnlock(l); }
};
constexpr U roundPage(U n) { return (n + 4095) & ~4095ULL; }
} // namespace
// 0x1400
IOService *RTW89Bridge::probe(IOService *p, SInt32 *score) {
    auto d = OSDynamicCast(IOPCIDevice, p);
    return d && d->extendedConfigRead32(0) == 0x061614c3 ? IOService::probe(p, score) : nullptr;
}
// 0x1470
bool RTW89Bridge::start(IOService *p) {
    UInt8 cap = 0;
    int type = 0;
    msi = -1;
    published = false;
    __builtin_memset(mac, 0, sizeof(mac));
    if (!IOService::start(p))
        return false;
    pci = OSDynamicCast(IOPCIDevice, p);
    lock = IOLockAlloc();
    irqLock = IOLockAlloc();
    active = (RTWBDma *)IOMallocZero(slots * sizeof(RTWBDma));
    parked = (RTWBDma *)IOMallocZero(slots * sizeof(RTWBDma));
    if (!pci || !lock || !irqLock || !active || !parked) {
        IOLog("RTW89Bridge: start refused — no PCI provider or allocation failed\n");
        stop(p);
        return false;
    }
    if (!pci->open(this)) {
        IOLog("RTW89Bridge: start refused — the IOPCIDevice is open by someone else\n");
        stop(p);
        return false;
    }
    opened = true;
    pci->setBusMasterEnable(false);
    pci->setMemoryEnable(true);
    // 0x15ad uses 0x10 despite original BAR2 log strings.
    bar = pci->getDeviceMemoryWithRegister(0x10);
    if (!bar || bar->getLength() < 4096) {
        IOLog("RTW89Bridge: start refused — BAR2 %s\n", bar ? "shorter than 4 KiB" : "absent");
        bar = nullptr;
        stop(p);
        return false;
    }
    bar->retain();
    mapper = IOMapper::copyMapperForDevice(pci);
    protectedRanges[rangeCount++] = {4, 2};
    protectedRanges[rangeCount++] = {16, 24};
    protectedRanges[rangeCount++] = {48, 4};
    if (pci->findPCICapability(5, &cap) && cap)
        protectedRanges[rangeCount++] = {cap, 24};
    cap = 0;
    if (pci->findPCICapability(17, &cap) && cap)
        protectedRanges[rangeCount++] = {cap, 12};
    cap = 0;
    if (pci->findPCICapability(1, &cap) && cap)
        protectedRanges[rangeCount++] = {unsigned(cap) + 4, 2};
    for (int i = 0; pci->getInterruptType(i, &type) == 0; i++) {
        if (type & 0x10000) {
            msi = i;
            break;
        }
    }
    if (msi >= 0) {
        loop = IOWorkLoop::workLoop();
        irq = loop ? IOInterruptEventSource::interruptEventSource(this, irqAction, pci, msi)
                   : nullptr;
        if (!irq || loop->addEventSource(irq)) {
            IOLog("RTW89Bridge: MSI index %d found but its event source failed — interrupts "
                  "refused\n",
                  msi);
            if (irq)
                irq->release();
            irq = nullptr;
        }
    }
    setProperty("rtwb-version", "1.0.2-park");
    setProperty("rtwb-abi", 2, 32);
    setProperty("rtwb-metadata-abi", 1, 32);
    setProperty("rtwb-bar2-length", bar->getLength(), 64);
    setProperty("rtwb-mapper", mapper != nullptr);
    setProperty("rtwb-msi-index", U(msi), 64);
    setProperty("IOUserClientClass", "RTW89BridgeClient");
    registerService();
    IOLog("RTW89Bridge %s: attached, BAR2 %llu B, DMA %s, MSI index %d, bus lead OFF\n",
          "1.0.2-park", bar->getLength(),
          mapper ? "MAPPED (IOMMU)" : "PHYS (no IOMMU: contiguous, below 4 GiB)", msi);
    return true;
}
// 0x19f0
void RTW89Bridge::irqAction(OSObject *o, IOInterruptEventSource *, int n) {
    auto b = static_cast<RTW89Bridge *>(o);
    Guard g(b->irqLock);
    b->interrupts += U(n);
    IOLockWakeup(b->irqLock, &b->interrupts, false);
}
// 0x1a40
void RTW89Bridge::stop(IOService *p) {
    if (lock) {
        Guard g(lock);
        stopping = true;
        teardownLocked();
    }
    wakeWaiters();
    if (irq) {
        irq->disable();
        if (loop)
            loop->removeEventSource(irq);
        irq->release();
        irq = nullptr;
    }
    if (opened) {
        pci->setBusMasterEnable(false);
        pci->close(this);
        opened = false;
    }
    if (lock && parked) {
        IOSleep(10);
        Guard g(lock);
        releaseParkedLocked(true);
    }
    IOService::stop(p);
}
// 0x1c40
void RTW89Bridge::teardownLocked() {
    if (opened)
        pci->setBusMasterEnable(false);
    master = false;
    if (armed && irq)
        irq->disable();
    armed = false;
    if (count)
        IOSleep(2);
    for (unsigned i = 0; active && i < slots; i++)
        freeOneLocked(i);
    if (parked) {
        ++generation;
        releaseParkedLocked(false);
        IOLog("RTW89Bridge: client %llu gone - parked %u buffers (%llu KiB); totals parked %llu "
              "reused %llu released %llu\n",
              generation, parkedCount, parkedBytes >> 10, totalParked, totalReused, totalReleased);
    }
}
// 0x1eb0
void RTW89Bridge::wakeWaiters() {
    if (!irqLock)
        return;
    Guard g(irqLock);
    ++wakeGeneration;
    IOLockWakeup(irqLock, &interrupts, false);
}
// 0x1f00
void RTW89Bridge::releaseParkedLocked(bool all) {
    for (unsigned i = 0; i < slots; i++) {
        auto &d = parked[i];
        if (d.buffer && (all || d.generation + 2 <= generation)) {
            --parkedCount;
            parkedBytes -= d.length;
            ++totalReleased;
            releaseDma(&d);
        }
    }
}
// 0x1fe0
void RTW89Bridge::free() {
    if (loop)
        loop->release();
    if (mapper)
        mapper->release();
    if (bar)
        bar->release();
    if (active)
        IOFree(active, slots * sizeof(RTWBDma));
    if (parked)
        IOFree(parked, slots * sizeof(RTWBDma));
    if (lock)
        IOLockFree(lock);
    if (irqLock)
        IOLockFree(irqLock);
    IOService::free();
}
// 0x2090
void RTW89Bridge::releaseDma(RTWBDma *d) {
    d->command->clearMemoryDescriptor(true);
    d->command->release();
    d->buffer->release();
    *d = {};
}
// 0x20f0
bool RTW89Bridge::parkLocked(RTWBDma *d) {
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < slots; i++) {
            if (parked[i].buffer)
                continue;
            parked[i] = *d;
            parked[i].generation = generation;
            ++parkedCount;
            parkedBytes += d->length;
            ++totalParked;
            return true;
        }
        releaseParkedLocked(false);
    }
    return false;
}
// 0x23c0
bool RTW89Bridge::reuseParkedLocked(U n, RTWBDma *d) {
    for (unsigned i = 0; i < slots; i++) {
        auto &p = parked[i];
        if (!p.buffer || p.length != roundPage(n))
            continue;
        *d = p;
        d->generation = 0;
        p = {};
        --parkedCount;
        parkedBytes -= d->length;
        ++totalReused;
        return true;
    }
    return false;
}
// 0x24a0
void RTW89Bridge::freeOneLocked(unsigned i) {
    auto &d = active[i];
    if (!d.buffer)
        return;
    --count;
    bytes -= d.length;
    if (!parkLocked(&d)) {
        IOLog("RTW89Bridge: park full (%u buffers, %llu KiB) - releasing a buffer the chip may "
              "still address\n",
              parkedCount, parkedBytes >> 10);
        releaseDma(&d);
    }
    d = {};
}
// 0x2560
IOReturn RTW89Bridge::clientAttach(IOUserClient *c) {
    Guard g(lock);
    if (stopping)
        return kIOReturnOffline;
    if (owner)
        return kIOReturnExclusiveAccess;
    owner = c;
    return 0;
}
// 0x25c0
void RTW89Bridge::clientDetach(IOUserClient *c) {
    {
        Guard g(lock);
        if (owner == c) {
            teardownLocked();
            owner = nullptr;
        }
    }
    wakeWaiters();
}
// 0x2650
IOReturn RTW89Bridge::publishMac(IOUserClient *c, const U *in) {
    if (!in)
        return kIOReturnBadArgument;
    uint8_t a[6];
    unsigned any = 0;
    for (int i = 0; i < 6; i++) {
        if (in[i] > 255)
            return kIOReturnBadArgument;
        any |= a[i] = uint8_t(in[i]);
    }
    if (!any || (a[0] & 1))
        return kIOReturnBadArgument;
    bool first;
    {
        Guard g(lock);
        if (stopping || owner != c)
            return kIOReturnNotAttached;
        if (published) {
            for (unsigned i = 0; i < 6; ++i)
                if (a[i] != mac[i])
                    return kIOReturnNotPermitted;
        }
        if (!setProperty("rtwb-mac", a, 6))
            return kIOReturnNoMemory;
        bcopy(a, mac, 6);
        first = !published;
        published = true;
    }
    if (first) {
        auto flag = OSDynamicCast(OSBoolean, getProperty("rtwb-rematch-on-mac"));
        if (flag && flag->isTrue()) {
            IOLog("RTW89Bridge: permanent address published; re-registering for matching\n");
            setProperty("rtwb-rematched-on-mac", true);
            registerService();
        }
    }
    return 0;
}
// 0x2890
IOReturn RTW89Bridge::info(U *out) {
    {
        Guard g(lock);
        out[0] = 2;
        out[1] = pci->extendedConfigRead32(0);
        out[2] = bar->getLength();
        out[3] = mapper ? 1 : 2;
        out[4] = master;
        out[5] = armed;
        out[7] = U(irq ? msi : -1);
        out[8] = count;
        out[9] = bytes;
    }
    Guard g(irqLock);
    out[6] = interrupts;
    return 0;
}
static bool validConfig(U off, U width) {
    return (width == 1 || width == 2 || width == 4) && off % width == 0 && off < 4096 &&
           off + width <= 4096;
}
// 0x2980
IOReturn RTW89Bridge::cfgRead(U off, U w, U *out) {
    if (!validConfig(off, w))
        return kIOReturnBadArgument;
    *out = w == 1   ? pci->extendedConfigRead8(off)
           : w == 2 ? pci->extendedConfigRead16(off)
                    : pci->extendedConfigRead32(off);
    return 0;
}
// 0x2a30
IOReturn RTW89Bridge::cfgWrite(U off, U w, U value) {
    if (!validConfig(off, w))
        return kIOReturnBadArgument;
    for (unsigned i = 0; i < rangeCount; i++) {
        auto r = protectedRanges[i];
        if (off + w > r.offset && off < U(r.offset) + r.length)
            return kIOReturnBadArgument;
    }
    if (value >> (8 * w))
        return kIOReturnBadArgument;
    if (w == 1)
        pci->extendedConfigWrite8(off, UInt8(value));
    else if (w == 2)
        pci->extendedConfigWrite16(off, UInt16(value));
    else
        pci->extendedConfigWrite32(off, UInt32(value));
    return 0;
}
// 0x2b40
IOReturn RTW89Bridge::busLead(U on) {
    if (on > 1)
        return kIOReturnBadArgument;
    Guard g(lock);
    pci->setBusMasterEnable(on);
    master = on;
    return 0;
}
// 0x2ba0
IOReturn RTW89Bridge::dmaAlloc(U requested, U *handle, U *addr, U *length) {
    const bool physical = !mapper;
    Guard g(lock);
    unsigned i = 0;
    while (i < slots && active[i].buffer)
        ++i;
    if (i == slots)
        return kIOReturnNoSpace;
    auto &d = active[i];
    U size = roundPage(requested);
    if (reuseParkedLocked(requested, &d)) {
        __bzero(d.buffer->getBytesNoCopy(), d.length);
    } else {
        auto allowed = [&]() {
            return requested && requested <= 0x400000 && count < slots &&
                   bytes + parkedBytes + size <= 0x4000000;
        };
        if (!allowed())
            releaseParkedLocked(false);
        if (!allowed())
            return kIOReturnNoSpace;
        auto buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, physical ? 0x10013 : 0x10003, size, physical ? 0xfffff000ULL : ~4095ULL);
        if (!buffer)
            return kIOReturnNoMemory;
        __bzero(buffer->getBytesNoCopy(), size);
        auto cmd = IODMACommand::withSpecification(IODMACommand::OutputHost64, 32, 0,
                                                   IODMACommand::MappingOptions(physical ? 1 : 0),
                                                   0, 1, mapper, nullptr);
        if (!cmd) {
            buffer->release();
            return kIOReturnNoMemory;
        }
        IODMACommand::Segment64 segments[2] = {};
        UInt32 n = 2;
        U offset = 0;
        IOReturn result = cmd->setMemoryDescriptor(buffer, true);
        if (!result)
            result = cmd->gen64IOVMSegments(&offset, segments, &n);
        auto &seg = segments[0];
        if (!result) {
            if (seg.fIOVMAddr + size > 0x100000000ULL || n != 1 || seg.fLength != size ||
                (seg.fIOVMAddr & 4095)) {
                IOLog("RTW89Bridge: DMA %llu B refused — %u segment(s), first %#llx+%#llx\n", size,
                      n, seg.fIOVMAddr, seg.fLength);
                result = kIOReturnNotAligned;
            } else if (physical) {
                IOByteCount span = 0;
                auto base = buffer->getPhysicalSegment(0, &span, 0x800);
                if (base != seg.fIOVMAddr || span < size) {
                    IOLog("RTW89Bridge: PHYS DMA %llu B refused — iova %#llx, own pages "
                          "%#llx+%#llx (bounced or split)\n",
                          size, seg.fIOVMAddr, base, span);
                    result = kIOReturnNotAligned;
                }
            }
        }
        if (result) {
            cmd->clearMemoryDescriptor(true);
            cmd->release();
            buffer->release();
            return result;
        }
        d = {buffer, cmd, seg.fIOVMAddr, size, 0};
    }
    ++count;
    bytes += d.length;
    *handle = i + 1;
    *addr = d.address;
    *length = d.length;
    return 0;
}
// 0x31b0
IOReturn RTW89Bridge::dmaFree(U h) {
    Guard g(lock);
    if (master)
        return kIOReturnBusy;
    if (!h || h > slots || !active[h - 1].buffer)
        return kIOReturnBadArgument;
    freeOneLocked(unsigned(h - 1));
    return 0;
}
// 0x32d0
IOReturn RTW89Bridge::irqArm(U on) {
    if (on > 1)
        return kIOReturnBadArgument;
    Guard g(lock);
    if (!irq)
        return kIOReturnUnsupported;
    if (bool(on) != armed) {
        if (on)
            irq->enable();
        else
            irq->disable();
        armed = bool(on);
    }
    return 0;
}
// 0x3360
IOReturn RTW89Bridge::irqWait(U last, U timeout, U *out) {
    if (timeout > 5000)
        return kIOReturnBadArgument;
    U deadline = 0;
    clock_interval_to_deadline(UInt32(timeout), 1000000, &deadline);
    Guard g(irqLock);
    U epoch = wakeGeneration;
    while (interrupts == last && wakeGeneration == epoch && !stopping) {
        if (IOLockSleepDeadline(irqLock, &interrupts, deadline, THREAD_INTERRUPTIBLE) != 0)
            break;
    }
    *out = interrupts;
    return 0;
}
// 0x3420
IOReturn RTW89Bridge::memoryFor(unsigned type, unsigned *options, IOMemoryDescriptor **out) {
    Guard g(lock);
    IOMemoryDescriptor *md = bar;
    if (type) {
        unsigned i = type - 0x1001;
        if (i >= slots || !active[i].buffer)
            return kIOReturnBadArgument;
        md = active[i].buffer;
    }
    md->retain();
    *out = md;
    *options = type ? 0 : 0x100;
    return 0;
}
// 0x36c0
bool RTW89BridgeClient::initWithTask(task_t t, void *token, UInt32 type, OSDictionary *props) {
    if (clientHasPrivilege(t, "root"))
        return false;
    return IOUserClient::initWithTask(t, token, type, props);
}
// 0x3730
bool RTW89BridgeClient::start(IOService *p) {
    bridge = OSDynamicCast(RTW89Bridge, p);
    if (!bridge || !IOUserClient::start(p) || bridge->clientAttach(this))
        return false;
    attached = true;
    return true;
}
// 0x37d0
IOReturn RTW89BridgeClient::clientClose() {
    if (attached) {
        bridge->clientDetach(this);
        attached = false;
    }
    terminate();
    return 0;
}
// 0x3820
IOReturn RTW89BridgeClient::clientDied() { return clientClose(); }
// 0x3830
IOReturn RTW89BridgeClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                                IOMemoryDescriptor **out) {
    return attached ? bridge->memoryFor(type, options, out) : kIOReturnNotAttached;
}
// 0x38f0. Jump table at 0x3aa0, scalar counts at 0x3fe7 and 0x3fef.
IOReturn RTW89BridgeClient::externalMethod(uint32_t s, IOExternalMethodArguments *a,
                                           IOExternalMethodDispatch *, OSObject *, void *) {
    static const uint8_t nin[] = {0, 2, 3, 1, 1, 1, 1, 2};
    static const uint8_t nout[] = {10, 1, 0, 0, 3, 0, 0, 1};
    if (!attached)
        return kIOReturnNotAttached;
    if (!a)
        return kIOReturnBadArgument;
    const U *in = a->scalarInput;
    U *out = a->scalarOutput;
    if (s == 0x100 || s == 0x101) {
        if (a->scalarInputCount != (s == 0x100 ? 0u : 6u) ||
            a->scalarOutputCount != (s == 0x100 ? 2u : 0u) || (s == 0x100 ? !out : !in))
            return kIOReturnBadArgument;
    } else if (s >= 8 || a->scalarInputCount != nin[s] || a->scalarOutputCount != nout[s])
        return kIOReturnBadArgument;
    if (a->structureInputSize || a->structureOutputSize || a->structureInputDescriptor ||
        a->structureOutputDescriptor || a->asyncWakePort)
        return kIOReturnBadArgument;
    switch (s) {
    case 0:
        return bridge->info(out);
    case 1:
        return bridge->cfgRead(in[0], in[1], out);
    case 2:
        return bridge->cfgWrite(in[0], in[1], in[2]);
    case 3:
        return bridge->busLead(in[0]);
    case 4:
        return bridge->dmaAlloc(in[0], out, out + 1, out + 2);
    case 5:
        return bridge->dmaFree(in[0]);
    case 6:
        return bridge->irqArm(in[0]);
    case 7:
        return bridge->irqWait(in[0], in[1], out);
    case 0x100:
        out[0] = out[1] = 1;
        return 0;
    case 0x101:
        return bridge->publishMac(this, in);
    default:
        return kIOReturnBadArgument;
    }
}

void *RTW89Bridge::operator new(size_t n) { return OSObject::operator new(n); }
void RTW89Bridge::operator delete(void *p, size_t n) { OSObject::operator delete(p, n); }

void *RTW89BridgeClient::operator new(size_t n) { return OSObject::operator new(n); }
void RTW89BridgeClient::operator delete(void *p, size_t n) { OSObject::operator delete(p, n); }
