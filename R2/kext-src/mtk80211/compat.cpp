//
//  compat.cpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/4/15.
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
//
//  compat.cpp
//  net80211
//
//  Copyright (c) 2012 Prashant Vaibhav. All rights reserved.
//

#include "compat.h"
#include <IOKit/IOLib.h>
#include <IOKit/IODMACommand.h>

/* MTK27 breadcrumb hooks (no-ops unless boot-arg mtk_gate>=0). */
extern "C" void mtk27_mark_c(const char *name);
extern "C" void mtk27_mark_fmt_c(const char *fmt, ...);
extern "C" int mtk27_prep_mode(void);
#define CM(name)		mtk27_mark_c(name)
#define CMF(fmt, args...)	mtk27_mark_fmt_c(fmt, ##args)
/* Only the buffers from alloc_dma_memory() may be un-prepared. */
#define CMDONE(d)	do { if (mtk27_prep_mode() != 0) (d)->complete(); } while (0)



#include <sys/random.h>
#include <sys/param.h>
#include <sys/proc.h>

OSDefineMetaClassAndStructors(pci_intr_handle, OSObject)

int pci_get_capability(pci_chipset_tag_t chipsettag, pcitag_t pcitag, int capid, int *offsetp, pcireg_t *valuep) {
	uint8_t offset;
	UInt32 value = pcitag->findPCICapability(capid, &offset);
	if (valuep)
		*valuep = (pcireg_t)value;
	if (offsetp)
		*offsetp = offset;
	if (value == 0)
		return 0;
	else
		return 1;
}

pcireg_t pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg) {
	return tag->configRead32(reg);
}

void pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg, pcireg_t val) {
	tag->configWrite32(reg, val);
}

pcireg_t pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg) {
	return 0; // XXX this is not needed on OS X, will always be memorymap
}

int pci_mapreg_map(const struct pci_attach_args *pa, int reg, pcireg_t type, int busflags, bus_space_tag_t *tagp,
		   bus_space_handle_t *handlep, bus_addr_t *basep, bus_size_t *sizep, bus_size_t maxsize)
{	
	IOMemoryMap* map = pa->pa_tag->mapDeviceMemoryWithRegister(reg);
	if (map == 0)
		return kIOReturnError;
	
	*handlep = reinterpret_cast<caddr_t>(map->getVirtualAddress());
	
	if (tagp)
		*tagp = map;
	if (basep)
		*basep = map->getVirtualAddress();
	if (sizep)
		*sizep = map->getSize();
	
	return 0;
}

int
pci_intr_map_msix(struct pci_attach_args *pa, int vec, pci_intr_handle_t *ihp)
{
    pci_chipset_tag_t pc = pa->pa_pc;
    pcitag_t tag = pa->pa_tag;
    pcireg_t reg;

    KASSERT(PCI_MSIX_VEC(vec) == vec, "PCI_MSIX_VEC(vec) == vec");

    if (pci_get_capability(pc, tag, PCI_CAP_MSIX, NULL, &reg) == 0)
        return 1;

    if (vec > PCI_MSIX_MC_TBLSZ(reg))
        return 1;
    
    return pci_intr_map_msi(pa, ihp);
}

int pci_intr_map_msi(struct pci_attach_args *paa, pci_intr_handle_t *ih) {
	if (paa == 0 || ih == 0)
		return 1;
	
	*ih = new pci_intr_handle();
	
	if (*ih == 0)
		return 1;
	
	(*ih)->dev = paa->pa_tag;  // pci device reference
	
	(*ih)->workloop = paa->workloop;
	
	return 0; // XXX not required on OS X
}

int pci_intr_map(struct pci_attach_args *paa, pci_intr_handle_t *ih) {
	return pci_intr_map_msi(paa, ih);
}

void interruptTrampoline(OSObject *ih, IOInterruptEventSource *, int count);
void interruptTrampoline(OSObject *ih, IOInterruptEventSource *, int count) {
	pci_intr_handle* _ih = OSDynamicCast(pci_intr_handle, ih);
	if (_ih == 0)
		return;
	(void)_ih->func(_ih->arg); // jump to actual interrupt handler
}

void* pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t ih, int level, int (*handler)(void *), void *arg) {
	ih->arg = arg;
	ih->func = handler;
	ih->intr = IOInterruptEventSource::interruptEventSource(ih, &interruptTrampoline, ih->dev);
	
	if (ih->intr == 0)
		return 0;
	if (ih->workloop->addEventSource(ih->intr) != kIOReturnSuccess)
		return 0;
	
	ih->intr->enable();
	return ih;
}

void* pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t ih, int level, int (*handler)(void *), void *arg, const char *name) {
	return pci_intr_establish(pc, ih, level, handler, arg);
}

void pci_intr_disestablish(pci_chipset_tag_t pc, void *ih) {
	pci_intr_handle_t intr = (pci_intr_handle_t) ih;
	
	if (intr->intr)
		intr->intr->disable();
	if (intr->workloop && intr->intr)
		intr->workloop->removeEventSource(intr->intr);
	if (intr->intr)
		intr->intr->release();
	intr->intr = 0;
	
	intr->dev = 0;
	
	intr->workloop = 0;
	
	intr->arg = 0;
	intr->func = 0;
	intr->release();
	intr = 0;
	ih = 0;
}

const char *pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t ih) {
	return "msi";
}

uint64_t bus_space_read_8(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset) {
    return *((uint64_t*)(handle + offset));
}

void bus_space_write_8(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset, uint64_t value) {
    *((uint64_t*)(handle + offset)) = value;
}

uint32_t bus_space_read_4(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset) {
	return *((volatile uint32_t*)(handle + offset));
}

void bus_space_write_1(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset, uint8_t value) {
    __sync_synchronize();
    *((volatile uint8_t*)(handle + offset)) = value;
}

void bus_space_write_4(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset, uint32_t value) {
	/* Publish coherent host descriptor writes before ringing a doorbell. */
	__sync_synchronize();
	*((volatile uint32_t*)(handle + offset)) = value;
}

void bus_space_barrier(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t offset, bus_size_t length, int flags) {
	__sync_synchronize();
}

void bus_space_unmap(bus_space_tag_t space, bus_space_handle_t handle, bus_size_t size) {
	if (space)
		space->release();
}

int bus_dmamap_create(bus_dma_tag_t tag, bus_size_t size, int nsegments, bus_size_t maxsegsz, bus_size_t boundary, int flags, bus_dmamap_t *dmamp) {
	if (dmamp == 0)
		return 1;
	*dmamp = new bus_dmamap;
	memset(*dmamp, 0, sizeof(**dmamp));
	(*dmamp)->dm_maxsize = size;
	(*dmamp)->dm_segmax = maxsegsz;
	(*dmamp)->dm_nsegmax = (nsegments > 0) ? nsegments : 1;
	CMF("bdm:create size=%zu nseg=%d maxsegsz=%zu", (size_t)size, nsegments,
	    (size_t)maxsegsz);
	/*
	 * The cursor is built lazily in the mbuf load path.  Creating one per
	 * map (512 for the txwi pool plus one per queue slot) deadlocks this
	 * kernel during boot: the breadcrumb stops right after bdm:create and
	 * the machine has to be powered off.
	 */
	(*dmamp)->cursor = 0;
	return 0;
}


