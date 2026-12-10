/*
 * wifi_kapi.h
 * RTW89 for macOS
 *
 * Kernel interfaces the Qualcomm Wi-Fi drivers (ath10k / ath11k / ath12k) and the MHI and QMI code under them use, that the rest of the
 * compat layer does not need: kernel sockets for the QMI link to the firmware, the irq variants of the reader/writer locks, interrupt
 * control, MSI descriptors, resources and MMIO mapping, device-tree address lookups, a few skb and per-CPU helpers. Types are minimal (the
 * members the drivers touch); constants carry the Linux numeric values; every function is declared and not defined, so a link against the
 * runtime lists exactly what still has to be provided. A function that is only a macro wrapper over an existing primitive is defined here.
 *
 * Written for this port from the public API (names, argument order, return values); no Linux source text is copied.
 *
 * Copyright (c) 2026 NullMoth Systems. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef LKPI_WIFI_KAPI_H
#define LKPI_WIFI_KAPI_H
#include <lkpi/lkpi.h>

#ifndef ulong
typedef unsigned long ulong;
#endif

/* ---- kernel sockets (the QMI transport is an AF_QIPCRTR datagram socket) ---- */
#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#define PF_QIPCRTR AF_QIPCRTR
#endif
#ifndef SOCK_DGRAM
#define SOCK_DGRAM 2
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x40
#endif
struct net { int nmx_unused; };
extern struct net init_net;
struct sockaddr;
struct sock {
	void *sk_user_data;
	void (*sk_data_ready)(struct sock *sk);
	void (*sk_error_report)(struct sock *sk);
};
struct socket { struct sock *sk; };
struct kvec { void *iov_base; size_t iov_len; };
struct msghdr {
	void *msg_name;
	int msg_namelen;
	void *msg_control;
	size_t msg_controllen;
	unsigned int msg_flags;
};
int sock_create_kern(struct net *net, int family, int type, int proto, struct socket **res);
void sock_release(struct socket *sock);
int kernel_sendmsg(struct socket *sock, struct msghdr *msg, struct kvec *vec, size_t num, size_t len);
int kernel_recvmsg(struct socket *sock, struct msghdr *msg, struct kvec *vec, size_t num, size_t len, int flags);
int kernel_getsockname(struct socket *sock, struct sockaddr *addr);
int kernel_connect(struct socket *sock, struct sockaddr *addr, int addrlen, int flags);
#define trace_sk_data_ready(...) ((void)0)

/* ---- reader/writer locks: the irq variants map onto the plain forms (no interrupts to mask in a daemon) ---- */
#define write_lock_irq(l) write_lock(l)
#define write_unlock_irq(l) write_unlock(l)
#define read_lock_irq(l) read_lock(l)
#define read_unlock_irq(l) read_unlock(l)
#define read_lock_irqsave(l, flags) do { (flags) = 0; read_lock(l); } while (0)
#define read_unlock_irqrestore(l, flags) do { (void)(flags); read_unlock(l); } while (0)

/* ---- interrupts, MSI ---- */
#define IRQF_NO_SUSPEND 0x00004000u
#define IRQ_DISABLE_UNLAZY (1u << 19)
struct cpumask { unsigned long bits[1]; };
const struct cpumask *cpumask_of(int cpu);
void enable_irq(unsigned int irq);
void disable_irq(unsigned int irq);
void disable_irq_nosync(unsigned int irq);
void irq_set_status_flags(unsigned int irq, unsigned long set);
int irq_set_affinity_and_hint(unsigned int irq, const struct cpumask *m);
struct msi_msg { u32 address_lo; u32 address_hi; u32 data; };
struct msi_desc { struct msi_msg msg; struct { struct { unsigned int is_64:1; } msi_attrib; } pci; };
struct msi_desc *irq_get_msi_desc(unsigned int irq);
u32 get_random_u32_inclusive(u32 floor, u32 ceil);

