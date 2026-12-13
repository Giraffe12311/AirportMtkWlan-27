// Modified 2026-10-25: SP6 bounded native scan scope and stale completion handling.
// Modified 2026-10-25: SP5 bounded bootstrap MCU reply polling.
// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
// Modified by the RZ616/Tahoe derivative on 2026-10-22; see MODIFICATIONS.md.
//
//  MtkMwx.cpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/5/5.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

/*	$OpenBSD: if_mwx.c,v 1.9 2026/05/09 12:13:15 claudio Exp $ */
/*
 * Copyright (c) 2022 Claudio Jeker <claudio@openbsd.org>
 * Copyright (c) 2021 MediaTek Inc.
 * Copyright (c) 2021 Lorenzo Bianconi <lorenzo.bianconi83@gmail.com>
 * Copyright (c) 2017 Stefan Sperling <stsp@openbsd.org>
 * Copyright (c) 2016 Felix Fietkau <nbd@nbd.name>
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "MtkMwx.hpp"
#include <MtkScanPlan.hpp>
#include <pexpert/pexpert.h>
#include <mach/mach_time.h>
#include <kern/thread.h>
#include <kern/debug.h>

#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/bitfield.h>
#include <sys/kpi_mbuf.h>
#include <sys/_if_ether.h>
#include <sys/_if_media.h>
#include <sys/_malloc.h>
#include <sys/_mbuf.h>
#include <sys/_task.h>
#include <net/ethernet.h>
#include <net80211/ieee80211_proto.h>
#include <net80211/ieee80211_radiotap.h>
#include <FwData.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSString.h>
#include <stdarg.h>
extern IOCommandGate *_fCommandGate;

#include "if_mwxreg.h"

/* Diagnostic build: route driver printf through smtw_log (IOLog + IORegistry copy). */
#define printf smtw_log

OSDefineMetaClassAndStructors(MtkMwx, MtkHalService)

#ifndef NBPFILTER
#define NBPFILTER 0
#endif

#define PCI_VENDOR_MEDIATEK            0x14c3
#define PCI_PRODUCT_MEDIATEK_MT7921    0x7961
#define PCI_PRODUCT_MEDIATEK_MT7921K   0x0608
#define PCI_PRODUCT_MEDIATEK_MT7922    0x7922
#define PCI_PRODUCT_MEDIATEK_RZ616     0x0616

#define MWX_LOG(x...) printf("SimpleMtkWlan-mwx: " x)
#define MWX_DEV_LOG(sc, fmt, args...) \
	printf("SimpleMtkWlan-mwx: %s: " fmt, DEVNAME(sc), ##args)

/*
 * MTK27 gate: boot-arg mtk_gate=N makes the HAL bail out (return rv) before
 * step N, so the controller start() returns cleanly and the machine boots.
 * Booting at all = the step before N did not hang; hanging = it did.
 * Levels 40..49 cover mwx_init_hardware() / mt7921_mcu_init().
 */
extern "C" int mtk27_gate_level(void);
extern "C" void mtk27_probe_alloc(void);
#define MXGATE_RV(n, name, rv)                                            \
	do {                                                              \
		if (mtk27_gate_level() == (n)) {                          \
			printf("SimpleMtkWlan-mwx: MTK27GATE stop: "       \
			    "%s (gate=%d)\n", (name), (int)(n));          \
			return (rv);                                      \
		}                                                         \
	} while (0)
static constexpr int MWX_GATE_STOP = -0x4d54;
#define MTK27_TRACE_ON()	(mtk27_gate_level() >= 0)

static IORegistryEntry *
mtk_nv_node(void)
{
	static IORegistryEntry *node	= NULL;
	static int		probed	= 0;

	if (probed)
		return node;
	probed = 1;
	node = IORegistryEntry::fromPath("/options", gIODTPlane);
	printf("SimpleMtkWlan-mwx: MTKNV options node=%p\n", (void *)node);
	return node;
}

/*
 * NVRAM writes are NOT used any more.  Several forced power cycles left the
 * variable store in a state where a mid-boot setProperty() could block, which
 * made the hang point drift between boots and hid the real bug.  Tracing is
 * kernel-log only now; a hang is diagnosed by polling dmesg from user space.
 */
static void
mtk_nv_mark(const char *name)
{
	/*
	 * 可选：把最后阶段写入 NVRAM "mtk-mark"（/options 节点），硬重启后
	 * 用 `nvram -p | grep mtk-mark` 就能看到"卡死前最后到达的阶段"，
	 * 一次重启即可定位，不必多轮二分。默认关闭，boot-arg mtk_nvmark=1 开启。
	 */
	static int on = -1;
	if (on < 0) {
		int v = 0;
		on = (PE_parse_boot_argn("mtk_nvmark", &v, sizeof(v)) && v) ? 1 : 0;
	}
	if (!on)
		return;
	IORegistryEntry *node = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (node == NULL)
		return;
	OSString *str = OSString::withCString(name);
	if (str != NULL) {
		node->setProperty("mtk-mark", str);
		str->release();
	}
	node->release();
}

/*
 * C linkage so compat.cpp (DMA shims) can leave breadcrumbs too.
 */
extern "C" void
mtk27_mark_c(const char *name)
{
	if (!MTK27_TRACE_ON())
		return;
	printf("SimpleMtkWlan-mwx: MTK27MARK %s\n", name);
	mtk_nv_mark(name);
}

extern "C" void
mtk27_mark_fmt_c(const char *fmt, ...)
{
	char	buf[80];
	va_list	ap;

	if (!MTK27_TRACE_ON())
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	printf("SimpleMtkWlan-mwx: MTK27MARK %s\n", buf);
	mtk_nv_mark(buf);
}

static void
mtk_nv_mark_fmt(const char *fmt, ...)
{
	char	buf[80];
	va_list	ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	mtk27_mark_c(buf);
}

#define MXMARK(name)		mtk27_mark_c(name)
#define MXMARKF(fmt, args...)	mtk_nv_mark_fmt(fmt, ##args)

/*
 * Brick guard.  The driver sets mtk-crash=1 right before it touches hardware
 * and clears it again when attach() returns successfully.  So if a boot dies
 * inside the driver, the next boot sees mtk-crash==1 and skips the driver
 * entirely, which keeps the machine bootable without having to disable the
 * kext from the other macOS (that took a forced power cycle every time).
 */
static int
mtk_nv_get_flag(const char *key)
{
	(void)key;
	return 0;
}

static void
mtk_nv_set_flag(const char *key, int v)
{
	(void)key;
	(void)v;
}

/* Called by the Airport layer when attach fails *cleanly* (no hang). */
extern "C" void
mtk27_clear_crash(void)
{
	mtk_nv_set_flag("mtk-crash", 0);
}

/*
 * (attach timeout guard lives further down, next to MtkMwx::attach, so it can
 *  reference mwx_attach() and the HAL members)
 */

/*
 * DMA buffer prepare mode (see compat.cpp):
 *   1 = prepare(kIODirectionOutIn)   <- proven to work on 27
 *   2 = prepare()                    <- hangs on 27
 *   0 = skip prepare() entirely
 * No NVRAM involvement any more: mode 1 is hard-coded because the earlier
 * breadcrumb runs showed it gets past the whole DMA allocation stage.
 */
static int mtk_prep_mode_val = -1;   /* -1 = 未初始化 */

extern "C" int
mtk27_prep_mode(void)
{
	if (mtk_prep_mode_val < 0) {
		/* 可调：默认 1(prepare(direction))；桥用的是 IODMACommand 不用 prepare，
		 * 27 上 prepare 会死锁，可设 mtk_prep=0 跳过 prepare 验证。 */
		int v = 1;
		if (PE_parse_boot_argn("mtk_prep", &v, sizeof(v)) &&
		    v >= 0 && v <= 2)
			mtk_prep_mode_val = v;
		else
			mtk_prep_mode_val = 1;
		printf("SimpleMtkWlan-mwx: prep-mode=%d (boot-arg mtk_prep)\n",
		    mtk_prep_mode_val);
	}
	return mtk_prep_mode_val;
}

extern "C" int
mtk_att_stage(void)
{
	static int st = -2;
	if (st == -2) {
		int v = 99;   /* 默认：不早停 */
		if (!PE_parse_boot_argn("mtk_att", &v, sizeof(v)))
			v = 99;
		st = v;
	}
	return st;
}

extern "C" void
mtk_prep_advance(void)
{
	/* 不再强制 mode=1；尊重 boot-arg mtk_prep（0=跳过 prepare，1=prepare(dir)，2=prepare）*/
	int m = mtk27_prep_mode();
	mtk27_mark_fmt_c("prep-mode=%d", m);
}

#define ifnet _ifnet
#define mbuf __mbuf

#undef KASSERT
/*
 * While we chase the macOS 27 breakage, an assertion failure must not take
 * the whole machine down: a panic costs a reboot per data point and hides
 * every later failure.  Print it and keep going; the callers that would use
 * the bad state guard themselves (see mwx_queue_reset).
 */
#define KASSERT(exp, ...) do { if (!(exp)) \
	printf("SimpleMtkWlan-mwx: ASSERT FAILED (continuing): %s\n", #exp); \
} while (0)
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef ISSET
#define ISSET(t, f) (((t) & (f)) != 0)
#endif
#ifndef IEEE80211_CHAN_40MHZ
#define IEEE80211_CHAN_40MHZ IEEE80211_CHAN_HT40
#endif
#ifndef IEEE80211_CHAN_6GHZ
#define IEEE80211_CHAN_6GHZ 0
#endif
#ifndef IEEE80211_IS_CHAN_6GHZ
#define IEEE80211_IS_CHAN_6GHZ(_c) false
#endif

#ifndef M_DEVBUF
#define M_DEVBUF 0
#endif
#ifndef M_NOWAIT
#define M_NOWAIT 0
#endif
#ifndef M_WAITOK
#define M_WAITOK 0
#endif
#ifndef M_ZERO
#define M_ZERO 0
#endif

static MtkMwx *gMwxHal;

static inline void *
mallocarray(size_t n, size_t size, int type, int flags)
{
	if (size != 0 && n > SIZE_MAX / size)
		return NULL;
	return malloc(n * size, type, flags);
}

static inline void
mwx_free_mem(void *addr)
{
	free(addr);
}

#define free(addr, type, size) mwx_free_mem(addr)

static inline int
loadfirmware(const char *name, u_char **buf, size_t *len)
{
	MWX_LOG("firmware lookup start name=%s\n", name);
	OSData *data = getFWDescByName(name);
	if (data == NULL) {
		MWX_LOG("firmware lookup failed name=%s error=%d\n", name, ENOENT);
		return ENOENT;
	}
	*len = data->getLength();
	*buf = (u_char *)malloc(*len, M_DEVBUF, M_WAITOK);
	if (*buf == NULL) {
		data->release();
		MWX_LOG("firmware copy allocation failed name=%s size=%zu error=%d\n",
		    name, *len, ENOMEM);
		return ENOMEM;
	}
	memcpy(*buf, data->getBytesNoCopy(), *len);
	data->release();
	MWX_LOG("firmware lookup ok name=%s size=%zu\n", name, *len);
	return 0;
}

static inline int
tsleep_nsec(void *ident, int priority, const char *wmesg, uint64_t timo)
{
	if (gMwxHal == NULL)
		return EWOULDBLOCK;
	return gMwxHal->mwxSleepNsec(ident, priority, wmesg, timo);
}

static inline void
config_mountroot(struct device *self, void (*fn)(struct device *))
{
	fn(self);
}

static inline void delay(int usec) {
    if (usec <= 0) return;
    if (usec < 1000) IODelay(usec);
    else IOSleep((usec + 999) / 1000);
}

static inline struct mbuf *
m_pullup(struct mbuf *m, size_t len)
{
	struct mbuf *n = NULL;
	size_t pktlen;
	u_int32_t chunks = 1;
	static uint32_t pullup_rebuild_log_count;

	if (m == NULL)
		return NULL;
	if (mbuf_len(m) >= len)
		return m;

	pktlen = mbuf_pkthdr_len(m);
	if (len > pktlen) {
		m_freem(m);
		return NULL;
	}

	if (pullup_rebuild_log_count < 32) {
		MWX_LOG("m_pullup rebuild len=%zu first_len=%zu pktlen=%zu\n",
		    len, mbuf_len(m), pktlen);
		pullup_rebuild_log_count++;
	}
	if (mbuf_allocpacket(M_DONTWAIT, pktlen, &chunks, &n) != 0) {
		m_freem(m);
		return NULL;
	}
	mbuf_setlen(n, pktlen);
	mbuf_pkthdr_setlen(n, pktlen);
	if (mbuf_copydata(m, 0, pktlen, mtod(n, void *)) != 0) {
		m_freem(n);
		m_freem(m);
		return NULL;
	}
	m_freem(m);
	return n;
}

static inline void
m_adj(struct mbuf *m, int len)
{
	mbuf_adj(m, len);
}

static inline struct mbuf *
m_prepend(struct mbuf *m, size_t len, int how)
{
	return mbuf_prepend(&m, len, how) == 0 ? m : NULL;
}

static inline size_t
m_leadingspace(struct mbuf *m)
{
	return mbuf_leadingspace(m);
}

static inline size_t
m_trailingspace(struct mbuf *m)
{
	return mbuf_trailingspace(m);
}

static inline struct mbuf *
m_gethdr(int how, int type)
{
	struct mbuf *m = NULL;
	mbuf_gethdr(how, type, &m);
	return m;
}

static inline struct mbuf *
MCLGETL(struct mbuf *m, int how, size_t len)
{
	u_int32_t chunks = 1;
	if (m == NULL) {
		if (mbuf_allocpacket(how, len, &chunks, &m) != 0)
			return NULL;
	} else if (mbuf_getcluster(how, mbuf_type(m), len, &m) != 0) {
		return NULL;
	}
	return m;
}

static const struct pci_matchid mwx_devices[] = {
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7921 },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7921K },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_MT7922 },
	{ PCI_VENDOR_MEDIATEK, PCI_PRODUCT_MEDIATEK_RZ616 },
};

/* Keep the OpenBSD DPRINTF path available, but do not enable it by default.
 * The PCIe interrupt and MCU paths can otherwise flood the kernel log. */
/* #define MWX_DEBUG	1 */

#define	MT7921_ROM_PATCH	"mwx-mt7961_patch_mcu_1_2_hdr"
#define	MT7921_FIRMWARE_WM	"mwx-mt7961_ram_code_1"
#define	MT7922_ROM_PATCH	"mwx-mt7922_patch_mcu_1_1_hdr"
#define	MT7922_FIRMWARE_WM	"mwx-mt7922_ram_code_1"

#if NBPFILTER > 0
struct mwx_rx_radiotap_header {
	struct ieee80211_radiotap_header	wr_ihdr;
	uint64_t				wr_tsft;
	uint8_t					wr_flags;
	uint8_t					wr_rate;
	uint16_t				wr_chan_freq;
	uint16_t				wr_chan_flags;
	int8_t					wr_dbm_antsignal;
	int8_t					wr_dbm_antnoise;
} __packed;

#define	MWX_RX_RADIOTAP_PRESENT				\
	((1 << IEEE80211_RADIOTAP_TSFT) |		\
	(1 << IEEE80211_RADIOTAP_FLAGS) |		\
	(1 << IEEE80211_RADIOTAP_RATE) |		\
	(1 << IEEE80211_RADIOTAP_CHANNEL) |		\
	(1 << IEEE80211_RADIOTAP_DBM_ANTSIGNAL) |	\
	(1 << IEEE80211_RADIOTAP_DBM_ANTNOISE))

struct mwx_tx_radiotap_header {
	struct ieee80211_radiotap_header	wt_ihdr;
	uint8_t					wt_flags;
	uint8_t					wt_rate;
	uint16_t				wt_chan_freq;
	uint16_t				wt_chan_flags;
} __packed;

#define	MWX_TX_RADIOTAP_PRESENT			\
	((1 << IEEE80211_RADIOTAP_FLAGS) |	\
	(1 << IEEE80211_RADIOTAP_RATE) |	\
	(1 << IEEE80211_RADIOTAP_CHANNEL))

#endif

struct mwx_txwi {
	struct mt76_txwi		*mt_desc;
	struct mbuf			*mt_mbuf;
	bus_dmamap_t			mt_map;
	LIST_ENTRY(mwx_txwi)		mt_entry;
	u_int32_t			mt_addr;
	u_int				mt_idx;
	int				mt_busy;
	uint8_t				mt_inlist;	/* 0.4.59：当前是否在 freelist 中 */
};

struct mwx_txwi_desc {
	struct mt76_txwi		*mt_desc;
	struct mwx_txwi			*mt_data;

	u_int				mt_count;
	u_int				mt_inflight;
	bus_dmamap_t			mt_map;
	bus_dma_segment_t		mt_seg;
	LIST_HEAD(, mwx_txwi)		mt_freelist;
};

struct mwx_queue_data {
	struct mbuf			*md_mbuf;
	struct mwx_txwi			*md_txwi;
	bus_dmamap_t			md_map;
	/* raw DMA slot for RX rings: no mbuf, no per-frame mapping */
	bus_addr_t			md_paddr;
	void				*md_va;
};

/* bus_dmamem_alloc 可能返回多段；段数组在栈上，容量给足 */
#define MWX_MEM_SEGS_MAX	64

struct mwx_queue {
	uint32_t			mq_regbase;
	u_int				mq_count;
	u_int				mq_prod;
	u_int				mq_cons;

	struct mwx_desc		*mq_desc;
	struct mwx_queue_data		*mq_data;

	bus_dmamap_t			mq_map;
	bus_dma_segment_t		*mq_segs;	/* 堆数组；bus_dmamem_alloc 可能返回多段 */
	int				mq_nsegs;
	bus_size_t			mq_seglen;
	int				mq_wakeme;
	/* contiguous DMA memory backing the RX slots */
	bus_dma_segment_t		*mq_rx_segs;	/* 同上：RX 原始块可能是多段 */
	int				mq_rx_nsegs;
	bus_size_t			mq_rx_len;
	void				*mq_rx_va;
	int				mq_raw;
	/* bytes per RX slot; MT_RX_BUF_SIZE unless smtw_tune.rxbuf says otherwise */
	u_int				mq_buf_size;
    struct mbuf *mq_partial, *mq_partial_tail;
    bool mq_partial_discard;
	/* RX forensics: is the 2 KB slot ever the limiting factor? */
	uint64_t			mq_rx_desc;
	uint64_t			mq_rx_frames;
	uint64_t			mq_rx_multi;	/* frames spanning >1 descriptor */
	uint64_t			mq_rx_full;	/* descriptor filled to the brim */
	uint32_t			mq_rx_maxlen;
	u_int				mq_rx_frame_segs; /* descriptors of current frame */
};

struct mwx_hw_capa {
	int8_t		has_2ghz;
	int8_t		has_5ghz;
	int8_t		has_6ghz;
	uint8_t		antenna_mask;
	uint8_t		num_streams;
};

struct mwx_node {
	struct ieee80211_node	ni;
	uint16_t		wcid;
	uint16_t		flags;
    bool hw_amsdu;
};
#define	MWX_NODE_FLAG_HAVE_PAIRWISE_KEY		0x1
#define	MWX_NODE_FLAG_HAVE_GROUP_KEY		0x2

struct mwx_vif {
	struct mwx_node		vif_mn;
	uint8_t			idx;
	uint8_t			omac_idx;
	uint8_t			band_idx;
	uint8_t			wmm_idx;
	uint8_t			scan_seq_num;
};

enum mwx_hw_type {
	MWX_HW_MT7921,
	MWX_HW_MT7922,
};

struct mwx_setkey_task_arg {
	struct ieee80211_node	*ni;
	struct ieee80211_key	*k;
};

struct mwx_amsdu_reassembly {
    struct mbuf *packet;
    size_t used, hdrlen;
    uint64_t started_ms;
    uint8_t header[36];
    struct ieee80211_rxinfo info;
};

class IOPCIDevice;

struct mwx_softc {
#ifdef MTK_AWDL_RX_DIAG
	uint64_t sc_diag_mgmt, sc_diag_action, sc_diag_awdl;
#endif
	struct device		sc_dev;
	IOPCIDevice *		sc_regdev;	/* PCI 设备：启动黑匣子的发布点 */
	struct ieee80211com	sc_ic;

	enum mwx_hw_type	sc_hwtype;

	struct mwx_queue	sc_txq;
	struct mwx_queue	sc_txmcuq;
	struct mwx_queue	sc_txfwdlq;

	struct mwx_queue	sc_rxq;
	struct mwx_queue	sc_rxmcuq;
	struct mwx_queue	sc_rxfwdlq;

	struct mwx_txwi_desc	sc_txwi;
    struct mwx_amsdu_reassembly sc_amsdu_rx[8];
    uint8_t sc_rx_amsdu_format;
    uint32_t sc_amsdu_reassembled, sc_amsdu_rejected, sc_amsdu_raw;
    uint32_t sc_tx_amsdu_eligible, sc_hw_amsdu_ok, sc_hw_amsdu_fail;

	bus_space_tag_t		sc_st;
	bus_space_handle_t	sc_memh;
	bus_size_t		sc_mems;
	bus_dma_tag_t		sc_dmat;
	pcitag_t		sc_tag;
	pci_chipset_tag_t	sc_pc;
	void			*sc_ih;

	int			(*sc_newstate)(struct ieee80211com *,
				    enum ieee80211_state, int);

	struct taskq		*sc_nswq;
	struct task		sc_newstate_task;
	struct task		sc_bgscan_done_task;
	struct task		sc_setkey_task;
	struct task		sc_scan_task;
	struct task		sc_reset_task;
	struct task		sc_ba_task;
	struct task		sc_reassoc_task;
	struct task		sc_wcl_ready_task;
	uint8_t			sc_ba_start;	/* TIDs to enable, bitmask */
	uint8_t			sc_ba_stop;	/* TIDs to disable, bitmask */
	uint8_t			sc_txba_start;	/* TX BA TIDs to enable */
	uint8_t			sc_txba_stop;	/* TX BA TIDs to disable */
	uint8_t			sc_chw_valid;	/* ic_bss ni_chw negotiated */
	uint8_t			sc_wcl_ready_pending; /* DRIVER_READY on SCAN */
	CTimeout		*sc_reset_to;
	u_int			sc_flags;
#define MWX_FLAG_SCANNING		0x01
#define MWX_FLAG_BGSCAN			0x02
	int			sc_coredump_cnt;
	int8_t			sc_resetting;
	bool sc_detaching, sc_net_attached;
	bool sc_suspended, sc_quiescing, sc_intr_active;
	int8_t			sc_fw_loaded;
	/* ignore the stale N9_RDY bit when recovering from a dead firmware */
	int8_t			sc_force_fw_reload;
	int sc_preinit_error;
	uint8_t sc_boot_stage;	/* 启动黑匣子：当前阶段 */
	uint32_t sc_rx_hdrtrans;	/* 收到的 802.3 翻译帧（重建成功） */
	uint32_t sc_rx_hdrtrans_bad;	/* 翻译帧重建失败被丢 */
	uint8_t sc_rx_frame_trans;	/* 本帧是翻译帧（fill_rx 设置） */
	uint32_t sc_rx_dump[3][4];	/* 前 3 个翻译帧的前 16 字节 */
	uint32_t sc_rx_dump_len[3];
	uint32_t sc_rx_dump_taken;
	uint32_t sc_rx_trans_amsdu;	/* 翻译帧中 RXD4 标记 A-MSDU 的数量 */
	uint32_t sc_rx_trans_big;	/* 翻译帧 >=600 字节 */
	uint32_t sc_rx_trans_full;	/* 翻译帧 >=1400 字节（全长 TCP MSS） */
	uint32_t sc_rx_dump28[8];	/* 第一个 >=512 字节翻译帧的前 32 字节 */
	uint32_t sc_rx_dump28_len;
	uint8_t sc_rx_dump28_taken;
	/* 0.4.50：非翻译帧画像。翻译模式下 RXD 布局疑似变化，
	 * 非翻译 data 帧（含全部 TCP 下行）疑似死于 fill_rx 解析或交付前。 */
	uint32_t sc_rx_plain_ok;	/* 非翻译帧走完 fill_rx */
	uint32_t sc_rx_plain_grp4;	/* 非翻译帧 RXD1 GROUP_4 置位（P-RXV） */
	uint32_t sc_rx_plain_grp5;	/* 非翻译帧 RXD1 GROUP_5 置位 */
	uint32_t sc_rx_deliv_mgmt;	/* 交付 net80211：管理帧 */
	uint32_t sc_rx_deliv_tr_data;	/* 交付：翻译重建 data 帧 */
	uint32_t sc_rx_deliv_pl_data;	/* 交付：非翻译 data 帧 */
	uint32_t sc_rx_pl_smp[8][4];	/* 前 8 个非翻译 data 帧：fc0/fc1/rxd2/len */
	uint32_t sc_rx_rebuild_calls;	/* 重建函数调用次数（对照 TrData） */
	uint32_t sc_rx_tr_smp[8][3];	/* 前 8 个重建帧的分桶所见 fc0/fc1/len */
	/* 0.4.52：非翻译帧头错位取证。翻译模式下 RXD 组位变化，
	 * hdr_gap 算短，802.11 头整体错位（实测 fc1=0x34 而非 FromDS）。
	 * 抓第一个 >=60 字节非翻译帧 m_adj 后的 32 字节 + 原始 RXD。 */
	uint32_t sc_rx_pd[8][4];
	uint32_t sc_rx_pd_len;
	uint32_t sc_rx_pd_rxd[4];
	uint8_t sc_rx_pd_taken;
	/* 0.4.55：重建帧改 QoS 后，每个 TID 维护独立序列号 */
	uint32_t sc_rx_tid_seq[8];
	/* 0.4.57：最近一帧的 RSSI（dBm，负值），判断 1SS 是信号还是固件决策 */
	int sc_last_rssi;
	/* 0.4.59：TXWI token 泄漏自愈次数 */
	uint32_t sc_tx_token_rebuilds;
	uint32_t sc_boot_err;	/* 启动黑匣子：阶段错误码 */
    uint32_t sc_tx_reset_reclaims, sc_tx_reset_purges;
    bool sc_fw_stop_pending;
    uint32_t sc_ser_events, sc_ser_last_status;
    uint32_t sc_ser_tx_busy, sc_ser_ring_free, sc_ser_txba_fallbacks;
    uint32_t sc_ser_init_error;
    uint32_t sc_tx_budget_reductions;
    unsigned sc_join_frame_logs;
    unsigned sc_join_lp_logs;

	enum ieee80211_state	sc_ns_state;
	int			sc_ns_arg;

	struct ieee80211_node_switch_bss_arg	*sc_bgscan_arg;
	size_t			sc_bgscan_arg_size;

	struct mwx_setkey_task_arg	sc_setkey_arg[8];
	int			sc_setkey_cur;
	int			sc_setkey_tail;

#if NBPFILTER > 0
	caddr_t			sc_drvbpf;
	union {
		struct mwx_rx_radiotap_header th;
		uint8_t pad[IEEE80211_RADIOTAP_HDRLEN];
	}			sc_rxtapu;
	int			sc_rxtap_len;
	union {
		struct mwx_tx_radiotap_header th;
		uint8_t pad[IEEE80211_RADIOTAP_HDRLEN];
	}			sc_txtapu;
	int			sc_txtap_len;
#define	sc_rxtap	sc_rxtapu.th
#define	sc_txtap	sc_txtapu.th
#endif

	struct mwx_vif		sc_vif;
	uint32_t		sc_wcid_mask;
	uint32_t		sc_intr_mask;
	uint32_t		sc_intr_count;
	uint32_t		sc_rxdata_done_count;

	/* mcu */
	uint32_t		sc_mcu_seq;
	struct {
		struct mbuf	*mcu_m;
		uint32_t	 mcu_cmd;
		uint32_t	 mcu_int;
	}			sc_mcu_wait[16];
	uint8_t			sc_scan_seq_num;
	uint8_t sc_scan_completed_seq;
	bool sc_scan_completion_pending;

	/* phy / hw */
	struct mwx_hw_capa	sc_capa;
	uint8_t			sc_lladdr[ETHER_ADDR_LEN];
	char			sc_alpha2[4]; /* regulatory-domain */

	int16_t			sc_coverage_class;
	uint8_t			sc_slottime;

	/* mac specific */
	uint32_t		sc_rxfilter;

	/* diagnostic counters, all rate-limited at print sites */
	uint32_t		sc_rx_process_events;
	uint32_t		sc_rx_pkt_event;
	uint32_t		sc_rx_pkt_txrx_notify;
	uint32_t		sc_rx_pkt_normal_mcu;
	uint32_t		sc_rx_pkt_normal;
	uint32_t		sc_rx_pkt_unknown;
	uint32_t		sc_rx_fill_fail;
	uint32_t		sc_last_rxd1;
	uint32_t		sc_last_rxd2;
	uint32_t		sc_rx_delivered;
	uint32_t		sc_scan_done_count;
	uint32_t		sc_scan_last_ieee80211_nodes;
	uint32_t		sc_scan_after_nodes;	/* 0.6.36：scan 结束后的 node 表规模 */
	uint32_t		sc_he_sta_sent;	/* sta_rec_he TLVs programmed */
	uint32_t		sc_he_bss_sent;	/* UNI_BSS_INFO_HE_BASIC accepted */
	uint32_t		sc_he_v2_sent;	/* sta_rec_he_v2 TLVs programmed */
	uint8_t			sc_sta_phytype;	/* last sta_rec_phy.phy_type */
	/*
	 * 连接耗时打点（SP16）。单位毫秒，来自 mach_absolute_time()。
	 * 记录每一段状态迁移花了多久，用来定位「从点连接到能上网」到底
	 * 卡在哪一层：扫描 / 认证 / 关联 / 四次握手。
	 * sc_t_* 是绝对时刻，sc_ms_* 是相邻两段的差值，只用于显示。
	 */
	uint32_t		sc_t_scan;	/* 进入 SCAN 的时刻 */
	uint32_t		sc_t_auth;	/* 进入 AUTH 的时刻 */
	uint32_t		sc_t_assoc;	/* 进入 ASSOC 的时刻 */
	uint32_t		sc_t_run;	/* 进入 RUN 的时刻 */
	uint32_t		sc_ms_scan;	/* SCAN -> AUTH */
	uint32_t		sc_ms_auth;	/* AUTH -> ASSOC */
	uint32_t		sc_ms_assoc;	/* ASSOC -> RUN（含四次握手）*/
	uint32_t		sc_ms_total;	/* SCAN -> RUN */
	uint32_t		sc_conn_gen;	/* 第几次连接尝试 */
	uint32_t		sc_t_scan_req;	/* 扫描请求发给固件的时刻 */
	uint32_t		sc_ms_scan_exec;/* 固件扫描本身的耗时 */
	uint32_t		sc_scan_rounds;	/* 本次连接内扫描完成次数 */
	uint32_t		sc_scan_mid_reports;	/* 被忽略的扫描中间报告 */
	uint8_t			sc_scan_last_state;	/* 最近一次上报的 current_state */
	uint8_t			sc_scan_last_chdone;	/* 最近一次上报的 complete_channel_num */
	uint8_t			sc_scan_req_chans;	/* 本轮请求扫描的通道数 */
	uint8_t			sc_scan_ch_done;	/* 固件累计完成的通道数 */
	uint32_t		sc_t_scan_wait;		/* 本轮扫描开始时刻 */
	uint32_t		sc_scan_partial;	/* 因未扫完而放行的次数 */
	uint8_t			sc_he_tried;	/* HE went out in an assoc req */
	uint8_t			sc_he_run;	/* reached RUN since load */
	uint8_t			sc_he_fails;	/* scans after a failed HE assoc */

	/*
	 * Air-side forensics (SP10). Throughput is decided by how many MPDUs
	 * the AP packs into one PPDU, and by how much airtime each frame
	 * costs. The MAC reports both: RXD2_NON_AMPDU says the frame arrived
	 * outside an A-MPDU, and every subframe of one A-MPDU carries the
	 * same RX timestamp (RXD group 2), so a timestamp change marks a new
	 * PPDU. frames / PPDUs = average aggregation depth.
	 */
	uint64_t		sc_rx_ampdu;		/* frames inside an A-MPDU */
	uint64_t		sc_rx_nonampdu;		/* single-MPDU frames */
	uint64_t		sc_rx_ppdu;		/* A-MPDU bursts (gap >= 16us) */
	uint64_t		sc_rx_bytes;
	uint64_t		sc_rx_fcs;		/* FCS failures (air/retries) */
	uint64_t		sc_rx_icv;
	uint64_t		sc_rx_amsdu_err;
	uint64_t		sc_rx_gap_sum;		/* sum of inter-frame gaps, us */
	uint64_t		sc_rx_gap_n;
	uint32_t		sc_rx_gap[5];		/* <16 / <40 / <200 / <1000 / rest */
	uint32_t		sc_rx_last_ts;
	uint32_t		sc_rx_last_ts_seen;

	/*
	 * SP14: sc_rx_gap[] 的边界（16us）恰好等于一个 1538 字节帧在
	 * MCS9/80MHz 下的空口时长，同一个 A-MPDU 里的后续子帧会被算成
	 * "新 PPDU"，深度因此被压成 1.1。这里改用 2~8us 一档的细分桶，
	 * 直接看两个簇落在哪里：子帧间隔约 14~20us，PPDU 之间的
	 * SIFS+BlockAck 间隔约 45~60us。
	 */
	uint32_t		sc_rx_gapf[8];		/* <12 <16 <20 <26 <34 <46 <80 rest */
	/* SP15: A-MSDU 反聚合的记账。 */
	uint64_t		sc_rx_amsdu_frames;	/* 收到的 A-MSDU MPDU */
	uint64_t		sc_rx_amsdu_sub;	/* 成功还原的子帧 */
	uint64_t		sc_rx_amsdu_bad;	/* 布局不认识、丢弃 */
	uint64_t		sc_rx_amsdu_left;	/* 一个缓冲里还剩第二个子帧 */

};

const uint8_t mwx_channels_2ghz[] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
};

#define MWX_NUM_2GHZ_CHANNELS   nitems(mwx_channels_2ghz)

const uint8_t mwx_channels_5ghz[] = {
	36, 40, 44, 48, 52, 56, 60, 64,
	100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144,
	149, 153, 157, 161, 165, 169, 173
};

#define MWX_NUM_5GHZ_CHANNELS   nitems(mwx_channels_5ghz)

const uint8_t mwx_channels_6ghz[] = {
	/* UNII-5 */
	1, 5, 9, 13, 17, 21, 25, 29, 33, 37, 41, 45, 49, 53, 57,
	61, 65, 69, 73, 77, 81, 85, 89, 93,
	/* UNII-6 */
	97, 101, 105, 109, 113, 117,
	/* UNII-7 */
	121, 125, 129, 133, 137, 141, 145, 149, 153, 157, 161, 165, 169,
	173, 177, 181, 185,
	/* UNII-8 */
	189, 193, 197, 201, 205, 209, 213, 217, 221, 225, 229, 233
};

/*
 * 0.4.63：监管域（国家码）。
 *
 * 之前信道表是"全世界所有信道都算可用"，既没有 DFS 保护也没有按国家裁剪。
 * 后果有两个：一是扫描会去探 DFS 段（52-64 / 100-144），在雷达边上是不合规的；
 * 二是 160MHz 需要 36-64 或 100-128 这种连续块，没有国家码就没法判断哪一段能用。
 *
 * 现在用 boot-arg 指定：smtw_cc=CN（也接受 itlwm_cc=，与前端保持一致）。
 * 不指定时保持原行为（全信道、无 DFS 标记），不会让现有用户掉信道。
 */
enum {
	MWX_REG_NONE = 0,	/* 未指定：保持原有全信道表 */
	MWX_REG_ETSI,		/* 欧洲/英国/土耳其等 */
	MWX_REG_FCC,		/* 美国/波多黎各 */
	MWX_REG_JP,		/* 日本 */
	MWX_REG_CN,		/* 中国 */
};

static int
mwx_cc_region(const char *cc)
{
	static const char *etsi[] = {
		"GB", "DE", "FR", "IT", "ES", "NL", "BE", "AT", "CH", "SE",
		"NO", "DK", "FI", "IE", "PT", "PL", "CZ", "GR", "HU", "RO",
		"SK", "SI", "HR", "BG", "EE", "LV", "LT", "LU", "MT", "CY",
		"TR", "IS", "LI",
	};
	unsigned i;

	if (cc == NULL || cc[0] == '\0')
		return (MWX_REG_NONE);
	if (!strcmp(cc, "US") || !strcmp(cc, "PR"))
		return (MWX_REG_FCC);
	if (!strcmp(cc, "JP"))
		return (MWX_REG_JP);
	if (!strcmp(cc, "CN"))
		return (MWX_REG_CN);
	for (i = 0; i < nitems(etsi); i++)
		if (!strcmp(cc, etsi[i]))
			return (MWX_REG_ETSI);
	/* 不认识的国家码：不动信道表，只把码报给上层 */
	return (MWX_REG_NONE);
}

static int
mwx_cc_chan_allowed(int reg, int chan)
{
	if (chan <= 14) {
		int max2 = (reg == MWX_REG_FCC) ? 11 : 13;

		return (chan >= 1 && chan <= max2);
	}
	if (chan >= 36 && chan <= 64)
		return (1);
	if (reg == MWX_REG_NONE)
		return (chan >= 100 && chan <= 173);
	switch (reg) {
	case MWX_REG_ETSI:
	case MWX_REG_JP:
		return (chan >= 100 && chan <= 140);
	case MWX_REG_FCC:
		return ((chan >= 100 && chan <= 144) ||
		    (chan >= 149 && chan <= 165));
	case MWX_REG_CN:
		return (chan >= 149 && chan <= 165);
	default:
		return (0);
	}
}

/* 52-64 与 100-144 是 DFS 段：只能被动扫描，不能主动发探测 */
static int
mwx_cc_chan_dfs(int chan)
{
	return ((chan >= 52 && chan <= 64) || (chan >= 100 && chan <= 144));
}

static void
mwx_apply_country(struct mwx_softc *sc, int reg)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_channel *c;
	unsigned i;
	int chan, dropped = 0;

	if (reg == MWX_REG_NONE)
		return;

	for (i = 0; i < MWX_NUM_2GHZ_CHANNELS; i++) {
		chan = mwx_channels_2ghz[i];
		c = &ic->ic_channels[chan];
		if (!mwx_cc_chan_allowed(reg, chan)) {
			c->ic_freq = 0;
			c->ic_flags = 0;
			dropped++;
		}
	}
	for (i = 0; i < MWX_NUM_5GHZ_CHANNELS; i++) {
		chan = mwx_channels_5ghz[i];
		c = &ic->ic_channels[chan];
		if (!mwx_cc_chan_allowed(reg, chan)) {
			c->ic_freq = 0;
			c->ic_flags = 0;
			dropped++;
			continue;
		}
		if (mwx_cc_chan_dfs(chan))
			c->ic_flags |= IEEE80211_CHAN_DFS |
			    IEEE80211_CHAN_PASSIVE;
	}
	/* DEVNAME() 在本文件更靠下才定义，这里用固定前缀打印 */
	printf("mwx: country %c%c region=%d dropped=%d channels\n",
	    sc->sc_alpha2[0], sc->sc_alpha2[1], reg, dropped);
}

const struct mwx_rate {
	uint16_t	rate;
	uint16_t	hw_value;
} mt76_rates[] = {
	{	2,	(MT_PHY_TYPE_CCK << 8) | 0 },
	{	4,	(MT_PHY_TYPE_CCK << 8) | 1 },
	{	11,	(MT_PHY_TYPE_CCK << 8) | 2 },
	{	22,	(MT_PHY_TYPE_CCK << 8) | 3 },
	{	12,	(MT_PHY_TYPE_OFDM << 8) | 11 },
	{	18,	(MT_PHY_TYPE_OFDM << 8) | 15 },
	{	24,	(MT_PHY_TYPE_OFDM << 8) | 10 },
	{	36,	(MT_PHY_TYPE_OFDM << 8) | 14 },
	{	48,	(MT_PHY_TYPE_OFDM << 8) | 9 },
	{	72,	(MT_PHY_TYPE_OFDM << 8) | 13 },
	{	96,	(MT_PHY_TYPE_OFDM << 8) | 8 },
	{	108,	(MT_PHY_TYPE_OFDM << 8) | 12 },
};


#define MWX_NUM_6GHZ_CHANNELS   nitems(mwx_channels_6ghz)

#define MWX_RATE_HT_SISO_MCS_INV_PLCP 0x20

#define	DEVNAME(s)	((s)->sc_dev.dv_xname)
#define	DEVDEBUG(x)	((x)->sc_ic.ic_if.if_flags & IFF_DEBUG)

#define MWX_RX_DROP_LOG(sc, reason, rv, rxd0, rxd1, rxd2, rxd3, rxd4) do { \
	if ((sc)->sc_rx_fill_fail < 64) { \
		MWX_DEV_LOG((sc), \
		    "rx drop reason=%s rv=%d rxd=%08x/%08x/%08x/%08x/%08x len=%zu\n", \
		    (reason), (rv), (rxd0), (rxd1), (rxd2), (rxd3), \
		    (rxd4), mbuf_len(m)); \
	} \
} while (0)

#ifdef MWX_DEBUG
#define	DPRINTF(x...)		MWX_LOG(x)
#else
#define	DPRINTF(x...)
#endif

#ifdef MWX_PACKET_HEXDUMP
static void
pkt_hex_dump(struct mbuf *m)
{
	int len, rowsize = 16;
	int i, l, linelen;
	uint8_t *data;

	printf("Packet hex dump:\n");
	data = mtod(m, uint8_t *);
	len = mbuf_len(m);

	for (i = 0; i < len; i += linelen) {
		printf("%04x\t", i);
		linelen = len - i;
		if (len - i > rowsize)
			linelen = rowsize;
		for (l = 0; l < linelen; l++)
			printf("%02X ", (uint32_t)data[l]);
		data += linelen;
		printf("\n");
	}
}
#endif

int	mwx_init(struct ifnet *);
void	mwx_stop(struct ifnet *);
void	mwx_watchdog(struct ifnet *);
void	mwx_start(struct ifnet *);
int	mwx_ioctl(struct ifnet *, u_long, caddr_t);

struct ieee80211_node *mwx_node_alloc(struct ieee80211com *);
int	mwx_media_change(struct ifnet *);
#if NBPFILTER > 0
void	mwx_radiotap_attach(struct mwx_softc *);
#endif

int	mwx_newstate(struct ieee80211com *, enum ieee80211_state, int);
void	mwx_newstate_task(void *);
int	mwx_scan(struct mwx_softc *);
int	mwx_bgscan(struct ieee80211com *);
void	mwx_bgscan_done(struct ieee80211com *,
	    struct ieee80211_node_switch_bss_arg *, size_t);
void	mwx_bgscan_done_task(void *);
int	mwx_ampdu_rx_start(struct ieee80211com *, struct ieee80211_node *,
	    uint8_t);
void	mwx_ampdu_rx_stop(struct ieee80211com *, struct ieee80211_node *,
	    uint8_t);
void	mwx_ba_task(void *);
void	mwx_reassoc_task(void *);
int	mt7921_mcu_sta_ba(struct mwx_softc *, struct ieee80211_node *,
	    uint8_t, int, int);
int	mwx_ampdu_tx_start(struct ieee80211com *, struct ieee80211_node *,
	    uint8_t);
void	mwx_ampdu_tx_stop(struct ieee80211com *, struct ieee80211_node *,
	    uint8_t);
int	mwx_set_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);
void	mwx_delete_key(struct ieee80211com *, struct ieee80211_node *,
	    struct ieee80211_key *);
void	mwx_setkey_task(void *);

int	mwx_tx(struct mwx_softc *, struct mbuf *, struct ieee80211_node *);
void	mwx_rx(struct mwx_softc *, struct mbuf *, struct mbuf_list *);
int	mwx_count_nodes(struct ieee80211com *);
int	mwx_intr(void *);
static void	mwx_intr_rescue(struct mwx_softc *);
int	mwx_preinit(struct mwx_softc *);
int	mwx_boot_mark(struct mwx_softc *, uint8_t, uint32_t);
void	mwx_attach_hook(struct device *);
bool	mwx_attach(struct device *, struct device *, void *);
int	mwx_activate(struct device *, int);

void	mwx_reset(struct mwx_softc *);
void	mwx_reset_timeo(void *);
void	mwx_reset_task(void *);
static void mwx_amsdu_flush(struct mwx_softc *);
int	mwx_txwi_alloc(struct mwx_softc *, int);
unsigned mwx_txwi_rebuild(struct mwx_softc *);
void	mwx_txwi_free(struct mwx_softc *);
struct mwx_txwi	*mwx_txwi_get(struct mwx_softc *);
void	mwx_txwi_put(struct mwx_softc *, struct mwx_txwi *);
int	mwx_txwi_enqueue(struct mwx_softc *, struct mwx_txwi *, struct mbuf *);
int	mwx_queue_alloc(struct mwx_softc *, struct mwx_queue *, int, uint32_t,
	    int);
void	mwx_queue_free(struct mwx_softc *, struct mwx_queue *);
void	mwx_queue_reset(struct mwx_softc *, struct mwx_queue *);
int	mwx_buf_fill(struct mwx_softc *, struct mwx_queue *,
	    struct mwx_queue_data *, struct mwx_desc *);
int	mwx_queue_fill(struct mwx_softc *, struct mwx_queue *);
int	mwx_dma_alloc(struct mwx_softc *);
int	mwx_dma_reset(struct mwx_softc *, int);
void	mwx_dma_free(struct mwx_softc *);
int	mwx_dma_tx_enqueue(struct mwx_softc *, struct mwx_queue *,
	    struct mbuf *);
int	mwx_dma_txwi_enqueue(struct mwx_softc *, struct mwx_queue *,
	    struct mwx_txwi *);
void	mwx_dma_tx_cleanup(struct mwx_softc *, struct mwx_queue *);
void	mwx_dma_tx_done(struct mwx_softc *);
void	mwx_dma_rx_process(struct mwx_softc *, struct mbuf_list *);
void	mwx_dma_rx_dequeue(struct mwx_softc *, struct mwx_queue *,
	    struct mbuf_list *);
void	mwx_dma_rx_done(struct mwx_softc *, struct mwx_queue *);

struct mbuf	*mwx_mcu_alloc_msg(size_t);
void	mwx_mcu_set_len(struct mbuf *, void *);
int	mwx_mcu_send_mbuf(struct mwx_softc *, uint32_t, struct mbuf *, int *);
int	mwx_mcu_send_msg(struct mwx_softc *, uint32_t, void *, size_t, int *);
int	mwx_mcu_send_wait(struct mwx_softc *, uint32_t, void *, size_t);
int	mwx_mcu_send_mbuf_wait(struct mwx_softc *, uint32_t, struct mbuf *);
void	mwx_mcu_rx_event(struct mwx_softc *, struct mbuf *);
int	mwx_mcu_wait_resp_int(struct mwx_softc *, uint32_t, int, uint32_t *);
int	mwx_mcu_wait_resp_msg(struct mwx_softc *, uint32_t, int,
	    struct mbuf **);

int		mwx_dma_disable(struct mwx_softc *sc, int force);
void		mwx_dma_enable(struct mwx_softc *sc);
int		mwx_mcu_fw_pmctrl(struct mwx_softc *);
int		mwx_mcu_drv_pmctrl(struct mwx_softc *);
int		mwx_wfsys_reset(struct mwx_softc *sc);
int		mwx_pcie_flr(struct mwx_softc *sc);
uint32_t	mwx_reg_addr(struct mwx_softc *, uint32_t);
int		mwx_init_hardware(struct mwx_softc *);
int		mt7921_mcu_init(struct mwx_softc *);
int		mwx_load_firmware(struct mwx_softc *);
int		mwx_mac_wtbl_update(struct mwx_softc *, int);
void		mwx_mac_init_band(struct mwx_softc *sc, uint32_t);
void		mwx_mac_init(struct mwx_softc *);
int		mwx_mcu_patch_sem_ctrl(struct mwx_softc *, int);
int		mwx_mcu_init_download(struct mwx_softc *, uint32_t,
		    uint32_t, uint32_t);
int		mwx_mcu_send_firmware(struct mwx_softc *, int,
		    u_char *, size_t, size_t);
int		mwx_mcu_start_patch(struct mwx_softc *);
int		mwx_mcu_start_firmware(struct mwx_softc *, uint32_t,
		    uint32_t);
int		mt7921_mcu_get_nic_capability(struct mwx_softc *);
int		mt7921_mcu_fw_log_2_host(struct mwx_softc *, uint8_t);
int		mt7921_mcu_set_eeprom(struct mwx_softc *);
int		mt7921_mcu_set_rts_thresh(struct mwx_softc *, uint32_t,
		    uint8_t);
int		mwx_mcu_set_deep_sleep(struct mwx_softc *, int);
void		mt7921_mcu_low_power_event(struct mwx_softc *, struct mbuf *);
void		mt7921_mcu_tx_done_event(struct mwx_softc *, struct mbuf *);
void		mwx_end_scan_task(void *);
void		mt7921_mcu_scan_event(struct mwx_softc *, struct mbuf *);
int		mt7921_mcu_hw_scan(struct mwx_softc *, int);
int		mt7921_mcu_hw_scan_cancel(struct mwx_softc *);
int		mt7921_mcu_set_mac_enable(struct mwx_softc *, int, int);
int		mt7921_mcu_set_channel_domain(struct mwx_softc *);
void		mwx_bss_chandef(struct mwx_softc *, struct ieee80211_channel *,
		    uint8_t *, uint8_t *, uint8_t *);
int		mt7921_mcu_set_chan_info(struct mwx_softc *, int);
void		mt7921_mcu_build_sku(struct mwx_softc *, int, int8_t *);
int		mt7921_mcu_rate_txpower_band(struct mwx_softc *, int,
		    const uint8_t *, int, int);
int		mt7921_mcu_set_rate_txpower(struct mwx_softc *);
void		mt7921_mac_reset_counters(struct mwx_softc *);
void		mt7921_mac_set_timing(struct mwx_softc *);
int		mt7921_mcu_uni_add_dev(struct mwx_softc *, struct mwx_vif *,
		    struct mwx_node *, int);
int		mt7921_mcu_set_sniffer(struct mwx_softc *, int);
int		mt7921_mcu_set_beacon_filter(struct mwx_softc *, int);
int		mt7921_mcu_set_bss_pm(struct mwx_softc *, int);
int		mt7921_mcu_set_tx(struct mwx_softc *, struct mwx_vif *);
int		mt7921_mac_fill_rx(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_rxinfo *);
uint32_t	mt7921_mac_tx_rate_val(struct mwx_softc *);
void		mt7921_mac_write_txwi_80211(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_node *, struct mt76_txwi *);
void		mt7921_mac_write_txwi(struct mwx_softc *, struct mbuf *,
		    struct ieee80211_node *, struct mt76_txwi *);
void		mwx_mac_tx_free(struct mwx_softc *, struct mbuf *);
int		mt7921_set_channel(struct mwx_softc *);
int mt7921_mcu_set_associated_bss(struct mwx_softc *, int);
int mt7921_mcu_set_associated_peer(struct mwx_softc *);

uint8_t		 mt7921_get_phy_mode_v2(struct mwx_softc *,
		    struct ieee80211_node *);
struct mbuf	*mwx_alloc_sta_req_tlv(int);
void		*mwx_append_len(struct mbuf *, int);
void		*mwx_append_tlv(struct mbuf *, uint16_t *, int, int);
struct mbuf	*mwx_fill_sta_req_hdr(struct mbuf *, struct mwx_vif *,
		    uint8_t, uint16_t, uint16_t);
void		 mt7921_mcu_add_basic_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *, int, int);
void		 mt7921_mcu_add_sta_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *, int, int);
int		 mt7921_mcu_wtbl_generic_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mcu_wtbl_hdr_trans_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mcu_wtbl_ht_tlv(struct mbuf *, uint16_t *,
		    struct mwx_softc *, struct ieee80211_node *);
int		 mt7921_mac_sta_update(struct mwx_softc *,
		    struct ieee80211_node *, int, int);
void		 mt7921_mcu_add_key_tlv(struct mbuf *, uint16_t *,
		    struct ieee80211_key *, int);
int		 mt7921_mcu_sta_key_update(struct mwx_softc *,
		    struct ieee80211_node *, struct ieee80211_key *);
void		 mt7921_mcu_sta_key_delete(struct mwx_softc *,
			    struct ieee80211_node *, struct ieee80211_key *);

static inline int
mwx_dbm_to_rssi(int dbm)
{
	if (dbm <= -100)
		return 0;
	if (dbm >= 0)
		return 100;
	return dbm + 100;
}

#define MTKTR_N 512
struct mtktr { uint32_t addr; uint32_t val; uint8_t op; };
static struct mtktr mtktr_buf[MTKTR_N];
static volatile uint32_t mtktr_idx;
static inline void mtktr_rec(uint8_t op, uint32_t a, uint32_t v){ uint32_t i=mtktr_idx++; mtktr_buf[i%MTKTR_N].op=op; mtktr_buf[i%MTKTR_N].addr=a; mtktr_buf[i%MTKTR_N].val=v; }

static inline uint32_t
mwx_read(struct mwx_softc *sc, uint32_t reg)
{
	reg = mwx_reg_addr(sc, reg);
	uint32_t v = bus_space_read_4(sc->sc_st, sc->sc_memh, reg);
	mtktr_rec(0, reg, v);
	return v;
}

static inline void
mwx_write(struct mwx_softc *sc, uint32_t reg, uint32_t val)
{
	reg = mwx_reg_addr(sc, reg);
	mtktr_rec(1, reg, val);
	bus_space_write_4(sc->sc_st, sc->sc_memh, reg, val);
}

static inline void
mwx_barrier(struct mwx_softc *sc)
{
	bus_space_barrier(sc->sc_st, sc->sc_memh, 0, sc->sc_mems,
	    BUS_SPACE_BARRIER_READ | BUS_SPACE_BARRIER_WRITE);
}

static inline uint32_t
mwx_rmw(struct mwx_softc *sc, uint32_t reg, uint32_t val, uint32_t mask)
{
	reg = mwx_reg_addr(sc, reg);
	val |= bus_space_read_4(sc->sc_st, sc->sc_memh, reg) & ~mask;
	bus_space_write_4(sc->sc_st, sc->sc_memh, reg, val);
	return val;
}

static inline uint32_t
mwx_set(struct mwx_softc *sc, uint32_t reg, uint32_t bits)
{
	return mwx_rmw(sc, reg, bits, 0);
}

static inline uint32_t
mwx_clear(struct mwx_softc *sc, uint32_t reg, uint32_t bits)
{
	return mwx_rmw(sc, reg, 0, bits);
}

static inline uint32_t
mt7921_map_reg_l1(struct mwx_softc *sc, uint32_t reg)
{
	uint32_t offset = MWX_HIF_REG_OFFSET(reg);
	uint32_t base = MWX_HIF_REG_BASE(reg);

	mwx_rmw(sc, MT7921_HIF_REMAP_L1,
	    base << MT7921_HIF_REMAP_L1_SHIFT, MT7921_HIF_REMAP_L1_MASK);
	mwx_barrier(sc);

	return MT7921_HIF_REMAP_BASE_L1 + offset;
}

/*
 * Poll for timeout milliseconds or until register reg read the value val
 * after applying the mask to the value read. Returns 0 on success ETIMEDOUT
 * on failure.
 */
int
mwx_poll(struct mwx_softc *sc, uint32_t reg, uint32_t val, uint32_t mask,
    int timeout)
{
	uint32_t cur;

	reg = mwx_reg_addr(sc, reg);
	timeout *= 100;
	do {
		cur = bus_space_read_4(sc->sc_st, sc->sc_memh, reg) & mask;
		if (cur == val)
			return 0;
		delay(10);
	} while (timeout-- > 0);

	DPRINTF("%s: poll timeout reg %x val %x mask %x cur %x\n",
	    DEVNAME(sc), reg, val, mask, cur);
	return ETIMEDOUT;
}

/*
 * ifp specific functions
 */
static void
mwx_wcl_ready_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;

	if (sc->sc_detaching || sc->sc_suspended)
		return;
#ifdef AIRPORT_WCL
	if (sc->sc_wcl_ready_pending && ic->ic_event_handler) {
		sc->sc_wcl_ready_pending = 0;
		MWX_DEV_LOG(sc, "async driver ready (WCL, bootscan off)\n");
		ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_READY, NULL);
	}
#endif
}

int
mwx_init(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct mwx_node *mn;
	int rv;

	if (!sc->sc_fw_loaded) {
		rv = mwx_preinit(sc);
		if (rv == MWX_GATE_STOP)
			return ECANCELED;
		if (rv) {
			/*
			 * 一次 preinit 失败常常不是真的没救。MCU 里还留着上
			 * 一轮挂掉时的固件，N9_RDY 位是置着的，于是
			 * mwx_load_firmware() 认为"已经下载过"直接跳过，只
			 * 拿这份旧固件去查 NIC capability。
			 *
			 * 2026-10-28 的现场（私有地址换 MAC 触发 HAL 重启，
			 * 重启没回来）：
			 *   firmware already downloaded status=0x00000003
			 *   [SP5] bootstrap MCU response seq=3 polls=1
			 *   GET_NIC_CAPAB response size error
			 *   MCU init NIC capability failed error=22
			 * 之后每次 enable() 都重复这一段，永远出不来。
			 *
			 * 这里忽略那个陈旧的 N9_RDY，强制重下一遍固件再试。
			 * 现有代码在 mac enable 失败时本来就这么干（见下面的
			 * full_reload_tries），只是失败的层次更早，走不到那里。
			 */
			MWX_DEV_LOG(sc,
			    "init preinit failed error=%d, forcing fw reload\n",
			    rv);
			sc->sc_fw_loaded = 0;
			sc->sc_force_fw_reload = 1;
			rv = mwx_preinit(sc);
			sc->sc_force_fw_reload = 0;
			if (rv == MWX_GATE_STOP)
				return ECANCELED;
			if (rv) {
				MWX_DEV_LOG(sc,
				    "init preinit retry failed error=%d\n", rv);
				mwx_boot_mark(sc, 21, (uint32_t)rv);
				return rv;
			}
			MWX_DEV_LOG(sc, "init preinit retry ok\n");
		}
	}

	MXGATE_RV(72, "mwx_init: after preinit", 0);
	mwx_boot_mark(sc, 20, 0);
	MWX_DEV_LOG(sc, "init start opmode=%d flags=0x%x ic_state=%d\n",
	    ic->ic_opmode, ifp->if_flags, ic->ic_state);
	/*
	 * mwx_stop() leaves the firmware in deep sleep. Take driver own
	 * (LPCTL) first so it processes commands again; without it the MCU
	 * commands of the next init got no reply until some later retry
	 * (seen on every private-address HAL restart of the native layer).
	 */
	rv = mwx_mcu_drv_pmctrl(sc);
	if (rv)
		MWX_DEV_LOG(sc, "init driver own failed error=%d\n", rv);
	/*
	 * Update MAC in case the upper layers changed it (as iwm_preinit()),
	 * before it is programmed into the firmware by uni_add_dev below.
	 */
	if (!IEEE80211_ADDR_EQ(etheranyaddr, ic->ic_ac.ac_enaddr) &&
	    !IEEE80211_ADDR_EQ(ic->ic_myaddr, ic->ic_ac.ac_enaddr)) {
		IEEE80211_ADDR_COPY(ic->ic_myaddr, ic->ic_ac.ac_enaddr);
		MWX_DEV_LOG(sc, "init mac address now %s\n",
		    ether_sprintf(ic->ic_myaddr));
	}
	MXGATE_RV(66, "after drv_pmctrl", 0);
#ifdef AIRPORT_WCL
	/* As iwm_init() in the AirportItlwm fork. */
	sc->sc_wcl_ready_pending = 0;
	MXGATE_RV(69, "before reset_begin_event", 0);
	if (ic->ic_event_handler)
		ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_RESET_BEGIN, NULL);
	MXGATE_RV(67, "after reset_begin_event", 0);
#endif
	rv = mwx_mcu_set_deep_sleep(sc, 0);
	if (rv)
		MWX_DEV_LOG(sc, "init disable deep sleep returned %d\n", rv);
	else
		MWX_DEV_LOG(sc, "init deep sleep disabled\n");
	MXGATE_RV(60, "after init deep sleep disabled", 0);

	/*
	 * Right after mwx_stop() (e.g. the native layer restarting the HAL to
	 * apply a private address) the reply to MAC_INIT_CTRL can time out
	 * (EWOULDBLOCK); the firmware is still settling. Retry briefly.
	 */
	for (int try_ = 0; ; try_++) {
		rv = mt7921_mcu_set_mac_enable(sc, 0, 1);
		if (rv != EWOULDBLOCK || try_ >= 3)
			break;
		MWX_DEV_LOG(sc, "init mac enable timed out, retry %d\n",
		    try_ + 1);
		delay(100 * 1000);
	}
	if (rv) {
		/*
		 * The firmware can stop answering after a long burst of
		 * traffic. A plain retry never revives it: reset WFSYS and
		 * re-download the firmware (mwx_preinit -> init_hardware ->
		 * dma_reset(1)) before giving up, so a wedged chip costs a
		 * few seconds instead of a power cycle.
		 */
		static uint32_t full_reload_tries;
		int rv2;

		MWX_DEV_LOG(sc, "init mac enable failed error=%d (reload try %u)\n",
		    rv, full_reload_tries);
		if (full_reload_tries < 3) {
			full_reload_tries++;
			sc->sc_fw_loaded = 0;
			sc->sc_force_fw_reload = 1;
			rv2 = mwx_preinit(sc);
			sc->sc_force_fw_reload = 0;
			if (rv2 == MWX_GATE_STOP)
				return ECANCELED;
			if (rv2 == 0)
				rv2 = mwx_mcu_drv_pmctrl(sc);
			if (rv2 == 0)
				rv2 = mt7921_mcu_set_mac_enable(sc, 0, 1);
			MWX_DEV_LOG(sc, "init full reload result=%d\n", rv2);
			if (rv2 == 0) {
				full_reload_tries = 0;
				rv = 0;
			}
		}
		if (rv) {
			MWX_DEV_LOG(sc, "init mac enable failed after reload\n");
			mwx_boot_mark(sc, 22, (uint32_t)rv);
			return rv;
		}
	}
	MWX_DEV_LOG(sc, "init mac enable ok\n");
	MXGATE_RV(61, "after init mac enable ok\n", 0);
	mwx_boot_mark(sc, 22, 0);

	rv = mt7921_mcu_set_channel_domain(sc);
	if (rv) {
		MWX_DEV_LOG(sc, "init channel domain failed error=%d\n", rv);
		mwx_boot_mark(sc, 23, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "init channel domain ok\n");
	MXGATE_RV(62, "after init channel domain ok\n", 0);

#if 0
	/* XXX no channel available yet */
	rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH);
	if (rv)
		return rv;
#endif

	rv = mt7921_mcu_set_rate_txpower(sc);
	if (rv) {
		MWX_DEV_LOG(sc, "init rate txpower failed error=%d\n", rv);
		mwx_boot_mark(sc, 24, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "init rate txpower ok\n");
	MXGATE_RV(63, "after init rate txpower ok\n", 0);

	mt7921_mac_reset_counters(sc);
	MWX_DEV_LOG(sc, "init counters reset\n");

	mn = &sc->sc_vif.vif_mn;
	MWX_DEV_LOG(sc, "init vif node=%p wcid=%u\n", mn,
	    mn != NULL ? mn->wcid : 0);

	mwx_mac_wtbl_update(sc, mn->wcid);
	MWX_DEV_LOG(sc, "init wtbl updated wcid=%u\n", mn->wcid);

	rv = mt7921_mcu_uni_add_dev(sc, &sc->sc_vif, mn, 1);
	if (rv) {
		MWX_DEV_LOG(sc, "init add dev failed error=%d\n", rv);
		mwx_boot_mark(sc, 25, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "init add dev ok\n");
	MXGATE_RV(64, "after init add dev ok\n", 0);

	rv = mt7921_mcu_set_tx(sc, &sc->sc_vif);
	if (rv) {
		MWX_DEV_LOG(sc, "init set tx failed error=%d\n", rv);
		mwx_boot_mark(sc, 26, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "init set tx ok\n");
	MXGATE_RV(65, "after init set tx ok\n", 0);

	if (ic->ic_opmode == IEEE80211_M_MONITOR) {
		rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_SET_RX_PATH);
		if (rv)
			return rv;
		rv = mt7921_set_channel(sc);
		if (rv)
			return rv;

		rv = mt7921_mcu_set_sniffer(sc, 1);
		MWX_DEV_LOG(sc, "init monitor sniffer enable returned %d\n", rv);
		rv = mt7921_mcu_set_beacon_filter(sc, 0);
		MWX_DEV_LOG(sc, "init monitor beacon filter disable returned %d\n", rv);
		sc->sc_rxfilter = 0;
		mwx_set(sc, MT_DMA_DCR0(0), MT_DMA_DCR0_RXD_G5_EN);
	} else {
		MXGATE_RV(56, "before set_sniffer0", 0);
		/*
		 * macOS 27 修复：STA 模式下 mt7921_mcu_set_sniffer(sc,0) 会卡住
		 * （发 MCU_UNI_CMD_SNIFFER 后 mwx_mcu_send_wait 等不到响应，永久阻塞）。
		 * sniffer 关闭对普通 STA 运行非必需，这里跳过，只保留 RFCR 过滤设置。
		 * 可用 boot-arg mtk_sniffer=1 恢复原行为。
		 */
		{ int sn=0;
		  if (PE_parse_boot_argn("mtk_sniffer", &sn, sizeof(sn)) && sn)
			rv = mt7921_mcu_set_sniffer(sc, 0);
		  else { rv = 0; MWX_DEV_LOG(sc, "init sniffer disable SKIPPED (27 workaround)\n"); }
		}
		MXGATE_RV(57, "after set_sniffer0", 0);
		sc->sc_rxfilter |= MT_WF_RFCR_DROP_OTHER_UC;
		mwx_clear(sc, MT_DMA_DCR0(0), MT_DMA_DCR0_RXD_G5_EN);
	}
	mwx_write(sc, MT_WF_RFCR(0), sc->sc_rxfilter);
	MWX_DEV_LOG(sc, "init rxfilter set 0x%08x\n", sc->sc_rxfilter);

	ifp->if_flags |= IFF_RUNNING;
	ifq_clr_oactive(&ifp->if_snd);
	MWX_DEV_LOG(sc, "init interface running flags=0x%x\n", ifp->if_flags);
	mwx_boot_mark(sc, 27, 0);
	MXGATE_RV(50, "after interface running", 0);

	if (ic->ic_opmode == IEEE80211_M_MONITOR) {
		ic->ic_bss->ni_chan = ic->ic_ibss_chan;
		ieee80211_new_state(ic, IEEE80211_S_RUN, -1);
		MWX_DEV_LOG(sc, "init monitor state run\n");
		return 0;
	}

	MXGATE_RV(51, "before begin scan", 0);
	/*
	 * 开机扫描是本机唯一会让驱动"卡住开机"的路径（gate=51 能进、52 不能）。
	 * 默认不在开机路径里扫描：只上报 DRIVER_READY，把真正的扫描留给 27
	 * 在用户打开 Wi-Fi 时通过 SCAN_REQ 触发（那时即使卡住也只影响 Wi-Fi）。
	 * boot-arg mtk_bootscan=1 可恢复旧行为（开机即扫描）。
	 */
	{
		int bs = 0;
		if (!(PE_parse_boot_argn("mtk_bootscan", &bs, sizeof(bs)) && bs)) {
			MWX_DEV_LOG(sc, "init begin scan DEFERRED (boot scan off)\n");
			MXGATE_RV(54, "before manual driver ready", 0);
#ifdef AIRPORT_WCL
			/*
			 * 关键修复：绝不能在 mwx_init() / setPOWER() 持 _fWorkloop 锁期间
			 * 同步上报 DRIVER_READY，也不应落到下方重复置 sc_wcl_ready_pending=1。
			 * 改为投递到 sc_nswq，等 setPOWER() 返回并释放闸门后再异步通知一次。
			 */
			sc->sc_wcl_ready_pending = 1;
			if (sc->sc_nswq != NULL)
				task_add(sc->sc_nswq, &sc->sc_wcl_ready_task);
#endif
			MXGATE_RV(55, "end of mwx_init", 0);
			return 0;
		}
		MWX_DEV_LOG(sc, "init begin scan\n");
		ieee80211_begin_scan(ifp);
	}
	MWX_DEV_LOG(sc, "init begin scan returned state=%d flags=0x%x sc_flags=0x%x\n",
	    ic->ic_state, ifp->if_flags, sc->sc_flags);
	MXGATE_RV(52, "after begin scan", 0);
#ifdef AIRPORT_WCL
	/*
	 * iwm_init() sleeps until the SCAN transition and then reports
	 * IEEE80211_EVT_DRIVER_READY. Report it from mwx_newstate_task()
	 * once SCAN is reached instead. WCL waits for this after applying a
	 * private MAC address before it starts the deferred join; without it
	 * every join timed out (WCL_JOIN_ABORT 1009/1007).
	 */
	sc->sc_wcl_ready_pending = 1;
#endif

	/*
	 * ieee80211_begin_scan() ends up scheduling mwx_newstate_task().
	 * Wait until the transition to SCAN state has completed.
	 */
	MXGATE_RV(55, "end of mwx_init", 0);

	return 0;
}

void
mwx_stop(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	int s = splnet();
	int was_running = (ifp->if_flags & IFF_RUNNING) != 0;
    mwx_amsdu_flush(sc);

	DPRINTF("%s: stop\n", DEVNAME(sc));

	/* Cancel scheduled tasks and let any stale tasks finish up. */
	if (sc->sc_nswq != NULL) {
		task_del(sc->sc_nswq, &sc->sc_newstate_task);
		task_del(sc->sc_nswq, &sc->sc_bgscan_done_task);
		task_del(sc->sc_nswq, &sc->sc_setkey_task);
		task_del(sc->sc_nswq, &sc->sc_wcl_ready_task);
		/* A manual Wi-Fi stop may race with a queued firmware-stop
		 * recovery. Let that task invalidate the old firmware even if
		 * IFF_UP is cleared before it runs. */
		if (!sc->sc_fw_stop_pending)
			task_del(sc->sc_nswq, &sc->sc_reset_task);
		task_del(sc->sc_nswq, &sc->sc_ba_task);
		task_del(sc->sc_nswq, &sc->sc_reassoc_task);
	}
	sc->sc_ba_start = sc->sc_ba_stop = 0;
	sc->sc_txba_start = sc->sc_txba_stop = 0;
	task_del(systq, &sc->sc_scan_task);
	timeout_del(&sc->sc_reset_to);

	ifp->if_timer = 0;
	ifp->if_flags &= ~IFF_RUNNING;
#ifdef AIRPORT_WCL
	/*
	 * A firmware scan stopped here never completes, so clear the scan
	 * state airportd asked for and report the stop (as iwm_stop() in the
	 * AirportItlwm fork).
	 */
	ic->ic_flags &= ~(IEEE80211_F_BGSCAN | IEEE80211_F_ASCAN);
	ic->ic_wcl_scan_requested = false;
	ic->ic_wcl_scan_active = false;
	ic->ic_wcl_scan_ssid_length = 0;
	if (ic->ic_event_handler)
		ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_STOPPED, NULL);
#endif
	ifq_clr_oactive(&ifp->if_snd);

	if (was_running) {
		struct mwx_node *mn;

		free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
		sc->sc_bgscan_arg = NULL;
		sc->sc_bgscan_arg_size = 0;
		if (sc->sc_flags & MWX_FLAG_SCANNING) {
			if (!sc->sc_fw_stop_pending)
				mt7921_mcu_hw_scan_cancel(sc);
			sc->sc_flags &= ~MWX_FLAG_SCANNING;
		}

		mn = &sc->sc_vif.vif_mn;
		if (!sc->sc_fw_stop_pending) {
			mt7921_mcu_uni_add_dev(sc, &sc->sc_vif, mn, 0);
			/* MAC off before deep sleep; a STOP_DMA firmware cannot
			 * answer either command, so recovery skips this block. */
			mt7921_mcu_set_mac_enable(sc, 0, 0);
			mwx_mcu_set_deep_sleep(sc, 1);
		}
	}

	sc->sc_newstate(ic, IEEE80211_S_INIT, -1);
	sc->sc_ns_state = IEEE80211_S_INIT;
	ifp->if_timer = 0;

	splx(s);
}

/*
 * Diagnostic: PHY mode / MCS / bandwidth of received frames longer than
 * 1000 bytes (i.e. data, not beacons), from the group-3 P-RXV word.
 * Mode: 0 CCK, 1 OFDM, 2 HT mixed, 3 HT greenfield, 4 VHT, 8+ HE.
 */
static uint32_t smtw_rxrate_mode[16];
static uint32_t smtw_rxrate_bw[4];
static uint32_t smtw_rxrate_sgi;
/* RX diagnostics: rate histogram and Block Ack activity. */
static uint32_t smtw_rx_ofdm[8];	/* by OFDM rate code 0x8..0xf */
static uint32_t smtw_rx_htmcs[16];
static uint32_t smtw_rx_vhtmcs[10];	/* any NSS */
static uint32_t smtw_rx_he_mcs[12]; /* data-frame HE MCS, per association */
static uint32_t smtw_rx_nsts[8];	/* raw MT_PRXV_NSTS index (GENMASK(10,7)) */
/* 0.4.56：原始 P-RXV0 采样。NSTS 解析一直读不出合理值，
 * 直接存几个样本供人工解码字段位置（mode/bw/nsts/mcs）。 */
static uint32_t smtw_rxv0_smp[6];
static uint32_t smtw_rxv0_n;

/*
 * TX status (TXS) diagnostics: rate the firmware actually used, bandwidth,
 * whether the frame went out in an A-MPDU and ACK errors. TXS word 0 as
 * MT_TXS0_* and the rate as MT_TX_RATE_* in Linux mt76 connac2.
 */
static uint32_t smtw_txs_n, smtw_txs_mode[16], smtw_txs_vhtmcs[10];
static uint32_t smtw_txs_htmcs[16], smtw_txs_nss[4], smtw_txs_bw[4];
static uint32_t smtw_txs_ampdu, smtw_txs_ackerr, smtw_txs_fixed;
/* Sampled HE TX status, accumulated per association. These are not
 * application throughput counters or an instantaneous negotiated rate. */
static uint32_t smtw_tx_he_mcs_total[12], smtw_tx_he_bw_total[4];
static uint32_t smtw_tx_he_nss_total[4], smtw_tx_he_samples;
/* 0.4.60：原始 TXS0 采样。上行只有 22-32 Mbps 而数据已全部发出，
 * 需要确认固件实际用的 MCS/NSS/带宽，直接留几个原始字供解码。 */
static uint32_t smtw_txs0_smp[6], smtw_txs0_n;

static void
smtw_txs_account(uint32_t txs0)
{
	uint32_t rate = txs0 & 0x3fff;
	uint32_t mode = (rate & MT_TX_RATE_MODE_MASK) >> MT_TX_RATE_MODE_SHIFT;
	uint32_t idx = rate & MT_TX_RATE_IDX_MASK;
	uint32_t nss = (rate & MT_TX_RATE_NSS_MASK) >> MT_TX_RATE_NSS_SHIFT;

	if (smtw_txs0_n < nitems(smtw_txs0_smp)) {
		uint32_t i, dup = 0;

		for (i = 0; i < smtw_txs0_n; i++)
			if (smtw_txs0_smp[i] == txs0)
				dup = 1;
		if (!dup)
			smtw_txs0_smp[smtw_txs0_n++] = txs0;
	}

	smtw_txs_n++;
	smtw_txs_mode[mode & 0xf]++;
	if (mode == 4 && (idx & 0xf) < 10)
		smtw_txs_vhtmcs[idx & 0xf]++;
	else if ((mode == 2 || mode == 3) && idx < 16)
		smtw_txs_htmcs[idx]++;
	else if (mode >= MT_PHY_TYPE_HE_SU && mode <= MT_PHY_TYPE_HE_MU &&
	    (idx & 0xf) < 12) {
		++smtw_tx_he_samples;
		++smtw_tx_he_mcs_total[idx & 0xf];
		++smtw_tx_he_bw_total[(txs0 >> 29) & 3];
		if (nss < 4)
			++smtw_tx_he_nss_total[nss];
	}
	smtw_txs_nss[nss & 3]++;
	smtw_txs_bw[(txs0 >> 29) & 3]++;
	if (txs0 & (1U << 25))
		smtw_txs_ampdu++;
	if (txs0 & (7U << 16))
		smtw_txs_ackerr++;
	if (txs0 & (1U << 31))
		smtw_txs_fixed++;
}
static uint32_t smtw_addba_req, smtw_addba_ok, smtw_addba_fail;
static uint32_t smtw_txba_req, smtw_txba_ok, smtw_txba_fail;
/*
 * Block Ack window per TID, in MPDUs. A window of a few units is what the
 * AP is allowed to aggregate; if this is small the AP cannot fill a PPDU
 * however much data it has queued.
 */
static uint8_t smtw_ba_rx_win[8], smtw_ba_tx_win[8];
static uint8_t smtw_rxrate_maxidx[16];

static void
smtw_rxrate_account(uint32_t v0)
{
	uint32_t mode = (v0 >> 24) & 0xf;
	uint32_t idx = v0 & 0x7f;
	uint32_t bw = (v0 >> 12) & 0x7;
	uint32_t nsts = (v0 >> 7) & 0xf;	/* MT_PRXV_NSTS = GENMASK(10,7) */

	if (smtw_rxv0_n < nitems(smtw_rxv0_smp)) {
		uint32_t i, dup = 0;

		for (i = 0; i < smtw_rxv0_n; i++)
			if (smtw_rxv0_smp[i] == v0)
				dup = 1;
		if (!dup)
			smtw_rxv0_smp[smtw_rxv0_n++] = v0;
	}

	if (nsts < nitems(smtw_rx_nsts))
		smtw_rx_nsts[nsts]++;

	smtw_rxrate_mode[mode]++;
	if (mode == 1 && idx >= 8 && idx <= 0xf)
		smtw_rx_ofdm[idx - 8]++;
	else if ((mode == 2 || mode == 3) && idx < 16)
		smtw_rx_htmcs[idx]++;
	else if (mode == 4 && (idx & 0xf) < 10)
		smtw_rx_vhtmcs[idx & 0xf]++;
	else if (mode >= 8 && mode <= 11 && (idx & 0xf) < 12)
		smtw_rx_he_mcs[idx & 0xf]++;
	if (idx > smtw_rxrate_maxidx[mode])
		smtw_rxrate_maxidx[mode] = idx;
	smtw_rxrate_bw[bw & 3]++;
	if ((v0 >> 15) & 0x3)
		smtw_rxrate_sgi++;
}

/*
 * TX flow control. Without it a full TX ring or TXWI pool made mwx_tx()
 * fail and the frame was dropped, which TCP reads as congestion. Now
 * mwx_start() stops (oactive) while there is no room, frames wait in
 * if_snd, and the TX-free event restarts output.
 */
static uint32_t smtw_tx_stall, smtw_tx_resume, smtw_tx_drop;

/*
 * 0.6.23：数据帧到底有没有进到 mwx_start。
 *   0.6.22 的现象是：BPF 上看得见 DHCP DISCOVER、en1 的 Obytes 也在涨，
 *   但网关上一条 ARP 应答都没有，组播却能收。要么帧根本没出驱动
 *   （state!=RUN 会在 mwx_start 里静默 break），要么出了驱动但上不了空口。
 *   这四个计数器只在热路径上自增（静态内存，无分配、无属性写），
 *   由原有的 5 秒发布器落地。
 */
static uint64_t smtw_tx_entry, smtw_tx_notrun, smtw_tx_statebrk, smtw_tx_subok;

/*
 * 0.4.61：RX 中断处理耗时画像。
 *
 * 目的：判断下行 400 Mbps 的天花板是「空口 AP 排得少」还是「驱动在中断里
 * 每帧花的 CPU 太多」。11,700 PPDU/s 配上每 PPDU 3.7 KB，若单帧处理要
 * 70us 就正好卡在这里——而中断时间不计入 loadavg，看 loadavg 会误判。
 *
 * 每次 mwx_dma_rx_done() 记一次往返，累加纳秒与帧数，由 SP33 发布：
 *   SP33RxPassUs  每次处理平均微秒
 *   SP33RxPass    处理次数
 *   SP33RxFrames  处理过的帧数
 *   SP33RxNsPerFrm 每帧平均纳秒（>20000 就说明 CPU 是瓶颈）
 */
static uint64_t smtw_rx_pass_ns;
static uint32_t smtw_rx_pass_n, smtw_rx_pass_frames;

/* net80211 (ieee80211.c), not exported in a header. */
void	ieee80211_configure_ampdu_tx(struct ieee80211com *, int);

/*
 * ht, ba, vht, bw, txba, sndq, txs, rxbuf, he.
 * bw = 160 advertises the VHT160 capability (5 GHz only, and only an AP
 * that runs a 160 MHz BSS will actually put the link there); 80 keeps the
 * previous behaviour.
 *
 * he = 0 by default since 0.4.16. 0.4.15 shipped it on and the first
 * association negotiated HE fine, but the BSS side was never told about it
 * (no UNI_BSS_INFO_HE_BASIC, so no BSS colour), and the run ended with no
 * data frames at all. Until that TLV exists, HE is opt-in:
 *
 *	sudo nvram boot-args="smtw_he=1"	# after 0.4.16
 */
/*
 * rxbuf 从 2048 提到 4096（0.4.18）：A-MSDU 的一个 MPDU 里可以装两个
 * 1500 字节的包（约 3.1KB），2KB 的 slot 装不下，硬件会把帧截掉。
 * 2048/4096/8192 三档都要在分配 DMA ring 之前定好，改这个要重新加载。
 */
/*
 * 0.4.61：默认提到 8192。实测 4096 时 17.4 万帧里有 6.9 万（40%）落满
 * 槽位、需要跨描述符拼装 —— 每拼一段就多一次 mbuf_allocpacket + memcpy，
 * 全在中断上下文里做。A-MSDU 上限 7935，8192 的槽可以一帧一槽装完。
 * 拿不到 2MB 物理连续块时 mwx_queue_alloc() 会自动降回 2048/4096。
 */
/* 0.4.30 is an opt-in experimental HE160 build, not the daily-use baseline. */
struct smtw_tune_t smtw_tune = { 1, 1, 1, 160, 1, 2048, 16, 8192, 1 };

/*
 * HE (802.11ax) master switch. Read once, so a boot arg cannot change under
 * a live association: the mode caps are built from this at attach and there
 * is no way back without a reload.
 *
 *	sudo nvram boot-args="smtw_he=0"	# fall back to 11ac
 *
 * smtw_he_parked is set at runtime (see mwx_newstate) when advertising HE
 * twice in a row ends in a failed association. Clearing IEEE80211_F_HEON is
 * enough to get it out of the next association request - ieee80211_he_supported()
 * checks it before anything else - so the link comes back as plain 11ac
 * without a reload.
 */
static int smtw_he_parked;
static bool smtw_amsdu_parked;

/*
 * RX header translation 总开关（0.4.54 起默认关闭 = 0）。
 *
 * 背景：0.4.46 打开固件翻译后，0.4.51（HWDEC 误改目的 MAC）与
 * 0.4.53（重建顺序错误，m_adj 剥掉 802.11 头前 14 字节）两处 bug
 * 已修，链路正确性验证通过（RxTrans = Rebuild = DelivTrData）。
 * 但实测吞吐只有 0.85 Mbps：SP10 显示 1.03 MPDU/PPDU，AP 完全不做
 * A-MPDU 聚合，空口 99% 空闲 —— 翻译帧是非 QoS 帧、真实 seq 已被
 * 固件消费，MAC 层聚合/重排能力丧失。关闭翻译回到 395 Mbps 路径。
 *
 * 重开实验（不用重装）：
 *	sudo nvram boot-args="smtw_rxtrans=1"
 */
static int
mwx_rxtrans_wanted(void)
{
	static int cached = -1;
	int n = 1;

	if (cached < 0) {
		cached = 0;	/* 0.4.56：回到 A 模式（翻译关闭） */
		if (PE_parse_boot_argn("smtw_rxtrans", &n, sizeof(n)))
			cached = n ? 1 : 0;
	}
	return cached;
}

static int
mwx_he_wanted(void)
{
	static int cached = -1;
	int n = 1;

	if (smtw_he_parked)
		return 0;
	if (cached < 0) {
		cached = smtw_tune.he ? 1 : 0;
		if (PE_parse_boot_argn("smtw_he", &n, sizeof(n)))
			cached = n ? 1 : 0;
	}
	return cached;
}

/*
 * A-MSDU 总开关（0.4.18 起默认为开）。
 *
 * 打开后有两件事同时发生：关联时声明支持 7935 字节的 A-MSDU，收包时把
 * 子帧还原成普通数据帧。这两件事必须一起生效——只声明不还原，一条 A-MSDU
 * 就会解成乱码；只还原不声明，AP 不会用 A-MSDU，白改。
 *
 * 出问题时的退路（不用重装，改完重启即可）：
 *	sudo nvram boot-args="smtw_amsdu=0"
 * 同时把 RX slot 退回 2KB：
 *	sudo nvram boot-args="smtw_amsdu=0 smtw_rxbuf=2048"
 */
static int
mwx_amsdu_wanted(void)
{
	static int cached = -1;
	int n = 1;

    if (smtw_amsdu_parked) return 0;

	if (cached < 0) {
		cached = 1;
		if (PE_parse_boot_argn("smtw_amsdu", &n, sizeof(n)))
			cached = n ? 1 : 0;
	}
	return cached;
}

static bool
mwx_hw_amsdu_allowed(struct mwx_softc *sc, struct ieee80211_node *ni,
    int add, int isnew)
{
    /*
     * 0.4.58：去掉 `!(ic_flags & (RSNON | WEPON))` 的加密限制。
     *
     * 这个条件让所有 WPA/WPA2 网络（包括本站的校园网）都无法写入
     * STA_REC_HW_AMSDU，等于 TX 侧永远不聚合 —— 实测上行只有
     * 14.5 Mbps，而手机同网络 96 Mbps。加密同样由固件 WTBL 完成，
     * 上游 mt76 对加密 STA 也照常下发 amsdu TLV，没有这个限制。
     */
    return ni && add && !isnew && sc->sc_hwtype == MWX_HW_MT7922 &&
        (ni->ni_flags & IEEE80211_NODE_HT) && mwx_amsdu_wanted();
}

static void
mwx_fill_hw_amsdu(struct sta_rec_amsdu *amsdu)
{
    amsdu->max_amsdu_num = 2;
    amsdu->max_mpdu_size = 0;
    amsdu->amsdu_en = 1;
    amsdu->rsv = 0;
}


/*
 * Our own HE capabilities, as they go into the association request.
 *
 * Two spatial streams up to MCS 11. MT7922 supports contiguous HE160;
 * MT7921 and an explicit bandwidth limit retain HE80. LDPC, 0.8 us GI,
 * trigger padding and nominal packet padding follow mt7921_init_he_caps()
 * in Linux mt76. LDPC is decoded by the chip, not by net80211. These
 * declarations fix missing capabilities; they do not establish that this
 * port's HE data path works. No 80+80 is advertised.
 *
 * 0.4.62：把能力宣告补齐到 mt7921 的水平。原来只宣告了带宽 / LDPC /
 * GI / padding，缺了 STBC、DCM、SU 波束成形反馈、OMI、A-MPDU 长度扩展，
 * 这些在 802.11ax 里是"常规能力"，缺了会让 AP 的速率与鲁棒性决策变保守。
 *
 * 分两档：
 *   第一档（默认开）：纯静态能力，不改变 AP 对我们的调度方式。
 *     phy[2] STBC TX/RX(<80MHz)、NDP 4xLTF 3.2us
 *     phy[3] DCM TX/RX 最高 QPSK
 *     phy[4] SU beamformee，最多 4 条 STS(<80MHz)
 *     phy[5] Ng=16 SU 反馈，探测维度 2
 *     phy[6] 码本 4/2 (SU)
 *     mac[3] OMI 控制 + Max A-MPDU Length Exponent 扩展 3
 *   第二档（boot-arg smtw_hemu=1 才开）：会改变 AP 的调度方式，
 *   因为我们没有实现 Trigger 帧的 TB PPDU 上行，属于有风险项。
 *     phy[0] RU mapping 2G/5G（OFDMA 资源单元）
 *     phy[2] UL MU full / partial MU-MIMO
 *     phy[5] Ng=16 MU 反馈、phy[6] 码本 7/5 (MU) + 触发式 CQI 反馈
 *     mac[2] BSR（缓冲状态报告）、mac[5] OM 控制关闭 UL MU 数据接收
 *
 * 实测本机 AP（SP17ApHePhy）的 UL MU 两位为 0、也没有 160MHz 位，
 * 所以第二档在当前网络下不会有任何效果，留作换 AP 后的实验开关。
 */
static int
mwx_he_mu_wanted(void)
{
	static int on = -1;

	if (on < 0) {
		int n = 0;

		on = PE_parse_boot_argn("smtw_hemu", &n, sizeof(n)) ? !!n : 0;
	}
	return (on);
}

static void
mwx_he_fill_caps(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_he_cap_elem *he = &ic->ic_he_cap_elem;
	struct ieee80211_he_mcs_nss_supp *mcs = &ic->ic_he_mcs_nss_supp;
	bool he160 = sc->sc_hwtype == MWX_HW_MT7922 && smtw_tune.bw >= 160;
	bool hemu = mwx_he_mu_wanted();
	/* Two streams, MCS 0-11 each; streams 3-8 not supported (0xfffa). */
	uint16_t map = htole16(0xfffa);

	memset(he, 0, sizeof(*he));
	he->mac_cap_info[0] = IEEE80211_HE_MAC_CAP0_HTC_HE;
	he->mac_cap_info[1] = IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_16US;
	/*
	 * A-MSDU in A-MPDU（HE MAC Capabilities 第 5 个字节的 bit6）。
	 * net80211 没有给这一位起名字，驱动里解析对端能力时也是直接判 0x40。
	 * 只有收包路径真的能反聚合时才声明——否则 AP 会把多个包塞进一个
	 * MPDU，我们解不出来，等于自断。
	 */
	if (mwx_amsdu_wanted())
		he->mac_cap_info[4] |= 0x40;
	/*
	 * 0.4.62：OMI 控制 + 最大 A-MPDU 长度指数扩展。
	 * 该字段是 2 位"扩展值"（0=不扩展，3=+3），0x18 即 +3，与 Linux
	 * mt7921 的 MAX_AMPDU_LEN_EXP_EXT_3 一致。本地头文件把 0x18 误标成
	 * RESERVED，所以这里直接用数值并注释说明。
	 */
	he->mac_cap_info[3] |= IEEE80211_HE_MAC_CAP3_OMI_CONTROL | 0x18;
	/*
	 * 0.4.63：RU mapping 与 UL MU 已改为无条件宣告（见 phy[0]/phy[2]）。
	 * 剩下这两位仍然只在 smtw_hemu=1 时宣告 —— 它们是"主动参与上行调度"的
	 * 语义：BSR 要真的报缓冲状态、OM 控制要真的能关掉 UL MU 数据接收。
	 * Linux mt7921 也不设这两位，所以默认保持关闭。
	 */
	if (hemu) {
		he->mac_cap_info[2] |= IEEE80211_HE_MAC_CAP2_BSR;
		he->mac_cap_info[5] |=
		    IEEE80211_HE_MAC_CAP5_OM_CTRL_UL_MU_DATA_DIS_RX;
	}

	he->phy_cap_info[0] =
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G |
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G |
	    /*
	     * 0.4.63：RU mapping（OFDMA 资源单元）改为无条件宣告。
	     * 0.4.62 曾把它和 UL MU 一起藏在 smtw_hemu 后面，理由是"我们没实现
	     * Trigger 帧上行"。但 Linux mt7921 与 YYavicWiFi 都无条件宣告，后者
	     * 在 160MHz / 913 Mbps 的实测下也没出问题 —— 说明这一位只是告诉 AP
	     * "我认得 RU 分配"，不会因为我们不主动发 TB PPDU 而失效。
	     */
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_2G |
	    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_5G;
	he->phy_cap_info[1] = IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD |
	    IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A |
	    IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US;
	/* STBC + NDP 4xLTF + UL MU（0.4.63 起 UL MU 不再门禁） */
	he->phy_cap_info[2] = IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US |
	    IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ |
	    IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ |
	    IEEE80211_HE_PHY_CAP2_UL_MU_FULL_MU_MIMO |
	    IEEE80211_HE_PHY_CAP2_UL_MU_PARTIAL_MU_MIMO;
	/* DCM 最高 QPSK（长距离/低 SNR 下的鲁棒模式） */
	he->phy_cap_info[3] = IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_QPSK |
	    IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_QPSK;
	/* SU 波束成形接收端：80MHz 内与 80MHz 以上都报 4 条 STS */
	he->phy_cap_info[4] = IEEE80211_HE_PHY_CAP4_SU_BEAMFORMEE |
	    IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_UNDER_80MHZ_4 |
	    IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_ABOVE_80MHZ_4;
	/* Ng=16 的 SU/MU 反馈 + 2 条探测维度（对应 2 流） */
	he->phy_cap_info[5] = IEEE80211_HE_PHY_CAP5_NG16_SU_FEEDBACK |
	    IEEE80211_HE_PHY_CAP5_NG16_MU_FEEDBACK |
	    IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_2;
	/* 码本 4/2 (SU) + 7/5 (MU) + 触发式 CQI + 部分带宽扩展范围 */
	he->phy_cap_info[6] = IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_42_SU |
	    IEEE80211_HE_PHY_CAP6_CODEBOOK_SIZE_75_MU |
	    IEEE80211_HE_PHY_CAP6_TRIG_CQI_FB |
	    IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE;
	/* 0.4.63：功率提升系数（AR）+ SU/MU PPDU 的 4xLTF + 0.8us GI */
	he->phy_cap_info[7] = IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_AR |
	    IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI;
	/* 0.4.63：2G 的 40MHz HE PPDU + DCM 最大 RU 484 */
	he->phy_cap_info[8] =
	    IEEE80211_HE_PHY_CAP8_20MHZ_IN_40MHZ_HE_PPDU_IN_2G |
	    IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_484;
	/*
	 * 0.4.63：phy[9] 从"只有 padding"补到 Linux mt7921 全量 ——
	 * 长于 16us 的 SIGB、非触发式 CQI、242 音调以下 RU 的 1024QAM 收发、
	 * 以及用 MU PPDU 的 comp/non-comp SIGB 承载全带宽 SU。
	 * 16us 名义包填充（该字段在 bit6-7，头文件给的是已移位的值）。
	 */
	he->phy_cap_info[9] =
	    IEEE80211_HE_PHY_CAP9_LONGER_THAN_16_SIGB_OFDM_SYM |
	    IEEE80211_HE_PHY_CAP9_NON_TRIGGERED_CQI_FEEDBACK |
	    IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU |
	    IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU |
	    IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_COMP_SIGB |
	    IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_NON_COMP_SIGB |
	    IEEE80211_HE_PHY_CAP9_NOMIMAL_PKT_PADDING_16US;
	if (he160) {
		he->phy_cap_info[0] |=
		    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G;
		he->phy_cap_info[8] |=
		    IEEE80211_HE_PHY_CAP8_20MHZ_IN_160MHZ_HE_PPDU |
		    IEEE80211_HE_PHY_CAP8_80MHZ_IN_160MHZ_HE_PPDU;
	}

	mcs->rx_mcs_80 = map;
	mcs->tx_mcs_80 = map;
	mcs->rx_mcs_160 = he160 ? map : htole16(0xffff);
	mcs->tx_mcs_160 = he160 ? map : htole16(0xffff);
	mcs->rx_mcs_80p80 = htole16(0xffff);
	mcs->tx_mcs_80p80 = htole16(0xffff);
	/* No PPE thresholds: phy_cap_info[6] PPE bit stays clear. */
	memset(ic->ic_ppe_thres, 0, sizeof(ic->ic_ppe_thres));
}


static inline int	mwx_dma_free_slots(struct mwx_queue *);

/* MT7922 experiment: retain BA, but bound firmware-owned packets separately
 * from DMA-ring occupancy. DMA completion does not release the TXWI token.
 * This count includes management frames, which bypass the data budget. */
static unsigned smtw_tx_pending_limit = 256;

static int
mwx_tx_has_room(struct mwx_softc *sc)
{
	return !LIST_EMPTY(&sc->sc_txwi.mt_freelist) &&
	    mwx_dma_free_slots(&sc->sc_txq) >= 1;
}

/* Keep 16 data-ring slots and TXWI tokens for authentication, BA and
 * other management traffic. A data stall must not starve a new join. */
static int
mwx_tx_has_data_room(struct mwx_softc *sc)
{
    struct mwx_txwi *mt;
    unsigned free_tokens = 0;
    if (sc->sc_hwtype == MWX_HW_MT7922 &&
        sc->sc_txwi.mt_inflight >= smtw_tx_pending_limit)
        return 0;
    if (mwx_dma_free_slots(&sc->sc_txq) <= 16)
        return 0;
    LIST_FOREACH(mt, &sc->sc_txwi.mt_freelist, mt_entry)
        if (++free_tokens > 16)
            return 1;
    return 0;
}

static void
mwx_tx_kick(struct mwx_softc *sc)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;

	if (!ifq_is_oactive(&ifp->if_snd) || !mwx_tx_has_room(sc) ||
        (mq_empty(&sc->sc_ic.ic_mgtq) && !mwx_tx_has_data_room(sc)))
		return;
	ifq_clr_oactive(&ifp->if_snd);
	smtw_tx_resume++;
	mwx_start(ifp);
	/* outputStart() returned NoResources; let IOKit pull again. */
	if (ifp->iface != NULL && !ifq_is_oactive(&ifp->if_snd))
		ifp->iface->signalOutputThread();
}

static void	mwx_publish_chw_diag(struct mwx_softc *, int);

void
mwx_watchdog(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	static uint32_t wd_ticks, wd_lines;

	/*
	 * The SP8/SP9 forensics used to be published only when newstate()
	 * entered RUN, i.e. right after joining, when the RX ring has not
	 * seen a single frame yet. Every RX counter therefore read 0 and
	 * the numbers said nothing about real traffic. Refresh them while
	 * the link is up; sw_rv = -1 keeps the last channel-switch result.
	 */
	static uint32_t wd_pub;

	if (sc != NULL && !sc->sc_suspended && !sc->sc_resetting &&
	    (++wd_pub % 2) == 0)
		mwx_publish_chw_diag(sc, -1);

	/*
	 * Diagnostic: every 2 s, while associated, dump DMA ring and power
	 * state so a stalled RX data ring (no RX, no TX-free after link up)
	 * can be told apart from lost interrupts or the chip going to sleep.
	 */
	static uint32_t wd_last_intr, wd_rescues;

	/*
	 * 0.4.59：TXWI token 泄漏自愈。
	 * freelist 空但没有任何 token 处于忙碌 = 状态机丢了引用（0.4.58 开
	 * TX 聚合后上行崩塌即此症）。重建空闲链表，真正在途的 token 不动。
	 */
	if (sc != NULL && !sc->sc_suspended && !sc->sc_resetting &&
	    sc->sc_ic.ic_state == IEEE80211_S_RUN &&
	    sc->sc_txwi.mt_data != NULL &&
	    LIST_EMPTY(&sc->sc_txwi.mt_freelist)) {
		unsigned i, busy = 0;

		for (i = 0; i < sc->sc_txwi.mt_count; i++)
			busy += !!sc->sc_txwi.mt_data[i].mt_busy;
		if (busy == 0) {
			unsigned back = mwx_txwi_rebuild(sc);

			++sc->sc_tx_token_rebuilds;
			MWX_DEV_LOG(sc, "[SP23] txwi leak: freelist empty "
			    "busy=0, rebuilt=%u (total=%u)\n", back,
			    sc->sc_tx_token_rebuilds);
			mwx_tx_kick(sc);
		}
	}

	/*
	 * A wedged firmware stops answering scan requests: the interface
	 * sits in SCAN, sc_scan_done_count never moves and nothing else in
	 * the driver notices. A real scan finishes within a few seconds
	 * (41 channels x 120ms), so ten ticks without a single completion
	 * means the firmware is gone. mwx_reset() then runs mwx_init(),
	 * which times out on MAC enable and falls into the forced reload.
	 */
	if (sc != NULL && !sc->sc_suspended && !sc->sc_resetting &&
	    (sc->sc_flags & MWX_FLAG_SCANNING)) {
		static uint32_t scan_stuck, scan_last_done;

		if (sc->sc_scan_done_count == scan_last_done) {
			if (++scan_stuck >= 10) {
				MWX_DEV_LOG(sc, "wd scan stuck %u ticks "
				    "(done=%u seq=%u), resetting\n", scan_stuck,
				    sc->sc_scan_done_count, sc->sc_scan_seq_num);
				scan_stuck = 0;
				mwx_reset(sc);
			}
		} else {
			scan_last_done = sc->sc_scan_done_count;
			scan_stuck = 0;
		}
	}

	/*
	 * Silent-death detector: the firmware can die during pure data
	 * traffic, when no scan is in flight and no TX is pending, so
	 * neither the scan watchdog nor the TX timeout has anything to
	 * observe. While the radio is up past S_INIT a living firmware
	 * produces interrupts (beacons, RX, TX completions) at least a
	 * few times per second; 15 consecutive ticks with no interrupt
	 * AND no RX data completion means it is gone. mwx_reset() now
	 * always does the WFSYS reset + firmware re-download, so this
	 * recovers without a power cycle.
	 */
	if (sc != NULL && !sc->sc_suspended && !sc->sc_resetting &&
	    (ifp->if_flags & IFF_UP) &&
	    sc->sc_ic.ic_state >= IEEE80211_S_SCAN) {
		static uint32_t sd_intr_last, sd_rx_last, sd_stuck;

		if (sc->sc_intr_count != sd_intr_last ||
		    sc->sc_rxdata_done_count != sd_rx_last) {
			sd_intr_last = sc->sc_intr_count;
			sd_rx_last = sc->sc_rxdata_done_count;
			sd_stuck = 0;
		} else if (++sd_stuck >= 15) {
			MWX_DEV_LOG(sc, "wd silent death: state=%d intr=%u "
			    "rx=%u stuck=%u, resetting\n", sc->sc_ic.ic_state,
			    sc->sc_intr_count, sc->sc_rxdata_done_count,
			    sd_stuck);
			sd_stuck = 0;
			mwx_reset(sc);
		}
	}

	/*
	 * Lost-MSI rescue: status pending, interrupts enabled, but the
	 * handler has not run since the last tick.
	 */
	if (sc != NULL && sc->sc_ih != NULL && !sc->sc_resetting &&
	    (ifp->if_flags & IFF_RUNNING)) {
		uint32_t raw = mwx_read(sc, MT_WFDMA0_HOST_INT_STA);
		uint32_t sta = raw & sc->sc_intr_mask;

		if (raw != 0xffffffff && sta != 0 &&
		    sc->sc_intr_count == wd_last_intr) {
			if (wd_rescues < 64)
				MWX_DEV_LOG(sc, "wd intr rescue sta=0x%08x "
				    "intr=%u\n", sta, sc->sc_intr_count);
			wd_rescues++;
			mwx_intr_rescue(sc);
		}
		wd_last_intr = sc->sc_intr_count;
	}

	if (sc != NULL && sc->sc_ic.ic_state >= IEEE80211_S_AUTH &&
	    (++wd_ticks % 2) == 0 && wd_lines < 90) {
		struct mwx_queue *rq = &sc->sc_rxq, *tq = &sc->sc_txq;
		struct mwx_queue *mq = &sc->sc_txmcuq, *mr = &sc->sc_rxmcuq;

		MWX_DEV_LOG(sc, "wd fw glo=0x%08x mcucmd=0x%08x misc=0x%08x "
		    "txmcu cpu=%u dma=%u rxmcu cpu=%u dma=%u\n",
		    mwx_read(sc, MT_WFDMA0_GLO_CFG), mwx_read(sc, MT_MCU_CMD),
		    mwx_read(sc, MT_CONN_ON_MISC),
		    mwx_read(sc, mq->mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, mq->mq_regbase + MT_DMA_DMA_IDX),
		    mwx_read(sc, mr->mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, mr->mq_regbase + MT_DMA_DMA_IDX));
		MWX_DEV_LOG(sc, "wd st=%d intr=%u rxdata=%u ena=0x%08x sta=0x%08x "
		    "lpctl=0x%08x rx cpu=%u dma=%u prod=%u cons=%u "
		    "tx cpu=%u dma=%u prod=%u cons=%u\n",
		    sc->sc_ic.ic_state, sc->sc_intr_count,
		    sc->sc_rxdata_done_count,
		    mwx_read(sc, MT_WFDMA0_HOST_INT_ENA),
		    mwx_read(sc, MT_WFDMA0_HOST_INT_STA),
		    mwx_read(sc, MT_CONN_ON_LPCTL),
		    mwx_read(sc, rq->mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, rq->mq_regbase + MT_DMA_DMA_IDX),
		    rq->mq_prod, rq->mq_cons,
		    mwx_read(sc, tq->mq_regbase + MT_DMA_CPU_IDX),
		    mwx_read(sc, tq->mq_regbase + MT_DMA_DMA_IDX),
		    tq->mq_prod, tq->mq_cons);
        MWX_DEV_LOG(sc, "[SP5] join watchdog state=%d mgt_timer=%d assoc_status=%u "
            "rx_delivered=%u rx_fill_fail=%u wrong_bss=%u discard=%u short=%u auth_fail=%u\n",
            sc->sc_ic.ic_state, sc->sc_ic.ic_mgt_timer, sc->sc_ic.ic_assoc_status,
            sc->sc_rx_delivered, sc->sc_rx_fill_fail,
            sc->sc_ic.ic_stats.is_rx_wrongbss, sc->sc_ic.ic_stats.is_rx_mgtdiscard,
            sc->sc_ic.ic_stats.is_rx_tooshort, sc->sc_ic.ic_stats.is_rx_auth_fail);
		wd_lines++;
	}
	ifp->if_timer = 0;
	ieee80211_watchdog(ifp);
	if (sc != NULL && sc->sc_ic.ic_state == IEEE80211_S_RUN &&
	    (wd_ticks % 2) == 0) {
		uint32_t total = 0;
		int k;

		for (k = 0; k < 16; k++)
			total += smtw_rxrate_mode[k];
		if (total > 0) {
			MWX_DEV_LOG(sc, "rxrate n=%u cck=%u ofdm=%u/max%u "
			    "ht=%u/max%u vht=%u/max%u he=%u bw20=%u bw40=%u "
			    "bw80=%u sgi=%u nsts0=%u nsts1=%u nsts2=%u\n", total,
			    smtw_rxrate_mode[0],
			    smtw_rxrate_mode[1], smtw_rxrate_maxidx[1],
			    smtw_rxrate_mode[2] + smtw_rxrate_mode[3],
			    MAX(smtw_rxrate_maxidx[2], smtw_rxrate_maxidx[3]),
			    smtw_rxrate_mode[4], smtw_rxrate_maxidx[4],
			    smtw_rxrate_mode[8] + smtw_rxrate_mode[9] +
			    smtw_rxrate_mode[10] + smtw_rxrate_mode[11],
			    smtw_rxrate_bw[0], smtw_rxrate_bw[1],
			    smtw_rxrate_bw[2], smtw_rxrate_sgi,
			    smtw_rx_nsts[0], smtw_rx_nsts[1], smtw_rx_nsts[2]);
			memset(smtw_rxrate_mode, 0, sizeof(smtw_rxrate_mode));
			memset(smtw_rxrate_maxidx, 0,
			    sizeof(smtw_rxrate_maxidx));
			memset(smtw_rxrate_bw, 0, sizeof(smtw_rxrate_bw));
			memset(smtw_rx_nsts, 0, sizeof(smtw_rx_nsts));
			smtw_rxrate_sgi = 0;
			/* OFDM codes 0x8..0xf listed by speed: 6 9 12 18 24 36 48 54. */
			MWX_DEV_LOG(sc, "rxhist ofdm %u %u %u %u %u %u %u %u | "
			    "ht mcs0-7 %u %u %u %u %u %u %u %u mcs8-15 %u %u %u "
			    "%u %u %u %u %u | vht mcs0-9 %u %u %u %u %u %u %u %u "
			    "%u %u\n",
			    smtw_rx_ofdm[3], smtw_rx_ofdm[7], smtw_rx_ofdm[2],
			    smtw_rx_ofdm[6], smtw_rx_ofdm[1], smtw_rx_ofdm[5],
			    smtw_rx_ofdm[0], smtw_rx_ofdm[4],
			    smtw_rx_htmcs[0], smtw_rx_htmcs[1], smtw_rx_htmcs[2],
			    smtw_rx_htmcs[3], smtw_rx_htmcs[4], smtw_rx_htmcs[5],
			    smtw_rx_htmcs[6], smtw_rx_htmcs[7], smtw_rx_htmcs[8],
			    smtw_rx_htmcs[9], smtw_rx_htmcs[10], smtw_rx_htmcs[11],
			    smtw_rx_htmcs[12], smtw_rx_htmcs[13], smtw_rx_htmcs[14],
			    smtw_rx_htmcs[15], smtw_rx_vhtmcs[0], smtw_rx_vhtmcs[1],
			    smtw_rx_vhtmcs[2], smtw_rx_vhtmcs[3], smtw_rx_vhtmcs[4],
			    smtw_rx_vhtmcs[5], smtw_rx_vhtmcs[6], smtw_rx_vhtmcs[7],
			    smtw_rx_vhtmcs[8], smtw_rx_vhtmcs[9]);
			memset(smtw_rx_vhtmcs, 0, sizeof(smtw_rx_vhtmcs));
			memset(smtw_rx_ofdm, 0, sizeof(smtw_rx_ofdm));
			memset(smtw_rx_htmcs, 0, sizeof(smtw_rx_htmcs));
		}
	}
	if (sc != NULL && sc->sc_ic.ic_state == IEEE80211_S_RUN &&
	    (wd_ticks % 2) == 0) {
		static uint32_t last_stall, last_resume, last_drop, last_rxfail,
		    last_addba;

		if (smtw_txs_n > 0) {
			MWX_DEV_LOG(sc, "txs n=%u cck=%u ofdm=%u ht=%u vht=%u "
			    "vht mcs0-9 %u %u %u %u %u %u %u %u %u %u | ht mcs "
			    "0-7 %u %u %u %u %u %u %u %u 8-15 %u %u %u %u %u %u "
			    "%u %u | nss1=%u nss2=%u bw20=%u bw40=%u bw80=%u "
			    "ampdu=%u ackerr=%u fixed=%u\n", smtw_txs_n,
			    smtw_txs_mode[0], smtw_txs_mode[1],
			    smtw_txs_mode[2] + smtw_txs_mode[3], smtw_txs_mode[4],
			    smtw_txs_vhtmcs[0], smtw_txs_vhtmcs[1],
			    smtw_txs_vhtmcs[2], smtw_txs_vhtmcs[3],
			    smtw_txs_vhtmcs[4], smtw_txs_vhtmcs[5],
			    smtw_txs_vhtmcs[6], smtw_txs_vhtmcs[7],
			    smtw_txs_vhtmcs[8], smtw_txs_vhtmcs[9],
			    smtw_txs_htmcs[0], smtw_txs_htmcs[1], smtw_txs_htmcs[2],
			    smtw_txs_htmcs[3], smtw_txs_htmcs[4], smtw_txs_htmcs[5],
			    smtw_txs_htmcs[6], smtw_txs_htmcs[7], smtw_txs_htmcs[8],
			    smtw_txs_htmcs[9], smtw_txs_htmcs[10],
			    smtw_txs_htmcs[11], smtw_txs_htmcs[12],
			    smtw_txs_htmcs[13], smtw_txs_htmcs[14],
			    smtw_txs_htmcs[15], smtw_txs_nss[0], smtw_txs_nss[1],
			    smtw_txs_bw[0], smtw_txs_bw[1], smtw_txs_bw[2],
			    smtw_txs_ampdu, smtw_txs_ackerr, smtw_txs_fixed);
			smtw_txs_n = smtw_txs_ampdu = smtw_txs_ackerr = 0;
			smtw_txs_fixed = 0;
			memset(smtw_txs_mode, 0, sizeof(smtw_txs_mode));
			memset(smtw_txs_vhtmcs, 0, sizeof(smtw_txs_vhtmcs));
			memset(smtw_txs_htmcs, 0, sizeof(smtw_txs_htmcs));
			memset(smtw_txs_nss, 0, sizeof(smtw_txs_nss));
			memset(smtw_txs_bw, 0, sizeof(smtw_txs_bw));
		}

		if (smtw_tx_stall != last_stall ||
		    smtw_tx_resume != last_resume ||
		    smtw_tx_drop != last_drop ||
		    sc->sc_rx_fill_fail != last_rxfail ||
		    smtw_addba_req != last_addba) {
			MWX_DEV_LOG(sc, "txflow stall=%u resume=%u drop=%u "
			    "snd=%u oactive=%u ring_free=%d rxfail=%u "
			    "addba req=%u ok=%u fail=%u txba req=%u ok=%u fail=%u "
			    "tune ht=%d ba=%d txba=%d\n",
			    smtw_tx_stall, smtw_tx_resume, smtw_tx_drop,
			    ifq_len(&ifp->if_snd),
			    ifq_is_oactive(&ifp->if_snd),
			    mwx_dma_free_slots(&sc->sc_txq),
			    sc->sc_rx_fill_fail, smtw_addba_req,
			    smtw_addba_ok, smtw_addba_fail, smtw_txba_req,
			    smtw_txba_ok, smtw_txba_fail, smtw_tune.ht,
			    smtw_tune.ba, smtw_tune.txba);
			last_stall = smtw_tx_stall;
			last_resume = smtw_tx_resume;
			last_drop = smtw_tx_drop;
			last_rxfail = sc->sc_rx_fill_fail;
			last_addba = smtw_addba_req;
		}
	}
}

void
mwx_start(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni;
	struct ether_header *eh;
	struct mbuf *m;

	smtw_tx_entry++;

	if (!(ifp->if_flags & IFF_RUNNING) || sc->sc_fw_stop_pending) {
		smtw_tx_notrun++;
		return;
	}

	for (;;) {
		if (!mwx_tx_has_room(sc)) {
			ifq_set_oactive(&ifp->if_snd);
			smtw_tx_stall++;
			break;
		}

		/* need to send management frames even if we're not RUNning */
		m = mq_dequeue(&ic->ic_mgtq);
		if (m) {
			ni = (struct ieee80211_node *)mbuf_pkthdr_rcvif(m);
			goto sendit;
		}

		if (ic->ic_state != IEEE80211_S_RUN ||
		    (ic->ic_xflags & IEEE80211_F_TX_MGMT_ONLY)) {
			smtw_tx_statebrk++;
			break;
		}

        if (!mwx_tx_has_data_room(sc)) {
            ifq_set_oactive(&ifp->if_snd);
            smtw_tx_stall++;
            break;
        }
        ifq_clr_oactive(&ifp->if_snd);
		m = ifq_dequeue(&ifp->if_snd);
		if (!m)
			break;
		if (mbuf_len(m) < sizeof (*eh) &&
		    (m = m_pullup(m, sizeof (*eh))) == NULL) {
			ifp->if_oerrors++;
			continue;
		}
#if NBPFILTER > 0
		if (ifp->if_bpf != NULL)
			bpf_mtap(ifp->if_bpf, m, BPF_DIRECTION_OUT);
#endif
		if ((m = ieee80211_encap(ifp, m, &ni)) == NULL) {
			ifp->if_oerrors++;
			continue;
		}

 sendit:
#if NBPFILTER > 0
		if (ic->ic_rawbpf != NULL)
			bpf_mtap(ic->ic_rawbpf, m, BPF_DIRECTION_OUT);
#endif
		int rv = mwx_tx(sc, m, ni);
		/* mwx_tx copies node metadata into the descriptor; completion uses
		 * the packet/token only, so release the enqueue reference here. */
		ieee80211_release_node(ic, ni);
		if (rv != 0) {
			ifp->if_oerrors++;
			smtw_tx_drop++;
			continue;
		}
		smtw_tx_subok++;

		if (ifp->if_flags & IFF_UP)
			ifp->if_timer = 1;
	}
}

int
mwx_ioctl(struct ifnet *ifp, u_long cmd, caddr_t data)
{
	int s, err = 0;

	s = splnet();
	switch (cmd) {
	case SIOCSIFADDR:
		ifp->if_flags |= IFF_UP;
		/* FALLTHROUGH */
	case SIOCSIFFLAGS:
		if (ifp->if_flags & IFF_UP) {
			if (!(ifp->if_flags & IFF_RUNNING)) {
				mwx_stop(ifp);
				err = mwx_init(ifp);
			}
		} else {
			if (ifp->if_flags & IFF_RUNNING)
				mwx_stop(ifp);
		}
		break;
	default:
		err = ieee80211_ioctl(ifp, cmd, data);
		break;
	}

	if (err == ENETRESET) {
		err = 0;
		if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) ==
		    (IFF_UP | IFF_RUNNING)) {
			mwx_stop(ifp);
			err = mwx_init(ifp);
		}
	}
	splx(s);
	return err;
}

int
mwx_media_change(struct ifnet *ifp)
{
	struct mwx_softc *sc = (struct mwx_softc *)ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	int err;

	err = ieee80211_media_change(ifp);
	if (err != ENETRESET)
		return err;

	/* TODO lot more handling here */
	if (ic->ic_fixed_mcs != -1) {
		;
	} else if (ic->ic_fixed_rate != -1) {
		;
	}
	if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) ==
	    (IFF_UP | IFF_RUNNING)) {
		/* XXX could be a bit harsh */
		mwx_stop(ifp);
		err = mwx_init(ifp);
	}
	return err;
}

/*
 * net80211 specific functions.
 */

struct ieee80211_node *
mwx_node_alloc(struct ieee80211com *ic)
{
	/* XXX this is just wrong */
	static uint32_t wcid = 0;
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn;

	mn = (struct mwx_node *)malloc(sizeof(struct mwx_node), M_DEVBUF, M_NOWAIT | M_ZERO);
	if (mn == NULL)
		return NULL;
	mn->wcid = 1 + wcid++ % (MWX_WTBL_STA - 1);

	/* init WCID table entry */
	mwx_mac_wtbl_update(sc, mn->wcid);

	return &mn->ni;
}

/*
 * RX Block Ack (A-MPDU receive). net80211 keeps the reorder buffer; the
 * firmware has to know the agreement (STA_REC_BA, recipient) to answer
 * with BlockAcks, as mt7921_mcu_uni_rx_ba() does in Linux. The MCU
 * command waits for a response, so it runs in mwx_ba_task(), which then
 * accepts or refuses the agreement (EBUSY here). With the "ba" tunable
 * off, requests are refused and the AP falls back to single MPDUs; on
 * the tested AP that meant 6 Mbit/s OFDM for all data frames.
 */
/* MT7922 is connac2. Match mt76_connac_mcu_wtbl_ba_tlv():
 * RX must identify the peer/TID and reset its scoreboard; originator
 * SN/ba_en fields are not recipient fields. Keep TLV tag/length intact. */
static void
mwx_fill_wtbl_ba(struct wtbl_ba *ba, const struct ieee80211_node *ni,
    uint8_t tid, int enable, int tx, uint16_t ssn, uint16_t winsize)
{
    memset((uint8_t *)ba + 4, 0, sizeof(*ba) - 4);
    ba->tid = tid;
    ba->ba_type = tx ? MT_BA_TYPE_ORIGINATOR : MT_BA_TYPE_RECIPIENT;
    ba->ba_winsize = enable ? htole16(winsize) : 0;
    if (tx) {
        ba->sn = enable ? htole16(ssn) : 0;
        ba->ba_en = enable;
    } else {
        memcpy(ba->peer_addr, ni->ni_macaddr, sizeof(ba->peer_addr));
        ba->rst_ba_tid = tid;
        ba->rst_ba_sel = 0; /* RST_BA_MAC_TID_MATCH */
        ba->rst_ba_sb = 1;
    }
}

int
mt7921_mcu_sta_ba(struct mwx_softc *sc, struct ieee80211_node *ni,
    uint8_t tid, int enable, int tx)
{
	struct mwx_node *mw = (struct mwx_node *)ni;
	struct mwx_vif *mvif = &sc->sc_vif;
	uint16_t ssn, winsize;
	struct sta_rec_ba *rba;
	struct mbuf *m;
	uint16_t tlvnum = 0;
	uint32_t status = 0;
	int seq, rv;

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;
	rba = (struct sta_rec_ba *)mwx_append_tlv(m, &tlvnum, STA_REC_BA,
	    sizeof(*rba));
	if (tx) {
		ssn = ni->ni_tx_ba[tid].ba_winstart;
		winsize = ni->ni_tx_ba[tid].ba_winsize;
	} else {
		ssn = ni->ni_rx_ba[tid].ba_winstart;
		winsize = ni->ni_rx_ba[tid].ba_winsize;
	}

	/*
	 * Linux (mt76_connac_mcu_sta_ba) sets the agreement in the hardware
	 * WTBL (WTBL_BA) for BOTH directions, then sends STA_REC_BA.
	 * Without the WTBL entry the hardware never aggregated (TXS: no
	 * A-MPDU). The RX direction used to rely on STA_REC_BA alone; mt76
	 * writes both, and doing the same keeps the reorder window in the
	 * hardware at 80 MHz VHT bursts.
	 */
	{
		struct sta_rec_wtbl *wtbl;
		struct wtbl_ba *wba;
		uint16_t wnum = 0, wtlv = 0;
		struct mbuf *wm;

		wm = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
		if (wm == NULL) {
			m_freem(m);
			return ENOBUFS;
		}
		wtbl = (struct sta_rec_wtbl *)mwx_append_tlv(wm, &wtlv,
		    STA_REC_WTBL, sizeof(*wtbl));
		wtbl->wlan_idx_lo = mw->wcid & 0xff;
		wtbl->wlan_idx_hi = mw->wcid >> 8;
		wtbl->operation = WTBL_SET;
		wba = (struct wtbl_ba *)mwx_append_tlv(wm, &wnum, WTBL_BA,
		    sizeof(*wba));
		mwx_fill_wtbl_ba(wba, ni, tid, enable, tx, ssn, winsize);
		wtbl->tlv_num = htole16(wnum);
		wtbl->len = htole16(le16toh(wtbl->len) + sizeof(*wba));
		wm = mwx_fill_sta_req_hdr(wm, mvif, mvif->omac_idx, mw->wcid,
		    wtlv);
		if (wm == NULL) {
			m_freem(m);
			return ENOBUFS;
		}
		rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, wm, &seq);
		if (rv == 0)
			rv = mwx_mcu_wait_resp_int(sc,
			    MCU_UNI_CMD_STA_REC_UPDATE, seq, &status);
		MWX_DEV_LOG(sc, "%s ba wtbl tid=%u enable=%d ssn=%u win=%u "
		    "transport=%d firmware=%u\n", tx ? "tx" : "rx", tid,
		    enable, ssn, winsize, rv, status);
		if (rv == 0 && status != 0)
			rv = EIO;
		if (rv) {
			m_freem(m);
			return rv;
		}
		status = 0;
	}
	rba->tid = tid;
	rba->ba_type = tx ? MT_BA_TYPE_ORIGINATOR : MT_BA_TYPE_RECIPIENT;
    rba->amsdu = enable && mwx_amsdu_wanted() &&
        ((tx ? ni->ni_tx_ba[tid].ba_params : ni->ni_rx_ba[tid].ba_params) &
        IEEE80211_ADDBA_AMSDU) ? 1 : 0;
	rba->ba_en = enable << tid;
	rba->ssn = htole16(ssn);
	rba->winsize = htole16(winsize);

	if (enable && tid < 8) {
		if (tx)
			smtw_ba_tx_win[tid] = winsize > 255 ? 255 : (uint8_t)winsize;
		else
			smtw_ba_rx_win[tid] = winsize > 255 ? 255 : (uint8_t)winsize;
	}

	m = mwx_fill_sta_req_hdr(m, mvif, mvif->omac_idx, mw->wcid, tlvnum);
	if (m == NULL)
		return ENOBUFS;

	rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, &seq);
	if (rv == 0)
		rv = mwx_mcu_wait_resp_int(sc, MCU_UNI_CMD_STA_REC_UPDATE, seq,
		    &status);
	MWX_DEV_LOG(sc, "%s ba tid=%u enable=%d ssn=%u win=%u transport=%d "
	    "firmware=%u\n", tx ? "tx" : "rx", tid, enable, ssn, winsize, rv,
	    status);
	return rv ? rv : (status ? EIO : 0);
}

void
mwx_ba_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	int s = splnet();
	uint8_t tid;

	for (tid = 0; tid < 8; tid++) {
		uint8_t bit = 1U << tid;

		if (sc->sc_ba_stop & bit) {
			sc->sc_ba_stop &= ~bit;
			if (ic->ic_state == IEEE80211_S_RUN)
				mt7921_mcu_sta_ba(sc, ni, tid, 0, 0);
		}
		if (sc->sc_ba_start & bit) {
			sc->sc_ba_start &= ~bit;
			if (ic->ic_state != IEEE80211_S_RUN)
				continue;
			if (mt7921_mcu_sta_ba(sc, ni, tid, 1, 0) == 0) {
				ieee80211_addba_req_accept(ic, ni, tid);
				smtw_addba_ok++;
			} else {
				ieee80211_addba_req_refuse(ic, ni, tid);
				smtw_addba_fail++;
			}
		}
		/* TX (originator): the AP accepted our ADDBA request. */
		if (sc->sc_txba_stop & bit) {
			sc->sc_txba_stop &= ~bit;
			if (ic->ic_state == IEEE80211_S_RUN)
				mt7921_mcu_sta_ba(sc, ni, tid, 0, 1);
		}
		if (sc->sc_txba_start & bit) {
			sc->sc_txba_start &= ~bit;
			if (ic->ic_state != IEEE80211_S_RUN)
				continue;
			if (mt7921_mcu_sta_ba(sc, ni, tid, 1, 1) == 0) {
				ieee80211_addba_resp_accept(ic, ni, tid);
				smtw_txba_ok++;
			} else {
				ieee80211_addba_resp_refuse(ic, ni, tid,
				    IEEE80211_STATUS_UNSPECIFIED);
				smtw_txba_fail++;
			}
		}
	}
	splx(s);
}

/*
 * TX Block Ack: net80211 sent the ADDBA request and got a positive
 * response; program the firmware as originator (Linux
 * mt7921_mcu_uni_tx_ba()). The hardware then aggregates QoS data for
 * this TID and handles BlockAck/BAR itself.
 */
int
mwx_ampdu_tx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	smtw_txba_req++;
	if (!smtw_tune.txba || ni != ic->ic_bss || tid >= 8)
		return ENOTSUP;
	sc->sc_txba_stop &= ~(1U << tid);
	sc->sc_txba_start |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
	return EBUSY;
}

void
mwx_ampdu_tx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (ni != ic->ic_bss || tid >= 8 || ic->ic_state != IEEE80211_S_RUN)
		return;
	sc->sc_txba_start &= ~(1U << tid);
	sc->sc_txba_stop |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
}

/*
 * Rejoin the current network with the same SSID and key, so changed
 * tunables take effect without asking for the password again. RUN ->
 * SCAN is handled by net80211 like a beacon miss.
 */
void
mwx_reassoc_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	int s = splnet();

	MWX_DEV_LOG(sc, "reassoc requested state=%d\n", ic->ic_state);
	if (ic->ic_state == IEEE80211_S_RUN)
		ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
	splx(s);
}

void
smtw_request_reassoc(struct ieee80211com *ic)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (sc != NULL && sc->sc_nswq != NULL)
		task_add(sc->sc_nswq, &sc->sc_reassoc_task);
}

int
mwx_ampdu_rx_start(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	smtw_addba_req++;
	if (!smtw_tune.ba || ni != ic->ic_bss || tid >= 8) {
		if (smtw_addba_req <= 8)
			MWX_DEV_LOG(sc, "addba request tid=%u refused "
			    "(ba=%d)\n", tid, smtw_tune.ba);
		return ENOTSUP;
	}
	sc->sc_ba_stop &= ~(1U << tid);
	sc->sc_ba_start |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
	return EBUSY;
}

void
mwx_ampdu_rx_stop(struct ieee80211com *ic, struct ieee80211_node *ni,
    uint8_t tid)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	if (ni != ic->ic_bss || tid >= 8 || ic->ic_state != IEEE80211_S_RUN)
		return;
	sc->sc_ba_start &= ~(1U << tid);
	sc->sc_ba_stop |= 1U << tid;
	task_add(sc->sc_nswq, &sc->sc_ba_task);
}

void
mwx_newassoc(struct ieee80211com *ic, struct ieee80211_node *ni, int isnew)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn = (struct mwx_node *)ni;
	uint16_t wcid = 0;

	if (isnew && ni->ni_associd != 0) {
		/* only interested in true associations */
		wcid = IEEE80211_AID(ni->ni_associd);

	}
	printf("%s: new assoc isnew=%d addr=%s WCID=%d\n", DEVNAME(sc),
	    isnew, ether_sprintf(ni->ni_macaddr), mn->wcid);

	/* XXX TODO rate handling here */
}

#ifndef IEEE80211_STA_ONLY
void
mwx_node_leave(struct ieee80211com *ic, struct ieee80211_node *ni)
{
#if 0
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_node *mn = (struct mwx_node *)ni;
	uint16_t wcid = mn->wcid;

	/* TODO clear WCID */
#endif
}
#endif

int
mwx_scan(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	int rv;

	/*
	 * 0.6.11：连 MWX_FLAG_SCANNING 一起取消。
	 *
	 * join 现在会中途踢一轮定向扫描（WCL 的 startWCLJoin），那时上一轮
	 * 41 通道扫描通常还在固件里跑。原来只对 BGSCAN 取消，前台扫描会被
	 * 直接覆盖下发，固件回 rv 失败或把旧扫描的完成事件带进来，都会让
	 * net80211 以为这一轮已经扫完。先明确 cancel 再下发新的一轮。
	 */
	if (sc->sc_flags & (MWX_FLAG_BGSCAN | MWX_FLAG_SCANNING)) {
		rv = mt7921_mcu_hw_scan_cancel(sc);
		if (rv) {
			printf("%s: could not abort previous scan\n",
			    DEVNAME(sc));
			return rv;
		}
		sc->sc_flags &= ~MWX_FLAG_SCANNING;
	}

	rv = mt7921_mcu_hw_scan(sc, 0);
	if (rv) {
		printf("%s: could not initiate scan\n", DEVNAME(sc));
		return rv;
	}

	/*
	 * The current mode might have been fixed during association.
	 * Ensure all channels get scanned.
	 */
	if (IFM_MODE(ic->ic_media.ifm_cur->ifm_media) != IFM_AUTO)
		ieee80211_setmode(ic, IEEE80211_MODE_AUTO);

	sc->sc_flags |= MWX_FLAG_SCANNING;
	if (ifp->if_flags & IFF_DEBUG)
		printf("%s: %s -> %s\n", ifp->if_xname,
		    ieee80211_state_name[ic->ic_state],
		    ieee80211_state_name[IEEE80211_S_SCAN]);
	if ((sc->sc_flags & MWX_FLAG_BGSCAN) == 0) {
		ieee80211_set_link_state(ic, LINK_STATE_DOWN);
		ieee80211_node_cleanup(ic, ic->ic_bss);
	}
	ic->ic_state = IEEE80211_S_SCAN;

	return 0;
}

/*
 * Publish the negotiated channel width in IORegistry (SP8* next to the
 * SP7Scan* properties), so a 160 MHz problem can be told apart from "the
 * AP only offers 80" without kernel logging:
 *
 *   ioreg -n AirportItlwmSkywalkInterface -r -d 1 -w0 | grep SP8
 *
 * SP8Chw       ni_chw (0 20-noht, 1 20, 2 40, 3 80, 4 80+80, 5 160)
 * SP8ApWidth   AP VHT operation chan_width (0 use-HT, 1 80, 2 160, 3 80+80)
 * SP8ApVhtCaps AP VHT capability dword
 * SP8OwnVhtCaps our VHT capability dword sent in the association request
 * SP8StaBw     bandwidth handed to the firmware in sta_rec_state (0-3)
 * SP8FwBw      bandwidth handed to the firmware in chan_info (CMD_CBW_*)
 * SP8FwCenter  centre channel handed to the firmware
 * SP8SwRv      channel switch command result, 0 = ok
 * SP8TuneBw    smtw_tune.bw (160 enables the VHT160 capability)
 */
static uint8_t	mwx_sta_bw(struct ieee80211_node *);

static void
mwx_publish_chw_diag(struct mwx_softc *sc, int sw_rv)
{
	static int last_swrv;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	auto iface = ic->ic_if.iface;

	if (ni == NULL || iface == NULL)
		return;
	uint8_t bw = CMD_CBW_20MHZ, control = 0, center = 0;
	mwx_bss_chandef(sc, ni->ni_chan, &bw, &control, &center);
	iface->setProperty("SP8Chw", (uint64_t)ni->ni_chw, 32);
	/* Width=1 can mean revised-signalling 160; retain both segments. */
	iface->setProperty("SP8ApWidth", (uint64_t)ni->ni_vht_chanwidth, 32);
	iface->setProperty("SP8ApSeg0", (uint64_t)ni->ni_vht_chan1, 32);
	iface->setProperty("SP8ApSeg1", (uint64_t)ni->ni_vht_chan2, 32);
	iface->setProperty("SP8ApVhtCaps", (uint64_t)ni->ni_vhtcaps, 32);
	iface->setProperty("SP8OwnVhtCaps", (uint64_t)ic->ic_vhtcaps, 32);
	iface->setProperty("SP8StaBw", (uint64_t)mwx_sta_bw(ni), 32);
	iface->setProperty("SP8FwBw", (uint64_t)bw, 32);
	iface->setProperty("SP8FwCenter", (uint64_t)center, 32);
	if (sw_rv >= 0)
		last_swrv = sw_rv;
	iface->setProperty("SP8SwRv", (uint64_t)last_swrv, 32);
	iface->setProperty("SP8TuneBw", (uint64_t)smtw_tune.bw, 32);
	/* TX BA diagnostics: callback count is not a request sent on air. */
	iface->setProperty("SP18TxBaCallback", (uint64_t)smtw_txba_req, 32);
	iface->setProperty("SP18TxBaFwOk", (uint64_t)smtw_txba_ok, 32);
	iface->setProperty("SP18TxBaFwFail", (uint64_t)smtw_txba_fail, 32);
	iface->setProperty("SP18TxDrop", (uint64_t)smtw_tx_drop, 32);
	/* 0.6.23：TX 入口画像 —— 帧有没有进到 mwx_start、被谁挡住 */
	iface->setProperty("SP26StartN", smtw_tx_entry, 64);
	iface->setProperty("SP26NotRun", smtw_tx_notrun, 64);
	iface->setProperty("SP26StateBrk", smtw_tx_statebrk, 64);
	iface->setProperty("SP26SubN", smtw_tx_subok, 64);
	iface->setProperty("SP26IfFlags", (uint64_t)ic->ic_if.if_flags, 32);
	iface->setProperty("SP26SndLen", (uint64_t)ifq_len(&ic->ic_if.if_snd), 32);
	iface->setProperty("SP18TxStall", (uint64_t)smtw_tx_stall, 32);
	iface->setProperty("SP18TxResume", (uint64_t)smtw_tx_resume, 32);
	uint32_t txba_states = 0;
	for (unsigned tid = 0; tid < 8; tid++)
		txba_states |= (ni->ni_tx_ba[tid].ba_state & 0xf) << (tid * 4);
	iface->setProperty("SP18TxBaStates", (uint64_t)txba_states, 32);
    iface->setProperty("SP19State", (uint64_t)ic->ic_state, 32);
    iface->setProperty("SP19TxOactive", (uint64_t)!!ifq_is_oactive(&ic->ic_if.if_snd), 8);
    iface->setProperty("SP19TxRingFree", (uint64_t)mwx_dma_free_slots(&sc->sc_txq), 32);
    unsigned tx_busy = 0;
    if (sc->sc_txwi.mt_data)
        for (unsigned i = 0; i < sc->sc_txwi.mt_count; i++)
            tx_busy += !!sc->sc_txwi.mt_data[i].mt_busy;
    iface->setProperty("SP19TxBusy", (uint64_t)tx_busy, 32);
    iface->setProperty("SP23TxTokenRebuild",
        (uint64_t)sc->sc_tx_token_rebuilds, 32);
    /*
     * 0.4.60：TX 侧速率画像。上行 22-32 Mbps 而驱动已把数据全部发出
     * （en0 Obytes/应用字节 ≈ 1.05），说明瓶颈在空口发送速率本身。
     * 这里把固件实际用的 HE MCS / NSS / 带宽分布发布出来，
     * 以及 TX 是否走 A-MPDU、ACK 错误（重传）计数。
     */
    iface->setProperty("SP21TxSamples", (uint64_t)smtw_txs_n, 32);
    iface->setProperty("SP21TxAmpdu", (uint64_t)smtw_txs_ampdu, 32);
    iface->setProperty("SP21TxAckErr", (uint64_t)smtw_txs_ackerr, 32);
    {
        char nm[32];
        uint32_t i, tot = smtw_tx_he_samples;

        for (i = 0; i < nitems(smtw_tx_he_mcs_total); i++) {
            snprintf(nm, sizeof(nm), "SP25TxHeMcs%u", i);
            iface->setProperty(nm,
                tot ? (uint64_t)smtw_tx_he_mcs_total[i] * 100 / tot : 0, 32);
        }
        iface->setProperty("SP25TxHeMcsN", (uint64_t)tot, 32);
        for (i = 0; i < nitems(smtw_tx_he_nss_total); i++) {
            snprintf(nm, sizeof(nm), "SP25TxNss%u", i);
            iface->setProperty(nm,
                tot ? (uint64_t)smtw_tx_he_nss_total[i] * 100 / tot : 0, 32);
        }
        for (i = 0; i < nitems(smtw_tx_he_bw_total); i++) {
            snprintf(nm, sizeof(nm), "SP25TxBw%u", i);
            iface->setProperty(nm,
                tot ? (uint64_t)smtw_tx_he_bw_total[i] * 100 / tot : 0, 32);
        }
        for (i = 0; i < nitems(smtw_txs0_smp); i++) {
            snprintf(nm, sizeof(nm), "SP25TxV0_%u", i);
            iface->setProperty(nm, (uint64_t)smtw_txs0_smp[i], 32);
        }
        iface->setProperty("SP25TxV0N", (uint64_t)smtw_txs0_n, 32);
        /* 非 HE（HT/VHT/OFDM）分布，便于确认是否根本没上 HE */
        for (i = 0; i < nitems(smtw_txs_mode); i++) {
            snprintf(nm, sizeof(nm), "SP21TxMode%u", i);
            iface->setProperty(nm,
                smtw_txs_n ? (uint64_t)smtw_txs_mode[i] * 100 /
                smtw_txs_n : 0, 32);
        }
    }
    iface->setProperty("SP20TxReclaimed", (uint64_t)sc->sc_tx_reset_reclaims, 32);
    iface->setProperty("SP20TxPurges", (uint64_t)sc->sc_tx_reset_purges, 32);
    iface->setProperty("SP20TxTotal", (uint64_t)sc->sc_txwi.mt_count, 32);
    iface->setProperty("SP21SerRecoveries", (uint64_t)sc->sc_ser_events, 32);
    iface->setProperty("SP21SerLastStatus", (uint64_t)sc->sc_ser_last_status, 32);
    iface->setProperty("SP21SerTxBusy", (uint64_t)sc->sc_ser_tx_busy, 32);
    iface->setProperty("SP21SerRingFree", (uint64_t)sc->sc_ser_ring_free, 32);
    iface->setProperty("SP21TxBaFallbacks", (uint64_t)sc->sc_ser_txba_fallbacks, 32);
    iface->setProperty("SP21TxBaEnabled", (uint64_t)!!smtw_tune.txba, 8);
    iface->setProperty("SP21SerInitError", (uint64_t)sc->sc_ser_init_error, 32);
    iface->setProperty("SP22TxPendingLimit", (uint64_t)smtw_tx_pending_limit, 32);
    iface->setProperty("SP22TxInflight", (uint64_t)sc->sc_txwi.mt_inflight, 32);
    iface->setProperty("SP22BudgetReductions", (uint64_t)sc->sc_tx_budget_reductions, 32);
    iface->setProperty("SP24HwAmsduOk", (uint64_t)sc->sc_hw_amsdu_ok, 32);
    iface->setProperty("SP24HwAmsduFail", (uint64_t)sc->sc_hw_amsdu_fail, 32);
    iface->setProperty("SP24TxAmsduEligible", (uint64_t)sc->sc_tx_amsdu_eligible, 32);
    iface->setProperty("SP24RxAmsduRaw", (uint64_t)sc->sc_amsdu_raw, 32);
    iface->setProperty("SP24RxAmsduJoined", (uint64_t)sc->sc_amsdu_reassembled, 32);
    iface->setProperty("SP24RxAmsduRejected", (uint64_t)sc->sc_amsdu_rejected, 32);
    iface->setProperty("SP24AmsduParked", (uint64_t)smtw_amsdu_parked, 8);
    iface->setProperty("SP24AmsduEnabled", (uint64_t)!!mwx_amsdu_wanted(), 8);
    unsigned tx_amsdu_tids = 0, rx_amsdu_tids = 0;
    for (unsigned tid = 0; tid < 8; ++tid) {
        if (ni->ni_tx_ba[tid].ba_state == IEEE80211_BA_AGREED &&
            (ni->ni_tx_ba[tid].ba_params & IEEE80211_ADDBA_AMSDU))
            tx_amsdu_tids |= 1u << tid;
        if (ni->ni_rx_ba[tid].ba_state == IEEE80211_BA_AGREED &&
            (ni->ni_rx_ba[tid].ba_params & IEEE80211_ADDBA_AMSDU))
            rx_amsdu_tids |= 1u << tid;
    }
    iface->setProperty("SP24TxAmsduTids", (uint64_t)tx_amsdu_tids, 8);
    iface->setProperty("SP24RxAmsduTids", (uint64_t)rx_amsdu_tids, 8);
#if defined(__x86_64__)
    iface->setProperty("SP24CachedDescriptors", (uint64_t)1, 8);
#else
    iface->setProperty("SP24CachedDescriptors", (uint64_t)0, 8);
#endif

    iface->setProperty("SP19MgmtQueued", (uint64_t)mq_len(&ic->ic_mgtq), 32);

	for (unsigned mcs = 0; mcs < 12; mcs++) {
		char key[24];
		snprintf(key, sizeof(key), "SP18RxHeMcs%u", mcs);
		iface->setProperty(key, (uint64_t)smtw_rx_he_mcs[mcs], 32);
		snprintf(key, sizeof(key), "SP23TxHeMcs%u", mcs);
		iface->setProperty(key, (uint64_t)smtw_tx_he_mcs_total[mcs], 32);
	}
	iface->setProperty("SP23TxHeSamples", (uint64_t)smtw_tx_he_samples, 32);
	for (unsigned i = 0; i < 4; i++) {
		char key[24];
		snprintf(key, sizeof(key), "SP23TxHeBw%u", 20u << i);
		iface->setProperty(key, (uint64_t)smtw_tx_he_bw_total[i], 32);
		snprintf(key, sizeof(key), "SP23TxHeNss%u", i + 1);
		iface->setProperty(key, (uint64_t)smtw_tx_he_nss_total[i], 32);
	}
	/*
	 * IE forensics. If VhtOpSeen/VhtOp80 stay 0 while VhtOpNone moves,
	 * the APs around us are VHT capable but we never see an operation
	 * IE, which is what pins ni_chw at 20. If they all move together,
	 * the IEs do arrive and the negotiation is what drops the width.
	 */
	iface->setProperty("SP8HtopSeen", (uint64_t)ic->ic_htop_seen, 32);
	iface->setProperty("SP8Htop40", (uint64_t)ic->ic_htop_40, 32);
	iface->setProperty("SP8VhtOpSeen", (uint64_t)ic->ic_vhtop_seen, 32);
	iface->setProperty("SP8VhtOp80", (uint64_t)ic->ic_vhtop_80, 32);
	iface->setProperty("SP8VhtOpNone", (uint64_t)ic->ic_vhtop_none, 32);
	iface->setProperty("SP8VhtOn", (uint64_t)!!(ic->ic_flags & IEEE80211_F_VHTON), 32);
	iface->setProperty("SP8HtCaps", (uint64_t)ic->ic_htcaps, 32);
	/*
	 * RX slot forensics. SP9RxMulti counts frames that needed more than
	 * one descriptor, i.e. a single MPDU longer than one slot; SP9RxFull
	 * counts descriptors filled right up to the slot size. Both zero
	 * means the slot size is not a limiting factor at all.
	 */
	iface->setProperty("SP9RxBuf", (uint64_t)sc->sc_rxq.mq_buf_size, 32);
	iface->setProperty("SP9RxDesc", (uint64_t)sc->sc_rxq.mq_rx_desc, 64);
	iface->setProperty("SP9RxFrames", (uint64_t)sc->sc_rxq.mq_rx_frames, 64);
	iface->setProperty("SP9RxMulti", (uint64_t)sc->sc_rxq.mq_rx_multi, 64);
	iface->setProperty("SP9RxFull", (uint64_t)sc->sc_rxq.mq_rx_full, 64);
	iface->setProperty("SP9RxMax", (uint64_t)sc->sc_rxq.mq_rx_maxlen, 32);
	/*
	 * SP10: air side. SP10Ampdu / SP10NonAmpdu split the received frames
	 * by "came in an A-MPDU" / "came alone"; SP10Ppdu counts air bursts.
	 * Frames per burst is the aggregation depth the AP actually uses.
	 * SP10Fcs is the air error count (retransmissions and interference).
	 */
	iface->setProperty("SP10Ampdu", sc->sc_rx_ampdu, 64);
	iface->setProperty("SP10NonAmpdu", sc->sc_rx_nonampdu, 64);
	iface->setProperty("SP10Ppdu", sc->sc_rx_ppdu, 64);
	iface->setProperty("SP10Bytes", sc->sc_rx_bytes, 64);
	iface->setProperty("SP10Fcs", sc->sc_rx_fcs, 64);
	iface->setProperty("SP10Icv", sc->sc_rx_icv, 64);
	iface->setProperty("SP10AmsduErr", sc->sc_rx_amsdu_err, 64);
	iface->setProperty("SP10PpduAmpdu", sc->sc_rx_ppdu, 64);
	iface->setProperty("SP10Gap0", (uint64_t)sc->sc_rx_gap[0], 64);
	iface->setProperty("SP10Gap1", (uint64_t)sc->sc_rx_gap[1], 64);
	iface->setProperty("SP10Gap2", (uint64_t)sc->sc_rx_gap[2], 64);
	iface->setProperty("SP10Gap3", (uint64_t)sc->sc_rx_gap[3], 64);
	iface->setProperty("SP10Gap4", (uint64_t)sc->sc_rx_gap[4], 64);
	iface->setProperty("SP10GapAvg",
	    (uint64_t)(sc->sc_rx_gap_n ? sc->sc_rx_gap_sum / sc->sc_rx_gap_n : 0), 32);
	/*
	 * SP14: 聚合深度的细分度量。
	 *
	 * SP10Ppdu 用 16us 当 PPDU 边界，而 16us 正好等于一个 1538 字节帧
	 * 在 VHT-MCS9/80MHz/SGI 下的空口时长（4 符号 x 3.6us = 14.4us），
	 * 于是同一个 A-MPDU 里的后续子帧被当成新 PPDU，深度被压到 1.1。
	 * 但深度 1 在同一速率下最高只有 ~119Mbps，实测是 268Mbps，两者
	 * 矛盾 —— 说明真实深度在 2.5~3 之间，SP10 的读数是假象。
	 *
	 * 这里给出更细的间隔分布，让两个簇直接可见：
	 *   12~26us  同一 PPDU 内，上一帧自己的发送时长
	 *   46~80us  两个 PPDU 之间：SIFS + BlockAck + SIFS
	 * 两簇的比例就是平均聚合深度，不必再假设阈值。
	 * （接收速率不用在这里发布：rxrate 日志每 2 秒打印并清零一次。）
	 */
	{
		static const char *gapname[] = {
			"SP14Gap0", "SP14Gap1", "SP14Gap2", "SP14Gap3",
			"SP14Gap4", "SP14Gap5", "SP14Gap6", "SP14Gap7"
		};
		uint64_t gt = 0;
		uint32_t i;

		for (i = 0; i < nitems(sc->sc_rx_gapf); i++)
			gt += sc->sc_rx_gapf[i];
		for (i = 0; i < nitems(sc->sc_rx_gapf); i++)
			iface->setProperty(gapname[i],
			    gt ? (uint64_t)sc->sc_rx_gapf[i] * 100 / gt : 0, 32);
		iface->setProperty("SP14GapN", gt, 64);
	}
	/*
	 * SP25: 接收速率直方图（>1000 字节的数据帧，来自 P-RXV）。
	 * rxrate 的 printf 进不了 OSLog，这里发布成属性才能在失败现场读取。
	 * 判读：HE MCS 索引 0~11（mode 8/9），NSTS 索引 0~3（1 流=idx0）。
	 * 追查 2x 差距用：AP 到底用 HE-MCS11 双流发给我们，还是降了 MCS/流数。
	 */
	{
		char nm[32];
		uint32_t i, tot = 0;

		for (i = 0; i < nitems(smtw_rx_he_mcs); i++)
			tot += smtw_rx_he_mcs[i];
		for (i = 0; i < nitems(smtw_rx_he_mcs); i++) {
			snprintf(nm, sizeof(nm), "SP25RxHeMcs%u", i);
			iface->setProperty(nm,
			    tot ? (uint64_t)smtw_rx_he_mcs[i] * 100 / tot : 0, 32);
		}
		iface->setProperty("SP25RxHeMcsN", tot, 32);
		for (i = 0; i < nitems(smtw_rx_nsts); i++) {
			snprintf(nm, sizeof(nm), "SP25RxNsts%u", i);
			iface->setProperty(nm,
			    tot ? (uint64_t)smtw_rx_nsts[i] * 100 / tot : 0, 32);
		}
		/* 0.4.56：原始 P-RXV0 样本（人工解码 NSTS 字段） */
		for (i = 0; i < nitems(smtw_rxv0_smp); i++) {
			snprintf(nm, sizeof(nm), "SP25RxV0_%u", i);
			iface->setProperty(nm,
			    (uint64_t)smtw_rxv0_smp[i], 32);
		}
		iface->setProperty("SP25RxV0N", (uint64_t)smtw_rxv0_n, 32);
		/* 0.4.57：最近 RSSI，低 16 位补码（读取时按 int16 解释） */
		iface->setProperty("SP32Rssi",
		    (uint64_t)(sc->sc_last_rssi & 0xffff), 32);
		/*
		 * 0.4.61：RX 中断耗时。SP33RxNsPerFrm > 20000（20us）说明
		 * 每帧在中断里花的时间已经能压住 400 Mbps 的帧率。
		 */
		iface->setProperty("SP33RxPass", (uint64_t)smtw_rx_pass_n, 32);
		iface->setProperty("SP33RxFrames",
		    (uint64_t)smtw_rx_pass_frames, 32);
		iface->setProperty("SP33RxPassUs",
		    smtw_rx_pass_n ?
		    smtw_rx_pass_ns / smtw_rx_pass_n / 1000 : 0, 32);
		iface->setProperty("SP33RxNsPerFrm",
		    smtw_rx_pass_frames ?
		    smtw_rx_pass_ns / smtw_rx_pass_frames : 0, 32);
		/* 0.4.61：BA 窗口按 TID 单独发布（原 64 位打包值不好读） */
		{
			char nm[24];
			uint32_t ti;

			for (ti = 0; ti < 8; ti++) {
				snprintf(nm, sizeof(nm), "SP10BaRw%u", ti);
				iface->setProperty(nm,
				    (uint64_t)smtw_ba_rx_win[ti], 8);
				snprintf(nm, sizeof(nm), "SP10BaTw%u", ti);
				iface->setProperty(nm,
				    (uint64_t)smtw_ba_tx_win[ti], 8);
			}
		}
		{
			char nm[40];
			uint32_t fi, wi;

			for (fi = 0; fi < 3; fi++) {
				for (wi = 0; wi < 4; wi++) {
					snprintf(nm, sizeof(nm),
					    "SP27F%dW%d", fi, wi);
					iface->setProperty(nm,
					    (uint64_t)sc->sc_rx_dump[fi][wi],
					    32);
				}
				snprintf(nm, sizeof(nm), "SP27L%d", fi);
				iface->setProperty(nm,
				    (uint64_t)sc->sc_rx_dump_len[fi], 32);
			}
		}
		iface->setProperty("SP26RxTrans",
		    (uint64_t)sc->sc_rx_hdrtrans, 32);
		iface->setProperty("SP26RxTransBad",
		    (uint64_t)sc->sc_rx_hdrtrans_bad, 32);
		iface->setProperty("SP26RxTransAmsdu",
		    (uint64_t)sc->sc_rx_trans_amsdu, 32);
		iface->setProperty("SP26RxTransBig",
		    (uint64_t)sc->sc_rx_trans_big, 32);
		iface->setProperty("SP26RxTransFull",
		    (uint64_t)sc->sc_rx_trans_full, 32);
		{
			char nm[32];
			uint32_t wi;

			for (wi = 0; wi < 8; wi++) {
				snprintf(nm, sizeof(nm), "SP28W%u", wi);
				iface->setProperty(nm,
				    (uint64_t)sc->sc_rx_dump28[wi], 32);
			}
			iface->setProperty("SP28L",
			    (uint64_t)sc->sc_rx_dump28_len, 32);
		}
		/* 0.4.50：非翻译帧画像 */
		iface->setProperty("SP29PlainOk",
		    (uint64_t)sc->sc_rx_plain_ok, 32);
		iface->setProperty("SP29PlainGrp4",
		    (uint64_t)sc->sc_rx_plain_grp4, 32);
		iface->setProperty("SP29PlainGrp5",
		    (uint64_t)sc->sc_rx_plain_grp5, 32);
		iface->setProperty("SP29DelivMgmt",
		    (uint64_t)sc->sc_rx_deliv_mgmt, 32);
		iface->setProperty("SP29DelivTrData",
		    (uint64_t)sc->sc_rx_deliv_tr_data, 32);
		iface->setProperty("SP29DelivPlData",
		    (uint64_t)sc->sc_rx_deliv_pl_data, 32);
		{
			char nm[32];
			uint32_t si, fi;

			for (si = 0; si < 8; si++)
				for (fi = 0; fi < 4; fi++) {
					snprintf(nm, sizeof(nm),
					    "SP29Pl%uF%u", si, fi);
					iface->setProperty(nm,
					    (uint64_t)sc->sc_rx_pl_smp[si][fi],
					    32);
				}
		}
		/* 0.4.51：重建调用数 + 重建帧分桶所见（对照 TrData） */
		iface->setProperty("SP30Rebuild",
		    (uint64_t)sc->sc_rx_rebuild_calls, 32);
		{
			char nm[32];
			uint32_t si, fi;

			for (si = 0; si < 8; si++)
				for (fi = 0; fi < 3; fi++) {
					snprintf(nm, sizeof(nm),
					    "SP30Tr%uF%u", si, fi);
					iface->setProperty(nm,
					    (uint64_t)sc->sc_rx_tr_smp[si][fi],
					    32);
				}
		}
		/* 0.4.52：非翻译帧 m_adj 后 32 字节 + 原始 RXD */
		iface->setProperty("SP31L", (uint64_t)sc->sc_rx_pd_len, 32);
		{
			char nm[32];
			uint32_t si, fi;

			for (si = 0; si < 8; si++)
				for (fi = 0; fi < 4; fi++) {
					snprintf(nm, sizeof(nm),
					    "SP31W%u%u", si, fi);
					iface->setProperty(nm,
					    (uint64_t)sc->sc_rx_pd[si][fi],
					    32);
				}
			for (fi = 0; fi < 4; fi++) {
				snprintf(nm, sizeof(nm), "SP31R%u", fi);
				iface->setProperty(nm,
				    (uint64_t)sc->sc_rx_pd_rxd[fi], 32);
			}
		}
		iface->setProperty("SP25RxModeVht", smtw_rxrate_mode[4], 32);
		/* mode 8-11 是 HE_SU/ER/TRIG/MU；0.4.56 把 12-15 也算进来，
		 * 之前只加 8-11，实测恒 0 而 MCS 直方图有值，说明索引偏了。 */
		iface->setProperty("SP25RxModeHe",
		    smtw_rxrate_mode[8] + smtw_rxrate_mode[9] +
		    smtw_rxrate_mode[10] + smtw_rxrate_mode[11] +
		    smtw_rxrate_mode[12] + smtw_rxrate_mode[13] +
		    smtw_rxrate_mode[14] + smtw_rxrate_mode[15], 32);
	}
	/*
	 * SP15: A-MSDU。Amsdu 是收到的 A-MSDU MPDU 数，Sub 是成功还原的
	 * 子帧数；Sub/Amsdu > 1 才说明一个 MPDU 真的装了多个包。
	 * Bad 非 0 表示布局没认出来（帧被丢掉，吞吐会掉但不会串包）。
	 * Left 非 0 表示硬件没有按子帧拆分，需要补循环。
	 */
	iface->setProperty("SP15Amsdu", ic->ic_amsdu_frames, 64);
	iface->setProperty("SP15Sub", ic->ic_amsdu_subframes, 64);
	iface->setProperty("SP15Bad", ic->ic_amsdu_bad, 64);
	iface->setProperty("SP15Left", sc->sc_rx_amsdu_left, 64);
	{
		uint64_t p = 0;
		int t;

		for (t = 0; t < 8; t++)
			p |= (uint64_t)smtw_ba_rx_win[t] << (t * 8);
		iface->setProperty("SP10BaRxWin", p, 64);
		p = 0;
		for (t = 0; t < 8; t++)
			p |= (uint64_t)smtw_ba_tx_win[t] << (t * 8);
		iface->setProperty("SP10BaTxWin", p, 64);
	}
	/*
	 * SP11: what the AP advertises for HE (802.11ax). net80211 parses the
	 * HE capabilities element into the BSS node whether or not HE is
	 * enabled for us, so reading it out costs nothing and answers the only
	 * question that matters when a phone on the same AP goes twice as
	 * fast: can this AP hand out 11ax rates at all, and how much do we
	 * give up by staying on 11ac?
	 */
	iface->setProperty("SP11HeCap",
	    (uint64_t)((ni->ni_flags & IEEE80211_NODE_HECAP) ? 1 : 0), 8);
	iface->setProperty("SP11HeOp",
	    (uint64_t)((ni->ni_flags & IEEE80211_NODE_HEOP) ? 1 : 0), 8);
	iface->setProperty("SP11OwnHe",
	    (uint64_t)((ic->ic_flags & IEEE80211_F_HEON) ? 1 : 0), 8);
	iface->setProperty("SP11Mac3", (uint64_t)ni->ni_he_cap_elem.mac_cap_info[3], 8);
	iface->setProperty("SP11Mac4", (uint64_t)ni->ni_he_cap_elem.mac_cap_info[4], 8);
	iface->setProperty("SP11Phy0", (uint64_t)ni->ni_he_cap_elem.phy_cap_info[0], 8);
	iface->setProperty("SP11Phy1", (uint64_t)ni->ni_he_cap_elem.phy_cap_info[1], 8);
	iface->setProperty("SP11RxMcs80",
	    (uint64_t)le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_80), 32);
	iface->setProperty("SP11TxMcs80",
	    (uint64_t)le16toh(ni->ni_he_mcs_nss_supp.tx_mcs_80), 32);
	iface->setProperty("SP11RxMcs160",
	    (uint64_t)le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_160), 32);
	/*
	 * SP12: did HE actually happen? SP11 is what the AP offers, this is
	 * what we negotiated and what the firmware was told.
	 *
	 * SP12HeOn    IEEE80211_F_HEON, we advertise HE at all
	 * SP12HeReq   HE capabilities went into the association request
	 * SP12HeNeg   IEEE80211_NODE_HE, net80211 took the AP's offer
	 * SP12OwnPhy0 our phy caps byte 0 (bit2 = 40/80 MHz in 5 GHz)
	 * SP12OwnRx80 our 80 MHz MCS map (0xfffa = 2 streams MCS0-11)
	 * SP12StaHe   sta_rec_he TLVs programmed into the firmware
	 */
	iface->setProperty("SP12HeOn",
	    (uint64_t)((ic->ic_flags & IEEE80211_F_HEON) ? 1 : 0), 8);
	iface->setProperty("SP12HeReq", (uint64_t)ni->ni_he_requested, 8);
	iface->setProperty("SP12HeNeg",
	    (uint64_t)((ni->ni_flags & IEEE80211_NODE_HE) ? 1 : 0), 8);
	iface->setProperty("SP12OwnPhy0",
	    (uint64_t)ic->ic_he_cap_elem.phy_cap_info[0], 8);
	iface->setProperty("SP12OwnPhy1",
	    (uint64_t)ic->ic_he_cap_elem.phy_cap_info[1], 8);
	iface->setProperty("SP12OwnRx160",
	    (uint64_t)le16toh(ic->ic_he_mcs_nss_supp.rx_mcs_160), 32);
	iface->setProperty("SP12OwnTx160",
	    (uint64_t)le16toh(ic->ic_he_mcs_nss_supp.tx_mcs_160), 32);
	iface->setProperty("SP12OwnRx80",
	    (uint64_t)le16toh(ic->ic_he_mcs_nss_supp.rx_mcs_80), 32);
	iface->setProperty("SP12StaHe", (uint64_t)sc->sc_he_sta_sent, 32);
	iface->setProperty("SP12BssHe", (uint64_t)sc->sc_he_bss_sent, 32);
	iface->setProperty("SP12HeV2", (uint64_t)sc->sc_he_v2_sent, 32);
	iface->setProperty("SP12PhyType", (uint64_t)sc->sc_sta_phytype, 8);
	iface->setProperty("SP12HePark", (uint64_t)(smtw_he_parked ? 1 : 0), 8);
	/*
	 * 连接耗时打点。单位毫秒。sc_ms_* 是相邻两段差，sc_t_* 是绝对时刻
	 * （两者都发，便于判断「扫描完成到点连接之间等了多久」这类间隔）。
	 */
	iface->setProperty("SP16ScanMs", (uint64_t)sc->sc_ms_scan, 32);
	iface->setProperty("SP16AuthMs", (uint64_t)sc->sc_ms_auth, 32);
	iface->setProperty("SP16AssocMs", (uint64_t)sc->sc_ms_assoc, 32);
	iface->setProperty("SP16TotalMs", (uint64_t)sc->sc_ms_total, 32);
	iface->setProperty("SP16ConnGen", (uint64_t)sc->sc_conn_gen, 32);
	iface->setProperty("SP16ScanExecMs", (uint64_t)sc->sc_ms_scan_exec, 32);
	iface->setProperty("SP16ScanRounds", (uint64_t)sc->sc_scan_rounds, 32);
	iface->setProperty("SP16ScanMid", (uint64_t)sc->sc_scan_mid_reports, 32);
	iface->setProperty("SP16ScanState", (uint64_t)sc->sc_scan_last_state, 8);
	iface->setProperty("SP16ScanChDone", (uint64_t)sc->sc_scan_last_chdone, 8);
	iface->setProperty("SP16ScanPartial", (uint64_t)sc->sc_scan_partial, 32);
	iface->setProperty("SP16ScanReqChans", (uint64_t)sc->sc_scan_req_chans, 8);

	/*
	 * 0.6.36：RX → BSS 的归因链。纯读，不改任何行为，挂在 watchdog
	 * 每 2 秒一次的既有发布路径里（与上面 SP8/SP9/SP10/SP16 同一上下文，
	 * 不新增调用点，避开 0.6.19 那种"启动早期多写属性"的坑）。
	 *
	 *   NodesBefore  scan 之前的 node 数（mt7921_mcu_scan_event 记下的）
	 *   NodesAfter   scan 结束后的 node 数（mwx_end_scan_task 记下的）
	 *   ScanDone     固件报告扫描完成的次数
	 *   RxNorm       正常路径处理过的 RX 包数
	 *   RxDelivery   真正投递给 802.11 层的帧数
	 *   RxFail       RX buffer 填充失败次数
	 *
	 * 判读：
	 *   RxNorm 涨而 NodesAfter 不涨  -> 帧进来了，被过滤或解析失败
	 *   RxFail 涨                    -> RX ring 耗尽，buffer 补不上
	 *   NodesAfter > 0 但 airportd 仍看不到 -> 卡在 WCL 上报层
	 */
	iface->setProperty("SP92NodesBefore",
	    (uint64_t)sc->sc_scan_last_ieee80211_nodes, 32);
	iface->setProperty("SP92NodesAfter", (uint64_t)sc->sc_scan_after_nodes, 32);
	iface->setProperty("SP92ScanDone", (uint64_t)sc->sc_scan_done_count, 32);
	iface->setProperty("SP92RxNorm", (uint64_t)sc->sc_rx_pkt_normal, 32);
	iface->setProperty("SP92RxDelivery", (uint64_t)sc->sc_rx_delivered, 32);
	iface->setProperty("SP92RxFail", (uint64_t)sc->sc_rx_fill_fail, 32);
}

/*
 * Freeze the selected BSS's scan-time capabilities before association.
 * Association responses may omit HE IEs when we request VHT only, and
 * background scans must not replace the evidence with another BSSID.
 * SP17 is a per-AUTH snapshot, not a promise that the AP still has these
 * settings after roaming. Invalid HE fields must not be interpreted.
 */
static void
mwx_capture_ap_caps(struct mwx_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	auto iface = ic->ic_if.iface;
	if (ni == NULL || ni->ni_chan == NULL || iface == NULL)
		return;
	iface->setProperty("SP17ApBssid", ni->ni_bssid, IEEE80211_ADDR_LEN);
	iface->setProperty("SP17ApControl",
	    (uint64_t)ieee80211_mhz2ieee(ni->ni_chan->ic_freq, 0), 32);
	iface->setProperty("SP17ApVhtWidth", (uint64_t)ni->ni_vht_chanwidth, 8);
	iface->setProperty("SP17ApVhtSeg0", (uint64_t)ni->ni_vht_chan1, 8);
	iface->setProperty("SP17ApVhtSeg1", (uint64_t)ni->ni_vht_chan2, 8);
	iface->setProperty("SP17ApHeCapValid",
	    (uint64_t)!!(ni->ni_flags & IEEE80211_NODE_HECAP), 8);
	iface->setProperty("SP17ApHeOpValid",
	    (uint64_t)!!(ni->ni_flags & IEEE80211_NODE_HEOP), 8);
	iface->setProperty("SP17ApHePhy", ni->ni_he_cap_elem.phy_cap_info,
	    sizeof(ni->ni_he_cap_elem.phy_cap_info));
	iface->setProperty("SP17ApHeRx160",
	    (uint64_t)le16toh(ni->ni_he_mcs_nss_supp.rx_mcs_160), 32);
	iface->setProperty("SP17ApHeTx160",
	    (uint64_t)le16toh(ni->ni_he_mcs_nss_supp.tx_mcs_160), 32);
	iface->setProperty("SP17ApHeOp", (uint64_t)ni->ni_he_oper_params, 32);
	/*
	 * 0.4.62：把我们自己宣告的 HE 能力也发布出来，装完可以直接核对
	 * "补齐"是否真的生效（不用每次都去解 ioreg 的十六进制块）。
	 */
	iface->setProperty("SP34OwnHeMac", ic->ic_he_cap_elem.mac_cap_info,
	    sizeof(ic->ic_he_cap_elem.mac_cap_info));
	iface->setProperty("SP34OwnHePhy", ic->ic_he_cap_elem.phy_cap_info,
	    sizeof(ic->ic_he_cap_elem.phy_cap_info));
	iface->setProperty("SP34HeMu", (uint64_t)mwx_he_mu_wanted(), 8);
	/*
	 * 0.4.63：监管域与信道表状态。SP36CC 是实际生效的国家码
	 * （boot-arg smtw_cc=/itlwm_cc= 覆盖后），SP36Reg 是解析出来的区域编号
	 * （0=未指定/未知，1=ETSI，2=FCC，3=日本，4=中国），
	 * SP36Nch 是裁剪后仍在用的信道数，SP36Dfs 是被标记为 DFS 的信道数。
	 */
	{
		char cc[3] = { sc->sc_alpha2[0], sc->sc_alpha2[1], 0 };
		uint32_t nch = 0, ndfs = 0, ci;

		iface->setProperty("SP36CC", cc, 3);
		iface->setProperty("SP36Reg",
		    (uint64_t)mwx_cc_region(sc->sc_alpha2), 8);
		for (ci = 1; ci <= IEEE80211_CHAN_MAX; ci++) {
			if (ic->ic_channels[ci].ic_freq == 0)
				continue;
			nch++;
			if (ic->ic_channels[ci].ic_flags & IEEE80211_CHAN_DFS)
				ndfs++;
		}
		iface->setProperty("SP36Nch", (uint64_t)nch, 16);
		iface->setProperty("SP36Dfs", (uint64_t)ndfs, 16);
	}
}

/*
 * Zero the air-time statistics. Called when a new association starts, so a
 * reading always describes the network we are on right now instead of every
 * network since boot (comparing an AP against a phone hotspot otherwise just
 * mixes the two together).
 */
static void
mwx_rx_stat_reset(struct mwx_softc *sc)
{
	sc->sc_rx_ampdu = 0;
	sc->sc_rx_nonampdu = 0;
	sc->sc_rx_ppdu = 0;
	sc->sc_rx_bytes = 0;
	sc->sc_rx_fcs = 0;
	sc->sc_rx_icv = 0;
	sc->sc_rx_amsdu_err = 0;
	sc->sc_rx_gap_sum = 0;
	sc->sc_rx_gap_n = 0;
	memset(sc->sc_rx_gap, 0, sizeof(sc->sc_rx_gap));
	memset(sc->sc_rx_gapf, 0, sizeof(sc->sc_rx_gapf));
	sc->sc_rx_amsdu_frames = 0;
    sc->sc_ic.ic_amsdu_frames = sc->sc_ic.ic_amsdu_subframes = sc->sc_ic.ic_amsdu_bad = 0;
	sc->sc_rx_amsdu_sub = 0;
	sc->sc_rx_amsdu_bad = 0;
	sc->sc_rx_amsdu_left = 0;
	memset(smtw_rxrate_mode, 0, sizeof(smtw_rxrate_mode));
	memset(smtw_rxrate_bw, 0, sizeof(smtw_rxrate_bw));
	memset(smtw_rx_vhtmcs, 0, sizeof(smtw_rx_vhtmcs));
	memset(smtw_rx_he_mcs, 0, sizeof(smtw_rx_he_mcs));
	memset(smtw_tx_he_mcs_total, 0, sizeof(smtw_tx_he_mcs_total));
	memset(smtw_tx_he_bw_total, 0, sizeof(smtw_tx_he_bw_total));
	memset(smtw_tx_he_nss_total, 0, sizeof(smtw_tx_he_nss_total));
	smtw_tx_he_samples = 0;
	memset(smtw_rx_htmcs, 0, sizeof(smtw_rx_htmcs));
	memset(smtw_rx_ofdm, 0, sizeof(smtw_rx_ofdm));
	memset(smtw_rx_nsts, 0, sizeof(smtw_rx_nsts));
	smtw_rxrate_sgi = 0;
	sc->sc_rx_last_ts = 0;
	sc->sc_rx_last_ts_seen = 0;

	sc->sc_rxq.mq_rx_desc = 0;
	sc->sc_rxq.mq_rx_frames = 0;
	sc->sc_rxq.mq_rx_multi = 0;
	sc->sc_rxq.mq_rx_full = 0;
	sc->sc_rxq.mq_rx_maxlen = 0;
}

int
mwx_newstate(struct ieee80211com *ic, enum ieee80211_state nstate, int arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	/*
	 * Prevent attempts to transition towards the same state, unless
	 * we are scanning in which case a SCAN -> SCAN transition
	 * triggers another scan iteration. And AUTH -> AUTH is needed
	 * to support band-steering.
	 */
	if (sc->sc_ns_state == nstate && nstate != IEEE80211_S_SCAN &&
	    nstate != IEEE80211_S_AUTH)
		return 0;

	if (ic->ic_state == IEEE80211_S_RUN) {
        mwx_amsdu_flush(sc);
		/* cancel other tasks here */
		sc->sc_ba_start = sc->sc_ba_stop = 0;
		sc->sc_txba_start = sc->sc_txba_stop = 0;
	}

	/* Runtime tunable: HT is advertised from the next association on. */
	if (nstate == IEEE80211_S_SCAN || nstate == IEEE80211_S_AUTH) {
		if (smtw_tune.ht)
			ic->ic_flags |= IEEE80211_F_HTON;
		else
			ic->ic_flags &= ~IEEE80211_F_HTON;
		/* 40 MHz is HT capability CBW20_40 plus SGI40. */
		if (smtw_tune.ht && smtw_tune.bw >= 40)
			ic->ic_htcaps |= IEEE80211_HTCAP_CBW20_40 |
			    IEEE80211_HTCAP_SGI40;
		else
			ic->ic_htcaps &= ~(IEEE80211_HTCAP_CBW20_40 |
			    IEEE80211_HTCAP_SGI40);
		/* VHT implies 80 MHz support. */
		if (smtw_tune.ht && smtw_tune.vht && smtw_tune.bw >= 80)
			ic->ic_flags |= IEEE80211_F_VHTON;
		else
			ic->ic_flags &= ~IEEE80211_F_VHTON;
		/*
		 * 160 MHz is a separate VHT capability bit (Supported Channel
		 * Width). The AP only puts us on a 160 MHz BSS if the
		 * association request announces it, so it has to be part of
		 * our own VHT caps before AUTH. SGI160 comes with it.
		 */
		if ((ic->ic_flags & IEEE80211_F_VHTON) && smtw_tune.bw >= 160)
			ic->ic_vhtcaps |=
			    IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_160MHZ |
			    IEEE80211_VHTCAP_SHORT_GI_160;
		else
			ic->ic_vhtcaps &= ~(IEEE80211_VHTCAP_SUPP_CHAN_WIDTH_MASK |
			    IEEE80211_VHTCAP_SHORT_GI_160);
		/*
		 * HE safety net. Advertising HE changes what we send in the
		 * association request; if the AP does not like it we simply
		 * never associate, which would leave the machine offline with
		 * no way to read the diagnostics. So: two failed attempts
		 * after HE went out, and HE is parked for this boot. Clearing
		 * IEEE80211_F_HEON is enough, because ieee80211_he_supported()
		 * checks it before anything else and the next association then
		 * looks exactly like 0.4.14.
		 */
		if (nstate == IEEE80211_S_SCAN && sc->sc_he_tried &&
		    !sc->sc_he_run && mwx_he_wanted() &&
		    ++sc->sc_he_fails >= 2) {
			smtw_he_parked = 1;
			MWX_DEV_LOG(sc, "HE: association failed twice, parked; "
			    "next attempt advertises 11ac only\n");
		}
		if (nstate == IEEE80211_S_AUTH && mwx_he_wanted())
			sc->sc_he_tried = 1;
		/*
		 * HE (802.11ax). net80211 adds IEEE80211_MODE_11AX to the mode
		 * caps only while this flag is set at ieee80211_channel_init()
		 * time, i.e. at attach, so all this does is keep the flag in
		 * sync with the tunable; flipping it here cannot add or remove
		 * the mode. The capabilities themselves are filled in
		 * mwx_attach() right before ieee80211_ifattach().
		 */
		if (mwx_he_wanted())
			ic->ic_flags |= IEEE80211_F_HEON;
		else
			ic->ic_flags &= ~IEEE80211_F_HEON;
		/* net80211 asks for TX Block Ack only with this capability. */
		/*
		 * IEEE80211_F_QOS (QoS data, needed to trigger ADDBA) is only
		 * set by ieee80211_configure_ampdu_tx() while the capability
		 * is present, so call it after every change.
		 */
		if (smtw_tune.ht && smtw_tune.txba) {
			ic->ic_caps |= IEEE80211_C_TX_AMPDU;
			ieee80211_configure_ampdu_tx(ic, 1);
		} else {
			ieee80211_configure_ampdu_tx(ic, 0);
			ic->ic_caps &= ~IEEE80211_C_TX_AMPDU;
		}
		sc->sc_chw_valid = 0;
		/* Fresh association: drop the previous network's air stats. */
		if (nstate == IEEE80211_S_AUTH) {
			mwx_capture_ap_caps(sc);
			mwx_rx_stat_reset(sc);
		}
	}

	/* Reaching RUN once clears the HE safety net for the rest of the boot. */
	if (nstate == IEEE80211_S_RUN)
		sc->sc_he_run = 1;

	sc->sc_ns_state = nstate;
	sc->sc_ns_arg = arg;

	task_add(sc->sc_nswq, &sc->sc_newstate_task);
	return 0;
}

/*
 * 毫秒时间戳。mach_absolute_time() 在本文件里已经在用（MCU 超时判断），
 * 交给 absolutetime_to_nanoseconds() 换算，省得自己去算 timebase。
 */
static inline uint32_t
mwx_now_ms(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return (uint32_t)(ns / 1000000ULL);
}

void
mwx_newstate_task(void *ptr)
{
	struct mwx_softc *sc = (struct mwx_softc *)ptr;
	struct ieee80211com *ic = &sc->sc_ic;
	enum ieee80211_state ostate = ic->ic_state;
	enum ieee80211_state nstate = sc->sc_ns_state;
	int arg = sc->sc_ns_arg;
	int s = splnet();
	int rv = 0;

	MWX_DEV_LOG(sc, "state %s -> %s arg=%d\n",
	    ieee80211_state_name[ostate], ieee80211_state_name[nstate], arg);

	switch (ostate) {
	case IEEE80211_S_RUN:
		if (nstate != ostate) {
			/*
			 * Leaving RUN: remove the BSS and peer from firmware while
			 * the chip is still in full-power mode. Enabling deep sleep
			 * here (as before) made the next MCU command, the channel
			 * switch for AUTH, time out and wedged the MCU. Linux mt76
			 * removes the station first and only then allows sleep.
			 */
			int td_bss = mt7921_mcu_set_associated_bss(sc, 0);
			int td_sta = ic->ic_bss != NULL ?
			    mt7921_mac_sta_update(sc, ic->ic_bss, 0, 0) : -1;
			MWX_DEV_LOG(sc, "leave RUN teardown bss=%d sta=%d\n",
			    td_bss, td_sta);
		}
		break;
	case IEEE80211_S_SCAN:
		if (nstate == ostate) {
			if (sc->sc_flags & MWX_FLAG_SCANNING) {
#ifdef AIRPORT_WCL
				// A newly accepted native join supersedes the idle full scan.
				// Reject delayed completions by sequence before restarting it.
				if (ic->ic_wcl_join_requested && ic->ic_wcl_join_channel) {
					rv = mt7921_mcu_hw_scan_cancel(sc);
					if (rv) { splx(s); return; }
				} else
#endif
				{ splx(s); return; }
			}
		}
		break;
	default:
		break;
	}

	DPRINTF("%s: %s %d -> %d\n", DEVNAME(sc), __func__, ostate, nstate);
	MWX_DEV_LOG(sc, "newstate task %d -> %d arg=%d\n", ostate, nstate, arg);

	/*
	 * 连接耗时打点（SP16）。真正执行状态迁移的是本任务，不是
	 * mwx_newstate()（那边只做登记 + task_add），所以打在这里。
	 *
	 * 每段只记「第一次」到达的时刻：AUTH 会因为重试被反复进入，
	 * 用 t_xxx != 0 跳过后续，否则重试的空等会被算进连接耗时。
	 */
	{
		uint32_t now = mwx_now_ms();

		switch (nstate) {
		case IEEE80211_S_SCAN:
			if (ostate != IEEE80211_S_SCAN) {
				sc->sc_conn_gen++;
				sc->sc_t_scan = now;
				sc->sc_t_auth = sc->sc_t_assoc = sc->sc_t_run = 0;
				sc->sc_ms_scan = sc->sc_ms_auth = 0;
				sc->sc_ms_assoc = sc->sc_ms_total = 0;
			}
			break;
		case IEEE80211_S_AUTH:
			if (sc->sc_t_scan != 0 && sc->sc_t_auth == 0) {
				sc->sc_t_auth = now;
				sc->sc_ms_scan = now - sc->sc_t_scan;
			}
			break;
		case IEEE80211_S_ASSOC:
			if (sc->sc_t_auth != 0 && sc->sc_t_assoc == 0) {
				sc->sc_t_assoc = now;
				sc->sc_ms_auth = now - sc->sc_t_auth;
			}
			break;
		case IEEE80211_S_RUN:
			if (sc->sc_t_scan != 0 && sc->sc_t_run == 0) {
				uint32_t base = sc->sc_t_assoc ? sc->sc_t_assoc :
				    (sc->sc_t_auth ? sc->sc_t_auth : sc->sc_t_scan);

				sc->sc_t_run = now;
				sc->sc_ms_assoc = now - base;
				sc->sc_ms_total = now - sc->sc_t_scan;
				MWX_DEV_LOG(sc, "[SP16] conn#%u scan=%ums auth=%ums "
				    "assoc=%ums total=%ums\n", sc->sc_conn_gen,
				    sc->sc_ms_scan, sc->sc_ms_auth,
				    sc->sc_ms_assoc, sc->sc_ms_total);
			}
			break;
		default:
			break;
		}
	}

	switch (nstate) {
	case IEEE80211_S_INIT:
		break;
	case IEEE80211_S_SCAN:
		rv = mwx_scan(sc);
		if (rv)
			break;
		break;
	case IEEE80211_S_AUTH:
		rv = mt7921_set_channel(sc);
		if (rv)
			break;
		mwx_mcu_set_deep_sleep(sc, 0);
		/*
		 * A failed earlier attempt (e.g. auto-join of another saved
		 * network) leaves a STA record on the same wcid. Firmware then
		 * rejects the new record (status 0x10003), the WTBL keeps the
		 * old peer address and RX from the AP is never matched (WLAN
		 * index 1023), so nothing gets decrypted. Remove the stale
		 * record first; an error here just means there was none.
		 */
		(void)mt7921_mac_sta_update(sc, sc->sc_ic.ic_bss, 0, 0);
		mt7921_mac_sta_update(sc, sc->sc_ic.ic_bss, 1, 1);
		break;
	case IEEE80211_S_ASSOC:
        // Modified 2026-10-25: do not allow deep sleep before the association
        // response. SP2 received authentication but stalled here with LP_INFO
        // events. OpenBSD if_mwx.c also does not enable sleep in ASSOC.
        rv = mwx_mcu_set_deep_sleep(sc, 0);
        MWX_DEV_LOG(sc, "[SP5] association keep-full-power rv=%d\n", rv);
		break;
	case IEEE80211_S_RUN:
		if (ic->ic_opmode == IEEE80211_M_MONITOR)
			break;

		mt7921_mcu_hw_scan_cancel(sc);
		mwx_mcu_set_deep_sleep(sc, 0);
		/*
		 * The association response has been parsed: ni_chw and the
		 * center frequency are known. AUTH tuned the 20 MHz control
		 * channel; widen it now if 40/80/160 MHz was negotiated.
		 */
		sc->sc_chw_valid = 1;
		MWX_DEV_LOG(sc, "negotiated chw=%d center=%u ht=%d vht=%d "
		    "vhtcaps=0x%08x vhtmcs rx=0x%04x tx=0x%04x\n",
		    ic->ic_bss->ni_chw, ic->ic_bss->ni_chan->ic_center_freq1,
		    !!(ic->ic_bss->ni_flags & IEEE80211_NODE_HT),
		    !!(ic->ic_bss->ni_flags & IEEE80211_NODE_VHT),
		    ic->ic_bss->ni_vhtcaps,
		    le16toh(ic->ic_bss->ni_vht_mcsinfo.rx_mcs_map),
		    le16toh(ic->ic_bss->ni_vht_mcsinfo.tx_mcs_map));
		{
			int sw_rv = 0;

			if (ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_40 ||
			    ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_80 ||
			    ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_160) {
				sw_rv = mt7921_mcu_set_chan_info(sc,
				    MCU_EXT_CMD_CHANNEL_SWITCH);
				MWX_DEV_LOG(sc, "wide channel switch rv=%d\n",
				    sw_rv);
				if (sw_rv) {
					/* Stay on 20 MHz rather than reset in a loop. */
					sc->sc_chw_valid = 0;
					rv = 0;
				}
			}
			mwx_publish_chw_diag(sc, sw_rv);
		}
		rv = mt7921_mcu_set_associated_bss(sc, 1);
		if (!rv && (ic->ic_bss->ni_flags & IEEE80211_NODE_HT)) {
			/*
			 * HT was negotiated in the association response. The
			 * AUTH-time STA record has no HT/RA info, so refresh it
			 * (as Linux mt76 does at ASSOC) before keys are set.
			 */
			int ht_rv = mt7921_mac_sta_update(sc, ic->ic_bss, 1, 0);
			MWX_DEV_LOG(sc, "ht sta update rv=%d htcaps=0x%04x "
			    "ampdu=0x%02x rxmcs=%02x %02x\n", ht_rv,
			    ic->ic_bss->ni_htcaps, ic->ic_bss->ni_ampdu_param,
			    ic->ic_bss->ni_rxmcs[0], ic->ic_bss->ni_rxmcs[1]);
		}
		if (!rv)
			rv = mt7921_mcu_set_associated_peer(sc);
		if (rv)
			break;
		mt7921_mcu_set_rts_thresh(sc, 0x92b, 0);
		break;
	}

	if (rv)
		mwx_reset(sc);
	else
		sc->sc_newstate(ic, nstate, arg);
#ifdef AIRPORT_WCL
	if (!rv && nstate == IEEE80211_S_SCAN && sc->sc_wcl_ready_pending) {
		sc->sc_wcl_ready_pending = 0;
		MWX_DEV_LOG(sc, "driver ready (WCL)\n");
		if (ic->ic_event_handler)
			ic->ic_event_handler(ic, IEEE80211_EVT_DRIVER_READY, NULL);
	}
#endif
	splx(s);
}

int
mwx_bgscan(struct ieee80211com *ic)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	int err;

	if (sc->sc_flags & MWX_FLAG_SCANNING)
		return 0;

	err = mt7921_mcu_hw_scan(sc, 1);
	if (err) {
		printf("%s: could not initiate scan\n", DEVNAME(sc));
		return err;
	}

	sc->sc_flags |= MWX_FLAG_BGSCAN;
	return 0;
}

void
mwx_bgscan_done(struct ieee80211com *ic,
    struct ieee80211_node_switch_bss_arg *arg, size_t arg_size)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
	sc->sc_bgscan_arg = arg;
	sc->sc_bgscan_arg_size = arg_size;
	task_add(sc->sc_nswq, &sc->sc_bgscan_done_task);
}

void
mwx_bgscan_done_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	int err = 0;
	int s = splnet();

	if (ic->ic_state != IEEE80211_S_RUN ||
	    (ic->ic_flags & IEEE80211_F_BGSCAN) == 0) {
		err = ENXIO;
		goto done;
	}

	/*
	 * Remove installed crypto keys while we still have access to them.
	 * Once mwx_newstate() is entered ic_bss will already contain
	 * information about our next AP.
	 */
	if (ic->ic_flags & IEEE80211_F_RSNON) {
		struct ieee80211_key *k;

		if (ni->ni_pairwise_key.k_cipher != IEEE80211_CIPHER_NONE)
			(*ic->ic_delete_key)(ic, ni, &ni->ni_pairwise_key);

		if (ic->ic_def_txkey == 1 || ic->ic_def_txkey == 2) {
			k = &ic->ic_nw_keys[ic->ic_def_txkey];
			if ((k->k_flags & IEEE80211_KEY_GROUP) &&
			    k->k_cipher == IEEE80211_CIPHER_CCMP)
				(*ic->ic_delete_key)(ic, ni, k);
		}

		if (ic->ic_igtk_kid == 4 || ic->ic_igtk_kid == 5) {
			k = &ic->ic_nw_keys[ic->ic_igtk_kid];
			if (k->k_flags & IEEE80211_KEY_IGTK)
				(*ic->ic_delete_key)(ic, ni, k);
		}

		ni->ni_port_valid = 0;
		ni->ni_flags &= ~IEEE80211_NODE_TXRXPROT;
		ni->ni_flags &= ~IEEE80211_NODE_TXMGMTPROT;
		ni->ni_flags &= ~IEEE80211_NODE_RXMGMTPROT;
		ni->ni_rsn_supp_state = RSNA_SUPP_INITIALIZE;
	}

	/*
	 * The local net80211 port switches BSS from ni_unref_cb when the
	 * current node's final reference is released. Install the same
	 * callback after the driver has removed hardware keys.
	 */
	ni->ni_unref_arg = sc->sc_bgscan_arg;
	ni->ni_unref_arg_size = sc->sc_bgscan_arg_size;
	ni->ni_unref_cb = ieee80211_node_switch_bss;
	sc->sc_bgscan_arg = NULL;
	sc->sc_bgscan_arg_size = 0;
	if (ni->ni_flags & IEEE80211_NODE_MFP)
		ieee80211_node_switch_bss(ic, ni);

 done:
	if (err) {
		free(sc->sc_bgscan_arg, M_DEVBUF, sc->sc_bgscan_arg_size);
		sc->sc_bgscan_arg = NULL;
		sc->sc_bgscan_arg_size = 0;
	}
	splx(s);
}

int
mwx_set_key(struct ieee80211com *ic, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;
	struct mwx_setkey_task_arg *a;

	DPRINTF("%s: set_key: ni %p, k_id %d, k_flags %x k_cipher %d\n",
	    DEVNAME(sc), ni, k->k_id, k->k_flags, k->k_cipher);

	if ((sc->sc_setkey_cur + 1) % nitems(sc->sc_setkey_arg) ==
	    sc->sc_setkey_tail)
		return ENOSPC;

	a = &sc->sc_setkey_arg[sc->sc_setkey_cur];
	a->ni = ni;
	a->k = k;
	sc->sc_setkey_cur = (sc->sc_setkey_cur + 1) % nitems(sc->sc_setkey_arg);
	task_add(sc->sc_nswq, &sc->sc_setkey_task);
	return EBUSY;
}

void
mwx_delete_key(struct ieee80211com *ic, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_softc *sc = (struct mwx_softc *)ic->ic_softc;

	DPRINTF("%s: delete_key: ni %p, k_id %d, k_flags %x k_cipher %d\n",
	    DEVNAME(sc), ni, k->k_id, k->k_flags, k->k_cipher);

	mt7921_mcu_sta_key_delete(sc, ni, k);
	if (k->k_flags & IEEE80211_KEY_SWCRYPTO)
		ieee80211_delete_key(ic, ni, k);
}

void
mwx_setkey_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct mwx_setkey_task_arg *a;
	int s = splnet();

	while (sc->sc_setkey_tail != sc->sc_setkey_cur) {
		a = &sc->sc_setkey_arg[sc->sc_setkey_tail];
		/*
		 * Experiment: also set up net80211 software crypto for this key.
		 * TX then encrypts in software (see mwx_tx) and RX frames the
		 * hardware did not decrypt are decrypted by net80211.
		 */
		if ((a->k->k_flags & IEEE80211_KEY_SWCRYPTO) == 0) {
			int swrv = ieee80211_set_key(&sc->sc_ic, a->ni, a->k);
			MWX_DEV_LOG(sc, "sw key setup id=%d cipher=%d rv=%d\n",
			    a->k->k_id, a->k->k_cipher, swrv);
		}
		mt7921_mcu_sta_key_update(sc, a->ni, a->k);
		a->ni = NULL;
		a->k = NULL;

		sc->sc_setkey_tail = (sc->sc_setkey_tail + 1) %
		    nitems(sc->sc_setkey_arg);
	}

	splx(s);
}

#if NBPFILTER > 0
void
mwx_radiotap_attach(struct mwx_softc *sc)
{
	bpfattach(&sc->sc_drvbpf, &sc->sc_ic.ic_if, DLT_IEEE802_11_RADIO,
	    sizeof(struct ieee80211_frame) + IEEE80211_RADIOTAP_HDRLEN);

	sc->sc_rxtap_len = sizeof sc->sc_rxtapu;
	sc->sc_rxtap.wr_ihdr.it_len = htole16(sc->sc_rxtap_len);
	sc->sc_rxtap.wr_ihdr.it_present = htole32(MWX_RX_RADIOTAP_PRESENT);

	sc->sc_txtap_len = sizeof sc->sc_txtapu;
	sc->sc_txtap.wt_ihdr.it_len = htole16(sc->sc_txtap_len);
	sc->sc_txtap.wt_ihdr.it_present = htole32(MWX_TX_RADIOTAP_PRESENT);
}
#endif

/*
 * Frames are handed to the hardware in 802.11 format. With
 * MT_TXD3_PROTECT_FRAME the MAC encrypts the payload and appends the
 * MIC, but the CCMP header (PN, key id) must already be in the frame:
 * Linux mac80211 inserts it for mt7921 (no GENERATE_IV), OpenBSD iwm
 * does the same. Without it the AP cannot decrypt anything we send.
 */
static struct mbuf *
mwx_tx_insert_ccmp_hdr(struct mbuf *m, struct ieee80211_key *k)
{
	struct ieee80211_frame *wh;
	u_int hdrlen;
	uint8_t *ivp;

	wh = mtod(m, struct ieee80211_frame *);
	hdrlen = ieee80211_get_hdrlen(wh);
	m = m_prepend(m, IEEE80211_CCMP_HDRLEN, M_DONTWAIT);
	if (m == NULL)
		return NULL;
	m = m_pullup(m, hdrlen + IEEE80211_CCMP_HDRLEN);
	if (m == NULL)
		return NULL;
	memmove(mtod(m, uint8_t *),
	    mtod(m, uint8_t *) + IEEE80211_CCMP_HDRLEN, hdrlen);
	ivp = mtod(m, uint8_t *) + hdrlen;
	k->k_tsc++;
	ivp[0] = k->k_tsc;
	ivp[1] = k->k_tsc >> 8;
	ivp[2] = 0;
	ivp[3] = k->k_id << 6 | IEEE80211_WEP_EXTIV;
	ivp[4] = k->k_tsc >> 16;
	ivp[5] = k->k_tsc >> 24;
	ivp[6] = k->k_tsc >> 32;
	ivp[7] = k->k_tsc >> 40;
	return m;
}

// Modified 2026-10-25: bounded connection-management diagnostics. Read
// fixed headers only with mbuf_copydata; never log SSIDs, keys or data payloads.
static void
mwx_join_frame_log(struct mwx_softc *sc, struct mbuf *m, const char *direction)
{
    if (!sc || !m || sc->sc_join_frame_logs >= 64) return;
    uint8_t h[30] = {};
    size_t n = mbuf_pkthdr_len(m);
    if (n < 24 || mbuf_copydata(m, 0, 24, h) != 0 || (h[0] & 0x0f) != 0)
        return;
    uint8_t subtype = h[0] & 0xf0;
    if (subtype != 0x00 && subtype != 0x10 && subtype != 0x20 &&
        subtype != 0x30 && subtype != 0xb0 && subtype != 0xa0 && subtype != 0xc0)
        return;
    int auth_alg = -1, auth_seq = -1, status = -1, reason = -1, aid = -1;
    // Protected/ordered management frames have a different fixed-field layout.
    if (!(h[1] & 0xc0)) {
        if ((subtype == 0xa0 || subtype == 0xc0) && n >= 26 &&
            mbuf_copydata(m, 24, 2, h + 24) == 0)
            reason = h[24] | (h[25] << 8);
        else if ((subtype == 0xb0 || subtype == 0x10 || subtype == 0x30) &&
            n >= 30 && mbuf_copydata(m, 24, 6, h + 24) == 0) {
            status = h[28] | (h[29] << 8);
            if (subtype == 0xb0) {
                auth_alg = h[24] | (h[25] << 8);
                auth_seq = h[26] | (h[27] << 8);
            } else {
                status = h[26] | (h[27] << 8);
                aid = (h[28] | (h[29] << 8)) & 0x3fff;
            }
        }
    }
    ++sc->sc_join_frame_logs;
    MWX_DEV_LOG(sc, "[SP5] join %s state=%d subtype=%02x len=%zu "
        "alg=%d auth_seq=%d status=%d reason=%d aid=%d "
        "da=%02x:%02x:%02x:%02x:%02x:%02x sa=%02x:%02x:%02x:%02x:%02x:%02x "
        "bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
        direction, sc->sc_ic.ic_state, subtype, n, auth_alg, auth_seq, status, reason, aid,
        h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15],
        h[16], h[17], h[18], h[19], h[20], h[21]);
}

int
mwx_tx(struct mwx_softc *sc, struct mbuf *m, struct ieee80211_node *ni)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mwx_txwi *mt;
	struct mt76_txwi *txp;
	int rv, swcrypt = 0;
    mwx_join_frame_log(sc, m, "TX");

	{
		struct ieee80211_frame *pwh = mtod(m, struct ieee80211_frame *);

		if (pwh->i_fc[1] & IEEE80211_FC1_PROTECTED) {
			struct ieee80211_key *k =
			    ieee80211_get_txkey(&sc->sc_ic, pwh, ni);
			static uint32_t ccmp_log_count;

			if (k->k_flags & IEEE80211_KEY_SWCRYPTO) {
				m = ieee80211_encrypt(&sc->sc_ic, m, k);
				if (m == NULL)
					return ENOBUFS;
				swcrypt = 1;
				if (ccmp_log_count < 8) {
					MWX_DEV_LOG(sc, "tx sw encrypt k_id=%d cipher=%d pn=%llu len=%zu\n",
					    k->k_id, k->k_cipher,
					    (unsigned long long)k->k_tsc,
					    mbuf_pkthdr_len(m));
					ccmp_log_count++;
				}
			} else if (k->k_cipher == IEEE80211_CIPHER_CCMP) {
				m = mwx_tx_insert_ccmp_hdr(m, k);
				if (m == NULL)
					return ENOBUFS;
				if (ccmp_log_count < 8) {
					MWX_DEV_LOG(sc, "tx ccmp hdr k_id=%d pn=%llu len=%zu\n",
					    k->k_id, (unsigned long long)k->k_tsc,
					    mbuf_pkthdr_len(m));
					ccmp_log_count++;
				}
			}
		}
	}

	if ((mt = mwx_txwi_get(sc)) == NULL) {
		m_freem(m);
		return ENOBUFS;
	}
	/* XXX DMA memory access without BUS_DMASYNC_PREWRITE */
	txp = mt->mt_desc;
	memset(txp, 0, sizeof(*txp));
	mt7921_mac_write_txwi(sc, m, ni, txp);
	/* Already encrypted in software: the MAC must not encrypt again. */
	if (swcrypt)
		txp->txwi[3] &= ~htole32(MT_TXD3_PROTECT_FRAME);

	rv = mwx_txwi_enqueue(sc, mt, m);
	if (rv != 0) {
		/* Mapping failed before ownership reached the TXWI. */
		m_freem(m);
		mwx_txwi_put(sc, mt);
		return rv;
	}

	static uint32_t tx_log_count;
	if (tx_log_count < 32) {
		MWX_DEV_LOG(sc, "tx frame wcid=%u pid=%d len=%zu\n",
		    mn->wcid, mt->mt_idx, mbuf_pkthdr_len(m));
		MWX_DEV_LOG(sc,
		    "txwi %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    txp->txwi[0], txp->txwi[1], txp->txwi[2], txp->txwi[3],
		    txp->txwi[4], txp->txwi[5], txp->txwi[6], txp->txwi[7]);
		MWX_DEV_LOG(sc,
		    "tx desc msdu=%u/%u/%u/%u len=%u/%u/%u/%u\n",
		    txp->msdu_id[0], txp->msdu_id[1], txp->msdu_id[2],
		    txp->msdu_id[3], txp->ptr[0].len0, txp->ptr[0].len1,
		    txp->ptr[1].len0, txp->ptr[1].len1);
		tx_log_count++;
	}

	rv = mwx_dma_txwi_enqueue(sc, &sc->sc_txq, mt);
	if (rv != 0) {
		mwx_txwi_put(sc, mt);
		return rv;
	}
#ifdef AIRPORT_WCL
	{
		/* Per-AC TX count for airportd link statistics. */
		struct ieee80211_frame *dwh = mtod(m, struct ieee80211_frame *);
		uint8_t fc0 = dwh->i_fc[0];

		if ((fc0 & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
		    !(fc0 & IEEE80211_FC0_SUBTYPE_NODATA))
			++sc->sc_ic.ic_wcl_tx_packets[ieee80211_has_qos(dwh) ?
			    ieee80211_wcl_ac(ieee80211_get_qos(dwh) &
			    IEEE80211_QOS_TID) : EDCA_AC_BE];
	}
#endif
	return 0;
}

#ifdef MTK_AWDL_RX_DIAG
/* Observe only frames already delivered by firmware. Never change filters,
 * retain packets, or expose peer addresses/payloads in registry diagnostics. */
static void
mwx_awdl_rx_diag(struct mwx_softc *sc, mbuf_t m)
{
    uint8_t h[29];
    size_t n = mbuf_pkthdr_len(m);
    if (n < 24 || mbuf_copydata(m, 0, 24, h) != 0)
        return;
    if ((h[0] & 0x0f) != 0) /* protocol version 0, management */
        return;
    ++sc->sc_diag_mgmt;
    bool match = false;
    if ((h[0] & 0xf0) == 0xd0) { /* Action */
        ++sc->sc_diag_action;
        /* Protected or ordered headers need different decoding: skip them. */
        if (!(h[1] & 0xc0) && n >= sizeof(h) &&
            mbuf_copydata(m, 0, sizeof(h), h) == 0 &&
            h[24] == 127 && h[25] == 0 && h[26] == 0x17 &&
            h[27] == 0xf2 && h[28] == 8) {
            ++sc->sc_diag_awdl;
            match = true;
        }
    }
    /* Publish on first frame, powers of two, or an AWDL signature match. */
    if (match || !(sc->sc_diag_mgmt & (sc->sc_diag_mgmt - 1))) {
        auto iface = sc->sc_ic.ic_if.iface;
        if (iface != NULL) {
            iface->setProperty("MtkRxDiagMgmt", sc->sc_diag_mgmt, 64);
            iface->setProperty("MtkRxDiagAction", sc->sc_diag_action, 64);
            iface->setProperty("MtkRxDiagAwdlSignature", sc->sc_diag_awdl, 64);
        }
    }
}
#endif

#include "MtkAmsduRx.hpp"

static IOReturn
mwx_rx_host_flush_action(OSObject *, void *arg, void *, void *, void *)
{
    auto sc = (struct mwx_softc *)arg;
    mwx_amsdu_flush_locked(sc);
    struct mwx_queue *queues[] = {&sc->sc_rxq, &sc->sc_rxmcuq, &sc->sc_rxfwdlq};
    for (auto q : queues) {
        if (q->mq_partial) m_freem(q->mq_partial);
        q->mq_partial = q->mq_partial_tail = NULL;
        q->mq_partial_discard = false;
        q->mq_rx_frame_segs = 0;
    }
    return kIOReturnSuccess;
}

static void
mwx_amsdu_flush(struct mwx_softc *sc)
{
    /* Task callbacks run outside the IRQ work loop; serialize host ownership
     * cleanup with RX before freeing any partial reconstruction. */
    if (_fCommandGate)
        _fCommandGate->runAction(mwx_rx_host_flush_action, sc);
    else
        mwx_rx_host_flush_action(NULL, sc, NULL, NULL, NULL);
}


/*
 * 0.4.46：固件 RX 头翻译（对齐 Windows/MTK 官方驱动的 decap offload）。
 * 翻译帧是以太网封装（dst/src/type + payload），固件已解密、已重排。
 * net80211 只吃 802.11，这里反向重建：FromDS 数据头 + LLC/SNAP。
 * 只处理 SNAP 型（type>1500，IP 网络全部如此）；802.3 长度型按帧丢弃计数。
 */
static struct mbuf *
mwx_rx_rebuild_80211(struct mwx_softc *sc, struct mbuf *m)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_frame *wh;
	uint8_t eth[14];
	uint16_t type;
	static const uint8_t llcsnap[6] = { 0xaa, 0xaa, 0x03, 0, 0, 0 };

	if ((m = m_pullup(m, 14)) == NULL)
		return NULL;
	memcpy(eth, mtod(m, void *), 14);
	type = (eth[12] << 8) | eth[13];
	if (type <= 1500) {
		/* 802.3 长度字段，不走 SNAP；数量极少，直接放弃该帧 */
		m_freem(m);
		return NULL;
	}
	/*
	 * 0.4.53 修复：必须「先剥以太网头，再在前面加 802.11 头」。
	 * 0.4.46-0.4.52 的顺序反了：先 m_prepend(32) 再 m_adj(14)，
	 * 而 m_adj 只从 mbuf 开头剥 —— 剥掉的是 802.11 头的前 14 字节
	 * （fc/dur/addr1 全部丢），整帧前移 14 字节错位。net80211 收到
	 * 的是垃圾，表现为「重建零失败、翻译帧计数正常，但零流量」。
	 *
	 * 0.4.55：重建为 **QoS data 帧**（带 QoS Control，TID=0）。非 QoS
	 * 重建帧让 net80211 走不了 BA/QoS 快路径，实测 AP 只发 1.03
	 * MPDU/PPDU、空口 99% 空闲。QoS 化后再看聚合是否恢复。
	 */
	m_adj(m, 14);
	m = m_prepend(m, sizeof(struct ieee80211_frame) + 2 + 8, MBUF_DONTWAIT);
	if (m == NULL)
		return NULL;
	wh = mtod(m, struct ieee80211_frame *);
	memset(wh, 0, sizeof(*wh) + 2);		/* 24 字节头 + 2 字节 QoS */
	wh->i_fc[0] = IEEE80211_FC0_VERSION_0 | IEEE80211_FC0_TYPE_DATA |
	    IEEE80211_FC0_SUBTYPE_QOS;
	wh->i_fc[1] = IEEE80211_FC1_DIR_FROMDS;   /* 固件已解密：不置保护位 */
	IEEE80211_ADDR_COPY(wh->i_addr1, eth);        /* DA = 我们 */
	IEEE80211_ADDR_COPY(wh->i_addr2, ic->ic_bss->ni_bssid);
	IEEE80211_ADDR_COPY(wh->i_addr3, eth + 6);    /* SA = 原发送方 */
	/*
	 * 真实序列号已被固件消费（RXD 里只有 8 bit 速率向量序号，不是
	 * MAC 序号）。按 TID 维护单调计数，片段位恒 0。
	 */
	{
		uint8_t tid = 0;	/* BE，与默认 QoS Control 一致 */
		uint16_t seq = (uint16_t)(sc->sc_rx_tid_seq[tid]++ & 0xfff) << 4;

		wh->i_seq[0] = seq & 0xff;
		wh->i_seq[1] = seq >> 8;
		{
			uint8_t *qos = (uint8_t *)wh + sizeof(*wh);
			uint8_t *llc = qos + 2;

			qos[0] = tid & 0xf;	/* ACK policy = normal, AMSDU = 0 */
			qos[1] = 0;
			memcpy(llc, llcsnap, 6);
			llc[6] = eth[12];
			llc[7] = eth[13];
		}
	}
	return m;
}

void
mwx_rx(struct mwx_softc *sc, struct mbuf *m, struct mbuf_list *ml)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct ieee80211_node *ni;
	struct ieee80211_frame *wh;
	struct ieee80211_rxinfo rxi = { 0 };
	int rv;

	rv = mt7921_mac_fill_rx(sc, m, &rxi);
	if (rv != 0) {
		if (sc->sc_rx_fill_fail < 32) {
			MWX_DEV_LOG(sc,
			    "rx fill failed rv=%d len=%zu fail_count=%u\n",
			    rv, mbuf_len(m), sc->sc_rx_fill_fail + 1);
		}
		sc->sc_rx_fill_fail++;
		ifp->if_ierrors++;
		m_freem(m);
		return;
	}

	int was_tr = (sc->sc_rx_frame_trans != 0);

	if (sc->sc_rx_frame_trans) {
		sc->sc_rx_frame_trans = 0;
		sc->sc_rx_rebuild_calls++;
		m = mwx_rx_rebuild_80211(sc, m);
		if (m == NULL) {
			sc->sc_rx_hdrtrans_bad++;
			ifp->if_ierrors++;
			return;
		}
	}
#ifdef MTK_AWDL_RX_DIAG
	mwx_awdl_rx_diag(sc, m);
#endif

	wh = mtod(m, struct ieee80211_frame *);
    /* Whole MPDUs keep their A-MSDU bit until software BA/replay processing.
     * If firmware still deaggregates, reconstruct before that decision. */
    if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA &&
        ieee80211_has_qos(wh) &&
        ((ieee80211_get_qos(wh) & IEEE80211_QOS_AMSDU) || sc->sc_rx_amsdu_format)) {
        m = mwx_amsdu_rx_join(sc, m, &rxi, sc->sc_rx_amsdu_format);
        if (!m) return; /* held for completion, or rejected; ownership consumed */
        ++sc->sc_rx_amsdu_frames;
        wh = mtod(m, struct ieee80211_frame *);
    }
    mwx_join_frame_log(sc, m, "RX");
	/* 0.4.57：记录 RSSI（判断 1 空间流是信号不足还是固件决策） */
	if (rxi.rxi_rssi < 0)
		sc->sc_last_rssi = rxi.rxi_rssi;
	/* 0.4.50：交付分桶 + 非翻译 data 帧取样（fc/rxd2/len） */
	{
		uint8_t fct = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;

		if (fct == IEEE80211_FC0_TYPE_MGT)
			sc->sc_rx_deliv_mgmt++;
		else if (fct == IEEE80211_FC0_TYPE_DATA) {
			if (was_tr) {
				sc->sc_rx_deliv_tr_data++;
				if (sc->sc_rx_deliv_tr_data <= 8) {
					int si = sc->sc_rx_deliv_tr_data - 1;

					sc->sc_rx_tr_smp[si][0] = wh->i_fc[0];
					sc->sc_rx_tr_smp[si][1] = wh->i_fc[1];
					sc->sc_rx_tr_smp[si][2] =
					    (uint32_t)mbuf_len(m);
				}
			} else {
				sc->sc_rx_deliv_pl_data++;
				if (sc->sc_rx_deliv_pl_data <= 8) {
					int si = sc->sc_rx_deliv_pl_data - 1;

					sc->sc_rx_pl_smp[si][0] = wh->i_fc[0];
					sc->sc_rx_pl_smp[si][1] = wh->i_fc[1];
					sc->sc_rx_pl_smp[si][2] = sc->sc_last_rxd2;
					sc->sc_rx_pl_smp[si][3] =
					    (uint32_t)mbuf_len(m);
				}
			}
		}
	}
	if (sc->sc_rx_delivered < 32) {
		uint8_t type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
		uint8_t subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;

		MWX_DEV_LOG(sc,
		    "rx frame delivered type=0x%02x subtype=0x%02x chan=%u rssi=%d len=%zu\n",
		    type, subtype, rxi.rxi_chan, rxi.rxi_rssi, mbuf_len(m));
	}
	{
		static uint32_t rx_run_log_count;
		uint8_t type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
		uint8_t subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;

		if (rx_run_log_count < 48 &&
		    (type == IEEE80211_FC0_TYPE_DATA ||
		    (ic->ic_state == IEEE80211_S_RUN &&
		    (rxi.rxi_flags & IEEE80211_RXI_HWDEC)))) {
			MWX_DEV_LOG(sc,
			    "rx run frame state=%d fc=%02x/%02x type=0x%02x subtype=0x%02x rxi_flags=0x%x chan=%u rssi=%d len=%zu a1=%s%s rxd1=0x%08x rxd2=0x%08x wlan_idx=%u\n",
			    ic->ic_state, wh->i_fc[0], wh->i_fc[1], type, subtype,
			    rxi.rxi_flags, rxi.rxi_chan, rxi.rxi_rssi, mbuf_len(m),
			    ether_sprintf(wh->i_addr1),
			    IEEE80211_IS_MULTICAST(wh->i_addr1) ? " (group)" : "",
			    sc->sc_last_rxd1, sc->sc_last_rxd2,
			    sc->sc_last_rxd1 & MT_RXD1_NORMAL_WLAN_IDX_MASK);
			rx_run_log_count++;
		}
	}
	sc->sc_rx_delivered++;

#if NBPFILTER > 0
	if (__predict_false(sc->sc_drvbpf != NULL)) {
		struct mwx_rx_radiotap_header *tap = &sc->sc_rxtap;
		uint32_t tsf_lo, tsf_hi;
		/* get timestamp (low and high 32 bits) */
		tsf_hi = 0;
		tsf_lo = 0;
		tap->wr_tsft = htole64(((uint64_t)tsf_hi << 32) | tsf_lo);
		tap->wr_flags = 0;
		tap->wr_rate = 2;	/* XXX */
		tap->wr_chan_freq =
		    htole16(ic->ic_channels[rxi.rxi_chan].ic_freq);
		tap->wr_chan_flags =
		    ic->ic_channels[rxi.rxi_chan].ic_flags;
		tap->wr_dbm_antsignal = rxi.rxi_rssi;
		bpf_mtap_hdr(sc->sc_drvbpf, tap, sc->sc_rxtap_len, m,
		    BPF_DIRECTION_IN);
	}
#endif

	/* grab a reference to the source node */
	ni = ieee80211_find_rxnode(ic, wh);

	if (ic->ic_max_rssi && rxi.rxi_rssi < 0)
		rxi.rxi_rssi = mwx_dbm_to_rssi(rxi.rxi_rssi);

	/* send the frame to the 802.11 layer */
	ieee80211_inputm(ifp, m, ni, &rxi, ml);

	/* node is no longer needed */
	ieee80211_release_node(ic, ni);
}

int
mwx_count_nodes(struct ieee80211com *ic)
{
	struct ieee80211_node *ni;
	int count = 0;

	RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree)
		count++;
	return count;
}

/*
 * Driver specific functions.
 */
/* A firmware STOP_DMA is an actionable failure, not a traffic timeout.
 * Queue the existing full WFSYS recovery on the work queue. Do not reset
 * hardware or free DMA-owned packets from the interrupt handler.
 * MT7922 retains TX BA and reduces the pending-token budget on a RUN
 * failure. This is an experiment, not proof that queue depth caused SER. */
static void
mwx_fw_stop(struct mwx_softc *sc, uint32_t status)
{
    if (!(status & (MT_MCU_CMD_STOP_DMA | MT_MCU_CMD_STOP_DMA_FW_RELOAD)) ||
        !sc->sc_fw_loaded || sc->sc_resetting || sc->sc_detaching ||
        sc->sc_quiescing || sc->sc_suspended || sc->sc_fw_stop_pending)
        return;
    ++sc->sc_ser_events;
    sc->sc_ser_last_status = status;
    sc->sc_ser_tx_busy = 0;
    if (sc->sc_txwi.mt_data)
        for (unsigned i = 0; i < sc->sc_txwi.mt_count; i++)
            sc->sc_ser_tx_busy += !!sc->sc_txwi.mt_data[i].mt_busy;
    sc->sc_ser_ring_free = mwx_dma_free_slots(&sc->sc_txq);
    sc->sc_fw_stop_pending = true;
    /* 0.4.58：减半底线从 32 提到 128 —— 原本降到 32 会让上传彻底残废，
     * 那正是"上行从 49 衰减到 5 Mbps"的另一半原因。 */
    if (sc->sc_hwtype == MWX_HW_MT7922 &&
        sc->sc_ic.ic_state == IEEE80211_S_RUN && smtw_tune.txba &&
        smtw_tx_pending_limit > 128) {
        unsigned lower = smtw_tx_pending_limit / 2;
        smtw_tx_pending_limit = lower < 128 ? 128 : lower;
        ++sc->sc_tx_budget_reductions;
    }
    MWX_DEV_LOG(sc, "[SP21] firmware stop status=0x%08x recovery=%u "
        "busy=%u ring_free=%u txba=%d pending_limit=%u reductions=%u; queue full reset\n",
        status, sc->sc_ser_events, sc->sc_ser_tx_busy, sc->sc_ser_ring_free,
        smtw_tune.txba, smtw_tx_pending_limit, sc->sc_tx_budget_reductions);
    mwx_reset(sc);
}

int
mwx_intr(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	uint32_t intr, intr_sw;
    if (sc == NULL || sc->sc_suspended || !sc->sc_memh || sc->sc_intr_active)
        return 0;
    sc->sc_intr_active = true;
    struct InterruptExit { mwx_softc *sc; ~InterruptExit() { sc->sc_intr_active = false; } } exit{sc};
	uint32_t mask = sc->sc_intr_mask;
	static uint32_t intr_log_count;
	static uint32_t intr_unhandled_log_count;

	int round = 0;

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA);
    if (intr == 0xffffffff) return 0;
	sc->sc_intr_count++;
	if ((intr & mask) == 0) {
		mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);
		return 0;
	}

again:

	/* TODO power management */
//	mt76_connac_pm_ref(&dev->mphy, &dev->pm);

	if (intr_log_count < 16) {
		MWX_DEV_LOG(sc, "interrupt status=0x%08x mask=0x%08x\n",
		    intr, mask);
		intr_log_count++;
	}

	if (intr & ~mask && intr_unhandled_log_count < 16) {
		printf("%s: unhandled interrupt %08x\n", DEVNAME(sc),
		    intr & ~mask);
		intr_unhandled_log_count++;
	}
	/* ack interrupts */
	intr &= mask;
	mwx_write(sc, MT_WFDMA0_HOST_INT_STA, intr);

	if (intr & MT_INT_MCU_CMD) {
		intr_sw = mwx_read(sc, MT_MCU_CMD);
		if (intr_log_count < 16 ||
		    (intr_sw & MT_MCU_CMD_ERROR_MASK) != 0)
			MWX_DEV_LOG(sc, "mcu interrupt status=0x%08x%s\n", intr_sw,
			    (intr_sw & MT_MCU_CMD_ERROR_MASK) ?
			    " (firmware error/SER)" : "");
		/* ack MCU2HOST_SW_INT_STA */
		mwx_write(sc, MT_MCU_CMD, intr_sw);
		mwx_fw_stop(sc, intr_sw);
		if (intr_sw & MT_MCU_CMD_WAKE_RX_PCIE)
			intr |= MT_INT_RX_DONE_DATA;
	}

	if (intr & MT_INT_TX_DONE_ALL)
		mwx_dma_tx_done(sc);

	if (intr & MT_INT_RX_DONE_WM)
		mwx_dma_rx_done(sc, &sc->sc_rxfwdlq);
	if (intr & MT_INT_RX_DONE_WM2)
		mwx_dma_rx_done(sc, &sc->sc_rxmcuq);
	if (intr & MT_INT_RX_DONE_DATA) {
		sc->sc_rxdata_done_count++;
		mwx_dma_rx_done(sc, &sc->sc_rxq);
	}

	/* TODO power management */
//	mt76_connac_pm_unref(&dev->mphy, &dev->pm);

	/*
	 * RZ616: MSI is edge triggered. Events that arrive while
	 * HOST_INT_ENA is 0 leave STA set without a new MSI, and the
	 * rings then wedge forever (intr counter frozen, sta != 0).
	 * Drain STA before re-enabling.
	 */
	intr = mwx_read(sc, MT_WFDMA0_HOST_INT_STA) & mask;
	if (intr != 0 && ++round < 8)
		goto again;

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, mask);

	return 1;
}

static IOReturn
mwx_intr_rescue_action(OSObject *owner, void *arg0, void *arg1,
    void *arg2, void *arg3)
{
	mwx_intr(arg0);
	return kIOReturnSuccess;
}

/* Run mwx_intr on the interrupt work loop when an MSI got lost. */
static void
mwx_intr_rescue(struct mwx_softc *sc)
{
	pci_intr_handle_t ih = (pci_intr_handle_t)sc->sc_ih;

	if (ih == NULL || ih->workloop == NULL)
		return;
	ih->workloop->runAction(mwx_intr_rescue_action, ih, sc);
}

int
mwx_boot_mark(struct mwx_softc *sc, uint8_t stage, uint32_t err)
{
	/*
	 * 启动黑匣子。发布点必须选注册表里从一开始就存在的对象：
	 * ic_if.iface 在 preinit/attach 阶段还是 NULL（0.4.41 的 SP90
	 * 全部落空就是这个原因），gMwxHal 是纯 OSObject 没有注册表
	 * 节点，只有 PCI 设备（IORegistryEntry）从 matching 起常驻。
	 * 查询：ioreg -l -w0 | grep SP90（不依赖节点名）。
	 */
	struct ieee80211com *ic = &sc->sc_ic;
	auto iface = ic->ic_if.iface;
	sc->sc_boot_stage = stage;
	sc->sc_boot_err = err;
	/*
	 * macOS 27 修复：init 持锁上下文中调用 setProperty() 会卡死（IORegistry 锁死锁）。
	 * 默认不发布到注册表，仅保留内存变量；需要时用 boot-arg mtk_bootmark=1 恢复。
	 */
	{ int bm=0;
	  if (iface == NULL || !(PE_parse_boot_argn("mtk_bootmark", &bm, sizeof(bm)) && bm))
		return 0;
	}
	if (sc->sc_regdev != NULL) {
		sc->sc_regdev->setProperty("SP90BootStage", (uint64_t)stage, 8);
		sc->sc_regdev->setProperty("SP90BootErr", (uint64_t)err, 32);
	}
	if (iface != NULL) {
		iface->setProperty("SP90BootStage", (uint64_t)stage, 8);
		iface->setProperty("SP90BootErr", (uint64_t)err, 32);
	}
	return 0;
}

int
mwx_preinit(struct mwx_softc *sc)
{
	mwx_boot_mark(sc, 1, 0);
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	int rv, i;
	uint8_t chan;

	MWX_DEV_LOG(sc, "preinit start fw_loaded=%d\n", sc->sc_fw_loaded);
	MXMARK("preinit:start");

	{
		int dms = 0;
		if (PE_parse_boot_argn("mtk_delayms", &dms, sizeof(dms)) && dms > 0 &&
		    dms <= 60000) {
			printf("SimpleMtkWlan-mwx: delaying init %d ms (mtk_delayms)\n", dms);
			IOSleep(dms);
		}
	}
	rv = mwx_init_hardware(sc);
	if (rv == MWX_GATE_STOP)
		return rv;
	if (rv != 0 && !sc->sc_force_fw_reload) {
		/*
		 * 0.5.19: 热重启后 MCU 里那份固件还在跑，N9_RDY 置着，
		 * 于是 mwx_load_firmware() 走"已经下载过"直接返回，跳过
		 * 下载，接着拿这份陈旧的固件去查 NIC capability，得到
		 *
		 *   firmware already downloaded status=0x00000003
		 *   GET_NIC_CAPAB response size error
		 *   MCU init NIC capability failed error=22
		 *
		 * 和 mwx_init() 里那段注释记录的是同一个症状，但那次兜底
		 * 在 mac enable 阶段，attach 走的是 preinit，覆盖不到，
		 * 结果整个驱动起不来。这里补一次同样的兜底：忽略陈旧的
		 * N9_RDY，WFSYS 复位后强制重下固件（mwx_init_hardware 开头
		 * 就是 mwx_dma_reset(1)，含 WFSYS 复位）。
		 */
		MWX_DEV_LOG(sc, "preinit hardware init failed error=%d, "
		    "forcing fw reload\n", rv);
		sc->sc_force_fw_reload = 1;
		rv = mwx_init_hardware(sc);
		sc->sc_force_fw_reload = 0;
		if (rv == MWX_GATE_STOP)
			return rv;
		if (rv == 0)
			MWX_DEV_LOG(sc, "preinit hardware init retry ok\n");
		else
			MWX_DEV_LOG(sc, "preinit hardware init retry failed "
			    "error=%d\n", rv);
	}
	if (rv != 0) {
		MWX_DEV_LOG(sc, "preinit hardware init failed error=%d\n", rv);
		mwx_boot_mark(sc, 2, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "preinit hardware init ok\n");
	MXGATE_RV(70, "preinit: after init_hardware", MWX_GATE_STOP);
	mwx_boot_mark(sc, 3, 0);

	if ((rv = mwx_mcu_set_deep_sleep(sc, 1)) != 0) {
		MWX_DEV_LOG(sc, "preinit deep sleep enable failed error=%d\n", rv);
		mwx_boot_mark(sc, 4, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "preinit deep sleep enabled\n");
	MXGATE_RV(71, "preinit: after deep_sleep(1)", MWX_GATE_STOP);
	mwx_boot_mark(sc, 5, 0);

	ic->ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
	ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
	MWX_DEV_LOG(sc, "preinit capability 2ghz=%d 5ghz=%d 6ghz=%d streams=%u antenna_mask=0x%x\n",
	    sc->sc_capa.has_2ghz, sc->sc_capa.has_5ghz,
	    sc->sc_capa.has_6ghz, sc->sc_capa.num_streams,
	    sc->sc_capa.antenna_mask);

	if (sc->sc_capa.has_2ghz) {
		for (i = 0; i < MWX_NUM_2GHZ_CHANNELS; i++) {
			chan = mwx_channels_2ghz[i];
			ic->ic_channels[chan].ic_freq =
			    ieee80211_ieee2mhz(chan, IEEE80211_CHAN_2GHZ);
			ic->ic_channels[chan].ic_flags =
			    IEEE80211_CHAN_CCK | IEEE80211_CHAN_OFDM |
			    IEEE80211_CHAN_DYN | IEEE80211_CHAN_2GHZ |
			    IEEE80211_CHAN_HT20;
			/* TODO 40 MHz and 11ac flags */
		}

	}
	if (sc->sc_capa.has_5ghz) {
		ic->ic_sup_rates[IEEE80211_MODE_11A] =
		    ieee80211_std_rateset_11a;
		/* set supported .11a channels */
		for (i = 0; i < MWX_NUM_5GHZ_CHANNELS; i++) {
			chan = mwx_channels_5ghz[i];
			ic->ic_channels[chan].ic_freq =
			    ieee80211_ieee2mhz(chan, IEEE80211_CHAN_5GHZ);
			/*
			 * HT40/VHT80 capable. What is used is decided per
			 * association from the tunables (ic_htcaps CBW20_40,
			 * IEEE80211_F_VHTON) and programmed from ni_chw, not
			 * from these flags (see mwx_bss_chandef()).
			 */
			ic->ic_channels[chan].ic_flags = IEEE80211_CHAN_A |
			    IEEE80211_CHAN_HT20 | IEEE80211_CHAN_HT40 |
			    IEEE80211_CHAN_VHT20 | IEEE80211_CHAN_VHT40 |
			    IEEE80211_CHAN_VHT80;
			/*
			 * Channels that can sit inside a contiguous 160 MHz
			 * block (36-64 / 100-128 / 149-161). This flag only
			 * feeds the capabilities the IO80211 layer reports.
			 */
			if (((chan >= 36 && chan <= 64) ||
			    (chan >= 100 && chan <= 128) ||
			    (chan >= 149 && chan <= 161)))
				ic->ic_channels[chan].ic_flags |=
				    IEEE80211_CHAN_VHT160;
		}
	}
#ifdef NOTYET
	/* TODO support for 6GHz */
	if (sc->sc_capa.has_6ghz) {
		for (i = 0; i < MWX_NUM_6GHZ_CHANNELS; i++) {
		}
	}
#endif

	/*
	 * 0.4.63：按国家码裁剪信道表并标记 DFS。
	 * boot-arg 没给（或给了不认识的国家码）时此函数直接返回，
	 * 保持原来"全信道可用"的行为。
	 */
	mwx_apply_country(sc, mwx_cc_region(sc->sc_alpha2));

	/* HT MCS 0-7 per spatial stream (MT7921 is 2x2). */
	memset(ic->ic_sup_mcs, 0, sizeof(ic->ic_sup_mcs));
	for (i = 0; i < sc->sc_capa.num_streams && i < 2; i++)
		ic->ic_sup_mcs[i] = 0xff;
	if (sc->sc_capa.num_streams == 0)
		ic->ic_sup_mcs[0] = 0xff;
	ic->ic_tx_mcs_set = IEEE80211_TX_MCS_SET_DEFINED;

	/* Configure channel information obtained from firmware. */
	ieee80211_channel_init(ifp);
	MWX_DEV_LOG(sc, "preinit channel table ready\n");

	if (IEEE80211_ADDR_EQ(etheranyaddr, sc->sc_ic.ic_myaddr))
		IEEE80211_ADDR_COPY(ic->ic_myaddr, sc->sc_lladdr);

	/* Configure MAC address. */
	rv = if_setlladdr(ifp, ic->ic_myaddr);
	if (rv)
		printf("%s: could not set MAC address (error %d)\n",
		    DEVNAME(sc), rv);
	else
		MWX_DEV_LOG(sc, "preinit mac address=%s\n",
		    ether_sprintf(ic->ic_myaddr));

	ieee80211_media_init(ifp);

	sc->sc_fw_loaded = 1;
	MWX_DEV_LOG(sc, "preinit complete\n");
	return 0;
}

void
mwx_attach_hook(struct device *self)
{
	struct mwx_softc *sc = (struct mwx_softc *)self;

	MWX_DEV_LOG(sc, "attach hook start\n");
	sc->sc_preinit_error = mwx_preinit(sc);
	MWX_DEV_LOG(sc, "[SP5] attach hook done fw_loaded=%d error=%d\n",
	    sc->sc_fw_loaded, sc->sc_preinit_error);
}

bool
mwx_attach(struct device *parent, struct device *self, void *aux)
{
	struct mwx_softc *sc = (struct mwx_softc *)self;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct pci_attach_args *pa = (struct pci_attach_args *)aux;
	pci_intr_handle_t ih;
	pcireg_t memtype;
	uint32_t hwid, hwrev;
	int error;

	MWX_DEV_LOG(sc, "attach start pci_id=0x%08x vendor=0x%04x product=0x%04x\n",
	    pa->pa_id, PCI_VENDOR(pa->pa_id), PCI_PRODUCT(pa->pa_id));
	MXMARK("attach:entry");
	MXGATE_RV(20, "attach entry", false);
	sc->sc_pc = pa->pa_pc;
	sc->sc_tag = pa->pa_tag;
	sc->sc_dmat = pa->pa_dmat;
	sc->sc_intr_mask = MT_INT_RX_DONE_ALL | MT_INT_TX_DONE_ALL |
	    MT_INT_MCU_CMD;
	if (PCI_PRODUCT(pa->pa_id) == PCI_PRODUCT_MEDIATEK_MT7922 ||
	    PCI_PRODUCT(pa->pa_id) == PCI_PRODUCT_MEDIATEK_RZ616)
		sc->sc_hwtype = MWX_HW_MT7922;
	else
		sc->sc_hwtype = MWX_HW_MT7921;
	MWX_DEV_LOG(sc, "attach hardware type=%s\n",
	    sc->sc_hwtype == MWX_HW_MT7922 ? "MT7922" : "MT7921");

	memtype = pci_mapreg_type(pa->pa_pc, pa->pa_tag, PCI_MAPREG_START);
	if (pci_mapreg_map(pa, PCI_MAPREG_START, memtype, 0,
	    &sc->sc_st, &sc->sc_memh, NULL, &sc->sc_mems, 0)) {
		printf("%s: can't map mem space\n", DEVNAME(sc));
		return false;
	}
	MWX_DEV_LOG(sc, "attach BAR mapped memtype=0x%x size=%zu\n",
	    memtype, (size_t)sc->sc_mems);
	MXMARK("attach:bar-mapped");
	MXGATE_RV(21, "after BAR map", false);

	if (pci_intr_map_msix(pa, 0, &ih) &&
	    pci_intr_map_msi(pa, &ih) &&
	    pci_intr_map(pa, &ih)) {
		printf("%s: can't map interrupt\n", DEVNAME(sc));
		/* HAL detach owns the mapping on failure. */
		return false;
	}
	sc->sc_ih = ih;
	MWX_DEV_LOG(sc, "attach interrupt mapped source=%s\n",
	    pci_intr_string(pa->pa_pc, ih));
	MXMARK("attach:intr-mapped");
	MXGATE_RV(22, "after intr map", false);

	if (mwx_mcu_fw_pmctrl(sc) != 0 ||
	    mwx_mcu_drv_pmctrl(sc) != 0) {
		MWX_DEV_LOG(sc, "attach MCU power control failed\n");
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach MCU power control ok\n");
	MXMARK("attach:mcu-pmctrl");
	MXGATE_RV(23, "after mcu pmctrl", false);

	hwid = mwx_read(sc, MT_HW_CHIPID) & 0xffff;
	hwrev = mwx_read(sc, MT_HW_REV) & 0xff;

	MWX_DEV_LOG(sc, "attach chip id=0x%04x hwrev=0x%02x interrupt=%s\n",
	    hwid, hwrev, pci_intr_string(pa->pa_pc, ih));
	MXMARK("attach:chipid");
	MXGATE_RV(24, "after chipid read", false);

	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE);
	if (mwx_wfsys_reset(sc) != 0) {
		MWX_DEV_LOG(sc, "attach WFSYS reset failed\n");
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach WFSYS reset ok\n");
	MXMARK("attach:wfsys-reset");
	MXGATE_RV(25, "after wfsys reset", false);

	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, 0);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);

	sc->sc_ih = pci_intr_establish(pa->pa_pc, ih, IPL_NET,
	    mwx_intr, sc, DEVNAME(sc));
	if (sc->sc_ih == NULL) {
		sc->sc_ih = ih;
		printf("%s: can't establish interrupt\n", DEVNAME(sc));
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach interrupt established handle=%p\n",
	    (void *)sc->sc_ih);
	MXMARK("attach:intr-established");
	MXGATE_RV(26, "after intr establish", false);

	if ((error = mwx_txwi_alloc(sc, MWX_TXWI_MAX)) != 0) {
		printf("%s: failed to allocate DMA resources %d\n",
		    DEVNAME(sc), error);
		goto fail;
	}
	MXMARK("attach:txwi-alloc");
	MXGATE_RV(27, "after txwi alloc", false);

	if ((error = mwx_dma_alloc(sc)) != 0) {
		printf("%s: failed to allocate DMA resources %d\n",
		    DEVNAME(sc), error);
		goto fail;
	}
	MWX_DEV_LOG(sc, "attach DMA resources ready\n");
	MXMARK("attach:dma-ready");
	MXGATE_RV(28, "after dma alloc", false);

	/* set regulatory domain to '00' */
	sc->sc_alpha2[0] = '0';
	sc->sc_alpha2[1] = '0';
	/*
	 * 0.4.63：允许用 boot-arg 指定监管域（smtw_cc=CN，或 itlwm_cc=CN
	 * 与前端保持一致）。这里先写进 sc_alpha2 —— 它同时被 MCU 的
	 * alpha2 字段和 tx_power TLV 使用，等于把国家码一并交给固件；
	 * 信道表的裁剪在下面的 mwx_apply_country() 里做。
	 */
	{
		char cc[8] = { 0 };

		if (!PE_parse_boot_argn("smtw_cc", cc, sizeof(cc)) ||
		    cc[0] == '\0')
			(void)PE_parse_boot_argn("itlwm_cc", cc, sizeof(cc));
		if (cc[0]) {
			if (cc[0] >= 'a' && cc[0] <= 'z')
				cc[0] -= 'a' - 'A';
			if (cc[1] >= 'a' && cc[1] <= 'z')
				cc[1] -= 'a' - 'A';
			sc->sc_alpha2[0] = cc[0];
			sc->sc_alpha2[1] = cc[1] ? cc[1] : '0';
		}
	}

	ic->ic_phytype = IEEE80211_T_OFDM;	/* not only, but not used */
	ic->ic_opmode = IEEE80211_M_STA;	/* default to BSS mode */
	ic->ic_state = IEEE80211_S_INIT;

	/* Set device capabilities. */
	ic->ic_caps =
	    IEEE80211_C_QOS |		/* WMM, needed for HT rates */
#if NOTYET
	    IEEE80211_C_TX_AMPDU | /* A-MPDU */
	    IEEE80211_C_ADDBA_OFFLOAD | /* device sends ADDBA/DELBA frames */
#endif
	    IEEE80211_C_WEP |		/* WEP */
	    IEEE80211_C_RSN |		/* WPA/RSN */
	    IEEE80211_C_SCANALL |	/* device scans all channels at once */
	    IEEE80211_C_SCANALLBAND |	/* device scans all bands at once */
	    IEEE80211_C_MONITOR |	/* monitor mode supported */
#ifndef IEEE80211_STA_ONLY
	    IEEE80211_C_IBSS |		/* IBSS mode supported */
	    IEEE80211_C_HOSTAP |	/* HostAP mode supported */
	    IEEE80211_C_APPMGT |	/* HostAP power management */
#endif
	    IEEE80211_C_SHSLOT |	/* short slot time supported */
	    IEEE80211_C_SHPREAMBLE;	/* short preamble supported */
	/*
	 * The firmware hardware scan covers both bands in one pass. This
	 * also makes ieee80211_node_choose_bss() prefer a 5 GHz AP of the
	 * same ESS over a stronger 2.4 GHz one (above the 5 GHz RSSI
	 * threshold) instead of picking only by RSSI.
	 */
	ic->ic_caps |= IEEE80211_C_SCANALLBAND;
    if (sc->sc_hwtype == MWX_HW_MT7922 && mwx_amsdu_wanted())
        ic->ic_caps |= IEEE80211_C_AMSDU_IN_AMPDU;

	/*
	 * HT at 20 MHz only for now: the channel and BSS RLM programming
	 * below is 20 MHz, so 40 MHz (CBW20_40/SGI40) stays off.
	 * ic_sup_mcs is filled in mwx_preinit() once the stream count is
	 * known from firmware.
	 */
	ic->ic_htcaps = IEEE80211_HTCAP_SGI20;
	/*
	 * A-MSDU：把 HT Capabilities 的 Maximum A-MSDU Length 置位，表示能收
	 * 7935 字节的 A-MSDU。这是唯一能告诉 AP "可以给我发 A-MSDU" 的字段——
	 * 置 0 时按标准仍表示支持 3839，但多数 AP 只有看到 7935 才真的启用。
	 */
	if (mwx_amsdu_wanted())
		ic->ic_htcaps |= IEEE80211_HTCAP_AMSDU7935;
	/*
	 * 0.4.63：LDPC 与 RX STBC。芯片侧本来就支持（Linux mt7921 同样宣告），
	 * 之前一直没报，AP 就只会在 MCS 较低时用 BCC、也不敢开 STBC 重传。
	 */
	ic->ic_htcaps |= IEEE80211_HTCAP_LDPC |
	    (1 << IEEE80211_HTCAP_RXSTBC_SHIFT);
	ic->ic_htcaps |=
	    (IEEE80211_HTCAP_SMPS_DIS << IEEE80211_HTCAP_SMPS_SHIFT);
	ic->ic_htxcaps = 0;
	ic->ic_txbfcaps = 0;
	ic->ic_aselcaps = 0;
	ic->ic_ampdu_params = (IEEE80211_AMPDU_PARAM_SS_4 | 0x3 /* 64k */);

	/*
	 * VHT。0.4.63 按 Linux mt7921 / YYavicWiFi 的宣告补齐：
	 *  - MAX_MPDU_LENGTH_11454：AP 允许一个 MPDU 里塞到 11.4 KB 的 A-MSDU，
	 *    这是"每 PPDU 载荷"的直接上限（之前 7991 把上限定在 8 KB 以内）。
	 *    超过 8 KB 的帧会跨两个 RX 槽，由 mwx_dma_rx_dequeue 的拼装路径处理。
	 *  - RXLDPC / RXSTBC_1：接收侧 LDPC 与 STBC。
	 *  - SU/MU beamformee + 3 条探测维度：与 HE 侧的 beamformee 宣告保持一致。
	 */
	if (mwx_amsdu_wanted())
		ic->ic_vhtcaps = IEEE80211_VHTCAP_MAX_MPDU_LENGTH_11454;
	else
		ic->ic_vhtcaps = IEEE80211_VHTCAP_MAX_MPDU_LENGTH_3895;
	ic->ic_vhtcaps |=
	    IEEE80211_VHTCAP_SHORT_GI_80 |
	    IEEE80211_VHTCAP_RXLDPC |
	    IEEE80211_VHTCAP_RXSTBC_1 |
	    IEEE80211_VHTCAP_SU_BEAMFORMEE_CAPABLE |
	    IEEE80211_VHTCAP_MU_BEAMFORMEE_CAPABLE |
	    (3 << IEEE80211_VHTCAP_BEAMFORMEE_STS_SHIFT) |
	    (7 << IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT);
	ic->ic_vht_rx_mcs_map = htole16(0xfffa);
	ic->ic_vht_tx_mcs_map = htole16(0xfffa);
	ic->ic_vht_rx_highest = 0;
	ic->ic_vht_tx_highest = 0;

	/* IBSS channel undefined for now. */
	ic->ic_ibss_chan = &ic->ic_channels[1];

	/* HW supports up to 288 STAs in HostAP and IBSS modes */
	ic->ic_max_aid = min(IEEE80211_AID_MAX, MWX_WTBL_STA - 1);

	ic->ic_max_rssi = 100;	/* rxi_rssi is normalized for ni_rssi. */

	ifp->if_softc = sc;
	ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
	ifp->if_ioctl = mwx_ioctl;
	ifp->if_start = mwx_start;
	ifp->if_watchdog = mwx_watchdog;
	memcpy(ifp->if_xname, DEVNAME(sc), IFNAMSIZ);

	/*
	 * HE (802.11ax) has to be decided here, not at association time:
	 * ieee80211_channel_init() is what turns IEEE80211_F_HEON into the
	 * 11AX mode capability, and it runs inside ieee80211_ifattach().
	 * With the flag set the association request carries our HE
	 * capabilities, so an 11ax AP is free to answer with HE PPDUs and
	 * 1024-QAM rates instead of VHT ones.
	 */
	if (mwx_he_wanted()) {
		mwx_he_fill_caps(sc);
		ic->ic_flags |= IEEE80211_F_HEON;
	} else {
		ic->ic_flags &= ~IEEE80211_F_HEON;
	}

	if_attach(ifp);
	ieee80211_ifattach(ifp, gMwxHal->mwxController());
	sc->sc_net_attached = true;
	ieee80211_media_init(ifp);
	MWX_DEV_LOG(sc, "attach net80211 attached caps=0x%x max_aid=%u\n",
	    ic->ic_caps, ic->ic_max_aid);
	MXMARK("attach:net80211");
	MXGATE_RV(29, "after net80211 attach", false);

#if NBPFILTER > 0
	mwx_radiotap_attach(sc);
#endif

	ic->ic_node_alloc = mwx_node_alloc;
	ic->ic_newassoc = mwx_newassoc;
#ifndef IEEE80211_STA_ONLY
	ic->ic_node_leave = mwx_node_leave;
#endif
	ic->ic_bgscan_start = mwx_bgscan;
	ic->ic_bgscan_done = mwx_bgscan_done;
	ic->ic_set_key = mwx_set_key;
	ic->ic_delete_key = mwx_delete_key;
	ic->ic_ampdu_rx_start = mwx_ampdu_rx_start;
	ic->ic_ampdu_rx_stop = mwx_ampdu_rx_stop;
	ic->ic_ampdu_tx_start = mwx_ampdu_tx_start;
	ic->ic_ampdu_tx_stop = mwx_ampdu_tx_stop;

	/* Override 802.11 state transition machine. */
	sc->sc_newstate = ic->ic_newstate;
	ic->ic_newstate = mwx_newstate;

	sc->sc_nswq = taskq_create("mwxns", 1, IPL_NET, 0);
	if (sc->sc_nswq == NULL) {
		printf("%s: can't create task queue\n", DEVNAME(sc));
		goto fail;
	}

	task_set(&sc->sc_newstate_task, mwx_newstate_task, sc, "mwx_newstate");
	task_set(&sc->sc_bgscan_done_task, mwx_bgscan_done_task, sc, "mwx_bgscan");
	task_set(&sc->sc_setkey_task, mwx_setkey_task, sc, "mwx_setkey");
	task_set(&sc->sc_reset_task, mwx_reset_task, sc, "mwx_reset");
	task_set(&sc->sc_scan_task, mwx_end_scan_task, sc, "mwx_scan");
	task_set(&sc->sc_ba_task, mwx_ba_task, sc, "mwx_ba");
	task_set(&sc->sc_reassoc_task, mwx_reassoc_task, sc, "mwx_reassoc");
	task_set(&sc->sc_wcl_ready_task, mwx_wcl_ready_task, sc, "mwx_wcl_ready");
	timeout_set(&sc->sc_reset_to, mwx_reset_timeo, sc);

	/*
	 * We cannot read the MAC address without loading the
	 * firmware from disk. Postpone until mountroot is done.
	 */
	config_mountroot(self, mwx_attach_hook);
    if (!sc->sc_fw_loaded || sc->sc_preinit_error != 0) {
        MWX_DEV_LOG(sc, "[SP5] attach rejected: firmware not ready error=%d\n", sc->sc_preinit_error);
        MXMARK("attach:rejected");
        if (sc->sc_regdev != NULL) {
            sc->sc_regdev->setProperty("SP90BootStage", (uint64_t)30, 8);
            sc->sc_regdev->setProperty("SP90BootErr",
                (uint64_t)(sc->sc_preinit_error & 0xffffffff), 32);
        }
        return false;
    }

	MWX_DEV_LOG(sc, "attach complete\n");
	return true;

fail:
	/* The HAL caller owns partial-attach cleanup through detach(). */
	return false;
}

int
mwx_activate(struct device *self, int act)
{
	/* XXX TODO */
	return 0;
}

#if 0
/* OpenBSD autoconf metadata is replaced by SimpleMtkWlan's IOKit matching path. */
struct cfdriver mwx_cd = {
	NULL, "mwx", DV_IFNET
};

struct cfattach mwx_ca = {
	sizeof(struct mwx_softc), mwx_match, mwx_attach,
	NULL, mwx_activate
};
#endif

void
mwx_reset(struct mwx_softc *sc)
{
	if (!sc->sc_fw_loaded || sc->sc_resetting || sc->sc_detaching || sc->sc_quiescing || sc->sc_suspended)
		return;
	sc->sc_resetting = 1;
	task_add(sc->sc_nswq, &sc->sc_reset_task);
}

void
mwx_reset_timeo(void *arg)
{
	mwx_reset((struct mwx_softc *)arg);
}

void
mwx_reset_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	int rv = ENETDOWN;
	bool ser_recovery = sc->sc_fw_stop_pending;

	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);

	/*
	 * Every reset is a full reload: WFSYS chip reset + firmware
	 * re-download. 0.4.0 relied on the MAC-enable timeout inside
	 * mwx_init() to escalate, but a half-dead firmware can answer
	 * the stale N9_RDY flag yet still never pass traffic, and the
	 * plain mwx_init() then "succeeds" on a chip that is gone.
	 * Forcing the reload here makes the scan watchdog, the silent
	 * death detector and all error paths cost a few seconds and
	 * actually recover. If the interface is not UP the flags stay
	 * cleared so the next power-on init does a preinit anyway.
	 */
	sc->sc_fw_loaded = 0;
	sc->sc_force_fw_reload = 1;
	/* The old firmware is no longer used. Bootstrap MCU commands and
	 * association management frames must be allowed on the new firmware. */
	sc->sc_fw_stop_pending = false;
	if ((ifp->if_flags & (IFF_UP | IFF_RUNNING)) == IFF_UP)
		rv = mwx_init(ifp);
	sc->sc_force_fw_reload = 0;
	sc->sc_resetting = 0;
	sc->sc_coredump_cnt = 0;
	if (ser_recovery) {
		sc->sc_ser_init_error = rv;
		MWX_DEV_LOG(sc, "[SP21] firmware-stop reset init_result=%d "
		    "txba=%d; association still pending\n", rv, smtw_tune.txba);
		mwx_publish_chw_diag(sc, -1);
	}
}

int
mwx_txwi_alloc(struct mwx_softc *sc, int count)
{
	int error, nsegs, i;
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	bus_size_t size = count * sizeof(*q->mt_desc);
	uint32_t addr;

	MWX_DEV_LOG(sc, "txwi alloc start count=%d size=%zu\n",
	    count, (size_t)size);
	LIST_INIT(&q->mt_freelist);
	q->mt_count = count;
	q->mt_inflight = 0;

	error = bus_dmamap_create(sc->sc_dmat, size, 1, size, 0,
	    BUS_DMA_NOWAIT, &q->mt_map);
	if (error != 0) {
		printf("%s: could not create desc TWXI map\n", DEVNAME(sc));
		goto fail;
	}

	{
	/* TXWI 池与描述符环回到 0.4.36 的一致性分配：cached 变体在冷启动时
	 * 会产生多段，而环基址按单段编程 —— 这是 0.4.38/0.4.39 冷启动
	 * Wi-Fi 起不来的直接原因。局部数组防止单段结构被多段覆盖。 */
	bus_dma_segment_t tsegs[8];
	error = bus_dmamem_alloc(sc->sc_dmat, size, PAGE_SIZE, 0,
	    tsegs, 8, &nsegs, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not allocate TWXI memory\n", DEVNAME(sc));
		goto fail;
	}
	if (nsegs != 1) {
		printf("%s: TXWI pool is %u segments, need 1\n",
		    DEVNAME(sc), nsegs);
		(void)bus_dmamem_free(sc->sc_dmat, tsegs, nsegs);
		error = ENOMEM;
		goto fail;
	}
	q->mt_seg = tsegs[0];
	}

	error = bus_dmamem_map(sc->sc_dmat, &q->mt_seg, nsegs, size,
	    (void **)&q->mt_desc, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: can't map desc DMA memory\n", DEVNAME(sc));
		goto fail;
	}

	error = bus_dmamap_load(sc->sc_dmat, q->mt_map, q->mt_desc,
	    size, NULL, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not load desc DMA map\n", DEVNAME(sc));
		goto fail;
	}

	addr = q->mt_map->dm_segs[0].ds_addr;

	q->mt_data = (struct mwx_txwi *)mallocarray(count, sizeof(*q->mt_data),
	    M_DEVBUF, M_NOWAIT | M_ZERO);
	if (q->mt_data == NULL) {
		printf("%s: could not allocate soft data\n", DEVNAME(sc));
		error = ENOMEM;
		goto fail;
	}

	for (i = 0; i < count; i++) {
		q->mt_data[i].mt_idx = i;
		q->mt_data[i].mt_desc = &q->mt_desc[i];
		q->mt_data[i].mt_addr = addr + i * sizeof(*q->mt_desc);
		error = bus_dmamap_create(sc->sc_dmat, MT_TXD_LEN_MASK,
		    MT_MAX_SCATTER, MT_TXD_LEN_MASK, 0, BUS_DMA_NOWAIT,
		    &q->mt_data[i].mt_map);
		if (error != 0) {
			printf("%s: could not create data DMA map\n",
			    DEVNAME(sc));
			goto fail;
		}
	}

	for (i = count - 1; i >= MT_PACKET_ID_FIRST; i--) {
		LIST_INSERT_HEAD(&q->mt_freelist, &q->mt_data[i], mt_entry);
		q->mt_data[i].mt_inlist = 1;
	}

	MWX_DEV_LOG(sc, "txwi alloc ok count=%d dma=0x%08x\n", count, addr);
	return 0;

fail:
	MWX_DEV_LOG(sc, "txwi alloc failed error=%d\n", error);
	mwx_txwi_free(sc);
	return error;
}

void
mwx_txwi_free(struct mwx_softc *sc)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;

	if (q->mt_data != NULL) {
		int i;
		for (i = 0; i < q->mt_count; i++) {
			struct mwx_txwi *mt = &q->mt_data[i];
			bus_dmamap_destroy(sc->sc_dmat, mt->mt_map);
			m_freem(mt->mt_mbuf);
			if (mt->mt_inlist)
				LIST_REMOVE(mt, mt_entry);
		}
		free(q->mt_data, M_DEVBUF, q->mt_count * sizeof(*q->mt_data));
	}

	if (q->mt_desc != NULL) {
		bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0,
			q->mt_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, q->mt_map);
	}

	/*
	 * XXX TODO this is probably not correct as a check, should use
	 * some state variable bitfield to decide which steps need to be run.
	 */
	if (q->mt_seg.ds_len != 0)
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mt_desc,
			q->mt_count * sizeof(*q->mt_desc));
	if (q->mt_seg.ds_len != 0)
		bus_dmamem_free(sc->sc_dmat, &q->mt_seg, 1);
	if (q->mt_map) bus_dmamap_destroy(sc->sc_dmat, q->mt_map);

	memset(q, 0, sizeof(*q));
}

struct mwx_txwi *
mwx_txwi_get(struct mwx_softc *sc)
{
	struct mwx_txwi *mt;

	mt = LIST_FIRST(&sc->sc_txwi.mt_freelist);
	if (mt == NULL)
		return NULL;
	LIST_REMOVE(mt, mt_entry);
	mt->mt_inlist = 0;
	mt->mt_busy = 1;
	++sc->sc_txwi.mt_inflight;
	return mt;
}

void
mwx_txwi_put(struct mwx_softc *sc, struct mwx_txwi *mt)
{
	if (mt->mt_busy == 0)
		return;

	if (mt->mt_mbuf != NULL) {
		bus_dmamap_sync(sc->sc_dmat, mt->mt_map, 0,
		    mt->mt_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, mt->mt_map);
		m_freem(mt->mt_mbuf);
		mt->mt_mbuf = NULL;
	}

	/* The next mwx_tx() initializes the descriptor before reuse. */
	mt->mt_busy = 0;
	KASSERT(sc->sc_txwi.mt_inflight > 0);
	--sc->sc_txwi.mt_inflight;

	if (mt->mt_idx < MT_PACKET_ID_FIRST)
		return;
	LIST_INSERT_HEAD(&sc->sc_txwi.mt_freelist, mt, mt_entry);
	mt->mt_inlist = 1;
}

/*
 * 0.4.59：TXWI token 泄漏自愈。
 *
 * 现场（0.4.58 开启 TX 聚合后）：上行跑到 20 Mbps 后崩塌到 0.4，
 * SP18TxStall 持续增长，但 TX 环全空（TxRingFree=255）、TxBusy=0
 * —— 既没有在途包，也没有可用 token，freelist 被"掏空"却没人归还。
 * 说明 token 状态机在半途丢了引用（既不在 freelist 也不 busy）。
 *
 * 检测：freelist 空且所有 token 都不忙 = 不可能状态，重建空闲链表。
 * 真正在用的 token（mt_busy=1）跳过，绝不重复发放；mt_inlist 防止
 * 重复插入破坏 LIST 结构。重建后重算 inflight，避免预算判断失真。
 */
unsigned
mwx_txwi_rebuild(struct mwx_softc *sc)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	unsigned i, busy = 0, back = 0;

	if (q->mt_data == NULL)
		return 0;

	for (i = 0; i < q->mt_count; i++) {
		struct mwx_txwi *mt = &q->mt_data[i];

		if (mt->mt_busy) {
			busy++;
			continue;
		}
		if (mt->mt_idx < MT_PACKET_ID_FIRST)
			continue;
		if (mt->mt_inlist)
			continue;
		LIST_INSERT_HEAD(&q->mt_freelist, mt, mt_entry);
		mt->mt_inlist = 1;
		back++;
	}
	q->mt_inflight = busy;
	return back;
}

int
mwx_txwi_enqueue(struct mwx_softc *sc, struct mwx_txwi *mt, struct mbuf *m)
{
	struct mwx_txwi_desc *q = &sc->sc_txwi;
	struct mt76_txwi *txp = mt->mt_desc;
	struct mt76_connac_txp_ptr *ptr = &txp->ptr[0];
	uint32_t addr;
	uint16_t len;
	int i, nsegs, rv;

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, mt->mt_map, m,
	    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv == EFBIG && m_defrag(m, M_DONTWAIT) == 0)
		rv = bus_dmamap_load_mbuf(sc->sc_dmat, mt->mt_map, m,
		    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv != 0)
		return rv;

	nsegs = mt->mt_map->dm_nsegs;
	/* The MT7922 hardware TXP has four buffer slots. Never trust a
	 * compatibility-layer cursor to fit them without checking. */
	if (nsegs < 1 || nsegs > MT_MAX_SCATTER) {
		bus_dmamap_unload(sc->sc_dmat, mt->mt_map);
		return EFBIG;
	}

	bus_dmamap_sync(sc->sc_dmat, mt->mt_map, 0, mt->mt_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	txp->msdu_id[0] = htole16(mt->mt_idx | MT_MSDU_ID_VALID);
	mt->mt_mbuf = m;

	bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0, q->mt_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	for (i = 0; i < nsegs; i++) {
		KASSERT(mt->mt_map->dm_segs[i].ds_addr <= UINT32_MAX);
		KASSERT(mt->mt_map->dm_segs[i].ds_len <= MT_TXD_LEN_MASK);
		addr = mt->mt_map->dm_segs[i].ds_addr;
		len = mt->mt_map->dm_segs[i].ds_len;

		if (i == nsegs - 1)
			len |= MT_TXD_LEN_LAST;

		if ((i & 1) == 0) {
			ptr->buf0 = htole32(addr);
			ptr->len0 = htole16(len);
		} else {
			ptr->buf1 = htole32(addr);
			ptr->len1 = htole16(len);
			ptr++;
		}
	}
	bus_dmamap_sync(sc->sc_dmat, q->mt_map, 0, q->mt_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	return 0;
}

/*
 * Bytes per RX slot on the data ring.
 *
 * The DMA length field (MT_DMA_CTL_SD_LEN_MASK) is 14 bits, so any slot up
 * to 16383 bytes can be described; the only real cost is pinned memory
 * (256 slots: 512 KB at 2048, 1 MB at 4096, 2 MB at 8192). Upstream mt76
 * uses 2048, which also caps one descriptor at 2 KB - anything longer
 * (a >2 KB A-MSDU, for instance) has to arrive split across descriptors.
 * smtw_tune.rxbuf lets us try a bigger slot; 2048 stays the default so
 * behaviour is unchanged unless it is asked for.
 */
static u_int
mwx_rx_slot_size(void)
{
	static int boot = -2;
	u_int v;

	/* boot-arg wins: smtw_rxbuf=4096 (or 8192) in boot-args */
	if (boot == -2) {
		int n = 0;

		boot = PE_parse_boot_argn("smtw_rxbuf", &n, sizeof(n)) ? n : -1;
	}
	v = (boot > 0) ? (u_int)boot : (u_int)smtw_tune.rxbuf;

	switch (v) {
	case 4096:
	case 8192:
		return (v);
	default:
		return (MT_RX_BUF_SIZE);
	}
}

int
mwx_queue_alloc(struct mwx_softc *sc, struct mwx_queue *q, int count,
    uint32_t regbase, int raw)
{
	bus_dma_segment_t segs[MWX_MEM_SEGS_MAX];
	int error, nsegs, i;
	bus_size_t size = count * sizeof(*q->mq_desc);

	MWX_DEV_LOG(sc, "queue alloc start regbase=0x%08x count=%d size=%zu\n",
	    regbase, count, (size_t)size);
	MXMARKF("qa:enter 0x%x count=%d size=%zu", regbase, count,
	    (size_t)size);
	q->mq_regbase = regbase;
	q->mq_count = count;
	q->mq_buf_size = MT_RX_BUF_SIZE;

	error = bus_dmamap_create(sc->sc_dmat, size, 1, size, 0,
	    BUS_DMA_NOWAIT, &q->mq_map);
	if (error != 0) {
		printf("%s: could not create desc DMA map\n", DEVNAME(sc));
		goto fail;
	}
	MXMARKF("qa:desc-map 0x%x", regbase);

	error = bus_dmamem_alloc(sc->sc_dmat, size, PAGE_SIZE, 0,
	    segs, MWX_MEM_SEGS_MAX, &nsegs, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not allocate DMA memory\n", DEVNAME(sc));
		goto fail;
	}
	MXMARKF("qa:desc-mem 0x%x", regbase);
	if (nsegs > MWX_MEM_SEGS_MAX) {
		printf("%s: desc ring split into %d segments (max %d)\n",
		    DEVNAME(sc), nsegs, MWX_MEM_SEGS_MAX);
		(void)bus_dmamem_free(sc->sc_dmat, segs, nsegs);
		error = ENOMEM;
		goto fail;
	}

	q->mq_segs = (bus_dma_segment_t *)mallocarray(nsegs,
	    sizeof(bus_dma_segment_t), M_DEVBUF, M_NOWAIT);
	if (q->mq_segs == NULL) {
		bus_dmamem_free(sc->sc_dmat, segs, nsegs);
		printf("%s: could not save desc segments\n", DEVNAME(sc));
		error = ENOMEM;
		goto fail;
	}
	memcpy(q->mq_segs, segs, nsegs * sizeof(bus_dma_segment_t));
	q->mq_nsegs = nsegs;
	q->mq_seglen = size;
	error = bus_dmamem_map(sc->sc_dmat, segs, nsegs, size,
	    (void **)&q->mq_desc, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: can't map desc DMA memory\n", DEVNAME(sc));
		goto fail;
	}
	MXMARKF("qa:desc-mapped 0x%x", regbase);

	error = bus_dmamap_load(sc->sc_dmat, q->mq_map, q->mq_desc,
	    size, NULL, BUS_DMA_NOWAIT);
	if (error != 0) {
		printf("%s: could not load desc DMA map\n", DEVNAME(sc));
		goto fail;
	}
	MXMARKF("qa:desc-loaded 0x%x", regbase);
	/* 环基址按单段编程（原 KASSERT 在 Release 下不生效）。多段时
	 * 固件只看得到第一段，后面的描述符全部错位，收发静默死亡。 */
	if (q->mq_map->dm_nsegs != 1) {
		printf("%s: desc ring is %u DMA segments, need exactly 1\n",
		    DEVNAME(sc), q->mq_map->dm_nsegs);
		error = ENOMEM;
		goto fail;
	}


	q->mq_data = (struct mwx_queue_data *)mallocarray(count, sizeof(*q->mq_data),
	    M_DEVBUF, M_NOWAIT | M_ZERO);
	if (q->mq_data == NULL) {
		printf("%s: could not allocate soft data\n", DEVNAME(sc));
		error = ENOMEM;
		goto fail;
	}

	/*
	 * RX rings get one contiguous, cacheable DMA block instead of one
	 * mbuf per slot. An mbuf slot needs a bounce buffer, and servicing
	 * that bounce buffer (bus_dmamap_sync POSTREAD) cost ~200us per
	 * frame - that, not the unmap, is what held RX at 45 Mbit/s.
	 */
	if (raw) {
		/*
		 * Only the data ring can profit from larger slots; the MCU and
		 * firmware-download rings only ever carry short messages, so
		 * they keep the 2 KB slot and do not cost extra memory.
		 */
		u_int slot = (regbase == MT_RX_DATA_RING_BASE) ?
		    mwx_rx_slot_size() : MT_RX_BUF_SIZE;
		bus_size_t bsz;
		int rsegs = 0;
		bus_dma_segment_t rxsegs[MWX_MEM_SEGS_MAX];

		/*
		 * 槽地址按 base + i*slot 计算，整个块必须物理连续；映射也
		 * 必须用真实段数（原代码写死 1，多段时映射失败或映射错，
		 * 重新分配还把段数组溢出写进相邻字段 —— 冷启动起不来、
		 * 关开 Wi-Fi 后扫不到网，都来自这一处）。
		 * 拿不到连续块就降槽位重试，与原有的降级路径一致。
		 */
		for (;;) {
			int contig = 1, s;
			bsz = (bus_size_t)count * slot;
			MXMARKF("qa:rxblock-before 0x%x bsz=%zu slot=%u",
			    regbase, (size_t)bsz, slot);
			error = bus_dmamem_alloc_cached(sc->sc_dmat, bsz,
			    PAGE_SIZE, rxsegs, &rsegs);
			MXMARKF("qa:rxblock-after 0x%x err=%d segs=%d",
			    regbase, error, rsegs);
			if (error == 0 && rsegs > MWX_MEM_SEGS_MAX) {
				printf("%s: RX block split into %d segments"
				    " (max %d)\n", DEVNAME(sc), rsegs,
				    MWX_MEM_SEGS_MAX);
				(void)bus_dmamem_free(sc->sc_dmat, rxsegs, rsegs);
				error = ENOMEM;
			}
			if (error == 0) {
				for (s = 1; s < rsegs; s++)
					if (rxsegs[s-1].ds_addr +
					    rxsegs[s-1].ds_len !=
					    rxsegs[s].ds_addr) {
						contig = 0;
						break;
					}
				if (!contig) {
					printf("%s: %u-byte RX block is not"
					    " physically contiguous"
					    " (%d segments)\n",
					    DEVNAME(sc), slot, rsegs);
					(void)bus_dmamem_free(sc->sc_dmat,
					    rxsegs, rsegs);
					error = ENOMEM;
				}
			}
			if (error == 0)
				break;
			if (slot == MT_RX_BUF_SIZE) {
				printf("%s: could not allocate RX buffers\n",
				    DEVNAME(sc));
				goto fail;
			}
			printf("%s: %u-byte RX slots unusable (%d), using %d\n",
			    DEVNAME(sc), slot, error, MT_RX_BUF_SIZE);
			slot = MT_RX_BUF_SIZE;
		}
		error = bus_dmamem_map(sc->sc_dmat, rxsegs, rsegs, bsz,
		    &q->mq_rx_va, BUS_DMA_NOWAIT);
		if (error != 0) {
			printf("%s: could not map RX buffers\n", DEVNAME(sc));
			(void)bus_dmamem_free(sc->sc_dmat, rxsegs, rsegs);
			goto fail;
		}
		q->mq_rx_segs = (bus_dma_segment_t *)mallocarray(rsegs,
		    sizeof(bus_dma_segment_t), M_DEVBUF, M_NOWAIT);
		if (q->mq_rx_segs == NULL) {
			printf("%s: could not save RX segments\n", DEVNAME(sc));
			(void)bus_dmamem_free(sc->sc_dmat, rxsegs, rsegs);
			error = ENOMEM;
			goto fail;
		}
		memcpy(q->mq_rx_segs, rxsegs, rsegs * sizeof(bus_dma_segment_t));
		q->mq_rx_nsegs = rsegs;
		q->mq_rx_len = bsz;
		q->mq_raw = 1;
		q->mq_buf_size = slot;
		for (i = 0; i < count; i++) {
			q->mq_data[i].md_paddr =
			    q->mq_rx_segs[0].ds_addr + (bus_addr_t)i * slot;
			q->mq_data[i].md_va =
			    (void *)((uint8_t *)q->mq_rx_va + i * slot);
		}
	}

	for (i = 0; i < count; i++) {
		if (q->mq_raw)
			continue;	/* raw slots need no mbuf map */
		error = bus_dmamap_create(sc->sc_dmat, MT_MAX_SIZE,
		    MT_MAX_SCATTER, MT_MAX_SIZE, 0, BUS_DMA_NOWAIT,
		    &q->mq_data[i].md_map);
		if (error != 0) {
			printf("%s: could not create data DMA map\n",
			    DEVNAME(sc));
			goto fail;
		}
	}

	mwx_queue_reset(sc, q);
	MWX_DEV_LOG(sc, "queue alloc ok regbase=0x%08x count=%d dma=0x%llx\n",
	    regbase, count, (unsigned long long)q->mq_map->dm_segs[0].ds_addr);
	return 0;

fail:
	MWX_DEV_LOG(sc, "queue alloc failed regbase=0x%08x error=%d\n",
	    regbase, error);
	mwx_queue_free(sc, q);
	return error;
}

void
mwx_queue_free(struct mwx_softc *sc, struct mwx_queue *q)
{
    if (q->mq_partial) m_freem(q->mq_partial);
    q->mq_partial = q->mq_partial_tail = NULL;

	if (q->mq_data != NULL) {
		int i;
		for (i = 0; i < q->mq_count; i++) {
			struct mwx_queue_data  *md = &q->mq_data[i];
			if (md->md_map != NULL)
				bus_dmamap_destroy(sc->sc_dmat, md->md_map);
			if (md->md_mbuf != NULL)
				m_freem(md->md_mbuf);
		}
		free(q->mq_data, M_DEVBUF, q->mq_count * sizeof(*q->mq_data));
	}

	if (q->mq_raw && q->mq_rx_segs != NULL) {
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mq_rx_va,
		    q->mq_rx_len);
		bus_dmamem_free(sc->sc_dmat, q->mq_rx_segs, q->mq_rx_nsegs);
		free(q->mq_rx_segs, M_DEVBUF,
		    q->mq_rx_nsegs * sizeof(bus_dma_segment_t));
		q->mq_rx_va = NULL;
		q->mq_rx_segs = NULL;
		q->mq_rx_nsegs = 0;
		q->mq_rx_len = 0;
	}

	if (q->mq_desc != NULL) {
		bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0,
			q->mq_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_dmat, q->mq_map);
	}

	/*
	 * XXX TODO this is probably not correct as a check, should use
	 * some state variable bitfield to decide which steps need to be run.
	 */
	if (q->mq_segs != NULL) {
		bus_dmamem_unmap(sc->sc_dmat, (caddr_t)q->mq_desc,
		    q->mq_seglen);
		bus_dmamem_free(sc->sc_dmat, q->mq_segs, q->mq_nsegs);
		free(q->mq_segs, M_DEVBUF,
		    q->mq_nsegs * sizeof(bus_dma_segment_t));
		q->mq_segs = NULL;
		q->mq_nsegs = 0;
		q->mq_seglen = 0;
	}
	if (q->mq_map) bus_dmamap_destroy(sc->sc_dmat, q->mq_map);

	memset(q, 0, sizeof(*q));
}

void
mwx_queue_reset(struct mwx_softc *sc, struct mwx_queue *q)
{
	int i;
	uint32_t dmaaddr;
	struct mwx_queue_data *md;

    if (q->mq_partial) m_freem(q->mq_partial);
    q->mq_partial = q->mq_partial_tail = NULL;
    q->mq_partial_discard = false;
    q->mq_rx_frame_segs = 0;

	/* clear descriptors */
	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	for (i = 0; i < q->mq_count; i++) {
		q->mq_desc[i].buf0 = 0;
		q->mq_desc[i].buf1 = 0;
		q->mq_desc[i].info = 0;
		q->mq_desc[i].ctrl = htole32(MT_DMA_CTL_DMA_DONE);
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	/* reset DMA registers */
	/*
	 * The descriptor ring must live in one physically contiguous block.
	 * macOS 27 changed what IOBufferMemoryDescriptor hands back, so this
	 * used to panic the whole machine (KASSERT -> "mwx assertion failed").
	 * Report and skip the ring instead: the driver then fails cleanly, the
	 * system still boots, and dmesg tells us how the block was split.
	 */
	if (q->mq_map->dm_nsegs != 1) {
		printf("%s: queue regbase=0x%08x desc not contiguous: "
		    "dm_nsegs=%d size=%llu seg0=0x%llx/0x%llx\n",
		    DEVNAME(sc), q->mq_regbase, q->mq_map->dm_nsegs,
		    (unsigned long long)q->mq_map->dm_mapsize,
		    (unsigned long long)q->mq_map->dm_segs[0].ds_addr,
		    (unsigned long long)q->mq_map->dm_segs[0].ds_len);
		return;
	}
	if (q->mq_map->dm_segs[0].ds_addr > UINT32_MAX) {
		printf("%s: queue regbase=0x%08x desc above 4G: 0x%llx\n",
		    DEVNAME(sc), q->mq_regbase,
		    (unsigned long long)q->mq_map->dm_segs[0].ds_addr);
		return;
	}
	dmaaddr	= q->mq_map->dm_segs[0].ds_addr;
	mwx_write(sc, q->mq_regbase + MT_DMA_DESC_BASE, dmaaddr);
	mwx_write(sc, q->mq_regbase + MT_DMA_RING_SIZE, q->mq_count);
	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, 0);
	mwx_write(sc, q->mq_regbase + MT_DMA_DMA_IDX, 0);
	q->mq_cons = 0;
	q->mq_prod = 0;
    q->mq_wakeme = 0;

	/* free buffers */
	for (i = 0; i < q->mq_count; i++) {
		md = &q->mq_data[i];
        md->md_txwi = NULL; // Borrowed token pointer is invalid after a ring reset.
		if (md->md_mbuf != NULL) {
			bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
			    md->md_map->dm_mapsize,
			    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
			bus_dmamap_unload(sc->sc_dmat, md->md_map);
			m_freem(md->md_mbuf);
			md->md_mbuf = NULL;
		}
	}
}

/*
 * Reuse an RX slot: the buffer address never changes, so the descriptor
 * only has to be written again. Replacing the old unmap/alloc/map cycle per
 * frame is what took RX from 45 Mbit/s to line rate.
 */
static void
mwx_buf_rearm(struct mwx_softc *sc, struct mwx_queue_data *md,
    struct mwx_desc *desc)
{
	KASSERT(md->md_mbuf != NULL);
	KASSERT(md->md_map != NULL);
	KASSERT(md->md_map->dm_nsegs == 1);

	mbuf_setlen(md->md_mbuf, MT_RX_BUF_SIZE);
	bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
	    md->md_map->dm_mapsize, BUS_DMASYNC_PREREAD);

	desc->buf0 = htole32(md->md_map->dm_segs[0].ds_addr);
	desc->buf1 = 0;
	desc->info = 0;
	desc->ctrl = htole32(MT_DMA_CTL_SD_LEN0(md->md_map->dm_segs[0].ds_len) |
	    MT_DMA_CTL_LAST_SEC0);
}

int
mwx_buf_fill(struct mwx_softc *sc, struct mwx_queue *q,
    struct mwx_queue_data *md, struct mwx_desc *desc)
{
	struct mbuf *m;
	uint32_t buf0, len0, ctrl;
	int rv;

	/* raw slot: nothing to allocate or map */
	if (q->mq_raw) {
		desc->buf0 = htole32(md->md_paddr);
		desc->buf1 = 0;
		desc->info = 0;
		desc->ctrl = htole32(MT_DMA_CTL_SD_LEN0(q->mq_buf_size) |
		    MT_DMA_CTL_LAST_SEC0);
		return (0);
	}

	if (md->md_mbuf != NULL && md->md_map != NULL &&
	    md->md_map->dm_nsegs == 1) {
		mwx_buf_rearm(sc, md, desc);
		return (0);
	}

	m = MCLGETL(NULL, M_DONTWAIT, MT_RX_BUF_SIZE);
	if (m == NULL)
		return (ENOMEM);

	mbuf_setlen(m, MT_RX_BUF_SIZE);
	mbuf_pkthdr_setlen(m, MT_RX_BUF_SIZE);

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
	     BUS_DMA_READ | BUS_DMA_NOWAIT);
	if (rv != 0) {
		printf("%s: could not load data, %d\n", DEVNAME(sc), rv);
		m_freem(m);
		return (rv);
	}

	bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
	    md->md_map->dm_mapsize, BUS_DMASYNC_PREREAD);

	md->md_mbuf = m;

	KASSERT(md->md_map->dm_nsegs == 1);
	KASSERT(md->md_map->dm_segs[0].ds_addr <= UINT32_MAX);
	buf0 = md->md_map->dm_segs[0].ds_addr;
	len0 = md->md_map->dm_segs[0].ds_len;
	ctrl = MT_DMA_CTL_SD_LEN0(len0);
	ctrl |= MT_DMA_CTL_LAST_SEC0;

	desc->buf0 = htole32(buf0);
	desc->buf1 = 0;
	desc->info = 0;
	desc->ctrl = htole32(ctrl);

	return 0;
}

int
mwx_queue_fill(struct mwx_softc *sc, struct mwx_queue *q)
{
	u_int idx, last;
	int rv;

	last = (q->mq_count + q->mq_cons - 1) % q->mq_count;
	idx = q->mq_prod;

	/* 0.4.94：qf 是高频路径，原来每次 fill 都打一行，把 64 KB 日志环形
	 * 缓冲几分钟就冲满、启动期证据全被挤掉。这里降采样到 1/128。 */
	{
		static uint32_t qf_calls;
		if ((qf_calls++ & 127) == 0)
			MXMARKF("qf:enter 0x%x count=%d", q->mq_regbase, q->mq_count);
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	while (idx != last) {
		if ((idx % 64) == 0 && (idx == 0 || (idx % 1024) == 0))
			MXMARKF("qf:slot 0x%x idx=%d", q->mq_regbase,
			    (int)idx);
		rv = mwx_buf_fill(sc, q, &q->mq_data[idx], &q->mq_desc[idx]);
		if (rv != 0) {
			printf("%s: could not fill data, slot %d err %d\n",
			    DEVNAME(sc), idx, rv);
			return rv;
		}
		idx = (idx + 1) % q->mq_count;
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;
	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

int
mwx_dma_alloc(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "dma alloc start\n");
	/* TX queues */
	MXMARK("dma:tx-alloc-before");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txq, 256,
	    MT_TX_DATA_RING_BASE, 0)) != 0)
		return rv;
	MXMARK("dma:tx-alloc-after");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txmcuq, 256,
	    MT_TX_MCU_RING_BASE, 0)) != 0)
		return rv;
	MXMARK("dma:txmcu-alloc-after");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_txfwdlq, 16 /* XXX */,
	    MT_TX_FWDL_RING_BASE, 0)) != 0)
		return rv;
	MXMARK("dma:txfwd-alloc-after");

	/* RX queues */
	MXMARK("dma:rx-alloc-before");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxq, 256,
	    MT_RX_DATA_RING_BASE, 1)) != 0)
		return rv;
	MXMARK("dma:rx-alloc-after");
	if ((rv = mwx_queue_fill(sc, &sc->sc_rxq)) != 0)
		return rv;
	MXMARK("dma:rx-fill-after");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxmcuq, 256,
	    MT_RX_MCU_RING_BASE, 1)) != 0)
		return rv;
	MXMARK("dma:rxmcu-alloc-after");
	if ((rv = mwx_queue_fill(sc, &sc->sc_rxmcuq)) != 0)
		return rv;
	MXMARK("dma:rxmcu-fill-after");
	if ((rv = mwx_queue_alloc(sc, &sc->sc_rxfwdlq, 16 /* XXX */,
	    MT_RX_FWDL_RING_BASE, 1)) != 0)
		return rv;
	MXMARK("dma:rxfwd-alloc-after");
	if ((rv = mwx_queue_fill(sc, &sc->sc_rxfwdlq)) != 0)
		return rv;
	MXMARK("dma:rxfwd-fill-after");

	/* enable DMA engine */
	MXMARK("dma:enable-before");
	mwx_dma_enable(sc);
	MXMARK("dma:enable-after");

	MWX_DEV_LOG(sc, "dma alloc complete\n");
	return 0;
}

/* Only after successful WFSYS reset and all ring resets. Old firmware
 * cannot DMA or report completions for these tokens any more. Never run
 * on a live ring or when the hardware reset failed. */
static void
mwx_txwi_reset_reclaim(struct mwx_softc *sc)
{
    unsigned reclaimed = 0;
    struct mwx_txwi_desc *pool = &sc->sc_txwi;
    if (pool->mt_data != NULL) {
        for (int i = 0; i < pool->mt_count; i++) {
            if (!pool->mt_data[i].mt_busy)
                continue;
            mwx_txwi_put(sc, &pool->mt_data[i]);
            reclaimed++;
        }
    }
    sc->sc_tx_reset_reclaims += reclaimed;
    sc->sc_tx_reset_purges++;
    ifq_clr_oactive(&sc->sc_ic.ic_if.if_snd);
    MWX_DEV_LOG(sc, "[SP20] full-reset TX token reclaim=%u total=%u purges=%u\n",
        reclaimed, sc->sc_tx_reset_reclaims, sc->sc_tx_reset_purges);
}

int
mwx_dma_reset(struct mwx_softc *sc, int fullreset)
{
	int rv;

	DPRINTF("%s: DMA reset\n", DEVNAME(sc));

	if ((rv = mwx_dma_disable(sc, fullreset)) != 0)
		return rv;
	if (fullreset)
		if ((rv = mwx_wfsys_reset(sc)) != 0)
			return rv;

	/* TX queues */
	mwx_queue_reset(sc, &sc->sc_txq);
	mwx_queue_reset(sc, &sc->sc_txmcuq);
	mwx_queue_reset(sc, &sc->sc_txfwdlq);

	/* RX queues */
	mwx_queue_reset(sc, &sc->sc_rxq);
	mwx_queue_reset(sc, &sc->sc_rxmcuq);
	mwx_queue_reset(sc, &sc->sc_rxfwdlq);

    /* Ring reset discards old TX-free notifications. Reclaim their owned
     * mbufs/tokens after the chip reset, before firmware/DMA can reuse IDs. */
    if (fullreset)
        mwx_txwi_reset_reclaim(sc);

	/* TDOD mt76_tx_status_check */

	/* refill RX queues */
	if ((rv = mwx_queue_fill(sc, &sc->sc_rxq)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxmcuq)) != 0 ||
	    (rv = mwx_queue_fill(sc, &sc->sc_rxfwdlq)) != 0)
		return rv;

	/* enable DMA engine */
	mwx_dma_enable(sc);

	return 0;
}

void
mwx_dma_free(struct mwx_softc *sc)
{
	/* TX queues */
	mwx_queue_free(sc, &sc->sc_txq);
	mwx_queue_free(sc, &sc->sc_txmcuq);
	mwx_queue_free(sc, &sc->sc_txfwdlq);

	/* RX queues */
	mwx_queue_free(sc, &sc->sc_rxq);
	mwx_queue_free(sc, &sc->sc_rxmcuq);
	mwx_queue_free(sc, &sc->sc_rxfwdlq);
}

static inline int
mwx_dma_free_slots(struct mwx_queue *q)
{
	int free = q->mq_count - 1;
	free += q->mq_cons;
	free -= q->mq_prod;
	free %= q->mq_count;
	return free;
}

int
mwx_dma_tx_enqueue(struct mwx_softc *sc, struct mwx_queue *q, struct mbuf *m)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	int i, nsegs, idx, rv;

	idx = q->mq_prod;
	md = &q->mq_data[idx];
	desc = &q->mq_desc[idx];

	rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
	    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv == EFBIG && m_defrag(m, M_DONTWAIT) == 0)
		rv = bus_dmamap_load_mbuf(sc->sc_dmat, md->md_map, m,
		    BUS_DMA_WRITE | BUS_DMA_NOWAIT);
	if (rv != 0)
		return rv;

	nsegs = md->md_map->dm_nsegs;

	/* TXDUMP 默认关闭（boot-arg mtk_txdump=1 才开），避免日志拖垮启动 */
	static int txd_on = -1, txd_data_n;
	if (txd_on < 0) { int v = 0; txd_on = PE_parse_boot_argn("mtk_txdump", &v, sizeof(v)) ? !!v : 0; }
	if (!txd_on || (q != &sc->sc_txq && q != &sc->sc_txmcuq))
		; /* 未开启或非目标队列：不打印 */
	else if (q == &sc->sc_txq && txd_data_n >= 24)
		; /* 数据队列配额 24 帧 */
	else {
		if (q == &sc->sc_txq) txd_data_n++;
		uint32_t *tp = mtod(m, uint32_t *);
		int ml = mbuf_pkthdr_len(m);
		MWX_DEV_LOG(sc, "TXDUMP len=%d w0..w15: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x bw0=%u/%u\n",
		    ml, tp[0],tp[1],tp[2],tp[3],tp[4],tp[5],tp[6],tp[7],
		    tp[8],tp[9],tp[10],tp[11],tp[12],tp[13],tp[14],tp[15],
		    (unsigned)sizeof(struct mwx_mcu_txd), (unsigned)ml);
	}

	/* check if there is enough space */
	if ((nsegs + 1)/2 > mwx_dma_free_slots(q)) {
		bus_dmamap_unload(sc->sc_dmat, md->md_map);
		return EBUSY;
	}

	bus_dmamap_sync(sc->sc_dmat, md->md_map, 0, md->md_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	md->md_mbuf = m;
	md->md_txwi = NULL;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);
	for (i = 0; i < nsegs; i += 2) {
		uint32_t	buf0, buf1 = 0;
		uint32_t	len0, len1 = 0, ctrl;

		KASSERT(md->md_map->dm_segs[i].ds_addr <= UINT32_MAX);
		buf0 = md->md_map->dm_segs[i].ds_addr;
		len0 = md->md_map->dm_segs[i].ds_len;
		ctrl = MT_DMA_CTL_SD_LEN0(len0);

		if (i < nsegs - 1) {
			KASSERT(md->md_map->dm_segs[i + 1].ds_addr <=
			    UINT32_MAX);
			buf1 = md->md_map->dm_segs[i + 1].ds_addr;
			len1 = md->md_map->dm_segs[i + 1].ds_len;
			ctrl |= MT_DMA_CTL_SD_LEN1(len1);
		}

		if (i == nsegs - 1)
			ctrl |= MT_DMA_CTL_LAST_SEC0;
		else if (i == nsegs - 2)
			ctrl |= MT_DMA_CTL_LAST_SEC1;

		desc->buf0 = htole32(buf0);
		desc->buf1 = htole32(buf1);
		desc->info = 0;
		desc->ctrl = htole32(ctrl);

		idx = (idx + 1) % q->mq_count;
		KASSERT(idx != q->mq_cons);
		md = &q->mq_data[idx];
		desc = &q->mq_desc[idx];
	}
	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;

	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

int
mwx_dma_txwi_enqueue(struct mwx_softc *sc, struct mwx_queue *q,
    struct mwx_txwi *mt)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	uint32_t buf0, len0, ctrl;
	int idx;

	idx = q->mq_prod;
	md = &q->mq_data[idx];
	desc = &q->mq_desc[idx];

	/* check if there is enough space */
	if (1 > mwx_dma_free_slots(q)) {
		bus_dmamap_unload(sc->sc_dmat, md->md_map);
		return EBUSY;
	}

	md->md_txwi = mt;
	md->md_mbuf = NULL;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_PREWRITE);

	buf0 = mt->mt_addr;
	len0 = sizeof(*mt->mt_desc);
	ctrl = MT_DMA_CTL_SD_LEN0(len0);
	ctrl |= MT_DMA_CTL_LAST_SEC0;

	static uint32_t txwi_dma_log_count;
	if (txwi_dma_log_count < 16) {
		MWX_DEV_LOG(sc, "txwi dma idx=%d addr=0x%08x len=%u\n",
		    idx, buf0, len0);
		txwi_dma_log_count++;
	}

	desc->buf0 = htole32(buf0);
	desc->buf1 = 0;
	desc->info = 0;
	desc->ctrl = htole32(ctrl);

	idx = (idx + 1) % q->mq_count;
	KASSERT(idx != q->mq_cons);

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_prod = idx;

	mwx_write(sc, q->mq_regbase + MT_DMA_CPU_IDX, q->mq_prod);

	return 0;
}

void
mwx_dma_tx_cleanup(struct mwx_softc *sc, struct mwx_queue *q)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	int idx, last;

    if (!q->mq_data || !q->mq_desc || !q->mq_map || q->mq_count == 0 || q->mq_cons >= q->mq_count)
        return;
	idx = q->mq_cons;
	last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
    if (last >= q->mq_count) {
        MWX_DEV_LOG(sc, "[SP5] invalid RX DMA index=%u count=%u\n", last, q->mq_count);
        return;
    }

	if (idx == last)
		return;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	     BUS_DMASYNC_PREWRITE);

	while (idx != last) {
		md = &q->mq_data[idx];
		desc = &q->mq_desc[idx];

		if (md->md_mbuf != NULL) {
			bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
			    md->md_map->dm_mapsize, BUS_DMASYNC_POSTWRITE);
			bus_dmamap_unload(sc->sc_dmat, md->md_map);
			m_freem(md->md_mbuf);
			md->md_mbuf = NULL;
		}
		if (md->md_txwi != NULL) {
			static uint32_t txwi_ack_log_count;

			/* TXWI cleanup is driven by the firmware TX free event. */
			md->md_txwi = NULL;
			if (txwi_ack_log_count < 32) {
				MWX_DEV_LOG(sc, "txwi reclaimed idx=%d (not an over-air ACK report)\n", idx);
				txwi_ack_log_count++;
			}
		}

		/* clear DMA desc just to be sure */
		desc->buf0 = 0;
		desc->buf1 = 0;
		desc->info = 0;
		desc->ctrl = htole32(MT_DMA_CTL_DMA_DONE);

		idx = (idx + 1) % q->mq_count;

		/* check if more data made it in */
		/* XXX should we actually do that? */
        if (idx == last) {
            last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
            if (last >= q->mq_count) break;
        }
	}

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTWRITE);

	q->mq_cons = idx;
	if (q->mq_wakeme) {
		q->mq_wakeme = 0;
		wakeup(q);
	}
}

void
mwx_dma_tx_done(struct mwx_softc *sc)
{
	mwx_dma_tx_cleanup(sc, &sc->sc_txq);
	mwx_dma_tx_cleanup(sc, &sc->sc_txmcuq);
	mwx_dma_tx_cleanup(sc, &sc->sc_txfwdlq);

	mwx_tx_kick(sc);
}

/* XXX wrong place */
void
mwx_dma_rx_process(struct mwx_softc *sc, struct mbuf_list *ml)
{
	struct mbuf_list mlout = MBUF_LIST_INITIALIZER();
	struct mbuf *m;
	uint32_t *data, rxd, type, flag;
	uint32_t event_count = 0, notify_count = 0, normal_mcu_count = 0;
	uint32_t normal_count = 0, unknown_count = 0;
	uint32_t first_unknown_type = 0, first_unknown_flag = 0, first_unknown_rxd = 0;

	while ((m = ml_dequeue(ml)) != NULL) {
		data = mtod(m, uint32_t *);
		rxd = le32toh(data[0]);

		type = MT_RXD0_PKT_TYPE_GET(rxd);
		flag = (rxd & MT_RXD0_PKT_FLAG_MASK) >> MT_RXD0_PKT_FLAG_SHIFT;

		if (type == PKT_TYPE_RX_EVENT && flag == 0x1)
			type = PKT_TYPE_NORMAL_MCU;

		switch (type) {
		case PKT_TYPE_RX_EVENT:
			event_count++;
			mwx_mcu_rx_event(sc, m);
			break;
		case PKT_TYPE_TXRX_NOTIFY:
			notify_count++;
			mwx_mac_tx_free(sc, m);
			break;
		case PKT_TYPE_TXS: {
			/* As mt7921_mac_add_txs(): 8 words per report after 2. */
			size_t nw = mbuf_len(m) / sizeof(uint32_t), w;

			for (w = 2; w + 8 <= nw; w += 8)
				smtw_txs_account(le32toh(data[w]));
			m_freem(m);
			break;
		}
		case PKT_TYPE_NORMAL_MCU:
			normal_mcu_count++;
			mwx_rx(sc, m, &mlout);
			break;
		case PKT_TYPE_NORMAL:
			normal_count++;
			mwx_rx(sc, m, &mlout);
			break;
		default:
			if (unknown_count == 0) {
				first_unknown_type = type;
				first_unknown_flag = flag;
				first_unknown_rxd = rxd;
			}
			unknown_count++;
			m_freem(m);
			break;
		}
	}

	if (event_count || notify_count || normal_mcu_count ||
	    normal_count || unknown_count) {
		sc->sc_rx_pkt_event += event_count;
		sc->sc_rx_pkt_txrx_notify += notify_count;
		sc->sc_rx_pkt_normal_mcu += normal_mcu_count;
		sc->sc_rx_pkt_normal += normal_count;
		sc->sc_rx_pkt_unknown += unknown_count;
		/* Rate-limited: data RX would otherwise flood the log buffer. */
		if (sc->sc_rx_process_events < 64 ||
		    (sc->sc_rx_process_events % 4096) == 0 ||
		    (unknown_count != 0 && sc->sc_rx_pkt_unknown <= 64)) {
			MWX_DEV_LOG(sc,
			    "rx process event=%u notify=%u normal_mcu=%u normal=%u unknown=%u totals e=%u n=%u nmcu=%u norm=%u unk=%u\n",
			    event_count, notify_count, normal_mcu_count,
			    normal_count, unknown_count, sc->sc_rx_pkt_event,
			    sc->sc_rx_pkt_txrx_notify,
			    sc->sc_rx_pkt_normal_mcu, sc->sc_rx_pkt_normal,
			    sc->sc_rx_pkt_unknown);
			if (unknown_count != 0) {
				MWX_DEV_LOG(sc,
				    "rx unknown first type=%u flag=0x%x rxd0=0x%08x\n",
				    first_unknown_type, first_unknown_flag,
				    first_unknown_rxd);
			}
		}
		sc->sc_rx_process_events++;
	}

	if_input(&sc->sc_ic.ic_if, &mlout);
}

void
mwx_dma_rx_dequeue(struct mwx_softc *sc, struct mwx_queue *q,
    struct mbuf_list *ml)
{
	struct mwx_queue_data *md;
	struct mwx_desc *desc;
	struct mbuf *m0 = NULL, *mtail = NULL;
	void *src;
	int idx, last;

    if (!sc || !q || !ml || sc->sc_suspended || !q->mq_data || !q->mq_desc ||
        !q->mq_map || q->mq_count == 0 || q->mq_cons >= q->mq_count)
        return;
    m0 = q->mq_partial;
    mtail = q->mq_partial_tail;

	idx = q->mq_cons;
	last = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
    if (last >= q->mq_count) return;

	if (idx == last)
		return;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	     BUS_DMASYNC_PREREAD);

	/* One pass moves at most 64 frames: a longer pass keeps */
	/* HOST_INT_ENA masked long enough to starve the MCU ring.   */
    unsigned budget = MIN((unsigned)q->mq_count, 64u);
	int reads = 0;

drain:
	while (idx != last && budget != 0) {
        --budget;
		uint32_t ctrl, seglen;

		md = &q->mq_data[idx];
		desc = &q->mq_desc[idx];

		/*
		 * Like mt76: only take descriptors the DMA engine marked
		 * done. Trusting DMA_IDX alone can consume a slot early and
		 * leave cons one ahead of the hardware (seen: dma=193,
		 * cons=194), after which the ring never refills.
		 */
		if ((le32toh(desc->ctrl) & MT_DMA_CTL_DMA_DONE) == 0)
			break;

		/*
		 * Raw slots are read straight from the DMA block: no
		 * per-frame bus_dmamap_sync at all. Servicing the bounce
		 * buffer was the entire 200us per frame.
		 */
		if (q->mq_raw) {
			if (md->md_va == NULL)
				break;
			src = md->md_va;
		} else {
			if (md->md_mbuf == NULL || md->md_map == NULL)
				break;
			bus_dmamap_sync(sc->sc_dmat, md->md_map, 0,
			    md->md_map->dm_mapsize, BUS_DMASYNC_POSTREAD);
			src = mtod(md->md_mbuf, void *);
		}

		/* only buf0 is used on RX rings */
		ctrl = le32toh(desc->ctrl);
		seglen = MT_DNA_CTL_SD_GET_LEN0(ctrl);
		if (seglen > q->mq_buf_size)
			seglen = q->mq_buf_size;

		/*
		 * Forensics: how close to the slot size does the hardware
		 * run? A descriptor that ends up exactly at mq_buf_size means
		 * the frame may have been cut at the slot boundary, and a
		 * frame spanning several descriptors means one MPDU was
		 * longer than a single slot.
		 */
		q->mq_rx_desc++;
		if (seglen == q->mq_buf_size)
			q->mq_rx_full++;
		if (seglen > q->mq_rx_maxlen)
			q->mq_rx_maxlen = seglen;

		if (seglen && m0 && mbuf_pkthdr_len(m0) + seglen > 16384) {
            m_freem(m0);
            m0 = mtail = NULL;
            q->mq_partial_discard = true;
            ++sc->sc_rx_fill_fail;
        }
        if (seglen != 0 && !q->mq_partial_discard) {
			q->mq_rx_frame_segs++;
			u_int32_t chunks = 1;
			struct mbuf *n = NULL, *t;

			if (mbuf_allocpacket(M_DONTWAIT, seglen, &chunks,
			    &n) != 0 || n == NULL)
				break;	/* descriptor stays with us */

			memcpy(mtod(n, void *), src, seglen);
			mbuf_setlen(n, seglen);
			for (t = n; mbuf_next(t) != NULL; t = mbuf_next(t))
				;
			if (m0 == NULL) {
				m0 = n;
				mbuf_pkthdr_setlen(m0, seglen);
			} else {
				mbuf_setnext(mtail, n);
				mbuf_pkthdr_setlen(m0,
				    mbuf_pkthdr_len(m0) + seglen);
			}
			mtail = t;
		}

		/* TODO handle desc->info */

		/* check if this was the last mbuf of the chain */
		if (ctrl & MT_DMA_CTL_LAST_SEC0) {
			q->mq_rx_frames++;
			if (q->mq_rx_frame_segs > 1)
				q->mq_rx_multi++;
			q->mq_rx_frame_segs = 0;
			if (m0 && !q->mq_partial_discard) ml_enqueue(ml, m0);
            q->mq_partial_discard = false;
			m0 = NULL;
			mtail = NULL;
		}

		idx = (idx + 1) % q->mq_count;
	}

	/*
	 * Re-reading MT_DMA_DMA_IDX on every wrap meant one MMIO read per
	 * frame. Chase new descriptors three times at most.
	 */
	if (idx == last && reads < 3) {
		uint32_t nl = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);

		if (nl < q->mq_count && nl != last) {
			reads++;
			last = nl;
			budget = MIN((unsigned)q->mq_count, 64u);
			goto drain;
		}
	}

    /* Preserve a host-owned partial MPDU across the bounded IRQ batch. */
    q->mq_partial = m0;
    q->mq_partial_tail = mtail;

	bus_dmamap_sync(sc->sc_dmat, q->mq_map, 0, q->mq_map->dm_mapsize,
	    BUS_DMASYNC_POSTREAD);

	q->mq_cons = idx;
}

void
mwx_dma_rx_done(struct mwx_softc *sc, struct mwx_queue *q)
{
	struct mbuf_list ml = MBUF_LIST_INITIALIZER();
    unsigned before = q->mq_cons;
	uint64_t t0 = 0, t1 = 0, nsf = 0;
	uint32_t f0 = 0;
	int timed = 0;

	/* 0.4.61：只给数据环打点，MCU/固件下载环不需要 */
	if (q == &sc->sc_rxq) {
		absolutetime_to_nanoseconds(mach_absolute_time(), &t0);
		f0 = (uint32_t)q->mq_rx_frames;
		timed = 1;
	}

	mwx_dma_rx_dequeue(sc, q, &ml);
    if (q->mq_cons != before)
        mwx_queue_fill(sc, q); /* includes a held partial MPDU */

	if (ml_empty(&ml))
		return;

	mwx_dma_rx_process(sc, &ml);

	if (timed) {
		absolutetime_to_nanoseconds(mach_absolute_time(), &t1);
		nsf = (uint32_t)(q->mq_rx_frames - f0);
		smtw_rx_pass_ns += t1 - t0;
		smtw_rx_pass_frames += (uint32_t)nsf;
		smtw_rx_pass_n++;
	}
}

struct mbuf *
mwx_mcu_alloc_msg(size_t len)
{
	const int headspace = sizeof(struct mwx_mcu_txd);
	struct mbuf *m;

	/* Allocate mbuf with enough space */
	m = MCLGETL(NULL, M_DONTWAIT, len + headspace);
	if (m == NULL)
		return NULL;
	mbuf_setlen(m, len + headspace);
	mbuf_pkthdr_setlen(m, len + headspace);
	m_adj(m, headspace);

	return m;
}

void
mwx_mcu_set_len(struct mbuf *m, void *end)
{
	uint8_t *start = mtod(m, uint8_t *);
	uint8_t *finish = (uint8_t *)end;
	int len = mbuf_pkthdr_len(m), adj;

	KASSERT(start <= finish && finish - start <= len);
	adj = len - (finish - start);
	m_adj(m, -adj);
}

int
mwx_mcu_send_mbuf(struct mwx_softc *sc, uint32_t cmd, struct mbuf *m, int *seqp)
{
	struct mwx_uni_txd *uni_txd;
	struct mwx_mcu_txd *mcu_txd;
	struct mwx_queue *q;
	uint32_t *txd, val;
	int s, rv, txd_len = 0, mcu_cmd = cmd & MCU_CMD_FIELD_ID_MASK;
	int tot_len, len = mbuf_pkthdr_len(m);
	size_t lead;
	uint8_t seq = 0;
	uint64_t enqueue_deadline;

	/* 参考抓包：把每条 MCU 命令的 id/长度/前 32 字节打到内核日志，
	 * 用于在"能工作的系统"上录下完整初始化序列。boot-arg mtkcmddump=1 开启。 */
	{
		static int dump_on = -1, cnt;
		if (dump_on < 0) {
			int v = 1;	/* 参考构建：默认开启，mtkcmddump=0 可关 */
			if (PE_parse_boot_argn("mtkcmddump", &v, sizeof(v)))
				dump_on = v ? 1 : 0;
			else
				dump_on = 1;
		}
		if (dump_on && cnt < 600) {
			int i, n = (len < 32) ? len : 32;
			const uint8_t *dp = (const uint8_t *)mtod(m, caddr_t);
			cnt++;
			printf("SimpleMtkWlan-mwx: MCUCMD %08x len=%d d=", cmd, len);
			for (i = 0; i < n; i++)
				printf("%02x", dp[i]);
			printf("\n");
		}
	}

	if (cmd == MCU_CMD_FW_SCATTER) {
		q = &sc->sc_txfwdlq;
		goto enqueue;
	}

	seq = ++sc->sc_mcu_seq & 0x0f;
	if (seq == 0)
		seq = ++sc->sc_mcu_seq & 0x0f;

	KASSERT(seq < nitems(sc->sc_mcu_wait));
	txd_len = cmd & MCU_CMD_FIELD_UNI ? sizeof(*uni_txd) : sizeof(*mcu_txd);
	tot_len = txd_len + len;
	lead = m_leadingspace(m);
	if (lead < (size_t)txd_len) {
		static uint32_t rebuild_log_count;
		struct mbuf *n;

		if (rebuild_log_count < 32) {
			MWX_DEV_LOG(sc,
			    "MCU tx mbuf rebuild cmd=0x%08x len=%d lead=%zu txd_len=%d\n",
			    cmd, len, lead, txd_len);
			rebuild_log_count++;
		}
		n = MCLGETL(NULL, M_DONTWAIT, len + txd_len);
		if (n == NULL) {
			m_freem(m);
			return ENOMEM;
		}
		mbuf_setlen(n, len + txd_len);
		mbuf_pkthdr_setlen(n, len + txd_len);
		if (len != 0 &&
		    mbuf_copydata(m, 0, len, mtod(n, uint8_t *) + txd_len) != 0) {
			m_freem(n);
			m_freem(m);
			return EINVAL;
		}
		m_freem(m);
		m = n;
	} else {
		m = m_prepend(m, txd_len, M_DONTWAIT);
		if (m == NULL)
			return ENOMEM;
	}
	txd = mtod(m, uint32_t *);
	memset(txd, 0, txd_len);

	val = (tot_len & MT_TXD0_TX_BYTES_MASK) |
	    MT_TX_TYPE_CMD | MT_TXD0_Q_IDX(MT_TX_MCU_PORT_RX_Q0);
	txd[0] = htole32(val);

	val = MT_TXD1_LONG_FORMAT | MT_HDR_FORMAT_CMD;
	txd[1] = htole32(val);

	if (cmd & MCU_CMD_FIELD_UNI) {
		uni_txd = (struct mwx_uni_txd *)txd;
		uni_txd->len = htole16(tot_len - sizeof(uni_txd->txd));
		uni_txd->option = MCU_CMD_UNI_EXT_ACK;
		uni_txd->cid = htole16(mcu_cmd);
		uni_txd->s2d_index = CMD_S2D_IDX_H2N;
		uni_txd->pkt_type = MCU_PKT_ID;
		uni_txd->seq = seq;
	} else {
		mcu_txd = (struct mwx_mcu_txd *)txd;
		mcu_txd->len = htole16(tot_len - sizeof(uni_txd->txd));
		mcu_txd->pq_id = htole16(MCU_PQ_ID(MT_TX_PORT_IDX_MCU,
			MT_TX_MCU_PORT_RX_Q0));
		mcu_txd->pkt_type = MCU_PKT_ID;
		mcu_txd->seq = seq;
		mcu_txd->cid = mcu_cmd;
		mcu_txd->s2d_index = CMD_S2D_IDX_H2N;
		mcu_txd->ext_cid = MCU_GET_EXT_CMD(cmd);

		if (mcu_txd->ext_cid || (cmd & MCU_CMD_FIELD_CE)) {
			if (cmd & MCU_CMD_FIELD_QUERY)
				mcu_txd->set_query = MCU_Q_QUERY;
			else
				mcu_txd->set_query = MCU_Q_SET;
			mcu_txd->ext_cid_ack = !!mcu_txd->ext_cid;
		} else {
			mcu_txd->set_query = MCU_Q_NA;
		}
	}

	if (seqp != NULL) {
		memset(&sc->sc_mcu_wait[seq], 0, sizeof(sc->sc_mcu_wait[0]));
		sc->sc_mcu_wait[seq].mcu_cmd = cmd;
		*seqp = seq;
	}
	q = &sc->sc_txmcuq;
enqueue:

	if (cmd != MCU_CMD_FW_SCATTER) {
		static uint32_t mcu_tx_log_count;

		if (mcu_tx_log_count < 96) {
			MWX_DEV_LOG(sc,
			    "mcu tx cmd=0x%08x seq=%u len=%d txd_len=%d q_reg=0x%08x\n",
			    cmd, seq, len, txd_len, q->mq_regbase);
			mcu_tx_log_count++;
		}
#ifdef MWX_PACKET_HEXDUMP
		pkt_hex_dump(m);
#endif
	}

    clock_interval_to_deadline(3, kSecondScale, &enqueue_deadline);
	s = splnet();
	while (1) {
		rv = mwx_dma_tx_enqueue(sc, q, m);
		if (rv != EBUSY)
			break;
        mwx_intr_rescue(sc);
        if (mach_absolute_time() >= enqueue_deadline) {
            MWX_DEV_LOG(sc, "[SP5] MCU TX queue stalled cmd=%x reg=%x\n", cmd, q->mq_regbase);
            rv = EWOULDBLOCK;
            break;
        }
		q->mq_wakeme = 1;
		tsleep_nsec(q, 0, "mwxq", MSEC_TO_NSEC(10));
	}
	splx(s);
	if (rv != 0) {
		if (seqp != NULL)
			memset(&sc->sc_mcu_wait[seq], 0,
			    sizeof(sc->sc_mcu_wait[0]));
		m_freem(m);
	}
	return rv;
}

int
mwx_mcu_send_msg(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len,
    int *seqp)
{
	struct mbuf *m;

	m = mwx_mcu_alloc_msg(len);
	if (m == NULL)
		return ENOMEM;

	if (len != 0)
		memcpy(mtod(m, caddr_t), data, len);

	return mwx_mcu_send_mbuf(sc, cmd, m, seqp);
}

int
mwx_mcu_send_wait(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len)
{
	int rv, seq;

	rv = mwx_mcu_send_msg(sc, cmd, data, len, &seq);
	if (rv != 0)
		return rv;
	return mwx_mcu_wait_resp_int(sc, cmd, seq, NULL);
}

int
mwx_mcu_send_mbuf_wait(struct mwx_softc *sc, uint32_t cmd, struct mbuf *m)
{
	int rv, seq;

	rv = mwx_mcu_send_mbuf(sc, cmd, m, &seq);
	if (rv != 0)
		return rv;
	return mwx_mcu_wait_resp_int(sc, cmd, seq, NULL);
}

void
mwx_mcu_rx_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mwx_mcu_rxd *rxd;
	uint32_t cmd, mcu_int = 0;
	uint8_t rxd_eid, rxd_ext_eid, rxd_seq;
	int len, rxd_size;

	{
		uint8_t *q = mtod(m, uint8_t *);
		int ql = mbuf_len(m);
		int qi, qn = ql < 40 ? ql : 40;
		char qb[3*40+1]; int qo=0;
		for (qi = 0; qi < qn; qi++) { const char *hx="0123456789abcdef"; qb[qo++]=hx[(q[qi]>>4)&0xf]; qb[qo++]=hx[q[qi]&0xf]; }
		qb[qo]=0;
		MWX_DEV_LOG(sc, "RXEV len=%d hex=%s\n", ql, qb);
	}
	rxd_size = MT7921_MCU_RXD_SIZE;
	if ((m = m_pullup(m, sizeof(*rxd) + rxd_size)) == NULL)
		return;
	m_adj(m, rxd_size);
	rxd = mtod(m, struct mwx_mcu_rxd *);

	if (rxd->ext_eid == MCU_EXT_EVENT_RATE_REPORT) {
		printf("%s: MCU_EXT_EVENT_RATE_REPORT COMMAND\n", DEVNAME(sc));
		m_freem(m);
		return;
	}

	len = le16toh(rxd->len);
	/* make sure all the data is in one mbuf */
	if ((m = m_pullup(m, len)) == NULL) {
		printf("%s: mwx_mcu_rx_event m_pullup failed\n", DEVNAME(sc));
		return;
	}
	/* refetch after pullup */
	rxd = mtod(m, struct mwx_mcu_rxd *);
	rxd_eid = rxd->eid;
	rxd_ext_eid = rxd->ext_eid;
	rxd_seq = rxd->seq;
	m_adj(m, sizeof(*rxd));

	{
		/* Diagnostic: trace MCU events once association starts. */
		static uint32_t ev_log_count;

		if (sc->sc_ic.ic_state >= IEEE80211_S_AUTH && ev_log_count < 200) {
			MWX_DEV_LOG(sc, "mcu event eid=0x%02x ext=0x%02x seq=%u len=%d\n",
			    rxd_eid, rxd_ext_eid, rxd_seq, len);
			ev_log_count++;
		}
	}

	switch (rxd_eid) {
	case MCU_EVENT_SCHED_SCAN_DONE:
	case MCU_EVENT_SCAN_DONE:
		mt7921_mcu_scan_event(sc, m);
		break;
	case MCU_EVENT_BSS_BEACON_LOSS: {
		/*
		 * Firmware stopped hearing the AP (Linux: connection loss). As
		 * iwm_rx_bmiss(): send a directed probe request first; if the
		 * AP does not answer, the management timer drops net80211 back
		 * to scanning, and the native layer reports the disconnect.
		 */
		struct ieee80211com *ic = &sc->sc_ic;

		MWX_DEV_LOG(sc, "beacon loss state=%d mgt_timer=%d\n",
		    ic->ic_state, ic->ic_mgt_timer);
		if (ic->ic_opmode == IEEE80211_M_STA &&
		    ic->ic_state == IEEE80211_S_RUN && ic->ic_mgt_timer == 0)
			IEEE80211_SEND_MGMT(ic, ic->ic_bss,
			    IEEE80211_FC0_SUBTYPE_PROBE_REQ, 0);
		break;
	}
#if 0
	case MCU_EVENT_BSS_ABSENCE:
		mt7921_mcu_bss_event(dev, skb);
		break;
#endif
	case MCU_EVENT_DBG_MSG: {
		/* Same layout as Linux mt7921_mcu_debug_msg_event(). */
		struct {
			uint16_t	id;
			uint8_t		type;
			uint8_t		flag;
			uint32_t	value;
			uint16_t	len;
			uint8_t		content[512];
		} __packed *msg;
		static uint32_t dbg_log_count;

		if (mbuf_len(m) >= 10 && dbg_log_count < 400) {
			char text[257];
			size_t n, i;

			msg = mtod(m, typeof(msg));
			n = le16toh(msg->len);
			if (n > mbuf_len(m) - 10)
				n = mbuf_len(m) - 10;
			if (n > sizeof(text) - 1)
				n = sizeof(text) - 1;
			for (i = 0; i < n; i++) {
				uint8_t c = msg->content[i];
				text[i] = (c >= 0x20 && c < 0x7f) ? c : ' ';
			}
			text[n] = '\0';
			MWX_DEV_LOG(sc, "fw dbg type=%u id=%u value=0x%x: %s\n",
			    msg->type, le16toh(msg->id), le32toh(msg->value), text);
			dbg_log_count++;
		}
		break;
	}
	case MCU_EVENT_COREDUMP:
		/* it makes little sense to write the coredump down */
		if (!sc->sc_resetting)
			printf("%s: coredump event\n", DEVNAME(sc));
		mwx_reset(sc);
		break;
	case MCU_EVENT_LP_INFO:
		mt7921_mcu_low_power_event(sc, m);
		break;
	case MCU_EVENT_TX_DONE:
		mt7921_mcu_tx_done_event(sc, m);
		break;
	case 0x6:
		printf("%s: MAGIC COMMAND\n", DEVNAME(sc));
	default:
		if (rxd_seq == 0 || rxd_seq >= nitems(sc->sc_mcu_wait)) {
			/*
			 * seq 0 is an unsolicited event (Linux routes !seq to
			 * mt7921_mcu_rx_unsolicited_event); not a command reply.
			 */
			static uint32_t unsolicited_log_count;

			if (unsolicited_log_count++ < 32)
				MWX_DEV_LOG(sc, "mcu unsolicited event eid=0x%02x "
				    "ext=0x%02x seq=%u len=%d\n", rxd_eid,
				    rxd_ext_eid, rxd_seq, len);
			break;
		}

		cmd = sc->sc_mcu_wait[rxd_seq].mcu_cmd;

		if (cmd == MCU_CMD_PATCH_SEM_CONTROL ||
		    cmd == MCU_CMD_PATCH_FINISH_REQ) {
			mcu_int = rxd_ext_eid;
			MWX_DEV_LOG(sc, "MCU patch response cmd=0x%08x seq=%u status=0x%x\n",
			    cmd, rxd_seq, mcu_int);
		} else if (cmd == MCU_EXT_CMD_THERMAL_CTRL) {
			if (mbuf_len(m) < sizeof(uint32_t) * 2)
				break;
			mcu_int = le32toh(mtod(m, uint32_t *)[1]);
		} else if (cmd == MCU_EXT_CMD_EFUSE_ACCESS) {
			//ret = mt7921_mcu_parse_eeprom(sc, m);
			printf("%s: mcu resp no handled yet\n", DEVNAME(sc));
		} else if (cmd == MCU_UNI_CMD_DEV_INFO_UPDATE ||
		    cmd == MCU_UNI_CMD_BSS_INFO_UPDATE ||
		    cmd == MCU_UNI_CMD_STA_REC_UPDATE ||
		    cmd == MCU_UNI_CMD_HIF_CTRL ||
		    cmd == MCU_UNI_CMD_OFFLOAD ||
		    cmd == MCU_UNI_CMD_SUSPEND) {
			struct mt7921_mcu_uni_event *event;

			if (mbuf_len(m) < sizeof(*event))
				break;
			event = mtod(m, struct mt7921_mcu_uni_event *);
			mcu_int = le32toh(event->status);
		} else if (cmd == MCU_CE_QUERY_REG_READ) {
			struct mt7921_mcu_reg_event *event;

			if (mbuf_len(m) < sizeof(*event))
				break;
			event = mtod(m, struct mt7921_mcu_reg_event *);
			mcu_int = le32toh(event->val);
		}

		sc->sc_mcu_wait[rxd_seq].mcu_int = mcu_int;
		sc->sc_mcu_wait[rxd_seq].mcu_m = m;
		wakeup(&sc->sc_mcu_wait[rxd_seq]);
		return;
	}

	m_freem(m);
}


// Modified 2026-10-25: SP5 services MCU replies before fw_loaded is set.
// All ring access is routed through the IRQ workloop, including during attach.
struct mwx_mcu_wait_check {
    struct mwx_softc *sc;
    int seq;
    bool ready;
    bool unavailable;
    bool trace;
};

static IOReturn
mwx_mcu_wait_check_action(OSObject *, void *arg0, void *, void *, void *)
{
    auto c = static_cast<mwx_mcu_wait_check *>(arg0);
    auto sc = c->sc;
    if (!sc->sc_memh || sc->sc_suspended || sc->sc_detaching) {
        c->unavailable = true;
        return kIOReturnNotReady;
    }
    // A reply can arrive before the waiter is registered: inspect the slot
    // before sleeping, rather than requiring a subsequent wakeup() signal.
    if (sc->sc_mcu_wait[c->seq].mcu_m == NULL)
        mwx_intr(sc);
    c->ready = sc->sc_mcu_wait[c->seq].mcu_m != NULL;
    if (c->trace) {
        MWX_DEV_LOG(sc, "[SP5] MCU wait seq=%d ready=%d intr=%u sta=%08x ena=%08x "
            "txmcu cpu=%u dma=%u prod=%u cons=%u rxmcu dma=%u cons=%u\n",
            c->seq, c->ready, sc->sc_intr_count,
            mwx_read(sc, MT_WFDMA0_HOST_INT_STA), mwx_read(sc, MT_WFDMA0_HOST_INT_ENA),
            mwx_read(sc, sc->sc_txmcuq.mq_regbase + MT_DMA_CPU_IDX),
            mwx_read(sc, sc->sc_txmcuq.mq_regbase + MT_DMA_DMA_IDX),
            sc->sc_txmcuq.mq_prod, sc->sc_txmcuq.mq_cons,
            mwx_read(sc, sc->sc_rxmcuq.mq_regbase + MT_DMA_DMA_IDX), sc->sc_rxmcuq.mq_cons);
    }
    return kIOReturnSuccess;
}

static int
mwx_mcu_wait_ready(struct mwx_softc *sc, int seq)
{
    if (!sc || seq <= 0 || seq >= (int)nitems(sc->sc_mcu_wait)) return EINVAL;
    auto ih = (pci_intr_handle_t)sc->sc_ih;
    if (!ih || !ih->workloop) return ENXIO;
    uint64_t deadline;
    clock_interval_to_deadline(3, kSecondScale, &deadline);
    mwx_mcu_wait_check check{sc, seq, false, false, false};
    unsigned polls = 0;
    for (;;) {
        IOReturn gateResult = ih->workloop->runAction(mwx_mcu_wait_check_action, ih, &check);
        if (check.unavailable || gateResult != kIOReturnSuccess) return ENXIO;
        if (check.ready) {
            if (!sc->sc_fw_loaded)
                MWX_DEV_LOG(sc, "[SP5] bootstrap MCU response seq=%d polls=%u\n", seq, polls);
            return 0;
        }
        if (mach_absolute_time() >= deadline) {
            check.trace = true;
            ih->workloop->runAction(mwx_mcu_wait_check_action, ih, &check);
            return check.ready ? 0 : EWOULDBLOCK;
        }
        ++polls;
        // commandSleep releases the network gate; outside it msleep is used.
        // A lost wakeup costs one 10ms slice, not the entire three-second wait.
        int rv = tsleep_nsec(&sc->sc_mcu_wait[seq], 0, "mwxwait", MSEC_TO_NSEC(10));
        if (rv != 0 && rv != EWOULDBLOCK) return rv;
    }
}

int
mwx_mcu_wait_resp_int(struct mwx_softc *sc, uint32_t cmd, int seq,
    uint32_t *val)
{
	int rv;

	KASSERT(seq < nitems(sc->sc_mcu_wait));

	rv = mwx_mcu_wait_ready(sc, seq);
	if (rv != 0) {
		printf("%s: command %x timeout\n", DEVNAME(sc), cmd);
		mwx_reset(sc);
		return rv;
	}

	if (sc->sc_mcu_wait[seq].mcu_m != NULL) {
		m_freem(sc->sc_mcu_wait[seq].mcu_m);
		sc->sc_mcu_wait[seq].mcu_m = NULL;
	}
	if (val != NULL)
		*val = sc->sc_mcu_wait[seq].mcu_int;
	return 0;
}

int
mwx_mcu_wait_resp_msg(struct mwx_softc *sc, uint32_t cmd, int seq,
    struct mbuf **mp)
{
	int rv;

	KASSERT(seq < nitems(sc->sc_mcu_wait));

	rv = mwx_mcu_wait_ready(sc, seq);
	if (rv != 0) {
		printf("%s: command %x timeout\n", DEVNAME(sc), cmd);
		mwx_reset(sc);
		return rv;
	}
	if (sc->sc_mcu_wait[seq].mcu_m == NULL) {
		printf("%s: command response missing\n", DEVNAME(sc));
		return ENOENT;
	}
	if (mp != NULL)
		*mp = sc->sc_mcu_wait[seq].mcu_m;
	else
		m_freem(sc->sc_mcu_wait[seq].mcu_m);
	sc->sc_mcu_wait[seq].mcu_m = NULL;
	return 0;
}

int
mwx_dma_disable(struct mwx_softc *sc, int force)
{
	int rv;

	/* disable WFDMA0 */
	mwx_clear(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
	    MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
	    MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);

	rv = mwx_poll(sc, MT_WFDMA0_GLO_CFG, 0,
	    MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY, 100);
	if (!force && rv != 0)
		return rv;

	/* disable DMASHDL and set bypass */
	mwx_clear(sc, MT_WFDMA0_GLO_CFG_EXT0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE);
	mwx_set(sc, MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS);

	if (force) {
		/* reset */
		mwx_clear(sc, MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST |
		    MT_WFDMA0_RST_LOGIC_RST);
		mwx_set(sc, MT_WFDMA0_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST |
		    MT_WFDMA0_RST_LOGIC_RST);
		delay(20);
	}

	return 0;
}

void
mwx_dma_enable(struct mwx_softc *sc)
{
#define PREFETCH(base, depth)   ((base) << 16 | (depth))
	/* configure perfetch settings */
	mwx_write(sc, MT_WFDMA0_RX_RING0_EXT_CTRL, PREFETCH(0x0, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING2_EXT_CTRL, PREFETCH(0x40, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING3_EXT_CTRL, PREFETCH(0x80, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING4_EXT_CTRL, PREFETCH(0xc0, 0x4));
	mwx_write(sc, MT_WFDMA0_RX_RING5_EXT_CTRL, PREFETCH(0x100, 0x4));

	mwx_write(sc, MT_WFDMA0_TX_RING0_EXT_CTRL, PREFETCH(0x140, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING1_EXT_CTRL, PREFETCH(0x180, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING2_EXT_CTRL, PREFETCH(0x1c0, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING3_EXT_CTRL, PREFETCH(0x200, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING4_EXT_CTRL, PREFETCH(0x240, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING5_EXT_CTRL, PREFETCH(0x280, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING6_EXT_CTRL, PREFETCH(0x2c0, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING16_EXT_CTRL, PREFETCH(0x340, 0x4));
	mwx_write(sc, MT_WFDMA0_TX_RING17_EXT_CTRL, PREFETCH(0x380, 0x4));

	/* reset dma idx */
	mwx_write(sc, MT_WFDMA0_RST_DTX_PTR, ~0);

	/* configure delay interrupt */
	mwx_write(sc, MT_WFDMA0_PRI_DLY_INT_CFG0, 0);

	mwx_set(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_WB_DDONE |
	    MT_WFDMA0_GLO_CFG_FIFO_LITTLE_ENDIAN |
	    MT_WFDMA0_GLO_CFG_CLK_GAT_DIS |
	    MT_WFDMA0_GLO_CFG_OMIT_TX_INFO |
	    MT_WFDMA0_GLO_CFG_DMA_SIZE(3) |
	    MT_WFDMA0_GLO_CFG_FIFO_DIS_CHECK |
	    MT_WFDMA0_GLO_CFG_RX_WB_DDONE |
	    MT_WFDMA0_GLO_CFG_CSR_DISP_BASE_PTR_CHAIN_EN |
	    MT_WFDMA0_GLO_CFG_OMIT_RX_INFO_PFET2);

	mwx_barrier(sc);
	mwx_set(sc, MT_WFDMA0_GLO_CFG,
	    MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);

	mwx_set(sc, MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT);

	/* enable interrupts for TX/RX rings */
	mwx_write(sc, MT_WFDMA0_HOST_INT_ENA, sc->sc_intr_mask);
	mwx_set(sc, MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE);
	mwx_write(sc, MT_PCIE_MAC_INT_ENABLE, 0xff);
}

int
mwx_mcu_fw_pmctrl(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
		mwx_write(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_SET_OWN);
		if (mwx_poll(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_OWN_SYNC,
		    4, 50) == 0)
			break;
	}

	if (i == MWX_MCU_INIT_RETRY_COUNT) {
		printf("%s: firmware own failed\n", DEVNAME(sc));
		return EIO;
	}

	return 0;
}

int
mwx_mcu_drv_pmctrl(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < MWX_MCU_INIT_RETRY_COUNT; i++) {
		mwx_write(sc, MT_CONN_ON_LPCTL, PCIE_LPCR_HOST_CLR_OWN);
		delay(3000);
		if (mwx_poll(sc, MT_CONN_ON_LPCTL, 0,
		    PCIE_LPCR_HOST_OWN_SYNC, 50) == 0)
			break;
	}

	if (i == MWX_MCU_INIT_RETRY_COUNT) {
		printf("%s: driver own failed\n", DEVNAME(sc));
		return EIO;
	}

	return 0;
}

int
mwx_wfsys_reset(struct mwx_softc *sc)
{
	/* Linux mt792x_wfsys_reset: MT7921 uses 0x18000140, MT7922 uses 0x7c000140 */
	uint32_t addr = (sc->sc_hwtype == MWX_HW_MT7922) ?
	    MT7925_WFSYS_SW_RST_B : MT_WFSYS_SW_RST_B;

	DPRINTF("%s: WFSYS reset\n", DEVNAME(sc));

	mwx_clear(sc, addr, WFSYS_SW_RST_B);
	delay(50 * 1000);
	mwx_set(sc, addr, WFSYS_SW_RST_B);

	return mwx_poll(sc, addr, WFSYS_SW_INIT_DONE,
	    WFSYS_SW_INIT_DONE, 500);
}

/*
 * PCIe function level reset (FLR), the same thing Linux's
 * pci_reset_function() does for mt792x when the device wedge survives a
 * WFSYS reset. After a long high-load run the MT7922 can end up in a state
 * where BAR accesses are accepted but silently dropped: the WFSYS reset
 * and the firmware download "succeed" and the MCU never starts, which is
 * how a build that only re-downloads firmware ends up binding to a radio
 * that cannot scan. FLR resets the whole function underneath us.
 *
 * Must be called with the device quiesced (DMA off, interrupts masked) and
 * before touching the rings again: everything in the chip is gone after it.
 */
#ifndef PCI_CAP_ID_EXP
#define PCI_CAP_ID_EXP		0x10	/* PCI Express capability */
#endif
#ifndef PCIR_EXPRESS_DEVICE_CTL
#define PCIR_EXPRESS_DEVICE_CTL	0x08	/* Device Control, cap-relative */
#endif
#ifndef PCIEM_DEVCTL_BCR_FLR
#define PCIEM_DEVCTL_BCR_FLR	0x8000	/* Initiate Function Level Reset */
#endif

int
mwx_pcie_flr(struct mwx_softc *sc)
{
	UInt8 cap = 0;
	uint16_t dctl;
	int i;

	if (sc->sc_tag == NULL)
		return EINVAL;

	if (sc->sc_tag->findPCICapability(PCI_CAP_ID_EXP, &cap) == 0)
		return ENXIO;

	dctl = sc->sc_tag->configRead16((UInt16)(cap + PCIR_EXPRESS_DEVICE_CTL));
	sc->sc_tag->configWrite16((UInt16)(cap + PCIR_EXPRESS_DEVICE_CTL),
	    dctl | PCIEM_DEVCTL_BCR_FLR);

	/*
	 * The bit is self-clearing; PCIe allows 100 ms for the reset to
	 * finish. Poll it, then leave the function a little extra time to
	 * come back before the caller reprograms BARs and rings.
	 */
	for (i = 0; i < 30; i++) {
		delay(10 * 1000);
		if ((sc->sc_tag->configRead16((UInt16)(cap +
		    PCIR_EXPRESS_DEVICE_CTL)) & PCIEM_DEVCTL_BCR_FLR) == 0)
			break;
	}
	delay(50 * 1000);

	return (i < 30) ? 0 : ETIMEDOUT;
}


/*
 * To be honest this is ridiculous.
 */
uint32_t
mwx_reg_addr(struct mwx_softc *sc, uint32_t reg)
{
	static const struct {
		uint32_t phys;
		uint32_t mapped;
		uint32_t size;
	} fixed_map[] = {
	{ 0x820d0000, 0x30000, 0x10000 }, /* WF_LMAC_TOP (WF_WTBLON) */
	{ 0x820ed000, 0x24800, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_MIB) */
	{ 0x820e4000, 0x21000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_TMAC) */
	{ 0x820e7000, 0x21e00, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_DMA) */
	{ 0x820eb000, 0x24200, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_LPON) */
	{ 0x820e2000, 0x20800, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_AGG) */
	{ 0x820e3000, 0x20c00, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_ARB) */
	{ 0x820e5000, 0x21400, 0x00800 }, /* WF_LMAC_TOP BN0 (WF_RMAC) */
	{ 0x00400000, 0x80000, 0x10000 }, /* WF_MCU_SYSRAM */
	{ 0x00410000, 0x90000, 0x10000 }, /* WF_MCU_SYSRAM (conf register) */
	{ 0x40000000, 0x70000, 0x10000 }, /* WF_UMAC_SYSRAM */
	{ 0x54000000, 0x02000, 0x01000 }, /* WFDMA PCIE0 MCU DMA0 */
	{ 0x55000000, 0x03000, 0x01000 }, /* WFDMA PCIE0 MCU DMA1 */
	{ 0x58000000, 0x06000, 0x01000 }, /* WFDMA PCIE1 MCU DMA0 (MEM_DMA) */
	{ 0x59000000, 0x07000, 0x01000 }, /* WFDMA PCIE1 MCU DMA1 */
	{ 0x7c000000, 0xf0000, 0x10000 }, /* CONN_INFRA */
	{ 0x7c020000, 0xd0000, 0x10000 }, /* CONN_INFRA, WFDMA */
	{ 0x7c060000, 0xe0000, 0x10000 }, /* CONN_INFRA, conn_host_csr_top */
	{ 0x80020000, 0xb0000, 0x10000 }, /* WF_TOP_MISC_OFF */
	{ 0x81020000, 0xc0000, 0x10000 }, /* WF_TOP_MISC_ON */
	{ 0x820c0000, 0x08000, 0x04000 }, /* WF_UMAC_TOP (PLE) */
	{ 0x820c8000, 0x0c000, 0x02000 }, /* WF_UMAC_TOP (PSE) */
	{ 0x820cc000, 0x0e000, 0x01000 }, /* WF_UMAC_TOP (PP) */
	{ 0x820cd000, 0x0f000, 0x01000 }, /* WF_MDP_TOP */
	{ 0x820ce000, 0x21c00, 0x00200 }, /* WF_LMAC_TOP (WF_SEC) */
	{ 0x820cf000, 0x22000, 0x01000 }, /* WF_LMAC_TOP (WF_PF) */
	{ 0x820e0000, 0x20000, 0x00400 }, /* WF_LMAC_TOP BN0 (WF_CFG) */
	{ 0x820e1000, 0x20400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_TRB) */
	{ 0x820e9000, 0x23400, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_WTBLOFF) */
	{ 0x820ea000, 0x24000, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_ETBF) */
	{ 0x820ec000, 0x24600, 0x00200 }, /* WF_LMAC_TOP BN0 (WF_INT) */
	{ 0x820f0000, 0xa0000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_CFG) */
	{ 0x820f1000, 0xa0600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_TRB) */
	{ 0x820f2000, 0xa0800, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_AGG) */
	{ 0x820f3000, 0xa0c00, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_ARB) */
	{ 0x820f4000, 0xa1000, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_TMAC) */
	{ 0x820f5000, 0xa1400, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_RMAC) */
	{ 0x820f7000, 0xa1e00, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_DMA) */
	{ 0x820f9000, 0xa3400, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_WTBLOFF) */
	{ 0x820fa000, 0xa4000, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_ETBF) */
	{ 0x820fb000, 0xa4200, 0x00400 }, /* WF_LMAC_TOP BN1 (WF_LPON) */
	{ 0x820fc000, 0xa4600, 0x00200 }, /* WF_LMAC_TOP BN1 (WF_INT) */
	{ 0x820fd000, 0xa4800, 0x00800 }, /* WF_LMAC_TOP BN1 (WF_MIB) */
	};
	int i;

	if (reg < 0x100000)
		return reg;

	for (i = 0; i < nitems(fixed_map); i++) {
		uint32_t ofs;

		if (reg < fixed_map[i].phys)
			continue;

		ofs = reg - fixed_map[i].phys;
		if (ofs > fixed_map[i].size)
			continue;

		return fixed_map[i].mapped + ofs;
	}

	if ((reg >= 0x18000000 && reg < 0x18c00000) ||
	    (reg >= 0x70000000 && reg < 0x78000000) ||
	    (reg >= 0x7c000000 && reg < 0x7c400000))
		return mt7921_map_reg_l1(sc, reg);

	panic("%s: Access to currently unsupported address %08x\n",
	    DEVNAME(sc), reg);
}

int
mwx_init_hardware(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "hardware init start\n");
	MXMARK("hw:init-entry");
	MXGATE_RV(40, "hardware init entry", MWX_GATE_STOP);
	/* reset dma */
	MXMARK("hw:dma-reset-before");
	rv = mwx_dma_reset(sc, 1);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init dma reset failed error=%d\n", rv);
		mwx_boot_mark(sc, 10, (uint32_t)rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "hardware init dma reset ok\n");
	mwx_boot_mark(sc, 10, 0);
	MXMARK("hw:dma-reset-after");
	MXGATE_RV(41, "after dma reset", MWX_GATE_STOP);

	/*
	 * force firmware operation mode into normal state,
	 * which should be set before firmware download stage.
	 */
	mwx_write(sc, MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE);
	mwx_barrier(sc);
	MWX_DEV_LOG(sc, "hardware init normal firmware mode set\n");
	MXMARK("hw:swdef-mode-set");

	rv = mt7921_mcu_init(sc);
	if (rv == MWX_GATE_STOP)
		return rv;
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init MCU init failed error=%d\n", rv);
		mwx_boot_mark(sc, 11, (uint32_t)rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "hardware init MCU init ok\n");
	mwx_boot_mark(sc, 12, 0);
	MXGATE_RV(47, "before eeprom setup", MWX_GATE_STOP);
	/* TODO override eeprom for systems with FDT */
	rv = mt7921_mcu_set_eeprom(sc);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init EEPROM setup failed error=%d\n", rv);
		mwx_boot_mark(sc, 12, (uint32_t)rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "hardware init EEPROM setup ok\n");
	MXGATE_RV(48, "before mac init", MWX_GATE_STOP);
	mwx_mac_init(sc);
	MWX_DEV_LOG(sc, "mac init done\n");
	MXGATE_RV(49, "after mac init", MWX_GATE_STOP);
	mwx_boot_mark(sc, 13, 0);

	sc->sc_vif.vif_mn.wcid = MWX_WTBL_RESERVED;

	/* MAYBE alloc beacon and mgmt frame wcid 0 here */

	MWX_DEV_LOG(sc, "hardware init complete\n");
	mwx_boot_mark(sc, 14, 0);
	return 0;

 fail:
	/* reset dma */
	MWX_DEV_LOG(sc, "hardware init recovery dma reset start\n");
	MXMARK("hw:recovery-dma-reset-before");
	rv = mwx_dma_reset(sc, 1);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "hardware init recovery dma reset failed error=%d\n",
		    rv);
		return rv;
	}
	return EAGAIN;
}

int
mt7921_mcu_init(struct mwx_softc *sc)
{
	int rv;

	MWX_DEV_LOG(sc, "MCU init start\n");
	MXMARK("mcu:entry");
	MXGATE_RV(42, "mcu init entry", MWX_GATE_STOP);
	/* this read is needed to make interrupts work */
	(void) mwx_read(sc, MT_TOP_LPCR_HOST_BAND0);
	mwx_write(sc, MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_DRV_OWN);
	if (mwx_poll(sc, MT_TOP_LPCR_HOST_BAND0, 0, MT_TOP_LPCR_HOST_FW_OWN,
	    5000) != 0) {
	    MWX_DEV_LOG(sc, "MCU init timeout for driver own\n");
	    return EIO;
	}
	MWX_DEV_LOG(sc, "MCU init driver own ok\n");
	MXMARK("mcu:driver-own-ok");

	mwx_set(sc, MT_PCIE_MAC_PM, MT_PCIE_MAC_PM_L0S_DIS);
	MXMARK("mcu:pm-l0s-disabled");

	MXGATE_RV(43, "before firmware load", MWX_GATE_STOP);
	MXMARK("mcu:firmware-load-before");
	if ((rv = mwx_load_firmware(sc)) != 0) {
		MWX_DEV_LOG(sc, "MCU init firmware load failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "MCU init firmware load ok\n");
	MXMARK("mcu:firmware-load-after");
	MXGATE_RV(44, "after firmware load", MWX_GATE_STOP);

	/*
	 * 0.5.12：GET_NIC_CAPAB 会偶发失败。
	 *
	 * 2026-11-19 17:03 那次启动实测：
	 *   interrupt status=0x00000001 ... bootstrap MCU response seq=1 polls=1
	 *   GET_NIC_CAPAB response size error / MCU init NIC capability failed error=22
	 *   → preinit error=35 → attach rejected → 整机没有 en1。
	 * 同一天前几次启动都正常，说明不是代码路径问题，而是固件刚 START 完、
	 * MCU 第一条应答还没就绪（拿到的消息长度不足 sizeof(cap_hdr)）。
	 * 这里隔 50ms 重发，最多再试 2 次；失败才真的判死。
	 */
	rv = mt7921_mcu_get_nic_capability(sc);
	for (int i = 0; i < 2 && rv != 0; i++) {
		MWX_DEV_LOG(sc, "MCU nic capab retry %d (rv=%d)\n", i + 1, rv);
		delay(50 * 1000);
		rv = mt7921_mcu_get_nic_capability(sc);
	}
	if (rv != 0) {
		MWX_DEV_LOG(sc, "MCU init NIC capability failed error=%d\n", rv);
		return rv;
	}
	MWX_DEV_LOG(sc, "MCU init NIC capability ok\n");
	MXMARK("mcu:nic-capability-ok");
	MXGATE_RV(45, "after nic capability", MWX_GATE_STOP);
	if ((rv = mt7921_mcu_fw_log_2_host(sc, 1)) != 0) {
		MWX_DEV_LOG(sc, "MCU init firmware log enable failed error=%d\n",
		    rv);
		return rv;
	}

	/* TODO mark MCU running */

	MXGATE_RV(46, "after mcu init complete", MWX_GATE_STOP);
	MWX_DEV_LOG(sc, "MCU init complete\n");
	return 0;
}

static inline uint32_t
mwx_get_data_mode(struct mwx_softc *sc, uint32_t info)
{
	uint32_t mode = DL_MODE_NEED_RSP;

	if (info == PATCH_SEC_NOT_SUPPORT)
		return mode;
	switch (info & PATCH_SEC_ENC_TYPE_MASK) {
	case PATCH_SEC_ENC_TYPE_PLAIN:
		break;
	case PATCH_SEC_ENC_TYPE_AES:
		mode |= DL_MODE_ENCRYPT;
		mode |= (info << DL_MODE_KEY_IDX_SHIFT) & DL_MODE_KEY_IDX_MASK;
		mode |= DL_MODE_RESET_SEC_IV;
		break;
	case PATCH_SEC_ENC_TYPE_SCRAMBLE:
		mode |= DL_MODE_ENCRYPT;
		mode |= DL_CONFIG_ENCRY_MODE_SEL;
		mode |= DL_MODE_RESET_SEC_IV;
		break;
	default:
		printf("%s: encryption type not supported\n", DEVNAME(sc));
	}
	return mode;
}

static inline uint32_t
mwx_mcu_gen_dl_mode(uint8_t feature_set)
{
	uint32_t ret = DL_MODE_NEED_RSP;

	if (feature_set & FW_FEATURE_SET_ENCRYPT)
		ret |= (DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV);
	if (feature_set & FW_FEATURE_ENCRY_MODE)
		ret |= DL_CONFIG_ENCRY_MODE_SEL;

	/* FW_FEATURE_SET_KEY_IDX_MASK == DL_MODE_KEY_IDX_MASK */
	ret |= feature_set & FW_FEATURE_SET_KEY_IDX_MASK;

	return ret;
}


int
mwx_load_firmware(struct mwx_softc *sc)
{
	struct mwx_patch_hdr *hdr;
	struct mwx_fw_trailer *fwhdr;
	const char *rompatch, *fw;
	u_char *buf = NULL, *fwbuf = NULL, *dl;
	size_t buflen = 0, fwlen = 0, offset = 0;
	uint32_t reg, n_region, override = 0, option = 0;
	int i, rv, sem;

	MWX_DEV_LOG(sc, "firmware load start hwtype=%s\n",
	    sc->sc_hwtype == MWX_HW_MT7922 ? "MT7922" : "MT7921");
	reg = mwx_read(sc, MT_CONN_ON_MISC) & MT_TOP_MISC2_FW_N9_RDY;
	if (reg == MT_TOP_MISC2_FW_N9_RDY && !sc->sc_force_fw_reload) {
		MWX_DEV_LOG(sc, "firmware already downloaded status=0x%08x\n", reg);
		return 0;
	}
	if (sc->sc_force_fw_reload)
		MWX_DEV_LOG(sc, "firmware N9_RDY=0x%08x ignored, forcing reload\n",
		    reg);
	if (reg != 0)
		MWX_DEV_LOG(sc, "firmware partially up status=0x%08x, reloading\n", reg);

	switch (sc->sc_hwtype) {
	case MWX_HW_MT7921:
		rompatch = MT7921_ROM_PATCH;
		fw = MT7921_FIRMWARE_WM;
		break;
	case MWX_HW_MT7922:
		rompatch = MT7922_ROM_PATCH;
		fw = MT7922_FIRMWARE_WM;
		break;
	}
	MWX_DEV_LOG(sc, "firmware selected patch=%s wm=%s\n", rompatch, fw);

	if ((rv = loadfirmware(rompatch, &buf, &buflen)) != 0) {
		MWX_DEV_LOG(sc, "patch firmware load failed name=%s error=%d\n",
		    rompatch, rv);
		return rv;
	}
	if ((rv = loadfirmware(fw, &fwbuf, &fwlen)) != 0) {
		MWX_DEV_LOG(sc, "WM firmware load failed name=%s error=%d\n",
		    fw, rv);
		free(buf, M_DEVBUF, buflen);
		return rv;
	}
	MWX_DEV_LOG(sc, "firmware blobs loaded patch_size=%zu wm_size=%zu\n",
	    buflen, fwlen);

	rv = mwx_mcu_patch_sem_ctrl(sc, 1);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "patch semaphore acquire failed error=%d\n", rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "patch semaphore acquired\n");

	if (buflen < sizeof(*hdr)) {
		MWX_DEV_LOG(sc, "invalid patch firmware size=%zu min=%zu\n",
		    buflen, sizeof(*hdr));
		rv = EINVAL;
		goto out;
	}
	hdr = (struct mwx_patch_hdr *)buf;
	n_region = be32toh(hdr->desc.n_region);
	if (buflen < sizeof(*hdr) + n_region * sizeof(struct mwx_patch_sec)) {
		MWX_DEV_LOG(sc, "invalid patch firmware short header size=%zu regions=%u\n",
		    buflen, n_region);
		rv = EINVAL;
		goto out;
	}
	MWX_DEV_LOG(sc, "patch header hw_sw=0x%x patch_ver=0x%x regions=%u build=%.15s\n",
	    be32toh(hdr->hw_sw_ver), be32toh(hdr->patch_ver),
	    n_region, hdr->build_date);

	for (i = 0; i < n_region; i++) {
		struct mwx_patch_sec *sec;
		uint32_t len, addr, mode, sec_info;

		sec = (struct mwx_patch_sec *)(buf + sizeof(*hdr) +
		    i * sizeof(*sec));
		if ((be32toh(sec->type) & PATCH_SEC_TYPE_MASK) !=
		    PATCH_SEC_TYPE_INFO) {
			MWX_DEV_LOG(sc, "invalid patch region index=%d type=0x%x\n",
			    i, be32toh(sec->type));
			rv = EINVAL;
			goto out;
		}

		addr = be32toh(sec->info.addr);
		len = be32toh(sec->info.len);
		dl = buf + be32toh(sec->offs);
		sec_info = be32toh(sec->info.sec_key_idx);
		mode = mwx_get_data_mode(sc, sec_info);
		MWX_DEV_LOG(sc, "patch region index=%d addr=0x%08x len=%u mode=0x%08x sec=0x%08x\n",
		    i, addr, len, mode, sec_info);

		if (dl + len > buf + buflen) {
			MWX_DEV_LOG(sc, "patch region index=%d exceeds payload len=%u\n",
			    i, len);
			rv = EINVAL;
			goto out;
		}

		rv = mwx_mcu_init_download(sc, addr, len, mode);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "patch download request failed index=%d error=%d\n",
			    i, rv);
			goto out;
		}
		rv = mwx_mcu_send_firmware(sc, MCU_CMD_FW_SCATTER,
		    dl, len, 4096);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "patch send failed index=%d error=%d\n",
			    i, rv);
			goto out;
		}
	}

	delay(5000);
	rv = mwx_mcu_start_patch(sc);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "patch start failed error=%d\n", rv);
		goto out;
	}
	MWX_DEV_LOG(sc, "patch start ok\n");

out:
	sem = mwx_mcu_patch_sem_ctrl(sc, 0);
	if (sem != 0)
		rv = sem;
	if (rv != 0)
		goto fail;

	if (fwlen < sizeof(*fwhdr)) {
		MWX_DEV_LOG(sc, "invalid WM firmware size=%zu min=%zu\n",
		    fwlen, sizeof(*fwhdr));
		rv = EINVAL;
		goto fail;
	}
	fwhdr = (struct mwx_fw_trailer *)(fwbuf + fwlen - sizeof(*fwhdr));
	MWX_DEV_LOG(sc, "WM header version=%.10s build=%.15s chip=0x%02x eco=0x%02x regions=%u\n",
	    fwhdr->fw_ver, fwhdr->build_date, fwhdr->chip_id,
	    fwhdr->eco_code, fwhdr->n_region);

	if (fwlen < sizeof(*fwhdr) +
	    fwhdr->n_region * sizeof(struct mwx_fw_region)) {
		MWX_DEV_LOG(sc, "invalid WM firmware short header size=%zu regions=%u\n",
		    fwlen, fwhdr->n_region);
		rv = EINVAL;
		goto fail;
	}

	for (i = 0; i < fwhdr->n_region; i++) {
		struct mwx_fw_region *region;
		uint32_t len, addr, mode;

		region = (struct mwx_fw_region *)((u_char *)fwhdr -
		    (fwhdr->n_region - i) * sizeof(*region));

		addr = le32toh(region->addr);
		len = le32toh(region->len);
		mode = mwx_mcu_gen_dl_mode(region->feature_set);

		if (region->feature_set & FW_FEATURE_OVERRIDE_ADDR)
			override = addr;
		MWX_DEV_LOG(sc, "WM region index=%d addr=0x%08x len=%u mode=0x%08x feature=0x%02x offset=%zu\n",
		    i, addr, len, mode, region->feature_set, offset);

		if (offset + len > fwlen - sizeof(*fwhdr) -
		    fwhdr->n_region * sizeof(struct mwx_fw_region)) {
			MWX_DEV_LOG(sc, "WM region index=%d exceeds payload len=%u offset=%zu\n",
			    i, len, offset);
			rv = EINVAL;
			goto fail;
		}

		if (region->feature_set & FW_FEATURE_NON_DL) {
			offset += len;
			continue;
		}

		rv = mwx_mcu_init_download(sc, addr, len, mode);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "WM download request failed index=%d error=%d\n",
			    i, rv);
			goto fail;
		}

		rv = mwx_mcu_send_firmware(sc, MCU_CMD_FW_SCATTER,
		    fwbuf + offset, len, 4096);
		if (rv != 0) {
			MWX_DEV_LOG(sc, "WM send failed index=%d error=%d\n",
			    i, rv);
			goto fail;
		}
		offset += len;
	}

	if (override != 0)
		option |= FW_START_OVERRIDE;

	rv = mwx_mcu_start_firmware(sc, override, option);
	if (rv != 0) {
		MWX_DEV_LOG(sc, "firmware start failed override=0x%08x option=0x%08x error=%d\n",
		    override, option, rv);
		goto fail;
	}
	MWX_DEV_LOG(sc, "firmware start ok override=0x%08x option=0x%08x\n",
	    override, option);

	/* XXX should not busy poll here */
	if (mwx_poll(sc, MT_CONN_ON_MISC, MT_TOP_MISC2_FW_N9_RDY,
	    MT_TOP_MISC2_FW_N9_RDY, 1500) != 0) {
		MWX_DEV_LOG(sc, "firmware ready poll timed out\n");
		rv = EIO;
		goto fail;
	}

	MWX_DEV_LOG(sc, "firmware loaded and ready\n");
	rv = 0;


	{
		uint32_t n = mtktr_idx; if (n > 128) n = 128;
		uint32_t start = mtktr_idx - n; uint32_t k;
		printf("SimpleMtkWlan-mwx: TRACE begin n=%u total=%u\n", n, mtktr_idx);
		for (k = 0; k < n; k++) {
			struct mtktr *t = &mtktr_buf[(start + k) % MTKTR_N];
			printf("SimpleMtkWlan-mwx: TRC %c %08x %08x\n",
			    t->op ? 'W' : 'R', t->addr, t->val);
		}
		printf("SimpleMtkWlan-mwx: TRACE end\n");
	}
fail:
	if (buf != NULL)
		free(buf, M_DEVBUF, buflen);
	if (fwbuf != NULL)
		free(fwbuf, M_DEVBUF, fwlen);
	return rv;
}

int
mwx_mac_wtbl_update(struct mwx_softc *sc, int idx)
{
	mwx_rmw(sc, MT_WTBL_UPDATE,
	    (idx & MT_WTBL_UPDATE_WLAN_IDX_MASK) | MT_WTBL_UPDATE_ADM_COUNT_CLEAR,
	    MT_WTBL_UPDATE_WLAN_IDX_MASK);

	return mwx_poll(sc, MT_WTBL_UPDATE, 0, MT_WTBL_UPDATE_BUSY, 5000);
}

void
mwx_mac_init_band(struct mwx_softc *sc, uint32_t band)
{
	mwx_rmw(sc, MT_TMAC_CTCR0(band), 0x3f, MT_TMAC_CTCR0_INS_DDLMT_REFTIME);
	mwx_set(sc, MT_TMAC_CTCR0(band),
	    MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN |
	    MT_TMAC_CTCR0_INS_DDLMT_EN);

	mwx_set(sc, MT_WF_RMAC_MIB_TIME0(band), MT_WF_RMAC_MIB_RXTIME_EN);
	mwx_set(sc, MT_WF_RMAC_MIB_AIRTIME0(band), MT_WF_RMAC_MIB_RXTIME_EN);

	/* enable MIB tx-rx time reporting */
	mwx_set(sc, MT_MIB_SCR1(band), MT_MIB_TXDUR_EN);
	mwx_set(sc, MT_MIB_SCR1(band), MT_MIB_RXDUR_EN);

	mwx_rmw(sc, MT_DMA_DCR0(band),
	    8191 << MT_DMA_DCR0_MAX_RX_LEN_SHIFT, MT_DMA_DCR0_MAX_RX_LEN_MASK);
	/* disable rx rate report by default due to hw issues */
	mwx_clear(sc, MT_DMA_DCR0(band), MT_DMA_DCR0_RXD_G5_EN);

	/* filter out non-resp frames and get instantaneous signal reporting */
	mwx_rmw(sc, MT_WTBLOFF_TOP_RSCR(band),
	    0 << MT_WTBLOFF_TOP_RSCR_RCPI_MODE_SHIFT |
	    0x3 << MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_SHIFT,
	    MT_WTBLOFF_TOP_RSCR_RCPI_MODE_MASK |
	    MT_WTBLOFF_TOP_RSCR_RCPI_PARAM_MASK);
}

void
mwx_mac_init(struct mwx_softc *sc)
{
	int i;

	mwx_rmw(sc, MT_MDP_DCR1, 8191 << MT_MDP_DCR1_MAX_RX_LEN_SHIFT,
	    MT_MDP_DCR1_MAX_RX_LEN_MASK);

	/* enable hardware de-agg */
    /* Prefer whole MPDUs so each A-MSDU goes through BA/replay once.
     * The RX fallback reconstructs firmware-deaggregated subframes. */
	mwx_clear(sc, MT_MDP_DCR0, MT_MDP_DCR0_DAMSDU_EN);
#if 0
	/* not enabled since our stack does not handle 802.3 frames */
	/* enable hardware rx header translation */
	mwx_set(sc, MT_MDP_DCR0, MT_MDP_DCR0_RX_HDR_TRANS_EN);
#endif

	for (i = 0; i < MWX_WTBL_SIZE; i++)
		mwx_mac_wtbl_update(sc, i);

	mwx_mac_init_band(sc, 0);
	mwx_mac_init_band(sc, 1);

	sc->sc_rxfilter = mwx_read(sc, MT_WF_RFCR(0));
}

int
mwx_mcu_patch_sem_ctrl(struct mwx_softc *sc, int semget)
{
#define	PATCH_SEM_RELEASE		0
#define PATCH_SEM_GET			1
#define	PATCH_NOT_DL_SEM_FAIL		0
#define	PATCH_IS_DL			1
#define	PATCH_NOT_DL_SEM_SUCCESS	2
#define	PATCH_REL_SEM_SUCCESS		3

	uint32_t op = semget ? PATCH_SEM_GET : PATCH_SEM_RELEASE;
	struct {
		uint32_t op;
	} req = {
		.op = htole32(op),
	};
	int rv, seq;
	uint32_t sem;

	rv = mwx_mcu_send_msg(sc, MCU_CMD_PATCH_SEM_CONTROL,
	    &req, sizeof(req), &seq);
	if (rv != 0)
		return rv;

	rv = mwx_mcu_wait_resp_int(sc, MCU_CMD_PATCH_SEM_CONTROL, seq, &sem);
	if (rv != 0)
		return rv;

	if (semget) {
		switch (sem) {
		case PATCH_IS_DL:
			return -1;
		case PATCH_NOT_DL_SEM_SUCCESS:
			return 0;
		default:
			DPRINTF("%s: failed to %s patch semaphore\n",
			    DEVNAME(sc), "get");
			return EAGAIN;
		}
	} else {
		switch (sem) {
		case PATCH_REL_SEM_SUCCESS:
			return 0;
		default:
			DPRINTF("%s: failed to %s patch semaphore\n",
			    DEVNAME(sc), "release");
			return EAGAIN;
		}
	}
}

int
mwx_mcu_init_download(struct mwx_softc *sc, uint32_t addr,
    uint32_t len, uint32_t mode)
{
	struct {
		uint32_t addr;
		uint32_t len;
		uint32_t mode;
	} req = {
		.addr = htole32(addr),
		.len = htole32(len),
		.mode = htole32(mode),
	};
	int cmd;

	if (addr == 0x200000 || addr == 0x900000)
		cmd = MCU_CMD_PATCH_START_REQ;
	else
		cmd = MCU_CMD_TARGET_ADDRESS_LEN_REQ;

	return mwx_mcu_send_wait(sc, cmd, &req, sizeof(req));
}

int
mwx_mcu_send_firmware(struct mwx_softc *sc, int cmd, u_char *data,
    size_t len, size_t max_len)
{
	size_t cur_len;
	int rv;

	/*
	 * Each chunk is sent in a single mbuf together with the MCU TXD.
	 * On macOS anything above a 4 KB cluster needs a 16 KB jumbo
	 * cluster, which may not be available (ENOMEM). Keep chunk + TXD
	 * within 4 KB, as Linux mt76 does (4096 - headroom).
	 */
	if (max_len + sizeof(struct mwx_mcu_txd) > 4096)
		max_len = 4096 - sizeof(struct mwx_mcu_txd);

	while (len > 0) {
		cur_len = len;
		if (cur_len > max_len)
			cur_len = max_len;

		rv = mwx_mcu_send_msg(sc, cmd, data, cur_len, NULL);
		if (rv != 0)
			return rv;

		data += cur_len;
		len -= cur_len;

		mwx_dma_tx_cleanup(sc, &sc->sc_txfwdlq);
	}

	return 0;
}

int
mwx_mcu_start_patch(struct mwx_softc *sc)
{
	struct {
		uint8_t check_crc;
		uint8_t reserved[3];
	} req = {
		.check_crc = 0,
	};

	return mwx_mcu_send_wait(sc, MCU_CMD_PATCH_FINISH_REQ, &req,
	    sizeof(req));
}

int
mwx_mcu_start_firmware(struct mwx_softc *sc, uint32_t addr, uint32_t option)
{
	struct {
		uint32_t option;
		uint32_t addr;
	} req = {
		.option = htole32(option),
		.addr = htole32(addr),
	};

	return mwx_mcu_send_wait(sc, MCU_CMD_FW_START_REQ, &req, sizeof(req));
}

int
mt7921_mcu_get_nic_capability(struct mwx_softc *sc)
{
	struct mt76_connac_cap_hdr {
		uint16_t	n_elements;
		uint16_t	pad;
	} __packed *hdr;
	struct tlv_hdr {
		uint32_t	type;
		uint32_t	len;
	} __packed *tlv;
	struct mt76_connac_phy_cap {
		uint8_t		ht;
		uint8_t		vht;
		uint8_t		_5g;
		uint8_t		max_bw;
		uint8_t		nss;
		uint8_t		dbdc;
		uint8_t		tx_ldpc;
		uint8_t		rx_ldpc;
		uint8_t		tx_stbc;
		uint8_t		rx_stbc;
		uint8_t		hw_path;
		uint8_t		he;
	} __packed *cap;
	struct mbuf *m;
	int rv, seq, count, i;

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_GET_NIC_CAPAB, NULL, 0, &seq);
	if (rv != 0)
		return rv;

	rv = mwx_mcu_wait_resp_msg(sc, MCU_CE_CMD_GET_NIC_CAPAB, seq, &m);
	if (rv != 0)
		return rv;

	/* the message was already pulled up by mwx_mcu_rx_event() */
	if (mbuf_len(m) < sizeof(*hdr)) {
		printf("%s: GET_NIC_CAPAB response size error\n", DEVNAME(sc));
		m_freem(m);
		return EINVAL;
	}
	hdr = mtod(m, struct mt76_connac_cap_hdr *);
	count = le16toh(hdr->n_elements);
	m_adj(m, sizeof(*hdr));

	for (i = 0; i < count; i++) {
		uint32_t type, len;

		if (mbuf_len(m) < sizeof(*tlv)) {
			printf("%s: GET_NIC_CAPAB tlv size error\n",
			    DEVNAME(sc));
			m_freem(m);
			return EINVAL;
		}

		tlv = mtod(m, struct tlv_hdr *);
		type = le32toh(tlv->type);
		len = le32toh(tlv->len);
		m_adj(m, sizeof(*tlv));

		if (mbuf_len(m) < len)
			break;
		switch (type) {
		case MT_NIC_CAP_6G:
			/* TODO 6GHZ SUPPORT */
			sc->sc_capa.has_6ghz = /* XXX 1 */ 0;
			break;
		case MT_NIC_CAP_MAC_ADDR:
			if (len < ETHER_ADDR_LEN)
				break;
			memcpy(sc->sc_lladdr, mtod(m, caddr_t), ETHER_ADDR_LEN);
			break;
		case MT_NIC_CAP_PHY:
			if (len < sizeof(*cap))
				break;
			cap = mtod(m, struct mt76_connac_phy_cap *);

			sc->sc_capa.num_streams = cap->nss;
			sc->sc_capa.antenna_mask = (1U << cap->nss) - 1;
			sc->sc_capa.has_2ghz = cap->hw_path & 0x01;
			sc->sc_capa.has_5ghz = cap->hw_path & 0x02;
			break;
		case MT_NIC_CAP_TX_RESOURCE:
			/* unused on PCIe devices */
			break;
		}
		m_adj(m, len);
	}

	printf("%s: address %s\n", DEVNAME(sc), ether_sprintf(sc->sc_lladdr));

	m_freem(m);
	return 0;
}

int
mt7921_mcu_fw_log_2_host(struct mwx_softc *sc, uint8_t ctrl)
{
	struct {
		uint8_t	ctrl;
		uint8_t	pad[3];
	} req = {
		.ctrl = ctrl,
	};

	return mwx_mcu_send_msg(sc, MCU_CE_CMD_FWLOG_2_HOST, &req,
	    sizeof(req), NULL);
}

int
mt7921_mcu_set_eeprom(struct mwx_softc *sc)
{
	struct req_hdr {
		uint8_t	buffer_mode;
		uint8_t	format;
		uint8_t pad[2];
	} req = {
		.buffer_mode = EE_MODE_EFUSE,
		.format = EE_FORMAT_WHOLE,
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_EFUSE_BUFFER_MODE, &req,
	    sizeof(req));
}

int
mt7921_mcu_set_rts_thresh(struct mwx_softc *sc, uint32_t val, uint8_t band)
{
	struct {
		uint8_t		prot_idx;
		uint8_t		band;
		uint8_t		rsv[2];
		uint32_t	len_thresh;
		uint32_t	pkt_thresh;
	} __packed req = {
		.prot_idx = 1,
		.band = band,
		.len_thresh = htole32(val),
		.pkt_thresh = htole32(0x2),
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_PROTECT_CTRL, &req,
	    sizeof(req));
}

int
mwx_mcu_set_deep_sleep(struct mwx_softc *sc, int ena)
{
	struct mwx_connac_config req = {
		.resp_type = 0,
	};

	DPRINTF("%s: %s deep sleep\n", DEVNAME(sc), ena ? "enable" : "disable");
	snprintf((char *)req.data, sizeof(req.data), "KeepFullPwr %d", !ena);
	return mwx_mcu_send_msg(sc, MCU_CE_CMD_CHIP_CONFIG, &req,
	     sizeof(req), NULL);
}

void
mt7921_mcu_low_power_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mt7921_mcu_lp_event {
		uint8_t state;
		uint8_t reserved[3];
	} __packed *event;

	if (mbuf_len(m) < sizeof(*event))
		return;
	event = mtod(m, struct mt7921_mcu_lp_event *);
    if (sc->sc_join_lp_logs++ < 32)
        MWX_DEV_LOG(sc, "[SP5] low-power event state_byte=%u net_state=%d mgt_timer=%d\n",
            event->state, sc->sc_ic.ic_state, sc->sc_ic.ic_mgt_timer);
	DPRINTF("%s: low power event state %d\n", DEVNAME(sc), event->state);
}

void
mt7921_mcu_tx_done_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct mt7921_mcu_tx_done_event {
		uint8_t		pid;
		uint8_t		status;
		uint16_t	seq;
		uint8_t		wlan_idx;
		uint8_t		tx_cnt;
		uint16_t	tx_rate;
		uint8_t		flag;
		uint8_t		tid;
		uint8_t		rsp_rate;
		uint8_t		mcs;
		uint8_t		bw;
		uint8_t		tx_pwr;
		uint8_t		reason;
		uint8_t		rsv0[1];
		uint32_t	delay;
		uint32_t	timestamp;
		uint32_t	applied_flag;
		uint8_t		txs[28];
		uint8_t		rsv1[32];
	} __packed *event;

	if (mbuf_len(m) < sizeof(*event))
		return;
	event = mtod(m, struct mt7921_mcu_tx_done_event *);
	// TODO mt7921_mac_add_txs(dev, event->txs);
}

int
mt7921_mcu_hw_scan(struct mwx_softc *sc, int bgscan)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_channel *c;
	struct mt76_connac_hw_scan_req	*req;
	struct mbuf *m;
	int n_ssids = 0;
	int rv;
	uint8_t nchan, n_2g = 0, n_5g = 0;
	unsigned nsel;
	bool fullScan;
#ifdef AIRPORT_WCL
	bool nativeRestricted = ic->ic_wcl_scan_requested && ic->ic_wcl_scan_restricted;
	const unsigned joinChannel = ic->ic_wcl_join_requested ? ic->ic_wcl_join_channel : 0;
#endif

	/*
	 * 扫描期间必须让固件保持全功率。
	 *
	 * 深睡眠在 preinit 就被打开（mwx_mcu_set_deep_sleep(sc, 1)），
	 * 之前只有 AUTH / ASSOC 两处会关掉，扫描这段一直漏着。
	 * 实测 3 个通道扫了 16.7 秒 —— 平均每通道 5.6 秒，而请求的
	 * dwell 只有 120ms、超时 360ms，正是「每个通道都要等固件醒
	 * 过来」的特征。唤醒延迟远大于驻留时间。
	 */
	(void)mwx_mcu_set_deep_sleep(sc, 0);
	sc->sc_t_scan_req = mwx_now_ms();

	/*
	 * 受限扫描的通道位图由 macOS 给，实测在这台机器上只覆盖 14 个
	 * 2.4GHz 通道，一个 5GHz 都没有 —— 而目标网络在 5GHz/36。
	 * 受限扫描因此永远找不到它，net80211 只能一轮轮重扫：
	 * 实测连续 19 轮、27.8 秒，其中固件真正扫描只占 2.8 秒。
	 *
	 * 连续两轮受限扫描还没连上，就放宽到全通道。正常情况第一轮
	 * 就能命中，不会走到这里。
	 */
	/*
	 * 决定性规则（不再依赖轮数：sc_scan_rounds 会随状态机重启被清零，
	 * 之前的判据时灵时不灵，实测出现过受限范围只剩 1 个通道的情况）。
	 *
	 *   有明确目标信道 joinChannel != 0 → 只扫那一个，最快；
	 *   没有目标且是前台扫描          → 全通道，保证能找到；
	 *   后台扫描                      → 保留 macOS 的限制，省电。
	 */
	if (nativeRestricted && joinChannel == 0 && !bgscan) {
		MWX_DEV_LOG(sc, "scan: no join target, widening restricted "
		    "scope to all channels\n");
		nativeRestricted = false;
	}

	m = mwx_mcu_alloc_msg(sizeof(*req));
	if (m == NULL)
		return ENOMEM;
	req = mtod(m, struct mt76_connac_hw_scan_req *);
	/* The mbuf payload is not initialized by allocation. */
	memset(req, 0, sizeof(*req));

	sc->sc_flags |= MWX_FLAG_SCANNING;
	sc->sc_scan_seq_num = (sc->sc_scan_seq_num + 1) & 0x7f;
	sc->sc_scan_completion_pending = false;

	req->seq_num = sc->sc_scan_seq_num /* | sc->sc_band_idx << 7 */;
	req->bss_idx = /* mvif->idx */ 0;
	req->scan_type = /* sreq->n_ssids ? 1 : */ 0;
	req->probe_req_num = /* sreq->n_ssids ? 2 : */ 0;
	req->version = 1;

#ifdef NOTYET
	for (i = 0; i < sreq->n_ssids; i++) {
		if (!sreq->ssids[i].ssid_len)
			continue;
		req->ssids[i].ssid_len = htole32(sreq->ssids[i].ssid_len);
		memcpy(req->ssids[i].ssid, sreq->ssids[i].ssid,
		    sreq->ssids[i].ssid_len);
		n_ssids++;
	}
#endif

	req->ssid_type = n_ssids ? 0x4 : 0x1;
	req->ssid_type_ext = n_ssids ? 1 : 0;
	req->ssids_num = n_ssids;

	/*
	 * The firmware reads only the 32-entry channels[] array: ext_channels[]
	 * is the 6GHz extension of newer chips and MT7921/MT7922 firmware
	 * ignores it. A full sweep needs 41 entries (14 x 2GHz + 27 x 5GHz), so
	 * listing channels in ascending order pushed 140/144/149/153/157/161/
	 * 165/169/173 into that ignored array. Result: every 5GHz AP above
	 * channel 136 was invisible while 2.4GHz and low 5GHz worked, and a
	 * phone hotspot disappeared the moment it moved to 5GHz. Count the set
	 * first and, when it does not fit, ask for a full-channel scan instead
	 * of silently dropping the top of the 5GHz band.
	 */
	nsel = 0;
	for (c = &ic->ic_channels[1];
	    c <= &ic->ic_channels[IEEE80211_CHAN_MAX]; c++) {
		if (c->ic_flags == 0)
			continue;
#ifdef AIRPORT_WCL
		if (!MtkScanPlan::selected(ic->ic_wcl_scan_channels,
		    nativeRestricted, ieee80211_mhz2ieee(c->ic_freq, 0),
		    joinChannel))
			continue;
#endif
		if (IEEE80211_IS_CHAN_2GHZ(c))
			n_2g++;
		else
			n_5g++;
		nsel++;
	}

	/* A restricted empty set must not silently request every channel. */
	if (nsel == 0) {
		sc->sc_flags &= ~MWX_FLAG_SCANNING;
		m_freem(m);
		return EINVAL;
	}

	fullScan = nsel > (unsigned)nitems(req->channels);
	if (fullScan) {
		/* channel_type 0: let the firmware walk its own channel plan,
		 * which covers the channels the 32-entry array cannot hold. */
		req->channel_type = 0;
		req->channels_num = 0;
		req->ext_channels_num = 0;
		/*
		 * nchan 在这个分支里原本没赋值，而下面 timeout_value 是按它
		 * 算的。栈上的残值可能很小，固件就会收到一个极短的超时，
		 * 扫一两个通道就收摊了。
		 */
		nchan = (uint8_t)(nsel > 255 ? 255 : nsel);
		nchan = nsel > 64 ? 64 : (uint8_t)nsel;
	} else {
		for (nchan = 0, c = &ic->ic_channels[1];
		    c <= &ic->ic_channels[IEEE80211_CHAN_MAX]; c++) {
			struct mt76_connac_mcu_scan_channel *chan;

			if (c->ic_flags == 0)
				continue;
#ifdef AIRPORT_WCL
			if (!MtkScanPlan::selected(ic->ic_wcl_scan_channels,
			    nativeRestricted,
			    ieee80211_mhz2ieee(c->ic_freq, 0), joinChannel))
				continue;
#endif
			chan = &req->channels[nchan];
			/* TODO IEEE80211_IS_CHAN_6GHZ -> chan->band = 3*/
			chan->band = IEEE80211_IS_CHAN_2GHZ(c) ? 1 : 2;
			chan->channel_num =
			    ieee80211_mhz2ieee(c->ic_freq, 0);
			nchan++;
		}
		req->channel_type = 4;
		req->channels_num = nchan;
		req->ext_channels_num = 0;
	}

#ifdef AIRPORT_WCL
	/*
	 * Leave a breadcrumb in the IORegistry: a scan that covers too few
	 * channels used to be invisible from user space.
	 * bits 0-7 channels, 8-15 5GHz count, 16-23 join channel,
	 * bits 24-31 flags (0x1 scope restricted, 0x2 full-channel mode).
	 */
	ic->ic_wcl_scan_diag = (uint32_t)(nchan & 0xff) |
	    ((uint32_t)(n_5g & 0xff) << 8) |
	    ((uint32_t)(joinChannel & 0xff) << 16) |
	    ((uint32_t)((nativeRestricted ? 0x1 : 0x0) |
	     (fullScan ? 0x2 : 0x0)) << 24);
	MWX_DEV_LOG(sc,
	    "[SP7] scan scope native=%d target=%u selected=%u full=%d 2g=%u 5g=%u bg=%d\n",
	    nativeRestricted, joinChannel, nchan, fullScan, n_2g, n_5g, bgscan);
#endif

	/* 超时留一倍余量加 1s：原来零余量，通道切换和首帧捕获都会让它超期 */
	req->timeout_value = htole16(nchan * 120 * 2 + 1000);
	req->channel_min_dwell_time = htole16(120);
	req->channel_dwell_time = htole16(120);

	/* 供"这一轮到底扫完没有"判断用 */
	sc->sc_scan_req_chans = nchan;
	sc->sc_scan_ch_done = 0;
	sc->sc_t_scan_wait = mwx_now_ms();


#ifdef NOTYET
	if (sreq->ie_len > 0) {
		memcpy(req->ies, sreq->ie, sreq->ie_len);
		req->ies_len = htole16(sreq->ie_len);
	}
#endif

	/*
	 * 不要再置 SCAN_FUNC_SPLIT_SCAN。
	 *
	 * 分片扫描下，固件每扫完一个分片就上报一次 scan done，而
	 * mt7921_mcu_scan_event() 收到事件后立刻 mt7921_mcu_hw_scan_cancel()，
	 * 于是这一轮只扫了开头一小段就被取消，net80211 判定没找到目标，
	 * 重开一轮 —— 如此往复。
	 *
	 * 实测：41 个通道（含 27 个 5G）每轮只花 162ms，连扫 10 轮、
	 * 22.3 秒仍未关联；而单通道驻留 120ms 意味着 41 通道至少要 4.9 秒。
	 * 162ms 证明每轮只完成了第一片。
	 *
	 * 去掉之后固件一次扫完全部通道，一轮即可命中 5GHz 的目标。
	 */
	/* req->scan_func |= SCAN_FUNC_SPLIT_SCAN; */

	/* wildcard BSSID */
	memset(req->bssid, 0xff, ETHER_ADDR_LEN);
#ifdef NOTYET
	if (sreq->flags & NL80211_SCAN_FLAG_RANDOM_ADDR) {
		get_random_mask_addr(req->random_mac, sreq->mac_addr,
		    sreq->mac_addr_mask);
		req->scan_func |= SCAN_FUNC_RANDOM_MAC;
	}
#endif

	MWX_DEV_LOG(sc,
	    "scan request t=%u seq=%u channels=%u 2g=%u 5g=%u primary=%u ext=%u timeout=%u dwell=%u min_dwell=%u scan_func=0x%08x ssid_type=0x%x\n",
	    (unsigned)mwx_now_ms(),
	    sc->sc_scan_seq_num, nchan, n_2g, n_5g, req->channels_num,
	    req->ext_channels_num, le16toh(req->timeout_value),
	    le16toh(req->channel_dwell_time),
	    le16toh(req->channel_min_dwell_time),
	    le32toh(req->scan_func), req->ssid_type);

	rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_START_HW_SCAN, m, NULL);
	if (rv != 0)
		sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);

	return rv;
}

int
mt7921_mcu_hw_scan_cancel(struct mwx_softc *sc)
{
	struct {
		uint8_t		seq_num;
		uint8_t		is_ext_channel;
		uint8_t		rsv[2];
	} __packed req = {
		.seq_num = sc->sc_scan_seq_num,
	};
	int rv;

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_CANCEL_HW_SCAN, &req,
	    sizeof(req), NULL);
	if (rv == 0)
		sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
	return rv;
}

void
mwx_end_scan_task(void *arg)
{
	struct mwx_softc *sc = (struct mwx_softc *)arg;
	struct ieee80211com *ic = &sc->sc_ic;
	int s;

	s = splnet();
	// task_add is asynchronous: a new scan can start after its old event.
	if (!sc->sc_scan_completion_pending ||
	    sc->sc_scan_completed_seq != sc->sc_scan_seq_num ||
	    (sc->sc_flags & MWX_FLAG_SCANNING) ||
	    (ic->ic_state != IEEE80211_S_SCAN && ic->ic_state != IEEE80211_S_RUN)) {
		splx(s);
		return;
	}
	sc->sc_scan_completion_pending = false;
	ieee80211_end_scan(&ic->ic_if);
	/*
	 * 0.6.36：scan 结束后的 node 表规模。
	 * 与 mt7921_mcu_scan_event 里记下的「scan 前」节点数配对，就能回答
	 * 唯一还没答案的问题：RX 收到的那些帧，到底有没有变成 802.11 层的
	 * BSS 节点。airportd 的网络列表就是从这里长的，节点为 0 它当然
	 * 认为"没有这个网络"，join 一律 -3900。
	 */
	sc->sc_scan_after_nodes = (uint32_t)mwx_count_nodes(ic);
	splx(s);
}

void
mt7921_mcu_scan_event(struct mwx_softc *sc, struct mbuf *m)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct mt76_connac_hw_scan_done *event;
	uint32_t probe_sum = 0, mdrdy_sum = 0;
	int i, nodes_before;

	// A completion from a cancelled pre-sleep / previous scan must never
	// cancel the current scan or start another association after RUN.
	if (mbuf_len(m) < 8) {
		MWX_DEV_LOG(sc, "[SP6] ignored short scan completion len=%zu\n", mbuf_len(m));
		return;
	}
	event = mtod(m, struct mt76_connac_hw_scan_done *);
	if (!(sc->sc_flags & MWX_FLAG_SCANNING) || event->seq_num != sc->sc_scan_seq_num ||
	    (ic->ic_state != IEEE80211_S_SCAN &&
	    !(ic->ic_state == IEEE80211_S_RUN && (sc->sc_flags & MWX_FLAG_BGSCAN)))) {
		MWX_DEV_LOG(sc, "[SP6] ignored stale scan completion seq=%u current=%u flags=0x%x state=%d\n",
		    event->seq_num, sc->sc_scan_seq_num, sc->sc_flags, ic->ic_state);
		return;
	}
	/*
	 * 固件在扫描过程中会周期性上报中间状态（current_state = RUNNING）。
	 *
	 * 上游 mt76 只在 DONE 时才当作扫描结束，本地一直没做这个判断，
	 * 于是固件刚扫几个通道就被当成"完成"，驱动立刻 hw_scan_cancel()
	 * 并重启扫描。实测 41 个通道（含 27 个 5G）每轮只花 151ms、
	 * 连扫 10 轮 22 秒仍连不上 —— 因为 5G/36 一直没轮到。
	 *
	 * 这里只在明确收到 RUNNING(1) 时忽略，其余取值照旧处理，避免
	 * 枚举值猜错时把扫描永久卡住；另外设 50 次上限兜底。
	 */
	sc->sc_scan_last_state = event->current_state;
	sc->sc_scan_last_chdone = event->complete_channel_num;

	/*
	 * 固件一次上报只完成 complete_channel_num 个通道（实测恒为 1），
	 * 而原代码收到事件就 hw_scan_cancel()，于是每轮只扫 1 个通道，
	 * 8 轮才碰上目标信道，中间还夹着 cancel/重启约 2 秒的开销。
	 *
	 * 还没扫够请求的通道数就先不 cancel，让固件继续；6 秒兜底，
	 * 避免固件回一条就停住时把扫描永久挂起。
	 */
	if (event->complete_channel_num > sc->sc_scan_ch_done)
		sc->sc_scan_ch_done = event->complete_channel_num;
	if (sc->sc_scan_req_chans > 1 &&
	    sc->sc_scan_ch_done < sc->sc_scan_req_chans &&
	    (mwx_now_ms() - sc->sc_t_scan_wait) < 6000) {
		sc->sc_scan_partial++;
		MWX_DEV_LOG(sc, "scan: partial %u/%u (state=%u), keep scanning\n",
		    sc->sc_scan_ch_done, sc->sc_scan_req_chans,
		    event->current_state);
		return;
	}
	if (event->current_state == 1 && sc->sc_scan_mid_reports < 50) {
		sc->sc_scan_mid_reports++;
		MWX_DEV_LOG(sc, "scan: mid report #%u state=%u chdone=%u, waiting\n",
		    sc->sc_scan_mid_reports, event->current_state,
		    event->complete_channel_num);
		return;
	}

	sc->sc_scan_done_count++;
	if (sc->sc_t_scan_req != 0) {
		sc->sc_ms_scan_exec = mwx_now_ms() - sc->sc_t_scan_req;
		sc->sc_t_scan_req = 0;
		sc->sc_scan_rounds++;
	}
	nodes_before = mwx_count_nodes(ic);
	sc->sc_scan_last_ieee80211_nodes = nodes_before;

	if (mbuf_len(m) >= sizeof(*event)) {
		event = mtod(m, struct mt76_connac_hw_scan_done *);
		for (i = 0; i < MT76_HW_SCAN_DONE_MAX_CHANNEL_NUM; i++) {
			probe_sum += event->beacon_probe_num[i];
			mdrdy_sum += event->mdrdy_count[i];
		}
		MWX_DEV_LOG(sc,
		    "scan done #%u t=%u seq=%u complete_ch=%u state=%u version=%u beacon_scan=%u probe_sum=%u mdrdy_sum=%u beacon_2g=%u beacon_5g=%u nodes_before=%d rx_norm=%u rx_fail=%u\n",
		    sc->sc_scan_done_count, (unsigned)mwx_now_ms(), event->seq_num,
		    event->complete_channel_num, event->current_state,
		    event->version, le32toh(event->beacon_scan_num),
		    probe_sum, mdrdy_sum, le32toh(event->beacon_2g_num),
		    le32toh(event->beacon_5g_num), nodes_before,
		    sc->sc_rx_pkt_normal, sc->sc_rx_fill_fail);
	} else {
		MWX_DEV_LOG(sc,
		    "scan done #%u short event len=%zu nodes_before=%d rx_norm=%u rx_fail=%u\n",
		    sc->sc_scan_done_count, mbuf_len(m), nodes_before,
		    sc->sc_rx_pkt_normal, sc->sc_rx_fill_fail);
	}

	if (mt7921_mcu_hw_scan_cancel(sc) != 0)
		return;
	sc->sc_scan_completed_seq = event->seq_num;
	sc->sc_scan_completion_pending = true;
	task_add(systq, &sc->sc_scan_task);
}

int
mt7921_mcu_set_mac_enable(struct mwx_softc *sc, int band, int enable)
{
	struct {
		uint8_t		enable;
		uint8_t		band;
		uint8_t		rsv[2];
	} __packed req = {
		.enable = (uint8_t)enable,
		.band = (uint8_t)band,
	};

	return mwx_mcu_send_wait(sc, MCU_EXT_CMD_MAC_INIT_CTRL, &req,
	    sizeof(req));
}

int
mt7921_mcu_set_channel_domain(struct mwx_softc *sc)
{
	struct {
		uint8_t		alpha2[4]; /* regulatory_request.alpha2 */
		uint8_t		bw_2g;	/* BW_20_40M		0
					 * BW_20M		1
					 * BW_20_40_80M		2
					 * BW_20_40_80_160M	3
					 * BW_20_40_80_8080M	4
					 */
		uint8_t		bw_5g;
		uint8_t		bw_6g;
		uint8_t		pad;
		uint8_t		n_2ch;
		uint8_t		n_5ch;
		uint8_t		n_6ch;
		uint8_t		pad2;
	} __packed *hdr;
	struct {
		uint16_t	hw_value;
		uint16_t	pad;
		uint32_t	flags;
	} __packed *channel;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_channel *chan;
	struct mbuf *m;
	int i, len, rv;
	int n_2ch = 0, n_5ch = 0, n_6ch = 0;

	len = sizeof(*hdr) + IEEE80211_CHAN_MAX * sizeof(channel);
	m = mwx_mcu_alloc_msg(len);
	if (m == NULL)
		return ENOMEM;
	hdr = (decltype(hdr))mbuf_data(m);

	hdr->alpha2[0] = '0';
	hdr->alpha2[1] = '0';

	channel = (decltype(channel))(hdr + 1);

	hdr->bw_2g = 0;	/* BW_20_40M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_2GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_2ch++;
	}
	hdr->bw_5g = 3; /* BW_20_40_80_160M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_5GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_5ch++;
	}
#ifdef NOTYET
	/* 6GHz handling */
	hdr->bw_6g = 3; /* BW_20_40_80_160M */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		chan = &ic->ic_channels[i];
		if (!IEEE80211_IS_CHAN_6GHZ(chan))
			continue;

		channel->hw_value = htole16(ieee80211_chan2ieee(ic, chan));
		channel->flags = htole32(0);	/* XXX */

		channel++;
		n_6ch++;
	}
#endif

	memcpy(hdr->alpha2, sc->sc_alpha2, sizeof(sc->sc_alpha2));
	hdr->n_2ch = n_2ch;
	hdr->n_5ch = n_5ch;
	hdr->n_6ch = n_6ch;

	mwx_mcu_set_len(m, channel);
	rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_SET_CHAN_DOMAIN, m, NULL);
	return rv;
}

/*
 * Channel width and center for the firmware. Until the association
 * response has been parsed (sc_chw_valid, set on RUN) this is the
 * 20 MHz control channel; afterwards it is what net80211 negotiated
 * (ni_chw, center in ni_chan->ic_center_freq1). Channel flags only say
 * what a channel could do, so they are not used here.
 */
void
mwx_bss_chandef(struct mwx_softc *sc, struct ieee80211_channel *channel,
    uint8_t *bw, uint8_t *control, uint8_t *center)
{
	struct ieee80211_node *ni = sc->sc_ic.ic_bss;

	*control = ieee80211_mhz2ieee(channel->ic_freq, 0);
	*center = *control;
	*bw = CMD_CBW_20MHZ;
	if (!sc->sc_chw_valid || ni == NULL || ni->ni_chan != channel)
		return;
	switch (ni->ni_chw) {
	case IEEE80211_CHAN_WIDTH_40:
		*bw = CMD_CBW_40MHZ;
		break;
	case IEEE80211_CHAN_WIDTH_80:
		*bw = CMD_CBW_80MHZ;
		break;
	case IEEE80211_CHAN_WIDTH_160:
		*bw = CMD_CBW_160MHZ;
		break;
	default:
		return;
	}
	*center = ieee80211_mhz2ieee(channel->ic_center_freq1, 0);
}

int
mt7921_mcu_set_chan_info(struct mwx_softc *sc, int cmd)
{
	struct ieee80211_channel *channel;
	struct {
		uint8_t		control_ch;
		uint8_t		center_ch;
		uint8_t		bw;
		uint8_t		tx_streams_num;
		uint8_t		rx_streams;	/* mask or num */
		uint8_t		switch_reason;
		uint8_t		band_idx;
		uint8_t		center_ch2;	/* for 80+80 only */
		uint16_t	cac_case;
		uint8_t		channel_band;
		uint8_t		rsv0;
		uint32_t	outband_freq;
		uint8_t		txpower_drop;
		uint8_t		ap_bw;
		uint8_t		ap_center_ch;
		uint8_t		rsv1[57];
	} __packed req = {
		.tx_streams_num = sc->sc_capa.num_streams,
		.rx_streams = sc->sc_capa.antenna_mask,
		.band_idx = 0,	/* XXX 0 or 1 */
	};

	if (sc->sc_ic.ic_opmode == IEEE80211_M_STA && sc->sc_ic.ic_bss != NULL)
		channel = sc->sc_ic.ic_bss->ni_chan;
	else
		channel = sc->sc_ic.ic_ibss_chan;

	mwx_bss_chandef(sc, channel, &req.bw, &req.control_ch,
	    &req.center_ch);

#ifdef NOTYET
	if (channel->ic_flags & IEEE80211_CHAN_6GHZ)
		req.channel_band = 2;
	else
#endif
	if (channel->ic_flags & IEEE80211_CHAN_5GHZ)
		req.channel_band = 1;
	else
		req.channel_band = 0;

#ifdef NOTYET
	if (dev->mt76.hw->conf.flags & IEEE80211_CONF_OFFCHANNEL)
		req.switch_reason = CH_SWITCH_SCAN_BYPASS_DPD;
	else if ((chandef->chan->flags & IEEE80211_CHAN_RADAR) &&
		 chandef->chan->dfs_state != NL80211_DFS_AVAILABLE)
		req.switch_reason = CH_SWITCH_DFS;
	else
#endif
		req.switch_reason = CH_SWITCH_NORMAL;

	if (cmd == MCU_EXT_CMD_CHANNEL_SWITCH)
		req.rx_streams = sc->sc_capa.num_streams;

#ifdef NOTYET
	if (chandef->width == NL80211_CHAN_WIDTH_80P80) {
		int freq2 = chandef->center_freq2;
		req.center_ch2 = ieee80211_frequency_to_channel(freq2);
	}
#endif

	return mwx_mcu_send_wait(sc, cmd, &req, sizeof(req));
}

/* hardcoded version of what linux does */
void
mt7921_mcu_build_sku(struct mwx_softc *sc, int band, int8_t *sku)
{
	int max_power = 127;
	int i, offset = 4;

	memset(sku, max_power, MT_SKU_POWER_LIMIT);

	if (band == MT_TX_PWR_BAND_2GHZ) {
		/* cck */
		memset(sku, 0x28, 4);
	}

	/* ofdm */
	memset(sku + offset, 0x28, 8);
	offset += 8;

	/* ht */
	for (i = 0; i < 2; i++) {
		memset(sku + offset, 0x28, 8);
		offset += 8;
	}
	sku[offset++] = 0x28;

	/* vht */
	for (i = 0; i < 4; i++) {
		/* this only sets 10 out of 12 bytes on purpose */
		memset(sku + offset, 0x28, 10);
		offset += 12;
	}

	/* he */
	for (i = 0; i < 7; i++) {
		memset(sku + offset, 0x28, 12);
		offset += 12;
	}
}

int
mt7921_mcu_rate_txpower_band(struct mwx_softc *sc, int band,
    const uint8_t *chans, int n_chans, int is_last)
{
	struct mt76_connac_sku_tlv *sku_tlv;
	struct mt76_connac_tx_power_limit_tlv *tx_power_tlv;
	struct mbuf *m;
	int batch_size = 8;
	const int len = sizeof(*tx_power_tlv) + batch_size * sizeof(*sku_tlv);
	int rv = 0, idx, j;

	for (idx = 0; idx < n_chans; ) {
		int num_ch = batch_size;

		m = mwx_mcu_alloc_msg(len);
		if (m == NULL)
			return ENOMEM;
		tx_power_tlv = mtod(m, struct mt76_connac_tx_power_limit_tlv *);
		tx_power_tlv->n_chan = num_ch;
		tx_power_tlv->band = band;
		memcpy(tx_power_tlv->alpha2, sc->sc_alpha2,
		    sizeof(sc->sc_alpha2));

		if (n_chans - idx < batch_size) {
			num_ch = n_chans - idx;
			if (is_last)
				tx_power_tlv->last_msg = 1;
		}

		sku_tlv = (struct mt76_connac_sku_tlv *)(tx_power_tlv + 1);

		for (j = 0; j < num_ch; j++, idx++) {
			sku_tlv->channel = chans[idx];
			mt7921_mcu_build_sku(sc, band, sku_tlv->pwr_limit);
			sku_tlv++;
		}

		mwx_mcu_set_len(m, sku_tlv);
		rv = mwx_mcu_send_mbuf(sc, MCU_CE_CMD_SET_RATE_TX_POWER, m,
		    NULL);
		if (rv != 0)
			break;
	}

	return rv;
}

int
mt7921_mcu_set_rate_txpower(struct mwx_softc *sc)
{
	static const uint8_t chan_list_2ghz[] = {
	    1, 2,  3,  4,  5,  6,  7,
	    8, 9, 10, 11, 12, 13, 14
	};
	static const uint8_t chan_list_5ghz[] = {
	    36,  38,  40,  42,  44,  46,  48,
	    50,  52,  54,  56,  58,  60,  62,
	    64, 100, 102, 104, 106, 108, 110,
	    112, 114, 116, 118, 120, 122, 124,
	    126, 128, 132, 134, 136, 138, 140,
	    142, 144, 149, 151, 153, 155, 157,
	    159, 161, 165
	};
	static const uint8_t chan_list_6ghz[] = {
	    1,   3,   5,   7,   9,  11,  13,
	    15,  17,  19,  21,  23,  25,  27,
	    29,  33,  35,  37,  39,  41,  43,
	    45,  47,  49,  51,  53,  55,  57,
	    59,  61,  65,  67,  69,  71,  73,
	    75,  77,  79,  81,  83,  85,  87,
	    89,  91,  93,  97,  99, 101, 103,
	    105, 107, 109, 111, 113, 115, 117,
	    119, 121, 123, 125, 129, 131, 133,
	    135, 137, 139, 141, 143, 145, 147,
	    149, 151, 153, 155, 157, 161, 163,
	    165, 167, 169, 171, 173, 175, 177,
	    179, 181, 183, 185, 187, 189, 193,
	    195, 197, 199, 201, 203, 205, 207,
	    209, 211, 213, 215, 217, 219, 221,
	    225, 227, 229, 233
	};
	int rv = 0;

	if (sc->sc_capa.has_2ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_2GHZ,
		    chan_list_2ghz, nitems(chan_list_2ghz),
		    !(sc->sc_capa.has_5ghz || sc->sc_capa.has_6ghz));
	if (rv == 0 && sc->sc_capa.has_5ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_5GHZ,
		    chan_list_5ghz, nitems(chan_list_5ghz),
		    !sc->sc_capa.has_6ghz);
	if (rv == 0 && sc->sc_capa.has_6ghz)
		rv = mt7921_mcu_rate_txpower_band(sc, MT_TX_PWR_BAND_6GHZ,
		    chan_list_6ghz, nitems(chan_list_6ghz), 1);
	return rv;
}

void
mt7921_mac_reset_counters(struct mwx_softc *sc)
{
	int i;

	for (i = 0; i < 4; i++) {
		mwx_read(sc, MT_TX_AGG_CNT(0, i));
		mwx_read(sc, MT_TX_AGG_CNT2(0, i));
	}

	/* XXX TODO stats in softc */

	/* reset airtime counters */
	mwx_read(sc, MT_MIB_SDR9(0));
	mwx_read(sc, MT_MIB_SDR36(0));
	mwx_read(sc, MT_MIB_SDR37(0));
	mwx_set(sc, MT_WF_RMAC_MIB_TIME0(0), MT_WF_RMAC_MIB_RXTIME_CLR);
	mwx_set(sc, MT_WF_RMAC_MIB_AIRTIME0(0), MT_WF_RMAC_MIB_RXTIME_CLR);
}

void
mt7921_mac_set_timing(struct mwx_softc *sc)
{
	uint16_t coverage_class = 0;		/* XXX */
	uint32_t val, reg_offset;
	uint32_t cck = MT_TIMEOUT_CCK_DEF_VAL;
	uint32_t ofdm = MT_TIMEOUT_OFDM_DEF_VAL;
	uint32_t offset;
	int is_2ghz = 1; /* XXX get from ic_bss node */
	uint32_t sifs = is_2ghz ? 10 : 16;
	uint32_t slottime = IEEE80211_DUR_DS_SHSLOT;	/* XXX get from stack */

#ifdef NOTYET
	if (!test_bit(MT76_STATE_RUNNING, &phy->mt76->state))
		return;
#endif

	mwx_set(sc, MT_ARB_SCR(0),
	    MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
	delay(1);

	offset = 3 * coverage_class;
	reg_offset = offset | (offset << 16);

	mwx_write(sc, MT_TMAC_CDTR(0), cck + reg_offset);
	mwx_write(sc, MT_TMAC_ODTR(0), ofdm + reg_offset);
	mwx_write(sc, MT_TMAC_ICR0(0),
	    MT_IFS_EIFS_DEF | MT_IFS_RIFS_DEF |
	    (sifs << MT_IFS_SIFS_SHIFT) |
	    (slottime << MT_IFS_SLOT_SHIFT));

	if (slottime < 20 || !is_2ghz)
		val = MT7921_CFEND_RATE_DEFAULT;
	else
		val = MT7921_CFEND_RATE_11B;

	mwx_rmw(sc, MT_AGG_ACR0(0), val, MT_AGG_ACR_CFEND_RATE_MASK);
	mwx_clear(sc, MT_ARB_SCR(0),
	    MT_ARB_SCR_TX_DISABLE | MT_ARB_SCR_RX_DISABLE);
}

int
mt7921_mcu_uni_add_dev(struct mwx_softc *sc, struct mwx_vif *mvif,
    struct mwx_node *mn, int enable)
{
	struct {
		struct {
			uint8_t		omac_idx;
			uint8_t		band_idx;
			uint16_t	pad;
		} __packed hdr;
		struct req_tlv {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		active;
			uint8_t		pad;
			uint8_t		omac_addr[ETHER_ADDR_LEN];
		} __packed tlv;
	} dev_req = {
		.hdr = {
			.omac_idx = mvif->omac_idx,
			.band_idx = mvif->band_idx,
		},
		.tlv = {
			.tag = htole16(DEV_INFO_ACTIVE),
			.len = htole16(sizeof(dev_req.tlv)),
			.active = (uint8_t)enable,
		},
	};
	struct {
		struct {
			uint8_t		bss_idx;
			uint8_t		pad[3];
		} __packed hdr;
		struct mt76_connac_bss_basic_tlv basic;
	} basic_req = {
		.hdr = {
			.bss_idx = mvif->idx,
		},
		.basic = {
			.tag = htole16(UNI_BSS_INFO_BASIC),
			.len = htole16(
			    sizeof(struct mt76_connac_bss_basic_tlv)),
			.omac_idx = mvif->omac_idx,
			.band_idx = mvif->band_idx,
			.wmm_idx = mvif->wmm_idx,
			.active = (uint8_t)enable,
			.bmc_tx_wlan_idx = htole16(mn->wcid),
			.sta_idx = htole16(mn->wcid),
			.conn_state = 1,
		},
	};
	int rv, idx, cmd, len;
	void *data;

	switch (sc->sc_ic.ic_opmode) {
	case IEEE80211_M_MONITOR:
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_HOSTAP:
#endif
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_AP | NETWORK_INFRA);
		break;
	case IEEE80211_M_STA:
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_STA | NETWORK_INFRA);
		break;
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_IBSS:
		basic_req.basic.conn_type =
		    htole32(STA_TYPE_ADHOC | NETWORK_IBSS);
		break;
#endif
	default:
		panic("%s: unknown operation mode", DEVNAME(sc));
	}

	idx = mvif->omac_idx > EXT_BSSID_START ? HW_BSSID_0 : mvif->omac_idx;
	basic_req.basic.hw_bss_idx = idx;

	/*
	 * The current address, not the factory one: the upper layers may have
	 * changed it (native Wi-Fi applies a private address per network), and
	 * the hardware only accepts unicast frames for this own-MAC address.
	 */
	memcpy(dev_req.tlv.omac_addr, sc->sc_ic.ic_myaddr, ETHER_ADDR_LEN);

	if (enable) {
		cmd = MCU_UNI_CMD_DEV_INFO_UPDATE;
		data = &dev_req;
		len = sizeof(dev_req);
	} else {
		cmd = MCU_UNI_CMD_BSS_INFO_UPDATE;
		data = &basic_req;
		len = sizeof(basic_req);
	}

printf("%s: %s cmd %x mvif idx %d omac %d band %d wmm %d\n", DEVNAME(sc), __func__, cmd, mvif->idx, mvif->omac_idx, mvif->band_idx, mvif->wmm_idx);
	rv = mwx_mcu_send_wait(sc, cmd, data, len);
	if (rv < 0)
		return rv;

	if (enable) {
		cmd = MCU_UNI_CMD_BSS_INFO_UPDATE;
		data = &basic_req;
		len = sizeof(basic_req);
	} else {
		cmd = MCU_UNI_CMD_DEV_INFO_UPDATE;
		data = &dev_req;
		len = sizeof(dev_req);
	}

printf("%s: %s cmd %x wcid %d\n", DEVNAME(sc), __func__, cmd, mn->wcid);
	return mwx_mcu_send_wait(sc, cmd, data, len);
}

int
mt7921_mcu_set_sniffer(struct mwx_softc *sc, int enable)
{
	struct {
		uint8_t		band_idx;
		uint8_t		pad[3];
		struct sniffer_enable_tlv {
			uint16_t	tag;
			uint16_t	len;
			uint8_t		enable;
			uint8_t		pad[3];
		}		enable;
	} req = {
		.band_idx = 0,
		.enable = {
			.tag = htole16(0),
			.len = htole16(sizeof(req.enable)),
			.enable = (uint8_t)enable,
		},
	};

	return mwx_mcu_send_wait(sc, MCU_UNI_CMD_SNIFFER, &req, sizeof(req));
}

int
mt7921_mcu_set_beacon_filter(struct mwx_softc *sc, int enable)
{
	int rv;

	if (enable) {
#ifdef NOTYET
		rv = mt7921_mcu_uni_bss_bcnft(dev, vif, true);
		if (rv)
			return rv;
#endif
		mwx_set(sc, MT_WF_RFCR(0), MT_WF_RFCR_DROP_OTHER_BEACON);
	} else {
		rv = mt7921_mcu_set_bss_pm(sc, 0);
		if (rv)
			return rv;
		mwx_clear(sc, MT_WF_RFCR(0), MT_WF_RFCR_DROP_OTHER_BEACON);
	}
	return 0;
}

int
mt7921_mcu_set_bss_pm(struct mwx_softc *sc, int enable)
{
#ifdef NOTYET
	struct {
		uint8_t		bss_idx;
		uint8_t		dtim_period;
		uint16_t	aid;
		uint16_t	bcn_interval;
		uint16_t	atim_window;
		uint8_t		uapsd;
		uint8_t		bmc_delivered_ac;
		uint8_t		bmc_triggered_ac;
		uint8_t		pad;
	} req = {
		.bss_idx = mvif->mt76.idx,
		.aid = htole16(vif->cfg.aid),
		.dtim_period = vif->bss_conf.dtim_period,
		.bcn_interval = htole16(vif->bss_conf.beacon_int),
	};
#endif
	struct {
		uint8_t		bss_idx;
		uint8_t		pad[3];
	} req_hdr = {
		.bss_idx = /* mvif->mt76.idx XXX */ 0,
	};
	int rv;

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_BSS_ABORT,
		&req_hdr, sizeof(req_hdr), NULL);
#ifdef NOTYET
	if (rv != 0 || !enable)
		return rv;
	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_BSS_CONNECTED,
		&req, sizeof(req), NULL);
#endif
	return rv;
}

#define IEEE80211_NUM_ACS	4
int
mt7921_mcu_set_tx(struct mwx_softc *sc, struct mwx_vif *mvif)
{
	struct edca {
		uint16_t	cw_min;
		uint16_t	cw_max;
		uint16_t	txop;
		uint16_t	aifs;
		uint8_t		guardtime;
		uint8_t		acm;
	} __packed;
	struct mt7921_mcu_tx {
		struct edca	edca[IEEE80211_NUM_ACS];
		uint8_t		bss_idx;
		uint8_t		qos;
		uint8_t		wmm_idx;
		uint8_t		pad;
	} __packed req = {
		.bss_idx = mvif->idx,
		.qos = /* vif->bss_conf.qos */ 0,
		.wmm_idx = mvif->wmm_idx,
	};
#ifdef NOTYET
	struct mu_edca {
		uint8_t		cw_min;
		uint8_t		cw_max;
		uint8_t		aifsn;
		uint8_t		acm;
		uint8_t		timer;
		uint8_t		padding[3];
	};
	struct mt7921_mcu_mu_tx {
		uint8_t		ver;
		uint8_t		pad0;
		uint16_t	len;
		uint8_t		bss_idx;
		uint8_t		qos;
		uint8_t		wmm_idx;
		uint8_t		pad1;
		struct mu_edca	edca[IEEE80211_NUM_ACS];
		uint8_t		pad3[32];
	} __packed req_mu = {
		.bss_idx = mvif->mt76.idx,
		.qos = vif->bss_conf.qos,
		.wmm_idx = mvif->mt76.wmm_idx,
	};
#endif
	static const int to_aci[] = { 1, 0, 2, 3 };
	int ac, rv;

	for (ac = 0; ac < IEEE80211_NUM_ACS; ac++) {
		//struct ieee80211_tx_queue_params *q = &mvif->queue_params[ac];
		struct edca *e = &req.edca[to_aci[ac]];

		e->aifs = htole16(/* q->aifs */ 2);
		e->txop = htole16(/* q->txop */ 0);

#ifdef NOTYET
		if (q->cw_min)
			e->cw_min = htole16(q->cw_min);
		else
#endif
			e->cw_min = htole16(5);

#ifdef NOTYET
		if ( q->cw_max)
			e->cw_max = htole16(q->cw_max);
		else
#endif
			e->cw_max = htole16(10);
	}

	rv = mwx_mcu_send_msg(sc, MCU_CE_CMD_SET_EDCA_PARMS, &req,
	    sizeof(req), NULL);

#ifdef NOTYET
	if (rv)
		return rv;
	if (!vif->bss_conf.he_support)
		return 0;

	for (ac = 0; ac < IEEE80211_NUM_ACS; ac++) {
		struct ieee80211_he_mu_edca_param_ac_rec *q;
		struct mu_edca *e;

		if (!mvif->queue_params[ac].mu_edca)
			break;

		q = &mvif->queue_params[ac].mu_edca_param_rec;
		e = &(req_mu.edca[to_aci[ac]]);

		e->cw_min = q->ecw_min_max & 0xf;
		e->cw_max = (q->ecw_min_max & 0xf0) >> 4;
		e->aifsn = q->aifsn;
		e->timer = q->mu_edca_timer;
	}

	rv = mt76_mcu_send_msg(&dev->mt76, MCU_CE_CMD(SET_MU_EDCA_PARMS),
	    &req_mu, sizeof(req_mu), false);
#endif
	return rv;
}

int
mt7921_mac_fill_rx(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_rxinfo *rxi)
{
	struct ieee80211com *ic = &sc->sc_ic;
	uint32_t *rxd, *rxv = NULL;
	uint32_t rxd0, rxd1, rxd2, rxd3, rxd4;
//	uint32_t mode = 0;
	uint16_t hdr_gap /*, seq_ctrl = 0, fc = 0 */;
	uint8_t chfnum, remove_pad /*, qos_ctl = 0, amsdu_info */;
	int idx, unicast, num_rxd = 6;
	int i;
//	bool insert_ccmp_hdr = false;

	if (mbuf_len(m) < num_rxd * sizeof(uint32_t)) {
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-rxd len=%zu need=%zu\n",
			    mbuf_len(m), num_rxd * sizeof(uint32_t));
		}
		return -1;
	}

	rxd = mtod(m, uint32_t *);
	rxd0 = le32toh(rxd[0]);
	rxd1 = le32toh(rxd[1]);
	rxd2 = le32toh(rxd[2]);
	rxd3 = le32toh(rxd[3]);
	rxd4 = le32toh(rxd[4]);
	sc->sc_last_rxd1 = rxd1;
	sc->sc_last_rxd2 = rxd2;
    sc->sc_rx_amsdu_format = rxd4 & MT_RXD4_NORMAL_PAYLOAD_FORMAT;

	/*
	 * SP10: was this frame delivered inside an A-MPDU (i.e. did the AP
	 * aggregate) or on its own? A single MPDU pays a full PPDU preamble
	 * plus SIFS plus a BlockAck/ACK for every 1500 bytes, which caps the
	 * link far below the 866 Mbps of VHT80 2SS MCS9.
	 */
	if (rxd2 & MT_RXD2_NORMAL_NON_AMPDU)
		sc->sc_rx_nonampdu++;
	else
		sc->sc_rx_ampdu++;
	sc->sc_rx_bytes += mbuf_len(m);

	if (rxd1 & MT_RXD1_NORMAL_BAND_IDX) {
		MWX_RX_DROP_LOG(sc, "band-idx", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -1;
	}

	if (rxd2 & MT_RXD2_NORMAL_AMSDU_ERR) {
		sc->sc_rx_amsdu_err++;
		MWX_RX_DROP_LOG(sc, "amsdu-err", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -1;
	}

	if (rxd2 & MT_RXD2_NORMAL_HDR_TRANS) {
		/* 0.4.46：固件 RX 头翻译已开（WTBL no_rx_trans=0）。
		 * 这类帧是以太网封装，调用方 mwx_rx() 重建 802.11+LLC。 */
		sc->sc_rx_frame_trans = 1;
		sc->sc_rx_hdrtrans++;
	} else {
		sc->sc_rx_frame_trans = 0;
		/* 0.4.50：非翻译帧的 RXV 组位画像（SP25 全 0 的取证） */
		if (rxd1 & MT_RXD1_NORMAL_GROUP_4)
			sc->sc_rx_plain_grp4++;
		if (rxd1 & MT_RXD1_NORMAL_GROUP_5)
			sc->sc_rx_plain_grp5++;
	}

	/* ICV error or CCMP/BIP/WPI MIC error */
	if (rxd1 & MT_RXD1_NORMAL_ICV_ERR) {
		sc->sc_rx_icv++;
		MWX_RX_DROP_LOG(sc, "icv", -1, rxd0, rxd1, rxd2, rxd3,
		    rxd4);
		ic->ic_stats.is_rx_decryptcrc++;
		return -1;
	}

	if (rxd1 & MT_RXD1_NORMAL_FCS_ERR) {
		sc->sc_rx_fcs++;
		MWX_RX_DROP_LOG(sc, "fcs", -1, rxd0, rxd1, rxd2, rxd3,
		    rxd4);
		return -1;
	}

	if (rxd1 & MT_RXD1_NORMAL_TKIP_MIC_ERR) {
		/* report MIC failures to net80211 for TKIP */
		MWX_RX_DROP_LOG(sc, "tkip-mic", -1, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		ic->ic_stats.is_rx_locmicfail++;
		ieee80211_michael_mic_failure(ic, 0/* XXX */);
		return -1;
	}


	chfnum = (rxd3 & MT_RXD3_NORMAL_CH_NUM_MASK) >>
	    MT_RXD3_NORMAL_CH_NUM_SHIFT;
	unicast = (rxd3 & MT_RXD3_NORMAL_ADDR_TYPE_MASK) == MT_RXD3_NORMAL_U2M;
	idx = rxd1 & MT_RXD1_NORMAL_WLAN_IDX_MASK;

#if 0
	status->wcid = mt7921_rx_get_wcid(dev, idx, unicast);
	if (status->wcid) {
		struct mt7921_sta *msta;

		msta = container_of(status->wcid, struct mt7921_sta, wcid);
		spin_lock_bh(&dev->sta_poll_lock);
		if (list_empty(&msta->poll_list))
			list_add_tail(&msta->poll_list, &dev->sta_poll_list);
		spin_unlock_bh(&dev->sta_poll_lock);
	}
#endif

#if NOTYET
	if ((rxd0 & (MT_RXD0_NORMAL_IP_SUM | MT_RXD0_NORMAL_UDP_TCP_SUM)) ==
	    (MT_RXD0_NORMAL_IP_SUM | MT_RXD0_NORMAL_UDP_TCP_SUM)) {
		m->m_pkthdr.csum_flags = M_IPV4_CSUM_IN_OK |
		    M_TCP_CSUM_IN_OK | M_UDP_CSUM_IN_OK;
	}
#endif

	if ((rxd1 & MT_RXD1_NORMAL_SEC_MODE_MASK) != 0 &&
	    !(rxd1 & (MT_RXD1_NORMAL_CLM | MT_RXD1_NORMAL_CM))) {
		rxi->rxi_flags |= IEEE80211_RXI_HWDEC;
	}

	remove_pad = (rxd2 & MT_RXD2_NORMAL_HDR_OFFSET_MASK) >>
	    MT_RXD2_NORMAL_HDR_OFFSET_SHIFT;

	if (rxd2 & MT_RXD2_NORMAL_MAX_LEN_ERROR) {
		MWX_RX_DROP_LOG(sc, "max-len", -EINVAL, rxd0, rxd1, rxd2,
		    rxd3, rxd4);
		return -EINVAL;
	}

	rxd += 6;

	if (rxd1 & MT_RXD1_NORMAL_GROUP_4) {
		num_rxd += 4;
		rxd += 4;
	}
	if (rxd1 & MT_RXD1_NORMAL_GROUP_1) {
		num_rxd += 4;
		rxd += 4;
	}
	/*
	 * RXD group 2 carries the RX timestamp (TSF, microseconds). Whether
	 * all subframes of one A-MPDU share it decides how the burst count
	 * has to be computed, so measure the spacing between consecutive
	 * frames instead of trusting an assumption:
	 *   < 16 us  - subframes back to back inside one PPDU
	 *   16..40   - SIFS + BlockAck between two PPDUs
	 *   > 40     - the air went to someone else
	 */
	if (rxd1 & MT_RXD1_NORMAL_GROUP_2) {
		uint32_t ts = le32toh(rxd[0]);
		uint32_t dt = 0;

		if (sc->sc_rx_last_ts_seen)
			dt = ts - sc->sc_rx_last_ts;
		/*
		 * dt is an unsigned difference of a free-running TSF, so a
		 * wrap or a stale counter shows up as a ~4295 s jump. Anything
		 * past 100 ms is treated as "not a real inter-frame gap" and
		 * skipped, otherwise a handful of those values drags the
		 * average up by seconds.
		 */
		if (sc->sc_rx_last_ts_seen && dt <= 100000) {
			if (dt < 16)
				sc->sc_rx_gap[0]++;
			else if (dt < 40)
				sc->sc_rx_gap[1]++;
			else if (dt < 200)
				sc->sc_rx_gap[2]++;
			else if (dt < 1000)
				sc->sc_rx_gap[3]++;
			else
				sc->sc_rx_gap[4]++;
			/* Same measurement, finer edges: see sc_rx_gapf in softc. */
			{
				uint32_t b;

				if (dt < 12)
					b = 0;
				else if (dt < 16)
					b = 1;
				else if (dt < 20)
					b = 2;
				else if (dt < 26)
					b = 3;
				else if (dt < 34)
					b = 4;
				else if (dt < 46)
					b = 5;
				else if (dt < 80)
					b = 6;
				else
					b = 7;
				sc->sc_rx_gapf[b]++;
			}
			sc->sc_rx_gap_sum += dt;
			sc->sc_rx_gap_n++;
		}
		/* A fresh A-MPDU, counted only for frames that have one. */
		if (!(rxd2 & MT_RXD2_NORMAL_NON_AMPDU) && dt >= 16)
			sc->sc_rx_ppdu++;
		sc->sc_rx_last_ts = ts;
		sc->sc_rx_last_ts_seen = 1;
		num_rxd += 2;
		rxd += 2;
	}
	if (rxd1 & MT_RXD1_NORMAL_GROUP_3) {	
		uint32_t v0, v1;
		int8_t chain[4], signal;

		rxv = rxd;
		num_rxd += 2;
		rxd += 2;

		v0 = le32toh(rxv[0]);
		v1 = le32toh(rxv[1]);
		if (mbuf_len(m) > 1000)
			smtw_rxrate_account(v0);

		if (rxd1 & MT_RXD1_NORMAL_GROUP_5) {
			num_rxd += 18;
			rxd += 6;
			rxv = rxd;
			v1 = le32toh(rxv[0]); 
			rxd += 12;
		}
	

		chain[0] = rcpi_to_rssi(MT_PRXV_RCPI0_SHIFT, v1);
		chain[1] = rcpi_to_rssi(MT_PRXV_RCPI1_SHIFT, v1);
		chain[2] = rcpi_to_rssi(MT_PRXV_RCPI2_SHIFT, v1);
		chain[3] = rcpi_to_rssi(MT_PRXV_RCPI3_SHIFT, v1);

		signal = -128;
		for (i = 0; i < sc->sc_capa.num_streams; i++) {
			if (!(sc->sc_capa.antenna_mask & (1U << i)))
				continue;	
			if (chain[i] >= 0)
				continue;
			signal = MAX(signal, chain[i]);
		}
		rxi->rxi_rssi = signal;
		}

	if (mbuf_len(m) < num_rxd * sizeof(uint32_t)) {
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-groups len=%zu need=%zu rxd=%08x/%08x/%08x/%08x/%08x\n",
			    mbuf_len(m), num_rxd * sizeof(uint32_t),
			    rxd0, rxd1, rxd2, rxd3, rxd4);
		}
		return -1;
	}

#if 0
	if (rxd1 & MT_RXD1_NORMAL_GROUP_4) {
		uint32_t v0 = le32toh(rxd[0]);
		uint32_t v2 = le32toh(rxd[2]);

		fc = htole16(FIELD_GET(MT_RXD6_FRAME_CONTROL, v0));
		seq_ctrl = FIELD_GET(MT_RXD8_SEQ_CTRL, v2);
		qos_ctl = FIELD_GET(MT_RXD8_QOS_CTL, v2);

		rxd += 4;
	}

	if (rxd1 & MT_RXD1_NORMAL_GROUP_1) {
		u8 *data = (u8 *)rxd;

		if (status->flag & RX_FLAG_DECRYPTED) {
			switch (FIELD_GET(MT_RXD1_NORMAL_SEC_MODE, rxd1)) {
			case MT_CIPHER_AES_CCMP:
			case MT_CIPHER_CCMP_CCX:
			case MT_CIPHER_CCMP_256:
				insert_ccmp_hdr =
					(rxd2 & MT_RXD2_NORMAL_FRAG);
				/* FALLTHROUGH */
			case MT_CIPHER_TKIP:
			case MT_CIPHER_TKIP_NO_MIC:
			case MT_CIPHER_GCMP:
			case MT_CIPHER_GCMP_256:
				status->iv[0] = data[5];
				status->iv[1] = data[4];
				status->iv[2] = data[3];
				status->iv[3] = data[2];
				status->iv[4] = data[1];
				status->iv[5] = data[0];
				break;
			default:
				break;
			}
		}
		rxd += 4;
	}

	if (rxd1 & MT_RXD1_NORMAL_GROUP_2) {
		status->timestamp = le32_to_cpu(rxd[0]);
		status->flag |= RX_FLAG_MACTIME_START;

		if (!(rxd2 & MT_RXD2_NORMAL_NON_AMPDU)) {
			status->flag |= RX_FLAG_AMPDU_DETAILS;

			/* all subframes of an A-MPDU have the same timestamp */
			if (phy->rx_ampdu_ts != status->timestamp) {
				if (!++phy->ampdu_ref)
					phy->ampdu_ref++;
			}
			phy->rx_ampdu_ts = status->timestamp;

			status->ampdu_ref = phy->ampdu_ref;
		}

		rxd += 2;
	}

	/* RXD Group 3 - P-RXV */
	if (rxd1 & MT_RXD1_NORMAL_GROUP_3) {
		u8 stbc, gi;
		u32 v0, v1;
		bool cck;

		rxv = rxd;
		rxd += 2;

		v0 = le32_to_cpu(rxv[0]);
		v1 = le32_to_cpu(rxv[1]);

		if (v0 & MT_PRXV_HT_AD_CODE)
			status->enc_flags |= RX_ENC_FLAG_LDPC;

		status->chains = mphy->antenna_mask;
		status->chain_signal[0] = to_rssi(MT_PRXV_RCPI0, v1);
		status->chain_signal[1] = to_rssi(MT_PRXV_RCPI1, v1);
		status->chain_signal[2] = to_rssi(MT_PRXV_RCPI2, v1);
		status->chain_signal[3] = to_rssi(MT_PRXV_RCPI3, v1);
		status->signal = -128;
		for (i = 0; i < hweight8(mphy->antenna_mask); i++) {
			if (!(status->chains & BIT(i)) ||
			    status->chain_signal[i] >= 0)
				continue;

			status->signal = max(status->signal,
					     status->chain_signal[i]);
		}

		stbc = FIELD_GET(MT_PRXV_STBC, v0);
		gi = FIELD_GET(MT_PRXV_SGI, v0);
		cck = false;

		idx = i = FIELD_GET(MT_PRXV_TX_RATE, v0);
		mode = FIELD_GET(MT_PRXV_TX_MODE, v0);

		switch (mode) {
		case MT_PHY_TYPE_CCK:
			cck = true;
			fallthrough;
		case MT_PHY_TYPE_OFDM:
			i = mt76_get_rate(&dev->mt76, sband, i, cck);
			break;
		case MT_PHY_TYPE_HT_GF:
		case MT_PHY_TYPE_HT:
			status->encoding = RX_ENC_HT;
			if (i > 31)
				return -EINVAL;
			break;
		case MT_PHY_TYPE_VHT:
			status->nss =
				FIELD_GET(MT_PRXV_NSTS, v0) + 1;
			status->encoding = RX_ENC_VHT;
			if (i > 9)
				return -EINVAL;
			break;
		case MT_PHY_TYPE_HE_MU:
		case MT_PHY_TYPE_HE_SU:
		case MT_PHY_TYPE_HE_EXT_SU:
		case MT_PHY_TYPE_HE_TB:
			status->nss =
				FIELD_GET(MT_PRXV_NSTS, v0) + 1;
			status->encoding = RX_ENC_HE;
			i &= GENMASK(3, 0);

			if (gi <= NL80211_RATE_INFO_HE_GI_3_2)
				status->he_gi = gi;

			status->he_dcm = !!(idx & MT_PRXV_TX_DCM);
			break;
		default:
			return -EINVAL;
		}

		status->rate_idx = i;

		switch (FIELD_GET(MT_PRXV_FRAME_MODE, v0)) {
		case IEEE80211_STA_RX_BW_20:
			break;
		case IEEE80211_STA_RX_BW_40:
			if (mode & MT_PHY_TYPE_HE_EXT_SU &&
			    (idx & MT_PRXV_TX_ER_SU_106T)) {
				status->bw = RATE_INFO_BW_HE_RU;
				status->he_ru =
					NL80211_RATE_INFO_HE_RU_ALLOC_106;
			} else {
				status->bw = RATE_INFO_BW_40;
			}
			break;
		case IEEE80211_STA_RX_BW_80:
			status->bw = RATE_INFO_BW_80;
			break;
		case IEEE80211_STA_RX_BW_160:
			status->bw = RATE_INFO_BW_160;
			break;
		default:
			return -EINVAL;
		}

		status->enc_flags |= RX_ENC_FLAG_STBC_MASK * stbc;
		if (mode < MT_PHY_TYPE_HE_SU && gi)
			status->enc_flags |= RX_ENC_FLAG_SHORT_GI;

		if (rxd1 & MT_RXD1_NORMAL_GROUP_5) {
			rxd += 18;
		}
	}

	amsdu_info = FIELD_GET(MT_RXD4_NORMAL_PAYLOAD_FORMAT, rxd4);
	status->amsdu = !!amsdu_info;
	if (status->amsdu) {
		status->first_amsdu = amsdu_info == MT_RXD4_FIRST_AMSDU_FRAME;
		status->last_amsdu = amsdu_info == MT_RXD4_LAST_AMSDU_FRAME;
	}
#endif

	hdr_gap = num_rxd * sizeof(uint32_t) + 2 * remove_pad;
	{
		uint32_t min_payload = sc->sc_rx_frame_trans ?
		    14 : sizeof(struct ieee80211_frame_min);
	if (mbuf_len(m) < hdr_gap + min_payload) {
		if (sc->sc_rx_fill_fail < 64) {
			MWX_DEV_LOG(sc,
			    "rx drop reason=short-80211 len=%zu hdr_gap=%u rxd=%08x/%08x/%08x/%08x/%08x\n",
			    mbuf_len(m), hdr_gap, rxd0, rxd1, rxd2, rxd3,
			    rxd4);
		}
		return -1;
	}
	}
	m_adj(m, hdr_gap);
	if (sc->sc_rx_frame_trans) {
		/*
		 * 0.4.49：翻译帧画像。ARP/DHCP（小帧）能通而 TCP 不通，
		 * 首要嫌疑是 A-MSDU 聚合帧：重建函数只处理单帧。
		 * 这里按 RXD4 payload format 与长度分级统计，并抓
		 * 第一个大帧的前 32 字节实证其布局。
		 */
		if (sc->sc_rx_amsdu_format)
			sc->sc_rx_trans_amsdu++;
		if (mbuf_len(m) >= 600)
			sc->sc_rx_trans_big++;
		if (mbuf_len(m) >= 1400)
			sc->sc_rx_trans_full++;
		if (!sc->sc_rx_dump28_taken && mbuf_len(m) >= 512) {
			uint8_t b[32];
			size_t want = mbuf_len(m) < 32 ? mbuf_len(m) : 32;

			memset(b, 0, sizeof(b));
			if (mbuf_copydata(m, 0, want, b) == 0) {
				memcpy(sc->sc_rx_dump28, b, 32);
				sc->sc_rx_dump28_len = (uint32_t)mbuf_len(m);
				sc->sc_rx_dump28_taken = 1;
			}
		}
	} else {
		/* 0.4.50：非翻译帧走完了 fill_rx（含 hdr_gap 剥离） */
		sc->sc_rx_plain_ok++;
		if (!sc->sc_rx_pd_taken && mbuf_len(m) >= 60) {
			uint8_t b[32];
			size_t want = mbuf_len(m) < 32 ? mbuf_len(m) : 32;

			memset(b, 0, sizeof(b));
			if (mbuf_copydata(m, 0, want, b) == 0) {
				memcpy(sc->sc_rx_pd, b, 32);
				sc->sc_rx_pd_len = (uint32_t)mbuf_len(m);
				sc->sc_rx_pd_rxd[0] = rxd0;
				sc->sc_rx_pd_rxd[1] = rxd1;
				sc->sc_rx_pd_rxd[2] = rxd2;
				sc->sc_rx_pd_rxd[3] = rxd3;
				sc->sc_rx_pd_taken = 1;
			}
		}
	}
	if (sc->sc_rx_frame_trans && sc->sc_rx_dump_taken < 3) {
		uint8_t b[16];
		size_t want = mbuf_len(m) < 16 ? mbuf_len(m) : 16;
		int idx = sc->sc_rx_dump_taken;

		memset(b, 0, sizeof(b));
		if (mbuf_copydata(m, 0, want, b) == 0) {
			memcpy(sc->sc_rx_dump[idx], b, 16);
			sc->sc_rx_dump_len[idx] = (uint32_t)mbuf_len(m);
			sc->sc_rx_dump_taken++;
		}
	}
#if 0
	if (status->amsdu) {
		memmove(skb->data + 2, skb->data,
			ieee80211_get_hdrlen_from_skb(skb));
		skb_pull(skb, 2);
	}

	struct ieee80211_hdr *hdr;

	if (insert_ccmp_hdr) {
		u8 key_id = FIELD_GET(MT_RXD1_NORMAL_KEY_ID, rxd1);

		mt76_insert_ccmp_hdr(skb, key_id);
	}

	hdr = mt76_skb_get_hdr(skb);
	fc = hdr->frame_control;
	if (ieee80211_is_data_qos(fc)) {
		seq_ctrl = le16_to_cpu(hdr->seq_ctrl);
		qos_ctl = *ieee80211_get_qos_ctl(hdr);
	}

	if (!status->wcid || !ieee80211_is_data_qos(fc))
		return 0;

	status->aggr = unicast && !ieee80211_is_qos_nullfunc(fc);
	status->seqno = IEEE80211_SEQ_TO_SN(seq_ctrl);
	status->qos_ctl = qos_ctl;
#endif
	rxi->rxi_chan = chfnum;

	if ((rxi->rxi_flags & IEEE80211_RXI_HWDEC) && !sc->sc_rx_frame_trans) {
		/*
		 * MT7921/MT7922 firmware decrypts and removes CCMP IV/MIC.
		 * Leave the protected bit clear so net80211 does not try to
		 * strip an IV which is no longer present.
		 *
		 * 0.4.51：翻译帧不能进这里！m 的起点是以太网帧，
		 * i_fc[1] 实际是目的 MAC 第 2 字节，清 bit6 会把
		 * xx:xx:xx:xx:xx:xx 改成 00:01:0e:9f:94:f5，
		 * 重建后 addr1 不再是本机 → net80211 静默丢弃全部翻译帧。
		 * 重建函数自己保证不置保护位。
		 */
		struct ieee80211_frame *wh;

		wh = mtod(m, struct ieee80211_frame *);
		wh->i_fc[1] &= ~IEEE80211_FC1_PROTECTED;
	}

	return 0;
}

uint32_t
mt7921_mac_tx_rate_val(struct mwx_softc *sc)
{
	int rateidx = 0, offset = 4;
	uint32_t rate, mode;

	/* XXX TODO basic_rates
	rateidx = ffs(vif->bss_conf.basic_rates) - 1;
	*/

	if (IEEE80211_IS_CHAN_2GHZ(sc->sc_ic.ic_bss->ni_chan))
		offset = 0;
	/* pick the lowest rate for hidden nodes */
	if (rateidx < 0)
		rateidx = 0;

	rateidx += offset;

	if (rateidx >= nitems(mt76_rates))
		rateidx = offset;

	rate =  mt76_rates[rateidx].hw_value;
	mode = (rate >> 8) << MT_TX_RATE_MODE_SHIFT;
	rate &= 0xff;

	return (rate & MT_TX_RATE_IDX_MASK) | (mode & MT_TX_RATE_MODE_MASK);
}

void
mt7921_mac_write_txwi_80211(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_node *ni, struct mt76_txwi *txp)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_frame *wh;
	uint32_t val;
	uint8_t type, subtype, tid = 0;
	u_int hdrlen;
	int multicast;


	wh = mtod(m, struct ieee80211_frame *);
	type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
	type >>= IEEE80211_FC0_TYPE_SHIFT;
	subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;
	subtype >>= IEEE80211_FC0_SUBTYPE_SHIFT;
	multicast = IEEE80211_IS_MULTICAST(wh->i_addr1);

	/* type is shifted here; compare with shifted constants. */
	if (type == IEEE80211_FC0_TYPE_CTL >> IEEE80211_FC0_TYPE_SHIFT)
		hdrlen = sizeof(struct ieee80211_frame_min);
	else
		hdrlen = ieee80211_get_hdrlen(wh);

	/* Put QoS frames on the data queue which maps to their TID. */
	if (ieee80211_has_qos(wh)) {
		uint16_t qos = ieee80211_get_qos(wh);

		tid = qos & IEEE80211_QOS_TID;
	}

#ifdef NOTYET
	if (ieee80211_is_action(fc) &&
	    mgmt->u.action.category == WLAN_CATEGORY_BACK &&
	    mgmt->u.action.u.addba_req.action_code == WLAN_ACTION_ADDBA_REQ) {
		u16 capab = le16_to_cpu(mgmt->u.action.u.addba_req.capab);

		txp->txwi[5] |= htole32(MT_TXD5_ADD_BA);
		tid = (capab >> 2) & IEEE80211_QOS_CTL_TID_MASK;
	} else if (ieee80211_is_back_req(hdr->frame_control)) {
		struct ieee80211_bar *bar = (struct ieee80211_bar *)hdr;
		u16 control = le16_to_cpu(bar->control);

		tid = FIELD_GET(IEEE80211_BAR_CTRL_TID_INFO_MASK, control);
	}
#endif

	val = MT_HDR_FORMAT_802_11 | MT_TXD1_HDR_INFO(hdrlen / 2) |
	    MT_TXD1_TID(tid);
	txp->txwi[1] |= htole32(val);

	val = MT_TXD2_FRAME_TYPE(type) | MT_TXD2_SUB_TYPE(subtype);
	if (multicast)
		val |= MT_TXD2_MULTICAST;

#ifdef NOTYET
	if (key && multicast && ieee80211_is_robust_mgmt_frame(skb) &&
	    key->cipher == WLAN_CIPHER_SUITE_AES_CMAC) {
		val |= MT_TXD2_BIP;
		txp->txwi[3] &= ~htole32(MT_TXD3_PROTECT_FRAME);
	}
#endif

	/*
	 * Fixed lowest rate and no aggregation for management, control and
	 * multicast only (Linux: !ieee80211_is_data() || multicast). This
	 * compared the shifted type with the unshifted IEEE80211_FC0_TYPE_DATA,
	 * so every data frame went out at OFDM 6 Mbit/s with BA disabled.
	 */
	if (multicast || type != IEEE80211_FC0_TYPE_DATA >> IEEE80211_FC0_TYPE_SHIFT) {
		/* Fixed rata is available just for 802.11 txd */
		uint32_t rate, val6;

		val |= MT_TXD2_FIX_RATE;
		/* hardware won't add HTC for mgmt/ctrl frame */
		val |= htole32(MT_TXD2_HTC_VLD);

		rate = mt7921_mac_tx_rate_val(sc);

		val6 = MT_TXD6_FIXED_BW;
		val6 |= (rate << MT_TXD6_TX_RATE_SHIFT) & MT_TXD6_TX_RATE_MASK;
		txp->txwi[6] |= htole32(val6);
		txp->txwi[3] |= htole32(MT_TXD3_BA_DISABLE);
	}

	txp->txwi[2] |= htole32(val);

#ifdef NOTYET
	if (ieee80211_is_beacon(fc)) {
		txp->txwi[3] &= ~htole32(MT_TXD3_SW_POWER_MGMT);
		txp->txwi[3] |= htole32(MT_TXD3_REM_TX_COUNT);
	}

	if (info->flags & IEEE80211_TX_CTL_INJECTED) {
		u16 seqno = le16_to_cpu(hdr->seq_ctrl);

		if (ieee80211_is_back_req(hdr->frame_control)) {
			struct ieee80211_bar *bar;

			bar = (struct ieee80211_bar *)skb->data;
			seqno = le16_to_cpu(bar->start_seq_num);
		}

		val = MT_TXD3_SN_VALID |
			FIELD_PREP(MT_TXD3_SEQ, IEEE80211_SEQ_TO_SN(seqno));
		txp->txwi[3] |= htole32(val);
		txp->txwi[7] &= ~htole32(MT_TXD7_HW_AMSDU);
	}
#endif

	val = MT_TXD7_TYPE(type) | MT_TXD7_SUB_TYPE(subtype);
	txp->txwi[7] |= htole32(val);

#if NBPFILTER > 0
	if (__predict_false(sc->sc_drvbpf != NULL)) {
		struct mwx_tx_radiotap_header *tap = &sc->sc_txtap;
		uint16_t chan_flags;

		tap->wt_flags = 0;
		tap->wt_chan_freq = htole16(ni->ni_chan->ic_freq);
		chan_flags = ni->ni_chan->ic_flags;
		if (ic->ic_curmode != IEEE80211_MODE_11N &&
			ic->ic_curmode != IEEE80211_MODE_11AC) {
			chan_flags &= ~IEEE80211_CHAN_HT;
			chan_flags &= ~IEEE80211_CHAN_40MHZ;
		}
		if (ic->ic_curmode != IEEE80211_MODE_11AC)
			chan_flags &= ~IEEE80211_CHAN_VHT;
		tap->wt_chan_flags = htole16(chan_flags);
#ifdef NOTYET
		if ((ni->ni_flags & IEEE80211_NODE_HT) &&
		    !IEEE80211_IS_MULTICAST(wh->i_addr1) &&
		    type == IEEE80211_FC0_TYPE_DATA &&
		    rinfo->ht_plcp != MWX_RATE_HT_SISO_MCS_INV_PLCP) {
			tap->wt_rate = (0x80 | rinfo->ht_plcp);
		} else
			tap->wt_rate = rinfo->rate;
#endif
		tap->wt_rate = 2;
		if ((ic->ic_flags & IEEE80211_F_WEPON) &&
		    (wh->i_fc[1] & IEEE80211_FC1_PROTECTED))
			tap->wt_flags |= IEEE80211_RADIOTAP_F_WEP;

		bpf_mtap_hdr(sc->sc_drvbpf, tap, sc->sc_txtap_len,
		    m, BPF_DIRECTION_OUT);
	}
#endif

}

/*
 * mac80211 queue (0 VO, 1 VI, 2 BE, 3 BK) for a frame, as Linux picks it:
 * data by TID (ieee802_1d_to_ac[]), non-QoS data BE, everything else VO.
 * All frames used to go to VO, where the firmware does not aggregate.
 */
static bool
mwx_tx_amsdu_allowed(struct mwx_softc *sc, struct ieee80211_node *ni,
    struct ieee80211_frame *wh)
{
    /*
     * 0.4.58：恢复 TX 聚合（撤销 2026-10-28 20:00 的 A/B 一刀切 return false）。
     *
     * 现场回顾：开启聚合时上行 64MB 连跑从 49 衰减到 5 Mbps，根因判断为
     * 固件攒 TX A-MSDU 时约 300ms 才归还一批 TXWI token，128 的 pending
     * 预算被慢回收顶死；而每次固件 STOP_DMA 又把预算减半（128→64→32），
     * 越修越糟。0.4.58 同时做两件事再试：预算提到 256，减半底线锁在 128。
     */
    struct mwx_node *mn = (struct mwx_node *)ni;
    if (!mn->hw_amsdu || !mwx_amsdu_wanted() || !ieee80211_has_qos(wh) ||
        (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_DATA ||
        (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_NODATA) ||
        IEEE80211_IS_MULTICAST(wh->i_addr1) ||
        (wh->i_fc[1] & (IEEE80211_FC1_PROTECTED | IEEE80211_FC1_MORE_FRAG)) ||
        (wh->i_fc[1] & IEEE80211_FC1_DIR_MASK) != IEEE80211_FC1_DIR_TODS)
        return false;
    unsigned qos = ieee80211_get_qos(wh), tid = qos & IEEE80211_QOS_TID;
    return tid < 8 && !(qos & IEEE80211_QOS_AMSDU) &&
        ni->ni_tx_ba[tid].ba_state == IEEE80211_BA_AGREED &&
        (ni->ni_tx_ba[tid].ba_params & IEEE80211_ADDBA_AMSDU);
}

static uint8_t
mwx_tx_queue_mapping(struct ieee80211_frame *wh)
{
	static const uint8_t tid2ac[8] = { 2, 3, 3, 2, 1, 1, 0, 0 };

	if ((wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_DATA)
		return 0;
	if (!ieee80211_has_qos(wh))
		return 2;
	return tid2ac[ieee80211_get_qos(wh) & 7];
}

static inline uint8_t
mt7921_lmac_mapping(uint8_t ac)
{
	/* LMAC uses the reverse order of mac80211 AC indexes */
	return 3 - ac;
}

void
mt7921_mac_write_txwi(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_node *ni, struct mt76_txwi *txp)
{
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct ieee80211_frame *wh;
	uint32_t val, p_fmt, omac_idx;
	uint8_t q_idx, wmm_idx, band_idx;
	uint8_t phy_idx = 0;
	/*
	 * Ask for a TX status report only every smtw_tune.txs frames
	 * (Linux samples too); MT_PACKET_ID_NO_SKB means no report.
	 */
	static uint32_t txs_seq;
	int pid = MT_PACKET_ID_NO_SKB;

	if (smtw_tune.txs > 0 && (++txs_seq % (uint32_t)smtw_tune.txs) == 0)
		pid = MT_PACKET_ID_FIRST;
	enum mt76_txq_id qid = MT_TXQ_BE;

	wh = mtod(m, struct ieee80211_frame *);
	omac_idx = sc->sc_vif.omac_idx << MT_TXD1_OWN_MAC_SHIFT;
	wmm_idx = sc->sc_vif.wmm_idx;
	band_idx = sc->sc_vif.band_idx;

	if (qid >= MT_TXQ_PSD) {
		p_fmt = MT_TX_TYPE_CT;
		q_idx = MT_LMAC_ALTX0;
	} else {
		p_fmt = MT_TX_TYPE_CT;
		q_idx = wmm_idx * MWX_MAX_WMM_SETS +
		    mt7921_lmac_mapping(mwx_tx_queue_mapping(wh));

#ifdef NOTYET
		/* counting non-offloading skbs */
		wcid->stats.tx_bytes += skb->len;
		wcid->stats.tx_packets++;
#endif
	}

	val = ((mbuf_pkthdr_len(m) + MT_TXD_SIZE) & MT_TXD0_TX_BYTES_MASK) |
		p_fmt | MT_TXD0_Q_IDX(q_idx);
	txp->txwi[0] = htole32(val);

	val = MT_TXD1_LONG_FORMAT | (mn->wcid & MT_TXD1_WLAN_IDX_MASK) |
	    (omac_idx & MT_TXD1_OWN_MAC_MASK);
	if (phy_idx || band_idx)
		val |= MT_TXD1_TGID;
	txp->txwi[1] = htole32(val);
	txp->txwi[2] = 0;

	val = 15 << MT_TXD3_REM_TX_COUNT_SHIFT;
	if (wh->i_fc[1] & IEEE80211_FC1_PROTECTED)
		val |= MT_TXD3_PROTECT_FRAME;
#ifdef NOTYET
	if (info->flags & IEEE80211_TX_CTL_NO_ACK)
		val |= MT_TXD3_NO_ACK;
#endif
	txp->txwi[3] = htole32(val);
	txp->txwi[4] = 0;

	val = pid & MT_TXD5_PID;
	if (pid >= MT_PACKET_ID_FIRST)
		val |= MT_TXD5_TX_STATUS_HOST;
	txp->txwi[5] = htole32(val);
	txp->txwi[6] = 0;
	txp->txwi[7] = /* XXX wcid->amsdu ? htole32(MT_TXD7_HW_AMSDU) : */ 0;

#ifdef NOTYET
	if (is_8023)
		mt76_connac2_mac_write_txwi_8023(txp, m, wcid);
	else
#endif
		mt7921_mac_write_txwi_80211(sc, m, ni, txp);
    if (mwx_tx_amsdu_allowed(sc, ni, wh)) {
        txp->txwi[7] |= htole32(MT_TXD7_HW_AMSDU);
        ++sc->sc_tx_amsdu_eligible;
    }
}

void
mwx_mac_tx_free(struct mwx_softc *sc, struct mbuf *m)
{
	struct mwx_txwi *mt;
	uint32_t *txfree;
	uint32_t txval;
	int count, i;

	mwx_dma_tx_cleanup(sc, &sc->sc_txq);

	/* Both the event header and each PAIR/MSDU word must be present. */
	if (mbuf_pkthdr_len(m) < 2 * sizeof(txval))
		goto out;

	if ((m = m_pullup(m, mbuf_pkthdr_len(m))) == NULL)
		return;

	txfree = mtod(m, uint32_t *);
	txval = le32toh(txfree[0]);
	m_adj(m, 2 * sizeof(txval));

	count = MT_TX_FREE0_MSDU_CNT_GET(txval);

	if (count * sizeof(txval) > mbuf_len(m))
		goto out;

	txfree = mtod(m, uint32_t *);
	for (i = 0; i < count; i++) {
		uint16_t msdu;

		/* PAIR words extend count, but never the received payload. */
		if ((size_t)i >= mbuf_len(m) / sizeof(*txfree))
			break;
		txval = le32toh(txfree[i]);
		if (txval & MT_TX_FREE_PAIR) {
			count++;
			continue;
		}

		msdu = MT_TX_FREE_MSDU_ID_GET(txval);
		if (msdu >= sc->sc_txwi.mt_count)
			continue;
		mt = &sc->sc_txwi.mt_data[msdu];
		if (mt->mt_busy == 0)
			continue;
		mwx_txwi_put(sc, mt);
	}

out:
	m_freem(m);
	mwx_tx_kick(sc);
}

int
mt7921_set_channel(struct mwx_softc *sc)
{
	int rv;

	/* stop queues, block other configs (MT76_RESET) */
	// XXX NOTYET mt76_set_channel(sc);

	rv = mt7921_mcu_set_chan_info(sc, MCU_EXT_CMD_CHANNEL_SWITCH);
	if (rv)
		return rv;
	mt7921_mac_set_timing(sc);
	mt7921_mac_reset_counters(sc);

	/* restart queues */
	return 0;
}

/*
 * ============ 0.4.90 固件 ROC（remain-on-channel）============
 *
 * 为什么值得试：0.4.84/0.4.85 测得"跳一次 11~17 ms、来回 26~37 ms"，
 * 但那是**主机驱动**发 MCU CHANNEL_SWITCH 并等应答的耗时，
 * 其中还混着 mwx_mcu_wait_ready() 的 10 ms 轮询粒度。
 * MT7921 固件本身支持 ROC：给一次配置（信道 + 时长），
 * 固件自己按时跳过去、自己跳回来，主机全程不参与。
 * 如果 ROC 的驻留精度足够，AWDL 的 16.4 ms 窗口才有可能被满足。
 *
 * 命令与结构按 Linux mt76 的 mt7921_mcu_set_roc()：
 *   cmd   = MCU_UNI_CMD(ROC) = BIT17 | 0x27 = 0x00020027
 *   tag   = UNI_ROC_ACQUIRE (0) / UNI_ROC_ABORT (1)
 *   band  = 1(2.4G) / 2(5G) / 3(6G)
 *   reqtype = MT7921_ROC_REQ_ROC (0)
 *   dbdcband = 0xff (auto)
 *   maxinterval = 驻留时长(ms)
 */
int
MtkMwx::awdlRocAcquire(uint32_t freq, uint32_t durationMs, uint32_t token)
{
	struct {
		uint8_t		hdr[4];
		uint16_t	tag;
		uint16_t	len;
		uint8_t		bss_idx;
		uint8_t		tokenid;
		uint8_t		control_channel;
		uint8_t		sco;
		uint8_t		band;
		uint8_t		bw;
		uint8_t		center_chan;
		uint8_t		center_chan2;
		uint8_t		bw_from_ap;
		uint8_t		center_chan_from_ap;
		uint8_t		center_chan2_from_ap;
		uint8_t		reqtype;
		uint32_t	maxinterval;
		uint8_t		dbdcband;
		uint8_t		rsv[3];
	} __packed req;
	int seq = 0;

	if (com == NULL)
		return -1;

	memset(&req, 0, sizeof(req));
	req.tag = 0;				/* UNI_ROC_ACQUIRE */
	req.len = (uint16_t)(sizeof(req) - 4);	/* TLV 长度，不含 4 字节头 */
	req.bss_idx = 0;
	req.tokenid = (uint8_t)token;
	/* 这个 net80211 移植没有 ieee80211_frequency_to_channel，手工换算 */
	if (freq == 2484)
		req.control_channel = 14;
	else if (freq < 2484)
		req.control_channel = (uint8_t)((freq - 2407) / 5);
	else
		req.control_channel = (uint8_t)((freq - 5000) / 5);
	req.band = (freq >= 5000) ? 2 : 1;
	req.bw = 0;				/* CMD_CBW_20MHZ */
	req.center_chan = req.control_channel;
	req.bw_from_ap = 0;
	req.center_chan_from_ap = req.control_channel;
	req.center_chan2_from_ap = 0;
	req.reqtype = 0;			/* MT7921_ROC_REQ_ROC */
	req.maxinterval = durationMs;
	req.dbdcband = 0xff;			/* auto */

	return mwx_mcu_send_msg(com, 0x00020027u, &req, sizeof(req), &seq);
}

int
MtkMwx::awdlRocAbort(uint32_t token)
{
	struct {
		uint8_t		hdr[4];
		uint16_t	tag;
		uint16_t	len;
		uint8_t		tokenid;
		uint8_t		rsv[3];
	} __packed req;
	int seq = 0;

	if (com == NULL)
		return -1;

	memset(&req, 0, sizeof(req));
	req.tag = 1;				/* UNI_ROC_ABORT */
	req.len = (uint16_t)(sizeof(req) - 4);
	req.tokenid = (uint8_t)token;

	return mwx_mcu_send_msg(com, 0x00020027u, &req, sizeof(req), &seq);
}

uint64_t
MtkMwx::awdlRocRxBytes(void)
{
	/*
	 * 0.4.90 用的是 sc_rx_bytes，实测四段取值完全相同（3865908）——
	 * 那是统计线程定期重置的快照，360ms 内根本不变，等于测了个空。
	 * 改用 sc_rx_delivered：MtkMwx.cpp:4319 在每个交付帧上 ++，是真正的逐包计数。
	 */
	return com ? (uint64_t)com->sc_rx_delivered : 0;
}

/*
 * 0.4.83 AWDL 射频可行性探针（见 MtkMwx.hpp 注释）。
 *
 * 只做一件事：改 ic_curchan → 发 MCU CHANNEL_SWITCH → 切回来 → 计时。
 * 故意绕过 net80211 状态机（不调 ieee80211_new_state），因为我们只想量
 * 一次固件切换的往返耗时，不想触发扫描/重关联。
 *
 * 判读：往返 ≤10 ms 才谈得上 AWDL（存在窗口 16.4 ms），否则此路不通。
 */
int
MtkMwx::awdlHopProbe(uint32_t freq, uint64_t *usTo, uint64_t *usBack,
                     int *rvTo, int *rvBack)
{
	struct ieee80211com *ic;
	struct ieee80211_channel *orig, *dst = NULL;
	uint64_t t0, t1, t2, ns;
	int i, r1, r2;

	if (com == NULL)
		return -1;
	ic = &com->sc_ic;
	if (ic->ic_state != IEEE80211_S_RUN || ic->ic_bss == NULL)
		return -2;

	/*
	 * 这个 net80211 移植没有 ic_curchan：mt7921_mcu_set_chan_info 在 STA 模式下
	 * 直接读 ic_bss->ni_chan。所以这里临时改 BSS 节点的信道，切完立刻改回来。
	 */
	orig = ic->ic_bss->ni_chan;
	if (orig == NULL)
		return -3;

	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		if (ic->ic_channels[i].ic_freq == (u_int16_t)freq) {
			dst = &ic->ic_channels[i];
			break;
		}
	}
	if (dst == NULL)
		return -4;
	if (dst == orig)
		return -5;

	t0 = mach_absolute_time();
	ic->ic_bss->ni_chan = dst;
	r1 = mt7921_set_channel(com);
	t1 = mach_absolute_time();
	ic->ic_bss->ni_chan = orig;
	r2 = mt7921_set_channel(com);
	t2 = mach_absolute_time();

	ns = 0;
	absolutetime_to_nanoseconds(t1 - t0, &ns);
	if (usTo != NULL)
		*usTo = ns / 1000;
	ns = 0;
	absolutetime_to_nanoseconds(t2 - t1, &ns);
	if (usBack != NULL)
		*usBack = ns / 1000;
	if (rvTo != NULL)
		*rvTo = r1;
	if (rvBack != NULL)
		*rvBack = r2;
	return 0;
}

uint8_t
mt7921_get_phy_mode_v2(struct mwx_softc *sc, struct ieee80211_node *ni)
{
	uint8_t mode = 0;

	if (ni == NULL)
		ni = sc->sc_ic.ic_bss;

	if (IEEE80211_IS_CHAN_2GHZ(ni->ni_chan)) {
		mode |= PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP;
		if (ni->ni_flags & IEEE80211_NODE_HT)
			mode |= PHY_TYPE_BIT_HT;
		if (ni->ni_flags & IEEE80211_NODE_HE)
			mode |= PHY_TYPE_BIT_HE;
	} else if (IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) /* || CHAN_6GHZ */) {
		mode |= PHY_TYPE_BIT_OFDM;
		if (ni->ni_flags & IEEE80211_NODE_HT)
			mode |= PHY_TYPE_BIT_HT;
		if (ni->ni_flags & IEEE80211_NODE_VHT)
			mode |= PHY_TYPE_BIT_VHT;
		/*
		 * 这条以前被 #ifdef NOTYET 屏蔽，理由是当时没有
		 * ieee80211_node_supports_he()。后果是 sta_rec_phy 的
		 * phy_type 永远没有 HE 位，而 BSS basic.phymode 在老早就
		 * 置了 PHY_MODE_AX_5G —— 固件同时看到 "BSS 是 HE" 和
		 * "这个 STA 只会 VHT"，数据帧因此一个都发不出去。
		 *
		 * 判据直接用人人都用的 IEEE80211_NODE_HE 标志，和
		 * sta_rec_he / BSS phymode 两处用的是同一个条件。
		 */
		if (ni->ni_flags & IEEE80211_NODE_HE)
			mode |= PHY_TYPE_BIT_HE;
	}
	return mode;
}

struct mbuf *
mwx_alloc_sta_req_tlv(int len)
{
	struct mbuf *m;

	/* Allocate mbuf cluster with enough space */
	m = MCLGETL(NULL, M_DONTWAIT, MCLBYTES);
	if (m == NULL)
		return NULL;

	/* align to have space for the mcu header */
	mbuf_setdata(m, (uint8_t *)mbuf_data(m) + sizeof(struct mwx_mcu_txd) + len, 0);
	mbuf_setlen(m, 0);
	mbuf_pkthdr_setlen(m, 0);

	return m;
}

void *
mwx_append_len(struct mbuf *m, int len)
{
	caddr_t p;
	size_t oldlen;

	KASSERT(m_trailingspace(m) >= len);

	oldlen = mbuf_len(m);
	p = mtod(m, caddr_t) + oldlen;
	mbuf_setlen(m, oldlen + len);
	mbuf_pkthdr_setlen(m, mbuf_len(m));
	memset(p, 0, len);

	return p;
}

/*
 * Reserve len bytes at the end of mbuf m, return to start of that area
 * after initializing the data. It also sets the tag and len hdr.
 */
void *
mwx_append_tlv(struct mbuf *m, uint16_t *tlvnum, int tag, int len)
{
	struct {
		uint16_t	tag;
		uint16_t	len;
	} tlv = {
		.tag = htole16(tag),
		.len = htole16(len),
	};
	caddr_t p;

	p = (caddr_t)mwx_append_len(m, len);
	memcpy(p, &tlv, sizeof(tlv));

	*tlvnum += 1;

	return p;
}

struct mbuf *
mwx_fill_sta_req_hdr(struct mbuf *m, struct mwx_vif *mvif,
    uint8_t muar_idx, uint16_t wcid, uint16_t tlvnum)
{
	struct sta_req_hdr *hdr;

	KASSERT(m_leadingspace(m) >= sizeof(struct sta_req_hdr));
	m = m_prepend(m, sizeof(struct sta_req_hdr), M_DONTWAIT);
	if (m == NULL)
		return NULL;
	hdr = mtod(m, struct sta_req_hdr *);
	memset(hdr, 0, sizeof(struct sta_req_hdr));

	hdr->bss_idx = mvif->idx;
	hdr->wlan_idx_lo = wcid & 0xff;
	hdr->wlan_idx_hi = wcid >> 8;
	hdr->muar_idx = muar_idx;
	hdr->is_tlv_append = 1;
	hdr->tlv_num = htole16(tlvnum);
	return m;
}

void
mt7921_mcu_add_basic_tlv(struct mbuf *m, uint16_t *tlvnum, struct mwx_softc *sc,
    struct ieee80211_node *ni, int add, int isnew)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct sta_rec_basic *basic;

	basic = (struct sta_rec_basic *)mwx_append_tlv(m, tlvnum,
	    STA_REC_BASIC, sizeof(*basic));

	basic->extra_info = htole16(EXTRA_INFO_VER);
	if (add) {
		if (isnew)
			basic->extra_info |= htole16(EXTRA_INFO_NEW);
		basic->conn_state = CONN_STATE_PORT_SECURE;
	} else {
		basic->conn_state = CONN_STATE_DISCONNECT;
	}

	if (ni == NULL) {
		basic->conn_type = htole32(STA_TYPE_BC | NETWORK_INFRA);
		memset(basic->peer_addr, 0xff, sizeof(basic->peer_addr));
		return;
	}

	switch (ic->ic_opmode) {
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_HOSTAP:
		basic->conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
		break;
#endif
	case IEEE80211_M_STA:
		basic->conn_type = htole32(STA_TYPE_AP | NETWORK_INFRA);
		break;
#ifndef IEEE80211_STA_ONLY
	case IEEE80211_M_IBSS:
	case IEEE80211_M_AHDEMO:
		basic->conn_type = htole32(STA_TYPE_ADHOC | NETWORK_IBSS);
		break;
#endif
	case IEEE80211_M_MONITOR:
		panic("mt7921_mcu_sta_basic_tlv unexpected operation mode");
	}

	basic->aid = htole16(IEEE80211_AID(ni->ni_associd));
	memcpy(basic->peer_addr, ni->ni_macaddr, IEEE80211_ADDR_LEN);
	basic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) != 0;
}

/* Spatial streams usable in a VHT MCS map (2 bits per stream, 3 = none). */
static int
mwx_vht_nss(uint16_t map)
{
	int i, nss = 0;

	for (i = 0; i < 8; i++)
		if (((map >> (i * 2)) & 3) != IEEE80211_VHT_MCS_NOT_SUPPORTED)
			nss = i + 1;
	return nss;
}

/*
 * ni_chw as mac80211's ieee80211_sta_rx_bandwidth:
 * 0 20, 1 40, 2 80, 3 160 MHz.
 */
static uint8_t
mwx_sta_bw(struct ieee80211_node *ni)
{
	switch (ni->ni_chw) {
	case IEEE80211_CHAN_WIDTH_40:
		return 1;
	case IEEE80211_CHAN_WIDTH_80:
		return 2;
	case IEEE80211_CHAN_WIDTH_160:
		return 3;
	default:
		return 0;
	}
}

void
mt7921_mcu_add_sta_tlv(struct mbuf *m, uint16_t *tlvnum, struct mwx_softc *sc,
    struct ieee80211_node *ni, int add, int isnew)
{
	//struct ieee80211com *ic = &sc->sc_ic;
	struct sta_rec_ra_info *ra_info;
	struct sta_rec_state *state;
	struct sta_rec_phy *phy;
	uint16_t supp_rates;

#ifdef NOTYET
	/* sta rec ht */
	if (sta->deflink.ht_cap.ht_supported) {
		struct sta_rec_ht *ht;

		ht = mwx_append_tlv(m, tlvnum, STA_REC_HT, sizeof(*ht));
		ht->ht_cap = htole16(sta->deflink.ht_cap.cap);
	}

	/* sta rec vht */
	if (sta->deflink.vht_cap.vht_supported) {
		struct sta_rec_vht *vht;

		vht = mwx_append_tlv(m, tlvnum, STA_REC_VHT,
		    sizeof(*vht));
		vht->vht_cap = htole32(sta->deflink.vht_cap.cap);
		vht->vht_rx_mcs_map = sta->deflink.vht_cap.vht_mcs.rx_mcs_map;
		vht->vht_tx_mcs_map = sta->deflink.vht_cap.vht_mcs.tx_mcs_map;
	}

	/* sta rec uapsd */
	/* from function:
		if (vif->type != NL80211_IFTYPE_AP || !sta->wme)
			return;
	*/
	mt7921_mcu_sta_uapsd(m, tlvnum, vif, ni);
#endif

#ifdef NOTYET
	if (sta->deflink.ht_cap.ht_supported || sta->deflink.he_cap.has_he)
		mt76_connac_mcu_sta_amsdu_tlv(skb, sta, vif);

	/* sta rec he */
	if (sta->deflink.he_cap.has_he) {
		mt76_connac_mcu_sta_he_tlv(skb, sta);
		if (band == NL80211_BAND_6GHZ &&
		    sta_state == MT76_STA_INFO_STATE_ASSOC) {
			struct sta_rec_he_6g_capa *he_6g_capa;

			he_6g_capa = mwx_append_tlv(m, tlvnum,
			    STA_REC_HE_6G, sizeof(*he_6g_capa));
			he_6g_capa->capa = sta->deflink.he_6ghz_capa.capa;
		}
	}
#endif

    if (mwx_hw_amsdu_allowed(sc, ni, add, isnew)) {
        struct sta_rec_amsdu *amsdu = (struct sta_rec_amsdu *)
            mwx_append_tlv(m, tlvnum, STA_REC_HW_AMSDU, sizeof(*amsdu));
        mwx_fill_hw_amsdu(amsdu);
    }

	if (ni->ni_flags & IEEE80211_NODE_HT) {
		struct sta_rec_ht *ht;
		uint16_t cap = ni->ni_htcaps;

		/* No LDPC yet; 40 MHz only when it was negotiated. */
		cap &= ~IEEE80211_HTCAP_LDPC;
		if (ni->ni_chw == IEEE80211_CHAN_WIDTH_20)
			cap &= ~(IEEE80211_HTCAP_CBW20_40 |
			    IEEE80211_HTCAP_SGI40);
		ht = (struct sta_rec_ht *)mwx_append_tlv(m, tlvnum, STA_REC_HT,
		    sizeof(*ht));
		ht->ht_cap = htole16(cap);
	}

	/* ni_vhtcaps and MCS maps are already intersected with ours. */
	if (ni->ni_flags & IEEE80211_NODE_VHT) {
		struct sta_rec_vht *vht;

		vht = (struct sta_rec_vht *)mwx_append_tlv(m, tlvnum,
		    STA_REC_VHT, sizeof(*vht));
		vht->vht_cap = htole32(ni->ni_vhtcaps &
		    ~IEEE80211_VHTCAP_RXLDPC);
		vht->vht_rx_mcs_map = ni->ni_vht_mcsinfo.rx_mcs_map;
		vht->vht_tx_mcs_map = ni->ni_vht_mcsinfo.tx_mcs_map;
		vht->rts_bw_sig = 0;
		memset(vht->rsv, 0, sizeof(vht->rsv));
	}

	/*
	 * HE capabilities of the *peer*, as mt76_connac_mcu_sta_he_tlv().
	 * The firmware reads this to know which PPDU formats the peer may
	 * use, so the fields come from the AP's HE element, not ours.
	 */
	if (ni->ni_flags & IEEE80211_NODE_HE) {
		const struct ieee80211_he_cap_elem *elem = &ni->ni_he_cap_elem;
		struct sta_rec_he *he;
		uint32_t cap = 0;

		he = (struct sta_rec_he *)mwx_append_tlv(m, tlvnum,
		    STA_REC_HE, sizeof(*he));
		/* tag/len are already written by mwx_append_tlv(). */
		memset((uint8_t *)he + 4, 0, sizeof(*he) - 4);
		/* 逐字对齐 mt76_connac_mcu_sta_he_tlv()：v1 的 he_cap 位图
		 * 是固件配置整个 HE 会话的开关板，0.4.44 之前只填了 5/20，
		 * BSR/OM/STBC/NDP-4LTF/1024QAM 全缺 —— AP 的速率自适应
		 * 据此把我们的会话按保守配置对待（实测 73% 帧在 MCS9 以下，
		 * 0.4.44 直方图 SP25RxHeMcs* 证实），这是与 Windows 驱动
		 * 差近 2x 的主嫌疑。 */
		if (elem->mac_cap_info[0] & IEEE80211_HE_MAC_CAP0_HTC_HE)
			cap |= STA_REC_HE_CAP_HTC;
		if (elem->mac_cap_info[2] & IEEE80211_HE_MAC_CAP2_BSR)
			cap |= STA_REC_HE_CAP_BSR;
		if (elem->mac_cap_info[3] & IEEE80211_HE_MAC_CAP3_OMI_CONTROL)
			cap |= STA_REC_HE_CAP_OM;
		if (elem->mac_cap_info[4] & 0x40)	/* A-MSDU in A-MPDU */
			cap |= STA_REC_HE_CAP_AMSDU_IN_AMPDU;
		if (elem->mac_cap_info[4] & IEEE80211_HE_MAC_CAP4_BQR)
			cap |= STA_REC_HE_CAP_BQR;
		if (elem->phy_cap_info[1] &
		    IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD)
			cap |= STA_REC_HE_CAP_LDPC;
		if (elem->phy_cap_info[1] &
		    IEEE80211_HE_PHY_CAP1_HE_LTF_AND_GI_FOR_HE_PPDUS_0_8US)
			cap |= STA_REC_HE_CAP_SU_PPDU_1LTF_8US_GI;
		if (elem->phy_cap_info[2] &
		    IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US)
			cap |= STA_REC_HE_CAP_NDP_4LTF_3DOT2MS_GI;
		if (elem->phy_cap_info[2] &
		    IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ)
			cap |= STA_REC_HE_CAP_LE_EQ_80M_TX_STBC;
		if (elem->phy_cap_info[2] &
		    IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ)
			cap |= STA_REC_HE_CAP_LE_EQ_80M_RX_STBC;
		if (elem->phy_cap_info[6] &
		    IEEE80211_HE_PHY_CAP6_PARTIAL_BW_EXT_RANGE)
			cap |= STA_REC_HE_CAP_PARTIAL_BW_EXT_RANGE;
		if (elem->phy_cap_info[7] &
		    IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI)
			cap |= STA_REC_HE_CAP_SU_MU_PPDU_4LTF_8US_GI;
		if (elem->phy_cap_info[7] &
		    IEEE80211_HE_PHY_CAP7_STBC_TX_ABOVE_80MHZ)
			cap |= STA_REC_HE_CAP_GT_80M_TX_STBC;
		if (elem->phy_cap_info[7] &
		    IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ)
			cap |= STA_REC_HE_CAP_GT_80M_RX_STBC;
		if (elem->phy_cap_info[8] &
		    IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI)
			cap |= STA_REC_HE_CAP_ER_SU_PPDU_4LTF_8US_GI;
		if (elem->phy_cap_info[8] &
		    IEEE80211_HE_PHY_CAP8_HE_ER_SU_1XLTF_AND_08_US_GI)
			cap |= STA_REC_HE_CAP_ER_SU_PPDU_1LTF_8US_GI;
		if (elem->phy_cap_info[9] &
		    IEEE80211_HE_PHY_CAP9_NON_TRIGGERED_CQI_FEEDBACK)
			cap |= STA_REC_HE_CAP_TRIG_CQI_FK;
		if (elem->phy_cap_info[9] &
		    IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU)
			cap |= STA_REC_HE_CAP_TX_1024QAM_UNDER_RU242;
		if (elem->phy_cap_info[9] &
		    IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU)
			cap |= STA_REC_HE_CAP_RX_1024QAM_UNDER_RU242;
		if (elem->phy_cap_info[0] &
		    (IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_2G |
		     IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_RU_MAPPING_IN_5G))
			cap |= STA_REC_HE_CAP_BW20_RU242_SUPPORT;
		he->he_cap = htole32(cap);
		/* TF MAC Padding Duration sits in mac_cap[1] bits 2-3. */
		he->t_frame_dur = (elem->mac_cap_info[1] >> 2) & 0x03;
		he->max_ampdu_exp = elem->mac_cap_info[3] & 0x03;
		he->bw_set = (elem->phy_cap_info[0] &
		    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_MASK) >> 1;
		he->device_class = !!(elem->phy_cap_info[1] &
		    IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A);
		he->punc_pream_rx = elem->phy_cap_info[1] &
		    IEEE80211_HE_PHY_CAP1_PREAMBLE_PUNC_RX_MASK;
		/* dcm_*：mt76 从 phy_cap[3]/[8] 提取，此前漏填（恒 0） */
		he->dcm_tx_mode = (elem->phy_cap_info[3] &
		    IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_MASK) >> 0;
		he->dcm_tx_max_nss = !!(elem->phy_cap_info[3] &
		    IEEE80211_HE_PHY_CAP3_DCM_MAX_TX_NSS_2);
		he->dcm_rx_mode = (elem->phy_cap_info[3] &
		    IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_MASK) >> 0;
		he->dcm_rx_max_nss = !!(elem->phy_cap_info[3] &
		    IEEE80211_HE_PHY_CAP3_DCM_MAX_RX_NSS_2);
		he->dcm_max_ru = (elem->phy_cap_info[8] &
		    IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_MASK) >> 0;
		he->max_nss_mcs[CMD_HE_MCS_BW80] =
		    ni->ni_he_mcs_nss_supp.rx_mcs_80;
		if (ni->ni_chw == IEEE80211_CHAN_WIDTH_160) {
			he->max_nss_mcs[CMD_HE_MCS_BW160] =
			    ni->ni_he_mcs_nss_supp.rx_mcs_160;
			if (elem->phy_cap_info[0] &
			    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G)
				he->max_nss_mcs[CMD_HE_MCS_BW8080] =
				    ni->ni_he_mcs_nss_supp.rx_mcs_80p80;
		}
		he->pkt_ext = 2;
		sc->sc_he_sta_sent++;

		/*
		 * STA_REC_HE_V2：把对端的 mac_cap[6] / phy_cap[11] 原样交给
		 * 固件。上面那条 v1 只有几个零散的能力位，固件真正拿来配 HE
		 * 收发（信道宽度、1024-QAM、LTF/GI、RU 分配）的是 v2。
		 *
		 * 缺了它，管理帧照走 legacy 速率，数据帧一个都发不出去 ——
		 * 0.4.20「关联成功、DHCP 拿不到地址」就是这么来的。
		 */
		{
			struct sta_rec_he_v2 *he2;

			he2 = (struct sta_rec_he_v2 *)mwx_append_tlv(m,
			    tlvnum, STA_REC_HE_V2, sizeof(*he2));
			/* tag/len 已由 mwx_append_tlv() 写好。 */
			memset((uint8_t *)he2 + 4, 0, sizeof(*he2) - 4);
			memcpy(he2->he_mac_cap, elem->mac_cap_info,
			    sizeof(he2->he_mac_cap));
			memcpy(he2->he_phy_cap, elem->phy_cap_info,
			    sizeof(he2->he_phy_cap));
			he2->max_nss_mcs[CMD_HE_MCS_BW80] =
			    ni->ni_he_mcs_nss_supp.rx_mcs_80;
			if (ni->ni_chw == IEEE80211_CHAN_WIDTH_160) {
				he2->max_nss_mcs[CMD_HE_MCS_BW160] =
				    ni->ni_he_mcs_nss_supp.rx_mcs_160;
				if (elem->phy_cap_info[0] &
				    IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G)
					he2->max_nss_mcs[CMD_HE_MCS_BW8080] =
					    ni->ni_he_mcs_nss_supp.rx_mcs_80p80;
			}
			he2->pkt_ext = 2;
			sc->sc_he_v2_sent++;
		}
	}

	phy = (struct sta_rec_phy *)mwx_append_tlv(m, tlvnum, STA_REC_PHY,
	    sizeof(*phy));
	/* XXX basic_rates: bitmap of basic rates, each bit stands for an
	 *      index into the rate table configured by the driver in
	 *      the current band.
	 */
	phy->basic_rate = htole16(0x0150); /* XXX */
	phy->phy_type = mt7921_get_phy_mode_v2(sc, ni);
	sc->sc_sta_phytype = phy->phy_type;
	/* A-MPDU parameters: factor in bits 0-1, density in bits 2-4. */
	if (ni->ni_flags & IEEE80211_NODE_HT)
		phy->ampdu = ni->ni_ampdu_param & 0x1f;
	// XXX phy->rcpi = rssi_to_rcpi(-ewma_rssi_read(&sc->sc_vif.rssi));
	phy->rcpi = 0xdc;	/* XXX STOLEN FROM LINUX DUMP */

#ifdef HACK
	supp_rates = sta->deflink.supp_rates[band];
	if (band == NL80211_BAND_2GHZ)
		supp_rates = FIELD_PREP(RA_LEGACY_OFDM, supp_rates >> 4) |
		FIELD_PREP(RA_LEGACY_CCK, supp_rates & 0xf);
	else
		supp_rates = FIELD_PREP(RA_LEGACY_OFDM, supp_rates);
#else
	supp_rates = RA_LEGACY_OFDM;
#endif

	ra_info = (struct sta_rec_ra_info *)mwx_append_tlv(m, tlvnum,
	    STA_REC_RA, sizeof(*ra_info));
	ra_info->legacy = htole16(supp_rates);
	if (ni->ni_flags & IEEE80211_NODE_HT) {
		struct ieee80211com *ic = &sc->sc_ic;
		int i;

		/* MCS the AP can receive that we can send. */
		for (i = 0; i < HT_MCS_MASK_NUM; i++)
			ra_info->rx_mcs_bitmask[i] =
			    ni->ni_rxmcs[i] & ic->ic_sup_mcs[i];
	}

	state = (struct sta_rec_state *)mwx_append_tlv(m, tlvnum,
	    STA_REC_STATE, sizeof(*state));
	/* AUTH-time record is NONE, the update after association is ASSOC. */
	state->state = isnew ? 0 : 2;
	if (ni->ni_flags & IEEE80211_NODE_VHT) {
		int nss = mwx_vht_nss(le16toh(ni->ni_vht_mcsinfo.rx_mcs_map));

		/* bandwidth | (rx_nss - 1) << 4, as Linux. */
		state->vht_opmode = mwx_sta_bw(ni);
		if (nss > 0)
			state->vht_opmode |= (nss - 1) << 4;
	}
}

int
mt7921_mcu_wtbl_generic_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct wtbl_generic *generic;
	struct wtbl_rx *rx;

	generic = (struct wtbl_generic *)mwx_append_tlv(m, tlvnum,
	    WTBL_GENERIC, sizeof(*generic));

	if (ni) {
		generic->partial_aid = htole16(IEEE80211_AID(ni->ni_associd));
		memcpy(generic->peer_addr, ni->ni_macaddr, IEEE80211_ADDR_LEN);
		generic->muar_idx = sc->sc_vif.omac_idx;
		generic->qos = (ni->ni_flags & IEEE80211_NODE_QOS) != 0;
	} else {
		memset(generic->peer_addr, 0xff, IEEE80211_ADDR_LEN);
		generic->muar_idx = 0xe;
	}

	rx = (struct wtbl_rx *)mwx_append_tlv(m, tlvnum, WTBL_RX,
	    sizeof(*rx));
#ifndef IEEE80211_STA_ONLY
	rx->rca1 = ni ? ic->ic_opmode != IEEE80211_M_HOSTAP : 1;
#else
	rx->rca1 = 1;
#endif
	rx->rca2 = 1;
	rx->rv = 1;

	return sizeof(*generic) + sizeof(*rx);
}

int
mt7921_mcu_wtbl_hdr_trans_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct wtbl_hdr_trans *htr;

	htr = (struct wtbl_hdr_trans *)mwx_append_tlv(m, tlvnum,
	    WTBL_HDR_TRANS, sizeof(*htr));

	/* 0.4.54：默认关闭 RX 翻译（见 mwx_rxtrans_wanted 注释）。
	 * boot-arg smtw_rxtrans=1 可重开实验，重建路径与两处修复保留。 */
	htr->no_rx_trans = mwx_rxtrans_wanted() ? 0 : 1;

	if (ic->ic_opmode == IEEE80211_M_STA)
		htr->to_ds = 1;
	else
		htr->from_ds = 1;

	return sizeof(*htr);
}

int
mt7921_mcu_wtbl_ht_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct mwx_softc *sc, struct ieee80211_node *ni)
{
	struct wtbl_smps *smps;
	int len = 0;

	if (ni->ni_flags & IEEE80211_NODE_HT) {
		struct wtbl_ht *ht;

		ht = (struct wtbl_ht *)mwx_append_tlv(m, tlvnum, WTBL_HT,
		    sizeof(*ht));
		ht->ht = 1;
		ht->ldpc = 0;
		ht->af = ni->ni_ampdu_param & 0x03;
		ht->mm = (ni->ni_ampdu_param >> 2) & 0x07;
		len += sizeof(*ht);

		if (ni->ni_flags & IEEE80211_NODE_VHT) {
			struct wtbl_vht *vht;
			uint8_t af = (ni->ni_vhtcaps >>
			    IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT) &
			    0x7;

			vht = (struct wtbl_vht *)mwx_append_tlv(m, tlvnum,
			    WTBL_VHT, sizeof(*vht));
			vht->ldpc = 0;
			vht->dyn_bw = 0;
			vht->vht = 1;
			vht->txop_ps = 0;
			memset(vht->rsv, 0, sizeof(vht->rsv));
			len += sizeof(*vht);
			/* As Linux: A-MPDU factor is the larger of HT/VHT. */
			if (af > ht->af)
				ht->af = af;
		}
	}

	smps = (struct wtbl_smps *)mwx_append_tlv(m, tlvnum, WTBL_SMPS,
	    sizeof(*smps));
	/* spatial multiplexing power save mode, off for now */
	//smps->smps = (sta->deflink.smps_mode == IEEE80211_SMPS_DYNAMIC);

	return len + sizeof(*smps);
}

int
mt7921_mac_sta_update(struct mwx_softc *sc, struct ieee80211_node *ni,
    int add, int isnew)
{
	struct mwx_node *mw = (struct mwx_node *)ni;
	struct mwx_vif *mvif = &sc->sc_vif;
	struct sta_rec_wtbl *wtbl;
	struct mbuf *m = NULL;
	uint16_t tlvnum = 0, wnum = 0;
	int wlen = 0;

    bool amsdu_requested = mwx_hw_amsdu_allowed(sc, ni, add, isnew);
    if (mw) mw->hw_amsdu = false;

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;

	if (ni != NULL)
		mt7921_mcu_add_basic_tlv(m, &tlvnum, sc, ni, add, isnew);

	if (ni != NULL && add)
		mt7921_mcu_add_sta_tlv(m, &tlvnum, sc, ni, add, isnew);

	wtbl = (struct sta_rec_wtbl *)mwx_append_tlv(m, &tlvnum,
	    STA_REC_WTBL, sizeof(*wtbl));
	wtbl->wlan_idx_lo = mw ? mw->wcid & 0xff : 0;
	wtbl->wlan_idx_hi = mw ? mw->wcid >> 8 : 0;
	wtbl->operation = WTBL_RESET_AND_SET;

	if (add) {
		wlen += mt7921_mcu_wtbl_generic_tlv(m, &wnum, sc, ni);
		wlen += mt7921_mcu_wtbl_hdr_trans_tlv(m, &wnum, sc, ni);

		if (ni)
			wlen += mt7921_mcu_wtbl_ht_tlv(m, &wnum, sc, ni);
	}

	wtbl->tlv_num = htole16(wnum);
	wtbl->len = htole16(le16toh(wtbl->len) + wlen);

	m = mwx_fill_sta_req_hdr(m, mvif, ni ? mvif->omac_idx : 0,
	    mw ? mw->wcid : 0, tlvnum);
	if (m == NULL)
		return ENOBUFS;

	{
		/* Diagnostic: report transport and firmware status. */
		int seq, rv;
		uint32_t status = 0;

		rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, &seq);
		if (rv == 0)
			rv = mwx_mcu_wait_resp_int(sc,
			    MCU_UNI_CMD_STA_REC_UPDATE, seq, &status);
		MWX_DEV_LOG(sc, "sta_update wcid=%u add=%d isnew=%d mac=%s "
		    "tlv=%u wtbl_tlv=%u transport=%d firmware=%u\n",
		    mw ? mw->wcid : 0, add, isnew,
		    ni ? ether_sprintf(ni->ni_macaddr) : "-", tlvnum, wnum,
		    rv, status);
        if (amsdu_requested && (rv != 0 || status != 0)) {
            ++sc->sc_hw_amsdu_fail;
            smtw_amsdu_parked = true;
            sc->sc_ic.ic_caps &= ~IEEE80211_C_AMSDU_IN_AMPDU;
            MWX_DEV_LOG(sc, "[SP24] HW A-MSDU parked transport=%d status=%u\n", rv, status);
            /* Explicit rejection can be retried now. A transport failure
             * keeps the ordinary firmware recovery path; no blind resend. */
            if (rv == 0)
                return mt7921_mac_sta_update(sc, ni, add, isnew);
        }
        if (mw && amsdu_requested && rv == 0 && status == 0) {
            mw->hw_amsdu = true;
            ++sc->sc_hw_amsdu_ok;
        }

		return rv ? rv : (status ? EIO : 0);
	}
}

static int
mt7921_key_to_cipher_id(struct ieee80211_key *k)
{
	switch (k->k_cipher) {
	case IEEE80211_CIPHER_CCMP:
		 return MCU_CIPHER_AES_CCMP;
	case IEEE80211_CIPHER_TKIP:
		return MCU_CIPHER_TKIP;
	case IEEE80211_CIPHER_WEP40:
		return MCU_CIPHER_WEP40;
	case IEEE80211_CIPHER_WEP104:
		 return MCU_CIPHER_WEP104;
	case IEEE80211_CIPHER_BIP:
		return MCU_CIPHER_BIP_CMAC_128;
	default:
		return MCU_CIPHER_NONE;
	}
}

void
mt7921_mcu_add_key_tlv(struct mbuf *m, uint16_t *tlvnum,
    struct ieee80211_key *k, int add)
{
	struct sta_rec_sec *sec;
	struct sta_rec_sec_key *key;

	sec = (struct sta_rec_sec *)mwx_append_tlv(m, tlvnum, STA_REC_KEY,
	    sizeof(*sec));

	if (add) {
		sec->n_cipher = 1;
		sec->add = 0;	/* connac2 has inverted logic */
		sec->len = htole16(sizeof(*sec) + sizeof(*key));

		key = (struct sta_rec_sec_key *)mwx_append_len(m, sizeof(*key));
		key->cipher_id = mt7921_key_to_cipher_id(k);
		key->cipher_len = sizeof(*key);
		key->key_id = k->k_id;
		key->key_len = k->k_len;

		KASSERT(k->k_len <= sizeof(key->key));
		memcpy(key->key, k->k_key, k->k_len);

		if (key->cipher_id == MCU_CIPHER_TKIP &&
		    k->k_len == sizeof(key->key)) {
			/* Rx/Tx MIC keys are swapped. */
			memcpy(key->key + 16, k->k_key + 24, 8);
			memcpy(key->key + 24, k->k_key + 16, 8);
		}
	} else {
		sec->add = 1;
		sec->n_cipher = 0;
	}
}

int
mt7921_mcu_sta_key_update(struct mwx_softc *sc, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_vif *mvif = &sc->sc_vif;
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mbuf *m;
	int want_keymask = (MWX_NODE_FLAG_HAVE_PAIRWISE_KEY |
	    MWX_NODE_FLAG_HAVE_GROUP_KEY);
	int rv;
	uint16_t tlvnum = 0, wcid = 0;
	uint8_t muar_idx = 0;

	if (ni == NULL) {
		ni = sc->sc_ic.ic_bss;
		mn = (struct mwx_node *)ni;
	}
	if (ni == NULL)
		return ENXIO;

	if ((k->k_flags & IEEE80211_KEY_GROUP) != 0) {
		wcid = mvif->vif_mn.wcid;
		muar_idx = 0x0e;
	} else {
		wcid = mn->wcid;
	}

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return ENOBUFS;

	DPRINTF("%s: %s: ni %p, k_id %d, k_flags %x k_cipher %d wcid %d\n",
	    DEVNAME(sc), "add key", ni, k->k_id, k->k_flags, k->k_cipher, wcid);
	MWX_DEV_LOG(sc,
	    "key add request id=%d flags=0x%x cipher=%d len=%d wcid=%u muar=%u ni=%p\n",
	    k->k_id, k->k_flags, k->k_cipher, k->k_len, wcid, muar_idx, ni);

	mt7921_mcu_add_key_tlv(m, &tlvnum, k, 1);
	m = mwx_fill_sta_req_hdr(m, mvif, muar_idx, wcid, tlvnum);
	if (m == NULL)
		return ENOBUFS;

	rv = mwx_mcu_send_mbuf_wait(sc, MCU_UNI_CMD_STA_REC_UPDATE, m);
	if (rv != 0)
		return rv;
	MWX_DEV_LOG(sc,
	    "key add done id=%d flags=0x%x cipher=%d wcid=%u node_flags_before=0x%x\n",
	    k->k_id, k->k_flags, k->k_cipher, wcid, mn->flags);

	/* Keep track of added keys to trigger link up when all are done. */
	if ((k->k_flags & IEEE80211_KEY_GROUP) != 0)
		mn->flags |= MWX_NODE_FLAG_HAVE_GROUP_KEY;
	else
		mn->flags |= MWX_NODE_FLAG_HAVE_PAIRWISE_KEY;

	if ((mn->flags & want_keymask) == want_keymask) {
		DPRINTF("marking port %s valid\n", ether_sprintf(ni->ni_macaddr));
		MWX_DEV_LOG(sc,
		    "key add complete port valid mac=%s node_flags=0x%x\n",
		    ether_sprintf(ni->ni_macaddr), mn->flags);
		if (ni->ni_flags & IEEE80211_NODE_MFP)
			ni->ni_flags |= IEEE80211_NODE_TXMGMTPROT;
		ni->ni_port_valid = 1;
		ieee80211_set_link_state(&sc->sc_ic, LINK_STATE_UP);
	}

	return 0;
}

void
mt7921_mcu_sta_key_delete(struct mwx_softc *sc, struct ieee80211_node *ni,
    struct ieee80211_key *k)
{
	struct mwx_vif *mvif = &sc->sc_vif;
	struct mwx_node *mn = (struct mwx_node *)ni;
	struct mbuf *m;
	uint16_t tlvnum = 0, wcid = 0;
	uint8_t muar_idx = 0;

	if (ni == NULL) {
		ni = sc->sc_ic.ic_bss;
		mn = (struct mwx_node *)ni;
	}
	if (ni == NULL)
		return;

	if ((k->k_flags & IEEE80211_KEY_GROUP) != 0) {
		wcid = mvif->vif_mn.wcid;
		muar_idx = 0x0e;
		mn->flags &= ~MWX_NODE_FLAG_HAVE_GROUP_KEY;
	} else {
		wcid = mn->wcid;
		mn->flags &= ~MWX_NODE_FLAG_HAVE_PAIRWISE_KEY;
	}

	m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
	if (m == NULL)
		return;

	DPRINTF("%s: %s: ni %p, k_id %d, k_flags %x k_cipher %d wcid %d\n",
	    DEVNAME(sc), "delete key", ni, k->k_id, k->k_flags, k->k_cipher,
	    wcid);

	mt7921_mcu_add_key_tlv(m, &tlvnum, k, 0);
	m = mwx_fill_sta_req_hdr(m, mvif, muar_idx, wcid, tlvnum);
	if (m == NULL)
		return;

	mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, NULL);
}

#undef free

bool
MtkMwx::mwx_match(IOPCIDevice *device)
{
	if (device == NULL) {
		MWX_LOG("probe skipped: null PCI device\n");
		return false;
	}
	uint16_t vendor = device->configRead16(kIOPCIConfigVendorID);
	uint16_t product = device->configRead16(kIOPCIConfigDeviceID);
	bool matched = pci_matchbyid(vendor, product, mwx_devices,
	    nitems(mwx_devices)) != 0;
	MWX_LOG("probe vendor=0x%04x product=0x%04x matched=%d\n",
	    vendor, product, matched);
	return matched;
}

/*
 * Attach timeout guard.
 *
 * The 27 DMA layer has hung more than once inside Apple's own APIs
 * (IOBufferMemoryDescriptor prepare, IOMemoryCursor creation).  Those calls
 * cannot be timed out from the calling thread, so the HAL attach runs on a
 * dedicated kernel thread and the boot thread only waits a bounded time.
 * If the worker wedges, the driver is abandoned for this boot and the machine
 * still comes up: a hang then costs 25 seconds instead of a dead machine,
 * while the last MTK27MARK line keeps showing the step that wedged.
 */
/* 超时与完成只有一个终态。超时保留依赖，避免后台线程使用已释放对象。 */
static void
mtk_attach_worker(void *arg, wait_result_t)
{
    MtkMwx *self = static_cast<MtkMwx *>(arg);
    IOPCIDevice *device = self->workerDevice;
    IOService *provider = self->workerProvider;
    MXMARK("hal:worker-enter");
    bool ok = self->mtkAttachBody(device);
    if (!ok && self->attachState.load() == MtkAttachState::Running)
        self->detach(device);
    MXMARK(ok ? "hal:worker-ok" : "hal:worker-fail");
    if (self->attachState.finish(ok)) {
        self->workerDevice = nullptr;
        self->workerProvider = nullptr;
        provider->release();
        device->release();
        self->release();
    }
    thread_terminate(current_thread());
}

bool
MtkMwx::attach(IOPCIDevice *device)
{
    thread_t th;
    if (!device || !getController() || mtk_att_stage() <= 0) return false;
    IOService *provider = getController()->getProvider();
    if (!provider || !attachState.begin()) return false;
    mtk_prep_advance();
    retain();
    device->retain();
    provider->retain();
    workerDevice = device;
    workerProvider = provider;
    if (kernel_thread_start((thread_continue_t)mtk_attach_worker, this, &th) != KERN_SUCCESS) {
        MXMARK("hal:worker-nostart");
        workerDevice = nullptr;
        workerProvider = nullptr;
        attachState.finish(false);
        provider->release();
        device->release();
        release();
        return false;
    }
    thread_deallocate(th);
    for (int t=0; t<250 && attachState.load()==MtkAttachState::Running; ++t)
        IOSleep(100);
    if (attachState.abandon()) {
        MXMARK("hal:attach-timeout-25s");
        return false;
    }
    return attachState.load()==MtkAttachState::Succeeded;
}


bool
MtkMwx::mtkAttachBody(IOPCIDevice *device)
{
	MXMARK("hal:body-enter");
	if (com == NULL)
		com = (struct mwx_softc *)malloc(sizeof(*com), M_DEVBUF, M_WAITOK | M_ZERO);
	if (pci == NULL)
		pci = (struct pci_attach_args *)malloc(sizeof(*pci), M_DEVBUF, M_WAITOK | M_ZERO);
	if (com == NULL || pci == NULL) {
		MWX_LOG("HAL attach allocation failed com=%p pci=%p\n",
		    (void *)com, (void *)pci);
		releaseAll();
		return false;
	}
	MXMARK("hal:com-allocated");
	MWX_LOG("HAL attach allocated com=%p pci=%p\n",
	    (void *)com, (void *)pci);

	/* One-shot: which allocator can still hand out memory below 4 GB. */
	int probe = 0;
	if (PE_parse_boot_argn("mtk_alloc_probe", &probe, sizeof(probe)) && probe == 1)
		mtk27_probe_alloc();
	if (mtk_att_stage() <= 1)
		return false;

	MtkMwx *expected = nullptr;
	if (!__atomic_compare_exchange_n(&gMwxHal, &expected, this, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return false;
	MXMARK("hal:taskq-enter");
	if (!taskq_init()) {
		MWX_LOG("HAL attach failed: taskq_init\n");
		releaseAll();
		return false;
	}
	taskQueueOwned = true;
	MXMARK("hal:taskq-ready");
	if (mtk_att_stage() <= 2)
		return false;
	com->sc_regdev = device;
	pci->pa_tag = device;
	MXMARK("hal:getworkloop-enter");
	pci->workloop = getMainWorkLoop();
	MXMARK("hal:workloop-ready");
	pci->pa_id = ((pcireg_t)device->configRead16(kIOPCIConfigDeviceID) << 16) |
	    device->configRead16(kIOPCIConfigVendorID);
	strlcpy(com->sc_dev.dv_xname, "mwx0", sizeof(com->sc_dev.dv_xname));
	MWX_LOG("HAL attach pci_id=0x%08x workloop=%p\n",
	    pci->pa_id, (void *)pci->workloop);
	if (mtk_att_stage() <= 3)
		return false;
	if (!mwx_attach(NULL, (struct device *)com, pci)) {
		MWX_LOG("HAL attach failed inside mwx_attach\n");
		MXMARK("hal:mwx-attach-fail");
		return false;
	}
	MWX_LOG("HAL attach complete\n");
	MXMARK("hal:attach-complete");
	return true;
}

void
MtkMwx::detach(IOPCIDevice *device)
{
    MWX_LOG("HAL detach begin device=%p com=%p\n", (void *)device, (void *)com);
    MXMARK("hal:detach-begin");
    if (com == NULL) {
        if (taskQueueOwned) { taskq_destroy(systq); taskQueueOwned = false; }
        releaseAll();
        return;
    }
    struct ifnet *ifp = &com->sc_ic.ic_if;
    com->sc_detaching = true;
    if (com->sc_reset_to) timeout_del(&com->sc_reset_to);
    /* Keep interrupts alive while in-flight MCU requests finish. */
    if (com->sc_nswq) taskq_quiesce(com->sc_nswq);
    if (taskQueueOwned) taskq_quiesce(systq);
    if (ifp->if_flags & IFF_RUNNING) mwx_stop(ifp);
    if (com->sc_reset_to) timeout_free(&com->sc_reset_to);
    /* No interrupt callback may access buffers during their destruction. */
    if (com->sc_ih) {
        pci_intr_disestablish(pci->pa_pc, com->sc_ih);
        com->sc_ih = NULL;
    }
    if (com->sc_memh) {
        mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
        mwx_dma_disable(com, 1);
    }
    if (com->sc_net_attached) {
        ieee80211_ifdetach(ifp);
        com->sc_net_attached = false;
    }
    if (com->sc_nswq) taskq_destroy(com->sc_nswq);
    com->sc_nswq = NULL;
    if (taskQueueOwned) { taskq_destroy(systq); taskQueueOwned = false; }
    mwx_amsdu_flush(com);

    if (device) device->setBusMasterEnable(false);
    mwx_txwi_free(com);
    mwx_dma_free(com);
    if (com->sc_memh) {
        bus_space_unmap(com->sc_st, com->sc_memh, com->sc_mems);
        com->sc_memh = 0;
    }
    releaseAll();
    MWX_LOG("HAL detach complete\n");
    MXMARK("hal:detach-complete");
}

void MtkMwx::drainForSleep()
{
    if (!com || com->sc_suspended) return;
    com->sc_quiescing = true;
    timeout_del(&com->sc_reset_to);
    MWX_LOG("[SP5] HAL drain begin (outside gate)\n");
    taskq_quiesce(com->sc_nswq);
    if (taskQueueOwned) taskq_quiesce(systq);
    MWX_LOG("[SP5] HAL drain complete\n");
}

IOReturn MtkMwx::suspendHardware()
{
    if (!com || !com->sc_memh || !pci) return kIOReturnNotReady;
    if (com->sc_suspended) return kIOReturnSuccess;
    MWX_LOG("[SP5] HAL mask IRQ and stop DMA\n");
    mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
    auto ih = (pci_intr_handle_t)com->sc_ih;
    if (ih && ih->intr) ih->intr->disable();
    int rv = mwx_dma_disable(com, 0);
    bool host_partial = com->sc_rxq.mq_partial || com->sc_rxmcuq.mq_partial ||
        com->sc_rxfwdlq.mq_partial;
    for (unsigned i = 0; i < 8; ++i)
        host_partial = host_partial || com->sc_amsdu_rx[i].packet;
    mwx_amsdu_flush(com);
    if (host_partial)
        com->sc_fw_loaded = 0; /* do not retain a half-received MPDU across sleep */
    com->sc_suspended = true;
    // Deny DMA even if the engine failed to report idle.
    pci->pa_tag->setBusMasterEnable(false);
    MWX_LOG("[SP5] HAL suspended dma_result=%d\n", rv);
    return rv == 0 ? kIOReturnSuccess : kIOReturnTimeout;
}

// Modified 2026-10-24: SP5 validates host allocations before restoring a
// device whose DMA register state disappeared across system sleep.
static bool
mwx_resume_rings_valid(struct mwx_softc *sc, bool hardware)
{
    struct mwx_queue *rings[] = {&sc->sc_txq, &sc->sc_txmcuq, &sc->sc_txfwdlq,
        &sc->sc_rxq, &sc->sc_rxmcuq, &sc->sc_rxfwdlq};
    for (auto q : rings) {
        if (!q->mq_map || !q->mq_desc || !q->mq_data || q->mq_count < 2 ||
            q->mq_count > 4096 || q->mq_map->dm_nsegs != 1 ||
            q->mq_map->dm_segs[0].ds_addr == 0 ||
            q->mq_map->dm_segs[0].ds_addr > UINT32_MAX ||
            q->mq_map->dm_mapsize < q->mq_count * sizeof(*q->mq_desc))
            return false;
        for (unsigned i = 0; i < q->mq_count; ++i)
            if (!q->mq_data[i].md_map) return false;
        if (!hardware) continue;
        uint32_t base = mwx_read(sc, q->mq_regbase + MT_DMA_DESC_BASE);
        uint32_t count = mwx_read(sc, q->mq_regbase + MT_DMA_RING_SIZE);
        uint32_t cpu = mwx_read(sc, q->mq_regbase + MT_DMA_CPU_IDX);
        uint32_t dma = mwx_read(sc, q->mq_regbase + MT_DMA_DMA_IDX);
        if (base != (uint32_t)q->mq_map->dm_segs[0].ds_addr ||
            count != q->mq_count || cpu >= q->mq_count || dma >= q->mq_count) {
            MWX_DEV_LOG(sc, "[SP5] resume ring mismatch reg=%x base=%x expected=%x count=%u expected_count=%u cpu=%u dma=%u\n",
                q->mq_regbase, base, (uint32_t)q->mq_map->dm_segs[0].ds_addr,
                count, q->mq_count, cpu, dma);
            return false;
        }
    }
    auto txwi = &sc->sc_txwi;
    if (!txwi->mt_map || !txwi->mt_desc || !txwi->mt_data ||
        txwi->mt_count <= MT_PACKET_ID_FIRST || txwi->mt_count > 4096 ||
        txwi->mt_map->dm_nsegs != 1 ||
        txwi->mt_map->dm_segs[0].ds_addr == 0 ||
        txwi->mt_map->dm_segs[0].ds_addr > UINT32_MAX ||
        txwi->mt_map->dm_mapsize < txwi->mt_count * sizeof(*txwi->mt_desc))
        return false;
    for (unsigned i = 0; i < txwi->mt_count; ++i)
        if (!txwi->mt_data[i].mt_map ||
            (!txwi->mt_data[i].mt_busy && txwi->mt_data[i].mt_mbuf))
            return false;
    return true;
}

static void
mwx_resume_discard_stale(struct mwx_softc *sc)
{
    mwx_amsdu_flush(sc);

    // Native IRQs and workers remain disabled; DMA and bus mastering are off.
    // TXWI owns data mbufs; ring slots only borrow the TXWI pointer.
    for (unsigned i = 0; i < sc->sc_txwi.mt_count; ++i)
        if (sc->sc_txwi.mt_data[i].mt_busy)
            mwx_txwi_put(sc, &sc->sc_txwi.mt_data[i]);
    for (unsigned i = 0; i < nitems(sc->sc_mcu_wait); ++i) {
        if (sc->sc_mcu_wait[i].mcu_m) m_freem(sc->sc_mcu_wait[i].mcu_m);
        memset(&sc->sc_mcu_wait[i], 0, sizeof(sc->sc_mcu_wait[i]));
    }
    sc->sc_mcu_seq = 0;
    sc->sc_fw_loaded = 0;
    sc->sc_resetting = 0;
    sc->sc_fw_stop_pending = false;
    sc->sc_coredump_cnt = 0;
    sc->sc_intr_active = false;
    sc->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
    sc->sc_chw_valid = 0;
    sc->sc_wcl_ready_pending = 0;
    sc->sc_ba_start = sc->sc_ba_stop = 0;
    sc->sc_txba_start = sc->sc_txba_stop = 0;
}

IOReturn MtkMwx::resumeHardware()
{
    lastResumeFail = 0;
    if (!com || !pci || !com->sc_memh || com->sc_detaching) {
        lastResumeFail = 1;
        return kIOReturnNotReady;
    }
    if (!com->sc_suspended) return kIOReturnSuccess;
    /*
     * Two of the preconditions below are bookkeeping, not hardware state, and
     * either one used to abort the whole resume: the device then stayed
     * suspended, enable() refused from then on and nothing short of a reboot
     * brought Wi-Fi back. Recover them instead of failing:
     *
     *  - quiescing is set by drainForSleep(), which early-returns when the
     *    device is already marked suspended (a previous wake left it so).
     *  - IFF_RUNNING is normally cleared by disable() during sleep; if the
     *    sleep path skipped that stop, do it here before rebuilding the rings.
     */
    if (!com->sc_quiescing) {
        MWX_LOG("[SP5] HAL resume: drain flag missing, quiescing here\n");
        com->sc_quiescing = true;
    }
    if (com->sc_ic.ic_if.if_flags & IFF_RUNNING) {
        MWX_LOG("[SP5] HAL resume: interface still running, stopping it\n");
        mwx_stop(&com->sc_ic.ic_if);
    }
    auto device = pci->pa_tag;
    auto ih = (pci_intr_handle_t)com->sc_ih;
    if (!device || !ih || !ih->intr || !ih->workloop ||
        device->configRead16(kIOPCIConfigVendorID) != 0x14c3) {
        MWX_LOG("[SP5] HAL resume PCI/IRQ unavailable\n");
        lastResumeFail = 2;
        return kIOReturnNoDevice;
    }
    ih->intr->disable();
    device->setMemoryEnable(true);
    device->setBusMasterEnable(false);
    if (!mwx_resume_rings_valid(com, false)) {
        MWX_LOG("[SP5] HAL resume invalid host DMA allocations; leave offline\n");
        lastResumeFail = 3;
        return kIOReturnNotReady;
    }
    // SP3 read ring registers before taking driver ownership. A sleeping
    // device may expose zeros until the ownership transition completes.
    int rv = mwx_mcu_drv_pmctrl(com);
    if (rv) {
        MWX_LOG("[SP5] HAL resume driver ownership failed=%d\n", rv);
        lastResumeFail = 4;
        return kIOReturnTimeout;
    }
    uint32_t fw = mwx_read(com, MT_CONN_ON_MISC);
    if (fw == 0xffffffff) {
        lastResumeFail = 5;
        return kIOReturnNoDevice;
    }
    bool retained = com->sc_fw_loaded && !com->sc_fw_stop_pending &&
        (fw & MT_TOP_MISC2_FW_N9_RDY) == MT_TOP_MISC2_FW_N9_RDY &&
        mwx_resume_rings_valid(com, true);
    if (!retained) {
        MWX_LOG("[SP5] HAL resume cold reload begin fw=%x\n", fw);
        mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
        rv = mwx_dma_disable(com, 1);
        uint32_t glo = mwx_read(com, MT_WFDMA0_GLO_CFG);
        if (rv || glo == 0xffffffff || (glo &
            (MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN |
             MT_WFDMA0_GLO_CFG_TX_DMA_BUSY | MT_WFDMA0_GLO_CFG_RX_DMA_BUSY))) {
            MWX_LOG("[SP5] HAL resume DMA not stopped rv=%d glo=%x\n", rv, glo);
            lastResumeFail = 6;
            return kIOReturnTimeout;
        }
        mwx_resume_discard_stale(com);
        // The existing boot init path resets WFSYS, programs all six rings
        // from the validated host mappings, enables DMA, then downloads firmware.
        // Keep ordinary producers paused; only bounded MCU response polling runs.
        device->setBusMasterEnable(true);
        com->sc_suspended = false;
        rv = mwx_init_hardware(com);
        com->sc_preinit_error = rv;
        if (!rv) {
            fw = mwx_read(com, MT_CONN_ON_MISC);
            if (fw == 0xffffffff ||
                (fw & MT_TOP_MISC2_FW_N9_RDY) != MT_TOP_MISC2_FW_N9_RDY ||
                !mwx_resume_rings_valid(com, true))
                rv = EIO;
        }
        if (rv) {
            mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
            (void)mwx_dma_disable(com, 1);
            device->setBusMasterEnable(false);
            com->sc_suspended = true;
            com->sc_fw_loaded = 0;
            com->sc_preinit_error = rv;
            MWX_LOG("[SP5] HAL resume cold reload failed=%d; DMA off, workers paused\n", rv);
            lastResumeFail = 7;
            return kIOReturnError;
        }
        com->sc_fw_loaded = 1;
        MWX_LOG("[SP5] HAL resume cold reload complete; rings and firmware verified\n");
    } else {
        MWX_LOG("[SP5] HAL resume retained context verified after driver own\n");
        device->setBusMasterEnable(true);
        mwx_set(com, MT_WFDMA0_GLO_CFG,
            MT_WFDMA0_GLO_CFG_TX_DMA_EN | MT_WFDMA0_GLO_CFG_RX_DMA_EN);
    }
    mwx_write(com, MT_PCIE_MAC_INT_ENABLE, 0xff);
    mwx_set(com, MT_MCU2HOST_SW_INT_ENA, MT_MCU_CMD_WAKE_RX_PCIE);
    mwx_write(com, MT_WFDMA0_HOST_INT_ENA, com->sc_intr_mask);
    com->sc_suspended = false;
    com->sc_quiescing = false;
    ih->intr->enable();
    taskq_resume(com->sc_nswq);
    if (taskQueueOwned) taskq_resume(systq);
    MWX_LOG("[SP5] HAL resume ready mode=%s\n", retained ? "retained" : "cold");
    return kIOReturnSuccess;
}

void MtkMwx::abandonResume()
{
    if (!com || com->sc_detaching) return;
    MWX_LOG("[SP5] HAL abandon resume: hand the device back to bring-up\n");
    if (com->sc_memh) {
        mwx_write(com, MT_WFDMA0_HOST_INT_ENA, 0);
        (void)mwx_dma_disable(com, 1);
    }
    mwx_amsdu_flush(com);

    /*
     * enable() refuses while either flag is set, so leaving them behind is
     * what made a failed wake unrecoverable: no amount of Wi-Fi power
     * cycling could bring the interface back. Clearing them returns the
     * device to the state a fresh boot starts from, where mwx_init() sees
     * sc_fw_loaded == 0 and runs the full preinit (WFSYS reset, ring
     * programming, firmware download) instead of trusting a half-dead chip.
     */
    com->sc_suspended = false;
    com->sc_quiescing = false;
    com->sc_fw_loaded = 0;
    com->sc_preinit_error = 0;
    com->sc_resetting = 0;
    com->sc_fw_stop_pending = false;
    com->sc_intr_active = false;
    com->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
    auto device = pci ? pci->pa_tag : nullptr;
    if (device) {
        device->setMemoryEnable(true);
        device->setBusMasterEnable(true);
    }
    auto ih = (pci_intr_handle_t)com->sc_ih;
    if (ih && ih->intr) ih->intr->enable();
    if (com->sc_nswq) taskq_resume(com->sc_nswq);
    if (taskQueueOwned) taskq_resume(systq);
}

void MtkMwx::pollInterrupts()
{
    if (!com || com->sc_suspended || com->sc_detaching || !com->sc_fw_loaded)
        return;
    mwx_intr(com);
}

IOReturn
MtkMwx::enable(IONetworkInterface *interface)
{
    if (com && (com->sc_suspended || com->sc_quiescing)) return kIOReturnNotReady;
	MWX_LOG("HAL enable begin interface=%p com=%p\n",
	    (void *)interface, (void *)com);
	if (com == NULL) {
		MWX_LOG("HAL enable failed: not attached\n");
		return kIOReturnNotAttached;
	}
	struct ifnet *ifp = &com->sc_ic.ic_if;
	if (ifp->if_flags & IFF_UP) {
		MWX_DEV_LOG(com, "HAL enable skipped: already up flags=0x%x\n",
		    ifp->if_flags);
		return kIOReturnSuccess;
	}
	ifp->if_flags |= IFF_UP;
	int rv = mwx_init(ifp);
	if (rv != 0)
		ifp->if_flags &= ~IFF_UP;
	MWX_DEV_LOG(com, "HAL enable done mwx_init=%d flags=0x%x\n",
	    rv, ifp->if_flags);
	return rv == 0 ? kIOReturnSuccess : kIOReturnError;
}

IOReturn
MtkMwx::disable(IONetworkInterface *interface)
{
	MWX_LOG("HAL disable begin interface=%p com=%p\n",
	    (void *)interface, (void *)com);
	if (com == NULL)
		return kIOReturnSuccess;
	struct ifnet *ifp = &com->sc_ic.ic_if;
	if (!(ifp->if_flags & IFF_UP)) {
		MWX_DEV_LOG(com, "HAL disable skipped: already down flags=0x%x\n",
		    ifp->if_flags);
		return kIOReturnSuccess;
	}
	ifp->if_flags &= ~IFF_UP;
	if (ifp->if_flags & IFF_RUNNING)
		mwx_stop(ifp);
	MWX_DEV_LOG(com, "HAL disable complete flags=0x%x\n", ifp->if_flags);
	return kIOReturnSuccess;
}

struct ieee80211com *
MtkMwx::get80211Controller()
{
	if (com == NULL)
		com = (struct mwx_softc *)malloc(sizeof(*com), M_DEVBUF, M_WAITOK | M_ZERO);
	return com == NULL ? NULL : &com->sc_ic;
}

MtkDriverInfo *
MtkMwx::getDriverInfo()
{
	return this;
}

MtkDriverController *
MtkMwx::getDriverController()
{
	return this;
}

IOEthernetController *
MtkMwx::mwxController()
{
	return getController();
}

int
MtkMwx::mwxSleepNsec(void *ident, int priority, const char *wmesg,
    uint64_t timo)
{
	return MtkHalService::tsleep_nsec(ident, priority, wmesg, timo);
}

void
MtkMwx::mwxWakeup(void *ident)
{
	wakeupOn(ident);
}

const char *
MtkMwx::getFirmwareVersion()
{
	if (com == NULL)
		return "MT792x";
	return com->sc_hwtype == MWX_HW_MT7922 ? "MT7922" : "MT7921";
}

int16_t
MtkMwx::getBSSNoise()
{
	return 0;
}

bool
MtkMwx::is5GBandSupport()
{
	return com != NULL && com->sc_capa.has_5ghz;
}

int
MtkMwx::getTxNSS()
{
	return (com != NULL && com->sc_capa.num_streams > 0) ? com->sc_capa.num_streams : 1;
}

const char *
MtkMwx::getFirmwareName()
{
	if (com == NULL || com->sc_hwtype == MWX_HW_MT7922)
		return MT7922_FIRMWARE_WM;
	return MT7921_FIRMWARE_WM;
}

UInt32
MtkMwx::supportedFeatures()
{
	return kIONetworkFeatureMultiPages;
}

const char *
MtkMwx::getFirmwareCountryCode()
{
	static char alpha2[3] = "00";
	if (com != NULL) {
		alpha2[0] = com->sc_alpha2[0];
		alpha2[1] = com->sc_alpha2[1];
		alpha2[2] = '\0';
	}
	return alpha2;
}

uint32_t
MtkMwx::getTxQueueSize()
{
	return 256;
}

void
MtkMwx::clearScanningFlags()
{
	if (com)
		com->sc_flags &= ~(MWX_FLAG_SCANNING | MWX_FLAG_BGSCAN);
}

IOReturn
MtkMwx::setMulticastList(IOEthernetAddress *addr, int count)
{
	return kIOReturnSuccess;
}

void
MtkMwx::releaseAll()
{
	MWX_LOG("HAL releaseAll com=%p pci=%p\n", (void *)com, (void *)pci);
	if (com) {
		mwx_free_mem(com);
		com = NULL;
	}
	if (pci) {
		mwx_free_mem(pci);
		pci = NULL;
	}
	MtkMwx *owner = this;
	__atomic_compare_exchange_n(&gMwxHal, &owner, (MtkMwx *)nullptr, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void
MtkMwx::free()
	{
		MWX_LOG("HAL free\n");
		releaseAll();
		MtkHalService::free();
	}

static int mwx_send_assoc_status(struct mwx_softc *sc, uint32_t cmd, void *data, size_t len)
{
    int seq, rv;
    uint32_t status = 0;
    rv = mwx_mcu_send_msg(sc, cmd, data, len, &seq);
    if (rv) return rv;
    rv = mwx_mcu_wait_resp_int(sc, cmd, seq, &status);
    MWX_DEV_LOG(sc, "assoc_status cmd=%x transport=%d firmware=%u\n", cmd, rv, status);
    return rv ? rv : (status ? EIO : 0);
}

/* Publish the associated peer without resetting WTBL or key state. */
int mt7921_mcu_set_associated_peer(struct mwx_softc *sc)
{
    struct ieee80211_node *ni = sc->sc_ic.ic_bss;
    if (!ni || IEEE80211_AID(ni->ni_associd) == 0) return EINVAL;
    struct mbuf *m = mwx_alloc_sta_req_tlv(sizeof(struct sta_req_hdr));
    if (!m) return ENOBUFS;
    uint16_t tlvnum = 0;
    mt7921_mcu_add_basic_tlv(m, &tlvnum, sc, ni, 1, 0);
    struct sta_rec_state *state = (struct sta_rec_state *)mwx_append_tlv(m, &tlvnum, STA_REC_STATE, sizeof(*state));
    state->state = 2; /* MT76_STA_INFO_STATE_ASSOC: NONE=0, AUTH=1, ASSOC=2. */
    /*
     * This record arrives after the full one from mt7921_mac_sta_update().
     * A zero vht_opmode here told the firmware the peer takes 20 MHz and one
     * spatial stream, so rate control never left BW20/NSS1 (seen in TXS).
     */
    if (ni->ni_flags & IEEE80211_NODE_VHT) {
        int nss = mwx_vht_nss(le16toh(ni->ni_vht_mcsinfo.rx_mcs_map));

        state->vht_opmode = mwx_sta_bw(ni);
        if (nss > 0)
            state->vht_opmode |= (nss - 1) << 4;
    }
    m = mwx_fill_sta_req_hdr(m, &sc->sc_vif, sc->sc_vif.omac_idx, ((struct mwx_node *)ni)->wcid, tlvnum);
    if (!m) return ENOBUFS;
    int seq, rv = mwx_mcu_send_mbuf(sc, MCU_UNI_CMD_STA_REC_UPDATE, m, &seq);
    uint32_t status = 0;
    if (!rv) rv = mwx_mcu_wait_resp_int(sc, MCU_UNI_CMD_STA_REC_UPDATE, seq, &status);
    MWX_DEV_LOG(sc, "assoc_peer aid=%u state=2 transport=%d firmware=%u\n", IEEE80211_AID(ni->ni_associd), rv, status);
    return rv ? rv : (status ? EIO : 0);
}

int
mt7921_mcu_set_associated_bss(struct mwx_softc *sc, int associated)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni = ic->ic_bss;
	struct mwx_vif *mvif = &sc->sc_vif;
	struct {
		uint8_t bss_idx;
		uint8_t pad[3];
		struct mt76_connac_bss_basic_tlv basic;
	} __packed bss = {};
	struct {
		uint8_t bss_idx;
		uint8_t pad[3];
		struct {
			uint16_t tag, len;
			uint8_t control_channel, center_chan, center_chan2, bw;
			uint8_t tx_streams, rx_streams, short_st, ht_op_info;
			uint8_t sco, band, pad[2];
		} __packed rlm;
	} __packed channel = {};
	int rv, is_2g;

	if (ic->ic_opmode != IEEE80211_M_STA)
		return 0;
	if (ni == NULL || ni->ni_chan == NULL ||
	    ni->ni_chan == IEEE80211_CHAN_ANYC)
		return EINVAL;
	is_2g = IEEE80211_IS_CHAN_2GHZ(ni->ni_chan);
	bss.bss_idx = mvif->idx;
	bss.basic.tag = htole16(UNI_BSS_INFO_BASIC);
	bss.basic.len = htole16(sizeof(bss.basic));
	bss.basic.active = 1;
	bss.basic.omac_idx = mvif->omac_idx;
	bss.basic.hw_bss_idx = mvif->omac_idx > EXT_BSSID_START ?
	    HW_BSSID_0 : mvif->omac_idx;
	bss.basic.band_idx = mvif->band_idx;
	bss.basic.conn_type = htole32(STA_TYPE_STA | NETWORK_INFRA);
	bss.basic.conn_state = associated ? 0 : 1;
	bss.basic.wmm_idx = mvif->wmm_idx;
	memcpy(bss.basic.bssid, ni->ni_bssid, ETHER_ADDR_LEN);
	bss.basic.bmc_tx_wlan_idx = htole16(mvif->vif_mn.wcid);
	bss.basic.sta_idx = htole16(mvif->vif_mn.wcid);
	bss.basic.bcn_interval = htole16(ni->ni_intval);
	bss.basic.dtim_period = ni->ni_dtimperiod;
	/* BSS phymode uses A/B/G bits; nonht_basic_phy uses PHY_TYPE bits. */
	bss.basic.phymode = is_2g ? (PHY_MODE_B | PHY_MODE_G) : PHY_MODE_A;
	if (ni->ni_flags & IEEE80211_NODE_HT)
		bss.basic.phymode |= is_2g ? PHY_MODE_GN : PHY_MODE_AN;
	if (!is_2g && (ni->ni_flags & IEEE80211_NODE_VHT))
		bss.basic.phymode |= PHY_MODE_AC;
	/*
	 * The BSS context has to say HE as well, otherwise the firmware keeps
	 * running the peer in VHT mode no matter what the IEs said. bit6 is
	 * 2.4 GHz AX, bit7 is 5 GHz AX (mt76_connac_mcu.h: PHY_MODE_AX_24G /
	 * PHY_MODE_AX_5G).
	 */
	if (ni->ni_flags & IEEE80211_NODE_HE)
		bss.basic.phymode |= is_2g ? PHY_MODE_AX_24G : PHY_MODE_AX_5G;
	bss.basic.nonht_basic_phy = htole16(is_2g ?
	    PHY_TYPE_BIT_HR_DSSS | PHY_TYPE_BIT_ERP : PHY_TYPE_BIT_OFDM);
	rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE, &bss, sizeof(bss));
	MWX_DEV_LOG(sc, "associated BSS enable=%d channel=%u beacon=%u dtim=%u rv=%d\n",
	    associated, ieee80211_mhz2ieee(ni->ni_chan->ic_freq, 0), ni->ni_intval, ni->ni_dtimperiod, rv);
	if (rv != 0 || !associated)
		return rv;

	channel.bss_idx = mvif->idx;
	channel.rlm.tag = htole16(UNI_BSS_INFO_RLM);
	channel.rlm.len = htole16(sizeof(channel.rlm));
	mwx_bss_chandef(sc, ni->ni_chan, &channel.rlm.bw,
	    &channel.rlm.control_channel, &channel.rlm.center_chan);
	/* Secondary channel offset, as mt76_connac_mcu_uni_set_chctx(). */
	if (channel.rlm.control_channel < channel.rlm.center_chan)
		channel.rlm.sco = 1;	/* SCA */
	else if (channel.rlm.control_channel > channel.rlm.center_chan)
		channel.rlm.sco = 3;	/* SCB */
	channel.rlm.tx_streams = sc->sc_capa.num_streams;
	channel.rlm.rx_streams = sc->sc_capa.antenna_mask;
	channel.rlm.short_st = 1;
	channel.rlm.band = is_2g ? 0 : 1;
	rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE,
	    &channel, sizeof(channel));
	MWX_DEV_LOG(sc, "associated BSS RLM channel=%u center=%u bw=%u "
	    "sco=%u band=%u rv=%d\n", channel.rlm.control_channel,
	    channel.rlm.center_chan, channel.rlm.bw, channel.rlm.sco,
	    channel.rlm.band, rv);
	if (rv != 0)
		return rv;

	/*
	 * UNI_BSS_INFO_HE_BASIC：把 BSS 上下文也切到 HE。
	 *
	 * 只发 sta_rec_he 是不够的（0.4.15 就是这么干的，结果是关联成功但
	 * 一个数据帧都收不到）：BSS 那一层仍然按 VHT 建，收 HE PPDU 时对不上。
	 *
	 * max_nss_mcs 按带宽分三档，直接抄我们自己声明的 tx 表（0xfffa =
	 * 两条流 MCS0-11，160/80+80 填 0xffff 即不支持）。pe_duration 和
	 * rts_thres 用上游 mt76 的默认值 4 / 1023——我们不做基于触发的
	 * PE 检测，也不靠 frame-time RTS。
	 */
	if ((ni->ni_flags & IEEE80211_NODE_HE) && mwx_he_wanted()) {
		struct {
			uint8_t bss_idx;
			uint8_t pad[3];
			struct bss_info_uni_he he;
		} __packed hereq = {};

		hereq.bss_idx = mvif->idx;
		hereq.he.tag = htole16(UNI_BSS_INFO_HE_BASIC);
		hereq.he.len = htole16(sizeof(hereq.he));
		hereq.he.he_rts_thres =
		    htole16(DEFAULT_HE_DURATION_RTS_THRES);
		hereq.he.he_pe_duration = DEFAULT_HE_PE_DURATION;
		hereq.he.su_disable = 0;
		/* 已按小端存好（mwx_he_fill_caps 用 htole16 写的），直接抄。 */
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW_80] =
		    ic->ic_he_mcs_nss_supp.tx_mcs_80;
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW_160] =
		    ic->ic_he_mcs_nss_supp.tx_mcs_160;
		hereq.he.max_nss_mcs[CMD_HE_MCS_BW_80P80] =
		    ic->ic_he_mcs_nss_supp.tx_mcs_80p80;
		rv = mwx_send_assoc_status(sc, MCU_UNI_CMD_BSS_INFO_UPDATE,
		    &hereq, sizeof(hereq));
		MWX_DEV_LOG(sc, "associated BSS HE rv=%d mcs80=0x%04x "
		    "mcs160=0x%04x mcs8080=0x%04x\n", rv,
		    ic->ic_he_mcs_nss_supp.tx_mcs_80,
		    ic->ic_he_mcs_nss_supp.tx_mcs_160,
		    ic->ic_he_mcs_nss_supp.tx_mcs_80p80);
		if (rv == 0) {
			sc->sc_he_bss_sent++;
		} else {
			/*
			 * MCU 拒绝了这条 TLV。此时绝不能"忽略错误继续关联"：
			 * BSS 停在 VHT、STA 按 HE 建，就是 0.4.15 那个「连上
			 * 但零数据帧」的状态，比连不上更难查。
			 *
			 * 所以让这次关联直接失败（调用方会 mwx_reset 一次），
			 * 同时把 HE 停用到本次开机结束——下一次关联的关联请求
			 * 里不再带 HE，自动退回 11ac，网络自己就回来了。
			 * 这和上面 SCAN 阶段的两次失败保护用的是同一个标志。
			 */
			smtw_he_parked = 1;
			MWX_DEV_LOG(sc, "associated BSS HE rejected rv=%d, parked; "
			    "next attempt advertises 11ac only\n", rv);
			return rv;
		}
	} else if (ni->ni_flags & IEEE80211_NODE_HE) {
		MWX_DEV_LOG(sc, "associated BSS HE skipped: tunable off\n");
	}
	return rv;
}