/* 用 IODMACommand 取物理地址（与 RTW89Bridge 的做法一致；不依赖 prepare()） */
static uint64_t dma_phys_via_cmd(IOBufferMemoryDescriptor *m)
{
	if (m == 0) return 0;
	IODMACommand *cmd = IODMACommand::withSpecification(
	    kIODMACommandOutputHost64, 64, 0xFFFFFFFFFFFFFFFFull,
	    IODMACommand::kBypassed, 0, 1, NULL, NULL);
	if (cmd == 0) return 0;
	uint64_t pa = 0;
	if (cmd->setMemoryDescriptor(m) == kIOReturnSuccess) {
		IODMACommand::Segment64 seg;
		uint64_t off = 0;
		UInt32 nseg = 1;
		if (cmd->gen64IOVMSegments(&off, &seg, &nseg) == kIOReturnSuccess && nseg >= 1)
			pa = seg.fIOVMAddr;
		cmd->clearMemoryDescriptor();
	}
	cmd->release();
	return pa;
}
IOBufferMemoryDescriptor* alloc_dma_memory(size_t size, mach_vm_address_t alignment,/* void** vaddr, mach_vm_address_t* paddr, */IOOptionBits opts);
IOBufferMemoryDescriptor* alloc_dma_memory(size_t size, mach_vm_address_t alignment,/* void** vaddr, mach_vm_address_t* paddr, */IOOptionBits opts = kIOMemoryPhysicallyContiguous | kIOMapInhibitCache)
{
	size_t		reqsize;
	uint64_t	phymask;
	int		i;
	/*
	if (alignment <= PAGE_SIZE) {
		reqsize = size;
		phymask = 0x00000000ffffffffull & (~(alignment - 1));
	} else {
		reqsize = size + alignment;
		phymask = 0x00000000fffff000ull; /* page-aligned 
	}*/
	
	phymask = 0x00000000ffffffffull & (~(alignment - 1));
	reqsize = size;

	IOBufferMemoryDescriptor* mem = 0;
	CMF("adm:enter size=%zu mask=%llx", (size_t)size,
	    (unsigned long long)phymask);

	/*
	 * macOS 27 only honours the physical mask on the real contiguous
	 * allocator.  A request that fits inside a single page takes a
	 * plain-page shortcut that ignores the mask completely and always
	 * hands back memory from the high arena.
	 *
	 * Measured in one boot: every 256/4096-byte descriptor ring landed at
	 * 0x1e60xxxxx (above 8 GB) while the 16384-byte TXWI pool and the
	 * 16383-byte MCU command buffer both landed at 0x2aaxxxxx (~700 MB).
	 * The MT7922 descriptor-base register is 32 bits wide, so a ring above
	 * 4 GB is never programmed, the ring stays at dma=0 and the MCU times
	 * out with sta=00000000.
	 *
	 * Asking for at least two pages keeps every block on the path that
	 * respects the mask.  The extra bytes cost a few pages and are never
	 * used; callers still see the original size.
	 */
	{
		static const size_t extra[] = {
			0, PAGE_SIZE, 3 * PAGE_SIZE, 15 * PAGE_SIZE
		};
		size_t base = (size + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);

		if (base <= PAGE_SIZE)
			base = 2 * PAGE_SIZE;
		for (i = 0; i < (int)(sizeof(extra) / sizeof(extra[0])); i++) {
			reqsize = base + extra[i];
			mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
			    kernel_task, opts, reqsize, phymask);
			if (mem == 0) {
				CMF("adm:try %d req=%zu null", i, reqsize);
				continue;
			}
			uint64_t pa = (uint64_t)mem->getPhysicalAddress();
			CMF("adm:try %d req=%zu pa=0x%llx low=%d", i, reqsize,
			    (unsigned long long)pa,
			    (pa != 0 && pa <= UINT32_MAX) ? 1 : 0);
			if (pa != 0 && pa <= UINT32_MAX)
				break;
			mem->release();
			mem = 0;
		}
	}
	if (!mem) {
		CM("adm:no-low-block");
		return 0;
	}
	CMF("adm:allocated pa=0x%llx",
	    (unsigned long long)mem->getPhysicalAddress());

	/*
	 * macOS 27 deadlocks inside IOBufferMemoryDescriptor::prepare() on a
	 * kernel-task physically-contiguous buffer (breadcrumb stops at
	 * adm:allocated).  Mode 1 = prepare(direction), 2 = prepare(),
	 * 0 = skip; mtk_prep_advance() degrades one step per boot, so a hang
	 * costs a power cycle instead of a rebuild.
	 */
	switch (mtk27_prep_mode()) {
	case 1: {
		CM("adm:prep-dir-enter");
		IOReturn rv = mem->prepare(kIODirectionOutIn);
		CMF("adm:prep-dir rv=%d", (int)rv);
		break;
	}
	case 2: {
		CM("adm:prep-none-enter");
		IOReturn rv = mem->prepare();
		CMF("adm:prep-none rv=%d", (int)rv);
		break;
	}
	default:
		CM("adm:prep-skip");
		break;
	}
	/*
	if (paddr)
		*paddr = mem->getPhysicalAddress();
	if (vaddr)
		*vaddr = mem->getBytesNoCopy();
	
	/*
	 * Check the alignment and increment by 4096 until we get the
	 * requested alignment. Fail if can't obtain the alignment
	 * we requested.
	 
	if ((*paddr & (alignment - 1)) != 0) {
		for (i = 0; i < alignment / 4096; i++) {
			if ((*paddr & (alignment - 1 )) == 0)
				break;
			*paddr += 4096;
			*vaddr = ((uint8_t*) *vaddr) + 4096;
		}
		if (i == alignment / 4096) {
			mem->complete();
			mem->release();
			return 0;
		}
	}*/
	return mem;
}