/* ---- resources, MMIO, device tree addresses ---- */
struct resource { u64 start; u64 end; unsigned long flags; const char *name; };
static inline u64 resource_size(const struct resource *r) { return r->end - r->start + 1; }
void *ioremap(u64 phys, size_t size);
void *devm_ioremap(struct device *dev, u64 phys, size_t size);
void iounmap(void *addr);
struct device_node;
int of_address_to_resource(struct device_node *np, int index, struct resource *r);
int of_reserved_mem_region_to_resource(const struct device_node *np, unsigned int index, struct resource *r);
int of_machine_is_compatible(const char *compat);
bool of_property_present(const struct device_node *np, const char *propname);
struct device_node *of_node_get(struct device_node *node);
struct device_node *of_graph_get_endpoint_by_regs(const struct device_node *parent, int port_reg, int reg);
struct device_node *of_graph_get_remote_endpoint(const struct device_node *node);
struct device_node *of_graph_get_port_parent(struct device_node *node);
int of_reserved_mem_region_to_resource_byname(const struct device_node *np, const char *name, struct resource *r);
struct device_node *of_find_node_by_type(struct device_node *from, const char *type);
static inline void __free_device_node(struct device_node **p) { (void)p; }
struct pci_dev;
int pci_assign_resource(struct pci_dev *dev, int resno);
bool pci_is_enabled(struct pci_dev *pdev);

/* ---- DMA, barriers, per-CPU, skb, memory info ---- */
#define dma_mb() __sync_synchronize()
void *dma_alloc_noncoherent(struct device *dev, size_t size, dma_addr_t *dma_handle, enum dma_data_direction dir, gfp_t gfp);
void dma_free_noncoherent(struct device *dev, size_t size, void *vaddr, dma_addr_t dma_handle, enum dma_data_direction dir);
#define this_cpu_ptr(p) (p)
#define rcu_dereference_rtnl(p) (p)
#define tracepoint_string(s) (s)
#ifndef SZ_512M
#define SZ_512M 0x20000000
#endif
struct sysinfo { unsigned long totalram; unsigned long freeram; unsigned int mem_unit; };
void si_meminfo(struct sysinfo *val);
struct sk_buff;
void *skb_pull_data(struct sk_buff *skb, size_t len);
int skb_cow_data(struct sk_buff *skb, int tailbits, struct sk_buff **trailer);
u32 skb_get_hash(struct sk_buff *skb);
void *pskb_put(struct sk_buff *skb, struct sk_buff *tail, int len);

/* ---- device model: just enough for ONE MHI controller (see docs/mhi-bus-plan.md); declared, not defined ---- */
#include <lkpi/hwmon.h>   /* struct attribute, attribute_group, device_attribute, ATTRIBUTE_GROUPS */
#ifndef __percpu
#define __percpu
#endif
typedef unsigned long kernel_ulong_t;
struct module;
struct kobj_uevent_env { char *envp[32]; int envp_idx; char buf[2048]; int buflen; };
enum kobject_action { KOBJ_ADD, KOBJ_REMOVE, KOBJ_CHANGE, KOBJ_MOVE, KOBJ_ONLINE, KOBJ_OFFLINE, KOBJ_BIND, KOBJ_UNBIND };
struct device_type {
	const char *name;
	const struct attribute_group **groups;
	int (*uevent)(const struct device *dev, struct kobj_uevent_env *env);
	void (*release)(struct device *dev);
};
struct bus_type {
	const char *name;
	const char *dev_name;
	const struct attribute_group **dev_groups;
	int (*match)(struct device *dev, const struct device_driver *drv);
	int (*uevent)(const struct device *dev, struct kobj_uevent_env *env);
	int (*probe)(struct device *dev);
	void (*remove)(struct device *dev);
	void (*shutdown)(struct device *dev);
};
#define DEVICE_ATTR(_name, _mode, _show, _store) \
	struct device_attribute dev_attr_##_name = { .attr = { .name = #_name, .mode = (_mode) }, .show = (_show), .store = (_store) }
#define DEVICE_ATTR_RO(_name) \
	struct device_attribute dev_attr_##_name = { .attr = { .name = #_name, .mode = 0444 }, .show = _name##_show }
#define DEVICE_ATTR_WO(_name) \
	struct device_attribute dev_attr_##_name = { .attr = { .name = #_name, .mode = 0200 }, .store = _name##_store }
#define DEVICE_ATTR_RW(_name) \
	struct device_attribute dev_attr_##_name = { .attr = { .name = #_name, .mode = 0644 }, .show = _name##_show, .store = _name##_store }