/*
 * macOS 27 ignores the physical mask of inTaskWithPhysicalMask: every block,
 * from 256 bytes to 2 MB, came back near 0x1ee4xxxxx (~8.3 GB).  The MT7922
 * descriptor-base register is 32 bits, so the rings stayed unprogrammed and
 * the MCU timed out with a status register of all zeros.  Probe the
 * alternatives once, so a single boot shows which allocator can still hand
 * out memory below 4 GB.
 */
static void
probe_md(const char *tag, IOBufferMemoryDescriptor *m)
{
	uint64_t pa_before, pa_after = 0;
	IOReturn rv;

	if (m == 0) {
		CMF("probe %s: null", tag);
		return;
	}
	pa_before = (uint64_t)m->getPhysicalAddress();
	rv = kIOReturnSuccess;
	if (mtk27_prep_mode() != 0)
		rv = m->prepare(kIODirectionOutIn);
	pa_after = (uint64_t)m->getPhysicalAddress();
	CMF("probe %s: pa=0x%llx prep=%d after=0x%llx low=%d", tag,
	    (unsigned long long)pa_before, (int)rv,
	    (unsigned long long)pa_after,
	    (pa_after != 0 && pa_after <= UINT32_MAX) ? 1 : 0);
	if (rv == kIOReturnSuccess && mtk27_prep_mode() != 0)
		m->complete(kIODirectionOutIn);
	m->release();
}

extern "C" void
mtk27_probe_alloc(void)
{
	static int done;
	const mach_vm_address_t mask32 = 0x00000000fffff000ull;

	if (done)
		return;
	done = 1;

	CM("probe begin");
	probe_md("A contig+nocache", IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIOMemoryPhysicallyContiguous | kIOMapInhibitCache,
	    4096, mask32));
	probe_md("B contig", IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIOMemoryPhysicallyContiguous, 4096, mask32));
	probe_md("C plain", IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIODirectionOutIn, 4096, mask32));
	probe_md("D mask32-full", IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
	    kernel_task, kIOMemoryPhysicallyContiguous | kIOMapInhibitCache,
	    4096, 0x00000000ffffffffull));

	/* IOMallocContiguous may still use a different pool. */
	{
		IOPhysicalAddress pa = 0;
		void *va = IOMallocContiguous(4096, 4096, &pa);
		CMF("probe E malloc-contig va=%p pa=0x%llx low=%d", va,
		    (unsigned long long)pa,
		    (pa != 0 && pa <= UINT32_MAX) ? 1 : 0);
		if (va != 0)
			IOFreeContiguous(va, 4096);
	}

	/* Does filling the high arena push small blocks below 4 GB? */
	{
		static const int mbs[] = { 8, 32, 128 };
		for (unsigned i = 0; i < sizeof(mbs) / sizeof(mbs[0]); i++) {
			IOBufferMemoryDescriptor *sink =
			    IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
			        kernel_task, kIOMemoryPhysicallyContiguous,
			        (size_t)mbs[i] << 20, mask32);
			if (sink == 0) {
				CMF("probe F sink %dMB null", mbs[i]);
				continue;
			}
			CMF("probe F sink %dMB pa=0x%llx", mbs[i],
			    (unsigned long long)sink->getPhysicalAddress());
			probe_md("G after-sink", IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
			    kernel_task, kIOMemoryPhysicallyContiguous | kIOMapInhibitCache,
			    4096, mask32));
			sink->release();
		}
	}
	CM("probe end");
}

int bus_dmamem_alloc(bus_dma_tag_t tag, bus_size_t size, bus_size_t alignment, bus_size_t boundary, bus_dma_segment_t *segs, int nsegs, int *rsegs, int flags) {
	// Ignore flags and don't pass in the number of segments, it's not used in the driver (always 1 anyway)
	if (segs == 0)
		return 1;
	memset(segs, 0, sizeof(*segs));
	segs->buf = alloc_dma_memory(size, alignment);
	if (segs->buf == 0)
		return 1;
	CM("adm:pre-getpa");
	{ uint64_t pa = dma_phys_via_cmd(segs->buf);
	  segs->ds_addr = pa ? pa : (bus_addr_t)segs->buf->getPhysicalAddress(); }
	segs->ds_len = size;
	CMF("adm:phys paddr=0x%llx size=%zu", (unsigned long long)segs->ds_addr, (size_t)size);
	if (rsegs)
		*rsegs = 1;
	return 0;
}

int bus_dmamem_alloc_cached(bus_dma_tag_t tag, bus_size_t size,
    bus_size_t alignment, bus_dma_segment_t *segs, int *rsegs) {
	if (segs == 0)
		return 1;
	memset(segs, 0, sizeof(*segs));
#if defined(__x86_64__)
	segs->buf = alloc_dma_memory(size, alignment,
	    kIOMemoryPhysicallyContiguous);
#else
	segs->buf = alloc_dma_memory(size, alignment);
#endif
	if (segs->buf == 0)
		return 1;
	segs->ds_addr = segs->buf->getPhysicalAddress();
	segs->ds_len = size;
	if (rsegs)
		*rsegs = 1;
	return 0;
}

int bus_dmamem_map(bus_dma_tag_t tag, bus_dma_segment_t *segs, int nsegs, size_t size, void **kvap, int flags) {
	// ignore flags, the memory is already mapped as one segment by the call to bus_dmamem_alloc so just return the virtual address
	if (segs == 0 || segs->buf == 0 || kvap == 0)
		return 1;
	CM("adm:map-pre");
	*kvap = segs->buf->getBytesNoCopy();
	CMF("adm:map-post va=%p", *kvap);
	return 0;
}

bus_addr_t bus_dmamap_get_paddr(bus_dma_segment_t seg) {
	if (seg.buf == 0)
		return 0;
	else
		return seg.ds_addr;
}

void bus_dmamap_sync(bus_dma_tag_t tag, bus_dmamap_t dmam, bus_addr_t offset, bus_size_t len, int ops) {
	/* x86 coherent DMA still needs ordering at ownership transitions.
	 * Keep this even for direct maps, which require no bounce copy. */
	struct WritePublish {
		int ops;
		~WritePublish() {
			if (ops & (BUS_DMASYNC_PREWRITE | BUS_DMASYNC_POSTWRITE))
				__sync_synchronize();
		}
	} publish{ops};
	if (ops & (BUS_DMASYNC_POSTREAD | BUS_DMASYNC_PREREAD))
		__sync_synchronize();
	if ((ops & (BUS_DMASYNC_PREWRITE | BUS_DMASYNC_POSTREAD)) == 0)
		return;
	if (dmam == 0 || !dmam->dm_bounce || dmam->dm_bounce_mem == 0 ||
	    dmam->dm_mbuf == 0)
		return;

	void *bounce = dmam->dm_bounce_mem->getBytesNoCopy();
	if (bounce == 0)
		return;

	size_t copy_len = len;
	if (offset > dmam->dm_mapsize)
		return;
	if (copy_len > dmam->dm_mapsize - offset)
		copy_len = dmam->dm_mapsize - offset;
	if (copy_len == 0)
		return;

	if (ops & BUS_DMASYNC_PREWRITE) {
		mbuf_copydata(dmam->dm_mbuf, offset, copy_len,
		    (uint8_t *)bounce + offset);
	}
	if (ops & BUS_DMASYNC_POSTREAD) {
		mbuf_copyback(dmam->dm_mbuf, offset, copy_len,
		    (uint8_t *)bounce + offset, MBUF_DONTWAIT);
		mbuf_inbound_modified(dmam->dm_mbuf);
	}
}