int bus_register(const struct bus_type *bus);
void bus_unregister(const struct bus_type *bus);
int driver_register(struct device_driver *drv);
void driver_unregister(struct device_driver *drv);
void device_initialize(struct device *dev);
int device_add(struct device *dev);
void device_del(struct device *dev);
int dev_set_name(struct device *dev, const char *fmt, ...);
int device_init_wakeup(struct device *dev, bool enable);
int device_for_each_child(struct device *dev, void *data, int (*fn)(struct device *child, void *data));
int sysfs_create_file(struct kobject *kobj, const struct attribute *attr);
void sysfs_remove_file(struct kobject *kobj, const struct attribute *attr);
int sysfs_emit_at(char *buf, int at, const char *fmt, ...);
int kobject_uevent_env(struct kobject *kobj, enum kobject_action action, char *envp[]);
int add_uevent_var(struct kobj_uevent_env *env, const char *fmt, ...);
struct ida { unsigned int next; };
#define DEFINE_IDA(_name) struct ida _name = { 0 }
int ida_alloc(struct ida *ida, gfp_t gfp);
void ida_free(struct ida *ida, unsigned int id);
#define SET_SYSTEM_SLEEP_PM_OPS(suspend_fn, resume_fn) \
	.suspend = (suspend_fn), .resume = (resume_fn), .freeze = (suspend_fn), .thaw = (resume_fn), .poweroff = (suspend_fn), .restore = (resume_fn),
#define SET_LATE_SYSTEM_SLEEP_PM_OPS(suspend_fn, resume_fn)   /* the late/early callback slots are not carried by dev_pm_ops here */
/* init levels: a static pointer to the function, so the daemon can call the table in order */
#define postcore_initcall(fn) static int (*const lkpi_postcore_##fn)(void) __attribute__((used)) = (fn)
#define MHI_NAME_SIZE 32
#define MHI_DEVICE_MODALIAS_FMT "mhi:%s"
struct mhi_device_id { const char chan[MHI_NAME_SIZE]; kernel_ulong_t driver_data; };
struct platform_device;
struct platform_driver {
	int (*probe)(struct platform_device *pdev);
	void (*remove)(struct platform_device *pdev);
	void (*shutdown)(struct platform_device *pdev);
	struct device_driver driver;
};
int platform_driver_register(struct platform_driver *drv);
void platform_driver_unregister(struct platform_driver *drv);

/* ---- per-CPU, interrupts, PCI domain, napi, lists, work ---- */
void *__alloc_percpu(size_t size, size_t align);
void free_percpu(void *ptr);
bool irq_can_set_affinity(unsigned int irq);
struct pci_bus;
int pci_domain_nr(struct pci_bus *bus);
struct net_device;
void netif_threaded_enable(struct net_device *dev);
struct list_head;
void list_cut_before(struct list_head *list, struct list_head *head, struct list_head *entry);
#define from_work(var, callback_work, work_name) container_of(callback_work, typeof(*(var)), work_name)

/* ---- mac80211 / cfg80211 helpers newer than the compat layer ---- */
struct ieee80211_hw;
struct ieee80211_hdr;
struct wiphy;
struct cfg80211_chan_def;
struct element;
struct ieee80211_he_cap_elem;
struct ieee80211_eht_cap_elem_fixed;
int ieee80211_queue_stopped(struct ieee80211_hw *hw, int queue);
void michael_mic(const u8 *key, struct ieee80211_hdr *hdr, u8 *data, size_t data_len, u8 *mic);
const struct element *cfg80211_find_ext_elem(u8 ext_eid, const u8 *ies, int len);
void cfg80211_incumbent_signal_notify(struct wiphy *wiphy, const struct cfg80211_chan_def *chandef, u32 signal_interference_bitmap, gfp_t gfp);
u8 ieee80211_eht_mcs_nss_size(const struct ieee80211_he_cap_elem *he_cap, const struct ieee80211_eht_cap_elem_fixed *eht_cap, bool from_ap);
u32 ieee80211_emlsr_pad_delay_in_us(u16 eml_cap);
u32 ieee80211_emlsr_trans_delay_in_us(u16 eml_cap);
u32 ieee80211_eml_trans_timeout_in_us(u16 eml_cap);
#endif