void bus_dmamem_unmap(bus_dma_segment_t seg) {
	if (seg.buf == 0)
		return;
	CMDONE(seg.buf);
}

void bus_dmamem_unmap(bus_dma_tag_t tag, void *kva, size_t size) {
	return;
}

void bus_dmamem_free(bus_dma_tag_t tag, bus_dma_segment_t *segs, int nsegs) {
	if (segs == 0)
		return;
	if (segs->buf == 0)
		return;
	segs->buf->release();
	memset(segs, 0, sizeof(*segs));
}

void bus_dmamap_destroy(bus_dma_tag_t tag, bus_dmamap_t dmam) {
	if (dmam == 0)
		return;
	if (dmam->mem) {
		dmam->mem->complete();
		dmam->mem->release();
	}
	dmam->mem = 0;
	if (dmam->dm_bounce_mem) {
		CMDONE(dmam->dm_bounce_mem);
		dmam->dm_bounce_mem->release();
	}
	dmam->dm_bounce_mem = 0;
	if (dmam->cursor)
		dmam->cursor->release();
	dmam->cursor = 0;
	delete dmam;
}

int bus_dmamap_load(bus_dmamap_t map, mbuf_t mb) {
	if (map == 0 || mb == 0)
		return 1;
	IOPhysicalSegment segs[23];
	if (map->mem) {
		map->mem->complete();
		map->mem->release();
		map->mem = 0;
	}
	map->dm_mbuf = mb;
	map->dm_bounce = false;
	if (map->cursor == 0) {
		map->cursor = IOMbufNaturalMemoryCursor::withSpecification(
		    map->dm_segmax, (UInt32)map->dm_nsegmax);
		if (map->cursor == 0) {
			CM("bdm:cursor-fail");
			return 1;
		}
		CM("bdm:cursor-lazy");
	}
	/* Zero selects the cursor's configured segment limit. Passing the
	 * temporary vector capacity here overrides the hardware limit. */
	map->dm_nsegs = map->cursor->getPhysicalSegmentsWithCoalesce(mb, segs, 0);
	if (map->dm_nsegs == 0)
		return 1;
	size_t pktlen = mbuf_pkthdr_len(mb);
	if (pktlen > UINT32_MAX)
		return 1;
	map->dm_mapsize = (bus_size_t)pktlen;
	bool needs_bounce = false;
	for (int i = 0; i < map->dm_nsegs; i++) {
		if (segs[i].location > UINT32_MAX || segs[i].length > UINT32_MAX) {
			needs_bounce = true;
			break;
		}
	}
	if (needs_bounce) {
		static uint32_t bounce_log_count;
		bus_size_t bounce_size = map->dm_maxsize;
		if (bounce_size == 0 || bounce_size < pktlen)
			bounce_size = (bus_size_t)pktlen;
		if (map->dm_bounce_mem == 0 ||
		    map->dm_bounce_size < bounce_size) {
			if (map->dm_bounce_mem != 0) {
				CMDONE(map->dm_bounce_mem);
				map->dm_bounce_mem->release();
				map->dm_bounce_mem = 0;
				map->dm_bounce_size = 0;
			}
#if defined(__x86_64__)
			/* Text of the copy is per packet: keep it cacheable. */
			IOBufferMemoryDescriptor *mem =
			    alloc_dma_memory(bounce_size, PAGE_SIZE,
			    kIOMemoryPhysicallyContiguous);
#else
			IOBufferMemoryDescriptor *mem =
			    alloc_dma_memory(bounce_size, PAGE_SIZE);
#endif
			if (mem == 0)
				return 1;
			map->dm_bounce_mem = mem;
			map->dm_bounce_size = bounce_size;
		}
		bus_addr_t addr = map->dm_bounce_mem->getPhysicalAddress();
		if (addr > UINT32_MAX) {
			return 1;
		}
		map->dm_bounce = true;
		map->dm_nsegs = 1;
		map->dm_segs[0].buf = NULL;
		map->dm_segs[0].ds_addr = addr;
		map->dm_segs[0].ds_len = (bus_size_t)pktlen;
		if (bounce_log_count < 16) {
			IOLog("SimpleMtkWlan-dma: bounce mbuf map len=%zu bounce_size=%u dma=0x%llx\n",
			    pktlen, map->dm_bounce_size, (unsigned long long)addr);
			bounce_log_count++;
		}
		return 0;
	}
	for (int i = 0; i < map->dm_nsegs; i++) {
		map->dm_segs[i].buf = NULL;
		map->dm_segs[i].ds_addr = segs[i].location;
		map->dm_segs[i].ds_len = (bus_size_t)segs[i].length;
	}
	return 0;
}

int bus_dmamap_load(bus_dma_tag_t tag, bus_dmamap_t map, void *buf, bus_size_t buflen, void *p, int flags) {
	if (map == 0 || buf == 0)
		return 1;
	if (map->mem) {
		map->mem->complete();
		map->mem->release();
		map->mem = 0;
	}
	IOMemoryDescriptor *mem = IOMemoryDescriptor::withAddress(buf, buflen,
	    kIODirectionOutIn);
	if (mem == 0)
		return 1;
	CMF("bdm:load-withaddr %zu", (size_t)buflen);
	if (mem->prepare(kIODirectionOutIn) != kIOReturnSuccess) {
		mem->release();
		return 1;
	}
	CM("bdm:load-prepared");

	IOByteCount offset = 0;
	bus_size_t remaining = buflen;
	int nsegs = 0;

	while (remaining > 0 && nsegs < 23) {
		IOByteCount seglen = 0;
		addr64_t addr = mem->getPhysicalSegment(offset, &seglen);

		if (addr == 0 || seglen == 0)
			break;
		if (seglen > remaining)
			seglen = remaining;
		/*
		 * macOS 27 may hand back one page per call even when the block
		 * really is physically contiguous.  Coalesce adjacent runs so a
		 * contiguous block still shows up as a single segment, which is
		 * what the hardware ring setup requires.
		 */
		if (nsegs > 0 &&
		    map->dm_segs[nsegs - 1].ds_addr +
		    map->dm_segs[nsegs - 1].ds_len == (bus_addr_t)addr) {
			map->dm_segs[nsegs - 1].ds_len += (bus_size_t)seglen;
		} else {
			map->dm_segs[nsegs].buf = NULL;
			map->dm_segs[nsegs].ds_addr = (bus_addr_t)addr;
			map->dm_segs[nsegs].ds_len = (bus_size_t)seglen;
			nsegs++;
		}
		offset += seglen;
		remaining -= seglen;
	}
	if (remaining != 0) {
		mem->complete();
		mem->release();
		map->dm_nsegs = 0;
		map->dm_mapsize = 0;
		return 1;
	}
	map->mem = mem;
	map->dm_mbuf = 0;
	map->dm_bounce = false;
	map->dm_nsegs = nsegs;
	map->dm_mapsize = buflen;
	if (nsegs != 1) {
		printf("SimpleMtkWlan: DMA block split in %d pieces "
		    "(size=%zu) seg0=0x%llx/%llu seg1=0x%llx/%llu\n",
		    nsegs, (size_t)buflen,
		    (unsigned long long)map->dm_segs[0].ds_addr,
		    (unsigned long long)map->dm_segs[0].ds_len,
		    (unsigned long long)map->dm_segs[1].ds_addr,
		    (unsigned long long)map->dm_segs[1].ds_len);
	}
	return 0;
}

int bus_dmamap_load_mbuf(bus_dma_tag_t tag, bus_dmamap_t map, mbuf_t m, int flags) {
	return bus_dmamap_load(map, m);
}

void bus_dmamap_unload(bus_dma_tag_t tag, bus_dmamap_t map) {
	if (map == 0)
		return;
	if (map->mem) {
		map->mem->complete();
		map->mem->release();
		map->mem = 0;
	}
	map->dm_mbuf = 0;
	map->dm_bounce = false;
	map->dm_nsegs = 0;
	map->dm_mapsize = 0;
}
