// Modified 2026-10-25: SP5 native-interface failure-stage logging.
//
//  AirportItlwmSkywalkInterface.cpp
//  AirportItlwm-Sonoma
//
//  Created by qcwap on 2023/6/27.
//  Copyright © 2023 钟先耀. All rights reserved.
//
#include "AirportItlwmV2.hpp"
#include "AirportItlwmSkywalkInterface.hpp"
#include <sys/CTimeout.hpp>
#include <libkern/c++/OSMetaClass.h>
#include <crypto/sha1.h>
#include <net80211/ieee80211_node.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_priv.h>
#include <pexpert/pexpert.h>   /* 0.4.99：-mtknogate 逃生开关 */
extern "C" void mtk_nv_mark(unsigned code);   /* 0.6.56：代码点面包屑 */
#include <libkern/c++/OSSymbol.h>   /* 0.5.09：属性查询拦截 */
#include <libkern/c++/OSString.h>

#ifdef AIRPORT_WCL
extern IOCommandGate *_fCommandGate;
#endif

/*
 * 0.6.44：按名字修虚表的对照表。由 analysis/build_vtslots.py 从
 * RTW89Wifi.kext 的 vtable 反推（它用真实 macOS 27 私有头编译，
 * 槽位即权威值）。详见 analysis/RTW89-COMPARISON.md。
 */
#include "vtslots_gen.h"

/* 0.6.46：槽位记账（定义在 WCL/WCL.cpp），用于卡死后定位"最后进入的槽"。 */
void mtk_slot_note(unsigned slot);

/* 0.5.14：接口入口账本（定义在 AirportItlwmV2.cpp 的 extern "C" 块里，
 * 随 SimpleMtkWlanRule 发布）。链接性必须和定义一致，否则 kxld 解析不到，
 * 整个 kext 装不进去（0.5.14 第一版就是这样开不了机的）。 */
extern "C" {
extern void mtk_p_rule_hit(int rule);
extern void mtk_p_rule_result(int rule, unsigned long value);
}

/*
 * 0.5.54：把硬件 MAC 灌进 IO80211 的 MacAddressAgent。
 *
 * 27 的关联流程里 airportd 送来的是「不使用私有 MAC」（关联参数里 MAC 全 0），
 * 苹果那层把它当成「沿用当前 MAC」，于是从 IO80211MacAddressAgent 里取自己存的
 * 那份地址。这台机器上那份存储一直是 0，于是每次点网络都是：
 *
 *   [ik] setMacAddress@254: role<Infrastructure> client=<2>
 *        Invalid MAC Address =<00:00:00:00:00:00>
 *   [wcl] cmdIouc@145: Fail to Set cmd=<APPLE80211_IOC_SET_MAC_ADDRESS,368> res=0xe00002c2
 *   [wcl] handleJoinRequest@1259: unable to set mac addre rVal[-536870206]
 *
 * 关联 0.4 秒就失败，而且我们连 setSET_MAC_ADDRESS 都收不到（苹果在校验里就
 * 直接返回 kIOReturnBadArgument）。
 *
 * 修法：接口 init 完成、以及 27 每次上电时，用硬件地址显式调一次基类的
 * setHardwareAddress —— 它内部就是 MacAddressAgent 的提交路径（把地址写进
 * agent 的 ivars+0x20）。这之后 agent 有值，关联参数全 0 也能正常沿用。
 * 计数发布在 SimpleMtkWlanMac 的 agent=/arc= 上。
 */
extern "C" {
unsigned long mtk_agent_seed;
unsigned long mtk_agent_rc;
unsigned long mtk_agent_heal;
}
extern uint8_t mtk_mac_hw[6];
static AirportItlwmSkywalkInterface *gMtkMacIface;
static bool mtk_addr_is_zero(const uint8_t *a);

/* 0.4.94：信道入口计数（定义在 MtkLog.cpp），作为属性发布，抗日志刷屏 */
extern "C" {
extern unsigned long mtk_ch_sup_calls;
extern unsigned long mtk_ch_sup_null;
extern unsigned long mtk_ch_sup_num_last;
/* 0.5.27：扫描链路计数（27 的 SCAN 到底走哪条路） */
extern unsigned long mtk_p_scan_set_calls;
extern unsigned long mtk_p_scan_set_type;
extern unsigned long mtk_p_scan_get_calls;
extern unsigned long mtk_p_scan_get_rc;
extern unsigned long mtk_p_scan_get_sent;
/* 0.4.98：接口侧探针，由 MtkLog 的定时器发布到 PCI 设备 */
extern unsigned long mtk_p_stage;
extern uintptr_t mtk_p_glue;
extern uintptr_t mtk_p_gd8;
extern uintptr_t mtk_p_gd8vt;
extern uintptr_t mtk_p_glue4[4];
extern uintptr_t mtk_p_ifself;
extern unsigned long mtk_p_vtend;
extern unsigned long mtk_p_vtend_val;
extern unsigned long mtk_p_vtraw[8];
/* 0.4.99：闸门探针 */
extern unsigned long mtk_p_gate;
extern unsigned long mtk_p_gate254;
extern unsigned long mtk_p_gate_last;
extern unsigned long mtk_p_gate_orig;
extern unsigned long mtk_p_gate_bits;    /* 0.5.23：cmd<64 命中位图 */
extern unsigned long mtk_gate_hits[256]; /* 0.5.33：命令号直方图 */
extern unsigned long mtk_gate_433;       /* 0.6.3：cmd 0x1b1 专用 */
extern unsigned long mtk_gate_433_self[2];
extern unsigned long mtk_gate_433_vt[2];
extern unsigned long mtk_gate_433_ra[2];
extern int           mtk_gate_433_n;
extern unsigned long mtk_gate_433_mc;    /* 0.6.4：链上 IO80211InfraProtocol 元类 */
extern unsigned long mtk_gate_433_gm;    /* 0.6.4：Apple 的 &gMetaClass */
extern unsigned long mtk_p_wcl_detach;   /* 0.5.23：摘掉 WCL 派发对象次数 */
extern uintptr_t     mtk_p_gd8_after;    /* 0.5.20/0.5.23：*(glue+0xd8) 留档 */
/* 0.5.24：虚表对位 + 元类链 + 活体 WCL 采样 */
extern uintptr_t     mtk_p_vt415;
extern uintptr_t     mtk_p_vt484;
extern uintptr_t     mtk_p_vt503;
extern char          mtk_p_mchain[192];
extern unsigned long mtk_p_wcl_live;     /* 复查时 gd8 非空的次数 */
extern unsigned long mtk_p_wcl_bad;      /* 复查时 glue 不像指针的次数 */
extern uintptr_t     mtk_p_vt484fix;     /* 0.5.24：补到槽 484 的函数 */
/* 0.5.29：虚表全槽位追踪 */
extern unsigned long mtk_p_vttrace;
extern "C" {
extern uintptr_t  g_mtk_real[800];
extern void      *mtk_tr_table[800];
/* 0.5.61：27 槽 460..620 的落点，值 = 目标地址 - mtk_vt_stub（同段内偏移） */
extern unsigned long g_mtk_vtmap[161];
}
/* 0.5.06：thunk 里 getProperty 的 key 探针 */
extern unsigned long mtk_p_keyaddr;
extern unsigned long mtk_p_keyderef;
extern char mtk_p_key[96];
extern char mtk_p_key_alt1[96];
extern char mtk_p_key_alt2[96];
extern char mtk_p_keystr[128];
extern char mtk_p_keydstr[128];
extern char mtk_p_keysig[64];
extern unsigned long mtk_p_keyset;
/*
 * 弱引用：内核若没有导出这个符号，值保持 0，kext 照常加载（不会因为
 * 一个未定义符号整包加载失败）。拿不到就整段跳过，绝不解引用。
 */
static uint64_t vm_kernel_slide = 0;   /* 诊断构建：不引用内核私有符号 */

extern unsigned long mtk_p_s503;
extern uintptr_t     mtk_p_s503buf;
extern unsigned long mtk_p_s503_head[8];
extern unsigned long mtk_p_prop_mask;
extern unsigned long mtk_p_vtswap;
extern uintptr_t     mtk_p_vt_hdr0;   /* 0.5.25：vptr[-2] offset_to_top */
extern uintptr_t     mtk_p_vt_ti;     /* 0.5.25：vptr[-1] type_info */
extern unsigned long mtk_p_vtlen;
}

#define super IO80211InfraProtocol
OSDefineMetaClassAndStructors(AirportItlwmSkywalkInterface, IO80211InfraProtocol);

/* 0.6.32：BSSID/SSID 查询账本与"把 joinBSSID 写进节点"的开关（定义在 WCL.cpp） */
extern "C" int mtk_ni_bssid_fix;
extern unsigned long mtk_bssid_ok;
extern unsigned long mtk_bssid_miss;
extern unsigned long mtk_ssid_get;
extern unsigned long mtk_ssid_get_ok;

/*
 * 0.5.09：属性查询拦截（见头文件说明）。
 *
 * 只做记账，不加锁、不分配内存、不在 getProperty 里面 setProperty
 * （getProperty 可能在注册表锁里被调用，那里再 setProperty 有死锁风险）。
 * 记账结果由 MtkLog 的定时器搬到 SimpleMtkWlanPropMiss，跟其它探针一起看。
 */
#define MTK_PROP_KEY_MAX   24
#define MTK_PROP_KEY_LEN   48

static char           gMtkPropKey[MTK_PROP_KEY_MAX][MTK_PROP_KEY_LEN];
static unsigned short gMtkPropCnt[MTK_PROP_KEY_MAX];
static int            gMtkPropNum;
static unsigned long  gMtkPropMiss;
static unsigned long  gMtkKeyHit;      /* 0.5.11：指针命中 254 key 槽的次数 */
static int            gMtkPropStrict = -1;

static bool mtk_prop_strict(void)
{
    if (gMtkPropStrict < 0) {
        int v = 0;
        gMtkPropStrict = (PE_parse_boot_argn("mtkstrictprop", &v, sizeof(v)) && v) ? 1 : 0;
    }
    return gMtkPropStrict == 1;
}

/* 记账，返回该 key 累计被问到的次数（含本次）；isNew 标出首次出现 */
static unsigned mtk_prop_note(const char *key, bool *isNew)
{
    int i;

    if (isNew)
        *isNew = false;
    if (key == NULL || key[0] == '\0')
        return 0;

    gMtkPropMiss++;

    for (i = 0; i < gMtkPropNum; i++) {
        if (strncmp(gMtkPropKey[i], key, MTK_PROP_KEY_LEN - 1) == 0) {
            if (gMtkPropCnt[i] != 0xffff)
                gMtkPropCnt[i]++;
            return gMtkPropCnt[i];
        }
    }
    if (gMtkPropNum < MTK_PROP_KEY_MAX) {
        strncpy(gMtkPropKey[gMtkPropNum], key, MTK_PROP_KEY_LEN - 1);
        gMtkPropKey[gMtkPropNum][MTK_PROP_KEY_LEN - 1] = '\0';
        gMtkPropCnt[gMtkPropNum] = 1;
        gMtkPropNum++;
        if (isNew)
            *isNew = true;
    }
    return 1;
}

/* 供 MtkLog 的发布器调用 */
extern "C" int mtk_prop_dump(char *out, int cap)
{
    int off = 0, i;

    if (out == NULL || cap < 64)
        return 0;
    out[0] = '\0';
    off = snprintf(out, cap, "miss=%lu n=%d khit=%lu", gMtkPropMiss, gMtkPropNum,
                   gMtkKeyHit);
    if (off < 0 || off >= cap)
        return cap - 1;
    for (i = 0; i < gMtkPropNum; i++) {
        int w = snprintf(out + off, cap - off, " [%s]x%u",
                         gMtkPropKey[i], (unsigned)gMtkPropCnt[i]);
        if (w < 0 || off + w >= cap)
            break;
        off += w;
    }
    return off;
}

/* 三个重载都要覆盖，否则会因为重载隐藏漏掉 char* 那条 */
static OSObject *mtk_prop_gate_result(const char *key, unsigned n)
{
    if (n >= 3 && !mtk_prop_strict())
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    return NULL;
}

/*
 * 0.5.11：不靠名字，靠"指针相等"认出 254 thunk 要的那个属性。
 *
 * 0.5.10 的读数（kx=7843391980ffffffe0c7056492ffffff）说明 key 槽里不是
 * 字符串，而是一个对象：头 8 字节 0xffffff8019394378 落在 IO80211 的
 * __DATA_CONST 里（虚表），+8 是 0xffffff926405c7e0（内核堆指针）。
 * 既然 27 一定是拿这个对象的地址当 key 传进 getProperty，那直接比指针
 * 就能精准命中，不需要知道名字。
 *
 * 只读、不分配、不动虚表，判断错也只会"没命中"。
 */
static bool mtk_key_is_gateway(const void *k)
{
    uintptr_t v = (uintptr_t)k;

    if (k == NULL || mtk_p_keyaddr == 0)
        return false;
    if (v == (uintptr_t)mtk_p_keyaddr)
        return true;
    if (mtk_p_keyderef != 0 && v == (uintptr_t)mtk_p_keyderef)
        return true;
    return false;
}

/*
 * 0.5.11：controller 侧的 getProperty 也记账（AirportItlwmV2.cpp 调进来）。
 * 0.5.10 的账本里只有接口侧的 key，254 的 getProperty 可能压根不是问接口，
 * 所以把 controller 也接上，用 "C:" 前缀区分。
 *
 * 0.5.12：controller 侧**只记账、不篡改**。返回 kOSBooleanTrue 让
 * IOBusyInterest / IOReportLegend 这类 IOService 内部 key 凭空存在，
 * 是没必要的风险；指针命中那条旁路留在 mtk_key_is_gateway_pub 里。
 */
extern "C" OSObject *mtk_prop_ctrl_gate(const char *key)
{
    char buf[MTK_PROP_KEY_LEN];
    bool isNew = false;
    unsigned n;

    if (key == NULL || key[0] == '\0')
        return NULL;

    snprintf(buf, sizeof(buf), "C:%s", key);
    n = mtk_prop_note(buf, &isNew);
    if (isNew)
        XYLog("[SPG] ctrl miss key=[%s]\n", key);
    else if (n == 3 || n == 10 || n == 100 || n == 1000)
        XYLog("[SPG] ctrl miss key=[%s] x%u\n", key, n);

    return NULL;
}

/* controller 侧入口：只认"指针就是这个 key 槽"，别的一律不管 */
extern "C" bool mtk_key_is_gateway_pub(const void *k)
{
    if (mtk_prop_strict() || !mtk_key_is_gateway(k))
        return false;
    ++gMtkKeyHit;
    XYLog("[SPG] gateway hit via controller\n");
    return true;
}

/*
 * 0.5.11：从一段内核内存里挑出最长的可打印串（>=4 字节）。
 * 纯读，用来把 key 槽里的对象还原成属性名。
 */
static void mtk_scan_ascii(const unsigned char *p, int cap, char *out, int outcap)
{
    int best = -1, bestlen = 0, cur = -1, curlen = 0;

    if (out == NULL || outcap < 2)
        return;
    out[0] = '\0';
    if (p == NULL)
        return;

    for (int i = 0; i < cap; i++) {
        unsigned char c = p[i];
        if (c >= 0x20 && c <= 0x7e) {
            if (cur < 0) {
                cur = i;
                curlen = 0;
            }
            curlen++;
            if (curlen > bestlen) {
                best = cur;
                bestlen = curlen;
            }
        } else {
            cur = -1;
            curlen = 0;
        }
    }
    if (best >= 0 && bestlen >= 4) {
        int n = (bestlen < outcap - 1) ? bestlen : (outcap - 1);
        memcpy(out, p + best, n);
        out[n] = '\0';
    }
}

OSObject *AirportItlwmSkywalkInterface::getProperty(const char *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;

    if (!mtk_prop_strict() && mtk_key_is_gateway(aKey)) {
        ++gMtkKeyHit;
        XYLog("[SPG] gateway hit via char*\n");
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    }

    bool isNew = false;
    unsigned n = mtk_prop_note(aKey, &isNew);
    if (isNew)
        XYLog("[SPG] miss key=[%s]\n", aKey);
    else if (n == 3 || n == 10 || n == 100 || n == 1000)
        XYLog("[SPG] miss key=[%s] x%u\n", aKey, n);

    return mtk_prop_gate_result(aKey, n);
}

OSObject *AirportItlwmSkywalkInterface::getProperty(const OSSymbol *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;

    if (!mtk_prop_strict() && mtk_key_is_gateway(aKey)) {
        ++gMtkKeyHit;
        XYLog("[SPG] gateway hit via OSSymbol*\n");
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    }

    const char *k = aKey->getCStringNoCopy();
    bool isNew = false;
    unsigned n = mtk_prop_note(k, &isNew);
    if (isNew)
        XYLog("[SPG] miss sym=[%s]\n", k ? k : "?");
    else if (n == 3 || n == 10 || n == 100 || n == 1000)
        XYLog("[SPG] miss sym=[%s] x%u\n", k ? k : "?", n);

    return mtk_prop_gate_result(k, n);
}

OSObject *AirportItlwmSkywalkInterface::getProperty(const OSString *aKey) const
{
    OSObject *r = super::getProperty(aKey);

    if (r != NULL || aKey == NULL)
        return r;

    if (!mtk_prop_strict() && mtk_key_is_gateway(aKey)) {
        ++gMtkKeyHit;
        XYLog("[SPG] gateway hit via OSString*\n");
        return const_cast<OSObject *>(static_cast<const OSObject *>(kOSBooleanTrue));
    }

    const char *k = aKey->getCStringNoCopy();
    bool isNew = false;
    unsigned n = mtk_prop_note(k, &isNew);
    if (isNew)
        XYLog("[SPG] miss str=[%s]\n", k ? k : "?");
    else if (n == 3 || n == 10 || n == 100 || n == 1000)
        XYLog("[SPG] miss str=[%s] x%u\n", k ? k : "?", n);

    return mtk_prop_gate_result(k, n);
}

const char* hexdump(uint8_t *buf, size_t len) {
    ssize_t str_len = len * 3 + 1;
    char *str = (char*)IOMalloc(str_len);
    if (!str)
        return nullptr;
    for (size_t i = 0; i < len; i++)
    snprintf(str + 3 * i, (len - i) * 3, "%02x ", buf[i]);
    str[MAX(str_len - 2, 0)] = 0;
    return str;
}

static int ieeeChanFlag2appleScanFlagVentura(int flags)
{
    int ret = 0;
    if (flags & IEEE80211_CHAN_2GHZ)
        ret |= APPLE80211_C_FLAG_2GHZ;
    if (flags & IEEE80211_CHAN_5GHZ)
        ret |= APPLE80211_C_FLAG_5GHZ;
    ret |= (APPLE80211_C_FLAG_ACTIVE | APPLE80211_C_FLAG_20MHZ);
    return ret;
}

static int ieeeChanFlag2apple(int flags, int bw)
{
    int ret = 0;
    if (flags & IEEE80211_CHAN_2GHZ)
        ret |= APPLE80211_C_FLAG_2GHZ;
    if (flags & IEEE80211_CHAN_5GHZ)
        ret |= APPLE80211_C_FLAG_5GHZ;
    if (!(flags & IEEE80211_CHAN_PASSIVE))
        ret |= APPLE80211_C_FLAG_ACTIVE;
    if (flags & IEEE80211_CHAN_DFS)
        ret |= APPLE80211_C_FLAG_DFS;
    if (bw == -1) {
        if (flags & IEEE80211_CHAN_VHT) {
            if ((flags & IEEE80211_CHAN_VHT160) || (flags & IEEE80211_CHAN_VHT80_80))
                ret |= APPLE80211_C_FLAG_160MHZ;
            if (flags & IEEE80211_CHAN_VHT80)
                ret |= APPLE80211_C_FLAG_80MHZ;
        } else if ((flags & IEEE80211_CHAN_HT40) && (flags & IEEE80211_CHAN_HT)) {
            ret |= APPLE80211_C_FLAG_40MHZ;
            if (flags & IEEE80211_CHAN_HT40U)
                ret |= APPLE80211_C_FLAG_EXT_ABV;
        } else if (flags & IEEE80211_CHAN_HT20)
            ret |= APPLE80211_C_FLAG_20MHZ;
        else if ((flags & IEEE80211_CHAN_CCK) || (flags & IEEE80211_CHAN_OFDM))
            ret |= APPLE80211_C_FLAG_10MHZ;
    } else {
        switch (bw) {
            case IEEE80211_CHAN_WIDTH_80P80:
            case IEEE80211_CHAN_WIDTH_160:
                ret |= APPLE80211_C_FLAG_160MHZ;
                break;
            case IEEE80211_CHAN_WIDTH_80:
                ret |= APPLE80211_C_FLAG_80MHZ;
                break;
            case IEEE80211_CHAN_WIDTH_40:
                ret |= APPLE80211_C_FLAG_40MHZ;
                if (flags & IEEE80211_CHAN_HT40U)
                    ret |= APPLE80211_C_FLAG_EXT_ABV;
                break;
            case IEEE80211_CHAN_WIDTH_20:
                ret |= APPLE80211_C_FLAG_20MHZ;
                break;
            default:
                if (flags & IEEE80211_CHAN_HT20)
                    ret |= APPLE80211_C_FLAG_20MHZ;
                else if ((flags & IEEE80211_CHAN_CCK) || (flags & IEEE80211_CHAN_OFDM))
                    ret |= APPLE80211_C_FLAG_10MHZ;
                break;
        }
    }
    return ret;
}

void AirportItlwmSkywalkInterface::associateSSID(uint8_t *ssid, uint32_t ssid_len, const struct ether_addr &bssid, uint32_t authtype_lower, uint32_t authtype_upper, uint8_t *key, uint32_t key_len, int key_index)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    
    struct ieee80211_wpaparams     wpa;
    struct ieee80211_nwkey         nwkey;
    bzero(&wpa, sizeof(wpa));
    bzero(&nwkey, sizeof(nwkey));
    
    memset(ic->ic_des_essid, 0, IEEE80211_NWID_LEN);
    memcpy(ic->ic_des_essid, ssid, ssid_len);
    ic->ic_des_esslen = ssid_len;
    
    bool is_zero = true;
    for (int i = 0; i < IEEE80211_ADDR_LEN; i++)
    is_zero &= bssid.octet[i] == 0;
    
    if (!is_zero) {
        IEEE80211_ADDR_COPY(ic->ic_des_bssid, bssid.octet);
        ic->ic_flags |= IEEE80211_F_DESBSSID;
    }
    else {
        memset(ic->ic_des_bssid, 0, IEEE80211_ADDR_LEN);
        ic->ic_flags &= ~IEEE80211_F_DESBSSID;
    }

#ifndef AIRPORT_WCL
    // AUTHTYPE_WPA3_SAE AUTHTYPE_WPA3_FT_SAE
    // we don't really support WPA3, but we have announced we support WPA3 in card capability function. so we fake it as WPA2 to support some WPA2/WPA3 mix wifi connection.
    if (authtype_upper == APPLE80211_AUTHTYPE_WPA3_SAE || authtype_upper == APPLE80211_AUTHTYPE_WPA3_FT_SAE) {
        wpa.i_protos |= IEEE80211_WPA_PROTO_WPA2;
        authtype_upper |= APPLE80211_AUTHTYPE_WPA2_PSK;// hack
    }
    // AUTHTYPE_WPA3_ENTERPRISE AUTHTYPE_WPA3_FT_ENTERPRISE
    if (authtype_upper == APPLE80211_AUTHTYPE_WPA3_ENTERPRISE || authtype_upper == APPLE80211_AUTHTYPE_WPA3_FT_ENTERPRISE) {
        wpa.i_protos |= IEEE80211_WPA_PROTO_WPA2;
        authtype_upper |= APPLE80211_AUTHTYPE_WPA2;// hack
    }
    
#endif
    if (authtype_upper & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA_PSK | APPLE80211_AUTHTYPE_WPA2 | APPLE80211_AUTHTYPE_WPA2_PSK | APPLE80211_AUTHTYPE_SHA256_PSK | APPLE80211_AUTHTYPE_SHA256_8021X)) {
        XYLog("%s %d\n", __FUNCTION__, __LINE__);
        wpa.i_protos = IEEE80211_WPA_PROTO_WPA1 | IEEE80211_WPA_PROTO_WPA2;
    }
    
    if (authtype_upper & (APPLE80211_AUTHTYPE_WPA_PSK | APPLE80211_AUTHTYPE_WPA2_PSK | APPLE80211_AUTHTYPE_SHA256_PSK)) {
        XYLog("%s %d\n", __FUNCTION__, __LINE__);
        wpa.i_akms |= IEEE80211_WPA_AKM_PSK | IEEE80211_WPA_AKM_SHA256_PSK;
        wpa.i_enabled = 1;
        memcpy(ic->ic_psk, key, sizeof(ic->ic_psk));
        ic->ic_flags |= IEEE80211_F_PSK;
        ieee80211_ioctl_setwpaparms(ic, &wpa);
    }
    if (authtype_upper & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2 | APPLE80211_AUTHTYPE_SHA256_8021X)) {
        XYLog("%s %d\n", __FUNCTION__, __LINE__);
        wpa.i_akms |= IEEE80211_WPA_AKM_8021X | IEEE80211_WPA_AKM_SHA256_8021X;
        wpa.i_enabled = 1;
        ieee80211_ioctl_setwpaparms(ic, &wpa);
    }
    
    if (authtype_lower == APPLE80211_AUTHTYPE_SHARED) {
        XYLog("shared key authentication is not supported!\n");
        return;
    }
    
    if (authtype_upper == APPLE80211_AUTHTYPE_NONE && authtype_lower == APPLE80211_AUTHTYPE_OPEN) { // Open or WEP Open System
        if (key_len > 0) {
            XYLog("%s %d\n", __FUNCTION__, __LINE__);
            nwkey.i_wepon = IEEE80211_NWKEY_WEP;
            nwkey.i_defkid = key_index + 1;
            nwkey.i_key[key_index].i_keylen = (int)key_len;
            nwkey.i_key[key_index].i_keydat = key;
            ieee80211_ioctl_setnwkeys(ic, &nwkey);
        }
    }
}

void AirportItlwmSkywalkInterface::setPTK(const u_int8_t *key, size_t key_len) {
    struct ieee80211com *ic = fHalService->get80211Controller();
    struct ieee80211_node    * ni = ic->ic_bss;
    struct ieee80211_key *k;
    int keylen;
    
    ni->ni_rsn_supp_state = RNSA_SUPP_PTKDONE;
    
    if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP) {
        u_int64_t prsc;
        
        /* check that key length matches that of pairwise cipher */
        keylen = ieee80211_cipher_keylen(ni->ni_rsncipher);
        if (key_len != keylen) {
            XYLog("PTK length mismatch. expected %d, got %zu\n", keylen, key_len);
            return;
        }
        prsc = /*(gtk == NULL) ? LE_READ_6(key->rsc) :*/ 0;
        
        /* map PTK to 802.11 key */
        k = &ni->ni_pairwise_key;
        memset(k, 0, sizeof(*k));
        k->k_cipher = ni->ni_rsncipher;
        k->k_rsc[0] = prsc;
        k->k_len = keylen;
        memcpy(k->k_key, key, k->k_len);
        /* install the PTK */
        if ((*ic->ic_set_key)(ic, ni, k) != 0) {
            XYLog("setting PTK failed\n");
            return;
        }
        else
            XYLog("setting PTK successfully\n");
        ni->ni_flags &= ~IEEE80211_NODE_RSN_NEW_PTK;
        ni->ni_flags &= ~IEEE80211_NODE_TXRXPROT;
        ni->ni_flags |= IEEE80211_NODE_RXPROT;
    } else if (ni->ni_rsncipher != IEEE80211_CIPHER_USEGROUP)
        XYLog("%s: unexpected pairwise key update received from %s\n",
              ic->ic_if.if_xname, ether_sprintf(ni->ni_macaddr));
}

void AirportItlwmSkywalkInterface::setGTK(const u_int8_t *gtk, size_t key_len, u_int8_t kid, u_int8_t *rsc) {
    struct ieee80211com *ic = fHalService->get80211Controller();
    struct ieee80211_node    * ni = ic->ic_bss;
    struct ieee80211_key *k;
    int keylen;
    
    if (gtk != NULL) {
        /* check that key length matches that of group cipher */
        keylen = ieee80211_cipher_keylen(ni->ni_rsngroupcipher);
        if (key_len != keylen) {
            XYLog("GTK length mismatch. expected %d, got %zu\n", keylen, key_len);
            return;
        }
        /* map GTK to 802.11 key */
        k = &ic->ic_nw_keys[kid];
        if (k->k_cipher == IEEE80211_CIPHER_NONE || k->k_len != keylen || memcmp(k->k_key, gtk, keylen) != 0) {
            memset(k, 0, sizeof(*k));
            k->k_id = kid;    /* 0-3 */
            k->k_cipher = ni->ni_rsngroupcipher;
            k->k_flags = IEEE80211_KEY_GROUP;
            //if (gtk[6] & (1 << 2))
            //  k->k_flags |= IEEE80211_KEY_TX;
            k->k_rsc[0] = LE_READ_6(rsc);
            k->k_len = keylen;
            memcpy(k->k_key, gtk, k->k_len);
            /* install the GTK */
            if ((*ic->ic_set_key)(ic, ni, k) != 0) {
                XYLog("setting GTK failed\n");
                return;
            }
            else
                XYLog("setting GTK successfully\n");
        }
    }
    
    if (true) {
        ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
#ifndef IEEE80211_STA_ONLY
        if (ic->ic_opmode != IEEE80211_M_IBSS ||
            ++ni->ni_key_count == 2)
#endif
        {
            XYLog("marking port %s valid\n",
                  ether_sprintf(ni->ni_macaddr));
            ni->ni_port_valid = 1;
            ieee80211_set_link_state(ic, LINK_STATE_UP);
            ni->ni_assoc_fail = 0;
            if (ic->ic_opmode == IEEE80211_M_STA)
                ic->ic_rsngroupcipher = ni->ni_rsngroupcipher;
        }
    }
}

/*
 * 0.4.99 闸门钩子。
 *
 * 27 的 loadHwChannels 回退路径：
 *     if ([vt+0xcf8](this, 254)) return;          // isCommandProhibited，被挡在这
 *     if (!getProperty(this, "…")) return 0xe082280e;
 *     tailcall [vt+0xfb8](this, buf);             // 槽 503 填信道表
 * 415 实测就是 isCommandProhibited（相对静态符号的偏移正好等于内核 slide），
 * 所以只放行 254，其它命令原样转发，行为不变。
 * 503/504/505 在我们这份 26 头编出来的表里是野指针，换成安全桩，
 * 这样 27 就算真的跳过去也只会留个记号，不会崩。
 */
static uintptr_t mtk_orig_gate;

static int mtk_gate_hook(void *self, int cmd)
{
    ++mtk_p_gate;
    mtk_p_gate_last = (unsigned long)(unsigned)cmd;
    int r = 0;
    if (mtk_orig_gate)
        r = ((int (*)(void *, int))mtk_orig_gate)(self, cmd);
    if (cmd == 254) {
        ++mtk_p_gate254;
        mtk_p_gate_orig = (unsigned long)(unsigned)r;
        return 0;   /* 只放行 254 */
    }
    return r;
}

static IOReturn mtk_slot503_hook(void *self, void *buf)
{
    ++mtk_p_s503;
    mtk_p_s503buf = (uintptr_t)buf;
    if (buf) {
        const unsigned long *p = (const unsigned long *)buf;
        for (int i = 0; i < 8; ++i)
            mtk_p_s503_head[i] = p[i];
    }
    XYLog("[SPL99] slot503 hit buf=%p head=%lx,%lx,%lx,%lx\n", buf,
        mtk_p_s503_head[0], mtk_p_s503_head[1],
        mtk_p_s503_head[2], mtk_p_s503_head[3]);
    return kIOReturnSuccess;
}

/*
 * 0.5.26：越界槽安全桩 + 本类 vtable 的真实跨度。
 *
 * 0.5.24/0.5.25 只拷 512 项，而这张表其实有 781 项（见下）。槽 512..780
 * 落在 IOMalloc 块的原始字节上，只要 27 从任何路径调到其中一格，就是
 * `call 垃圾` —— 三重故障、不留 panic，跟实测的两次"开不了机"完全一致。
 *
 * 表长不硬编码：__ZTV..SkywalkInterface 到 __ZTV..MetaClassE 之间的字节数
 * 就是真实跨度（nm 实测 0x1878 = 6264 字节 ≈ 781 项）。两个符号都在本
 * kext 内，直接相减即可；万一编译器没把它们相邻摆放，下面的合理性检查
 * 会退回保守值 781。
 */
extern "C" {
extern char mtk_vt_begin[] __asm("__ZTV28AirportItlwmSkywalkInterface");
extern char mtk_vt_next[]  __asm("__ZTVN28AirportItlwmSkywalkInterface9MetaClassE");
/* 0.5.61：27 槽 460..620 的落点偏移表（唯一一份定义） */
unsigned long g_mtk_vtmap[161];
}

/* 任何落到这里的虚调用只会拿到一个错误码，绝不执行野指针 */
static IOReturn mtk_vt_stub(void)
{
    static int once = 0;
    if (once < 3) {
        ++once;
        XYLog("[SPV26] vt stub hit #%d (slot beyond real table)\n", once);
    }
    return kIOReturnUnsupported;
}

/*
 * 0.4.69 AWDL 探针：第二个接口实例的轻量初始化。
 * 与 init() 的区别：不碰 scanSource、不 initWCL（无定时器线程），
 * 只完成 Skywalk 超类注册与 MAC 绑定；角色/命名由调用方 setInterfaceRole(6) 完成。
 */
/*
 * 0.6.57：修 NVRAM a2x-panic 解出的内核 panic。
 *
 * 记录（analysis/A2X-NVRAM-PANIC.txt）：
 *   panic: Kernel trap, type=14 page fault, CR2=0x0
 *   RIP = IOSkywalkNetworkBSDClient::start(IOService*) + 0x31d
 *   回溯 = startCandidate -> probeCandidates -> doServiceMatch（开机 ~20s）
 *
 * 反汇编 BootKC com.apple.iokit.IOSkywalkFamily 的该函数：
 *   start+0x30f: movq 0xe8(%rbx),%rax   ; rax = fProvider
 *   start+0x316: movq 0xc8(%rax),%rdi   ; rdi = provider+0xc8
 *   start+0x31d: movq (%rdi),%rax       ; ← 崩在这：rdi == NULL
 * 而 IONetworkController::init 把 +0xc8 清零、::start 里 IOLockAlloc 填上、
 * ::free 又清零（IONetworkingFamily 反汇编已核对）。也就是说：当接口的
 * start() 跑起来时，控制器**还没 start 完**，或者**已经在 release/free**，
 * 这个成员就是 NULL，Apple 不做判空直接解引用 → 整机 panic。
 *
 * 对应到本驱动：start() 失败路径会调 releaseAll()（置 cleanupStarted、
 * startupComplete=false），而已经注册的接口随后仍会被 config 线程 start，
 * 于是撞上被释放的 provider 状态 → 这就是"有概率进不来系统"。
 *
 * 处理：start() 先看控制器是否处于可服务状态（startupComplete && !cleanupStarted），
 * 不是就干净地拒绝启动（返回 false），不再调 super 进那条解引用路径。
 * 需要强制放行时用 boot-arg mtkallowstart=1。
 */
bool AirportItlwmSkywalkInterface::start(IOService *provider)
{
    mtk_nv_mark(9040);                     /* 接口 start 进入 */
    if (provider == nullptr) {
        XYLog("[SP57] iface start: null provider, refuse\n");
        return false;
    }
    int allow = 0;
    PE_parse_boot_argn("mtkallowstart", &allow, sizeof(allow));
    AirportItlwm *ctl = OSDynamicCast(AirportItlwm, provider);
    if (!allow && ctl != nullptr && !ctl->mtkInterfaceStartAllowed()) {
        XYLog("[SP57] iface start refused: controller not ready/tearing down (avoid +0xc8 NULL panic)\n");
        mtk_nv_mark(9042);
        return false;
    }
    mtk_nv_mark(9041);                     /* 交给 super::start */
    /* 显式调基类实现（避免经 vtable 派回自身造成递归） */
    return IO80211InfraInterface::start(provider);
}

bool AirportItlwmSkywalkInterface::
initAwdlProbe(IOService *provider)
{
    if (!IO80211InfraInterface::init()) {
        XYLog("[AWDL] probe if: InfraInterface init failed\n");
        return false;
    }
    instance = OSDynamicCast(AirportItlwm, provider);
    if (!instance) {
        XYLog("[AWDL] probe if: invalid controller provider\n");
        return false;
    }
    this->fHalService = instance->fHalService;
    IOEthernetAddress address;
    IOReturn macResult = instance->getHardwareAddress(&address);
    if (macResult != kIOReturnSuccess) {
        XYLog("[AWDL] probe if: hardware MAC unavailable result=0x%x\n", macResult);
        return false;
    }
    memcpy(wclPermanentMAC, &address, sizeof(wclPermanentMAC));
    {
        /* 0.5.50：lladdr 纠偏用的硬件地址快照，必须在 init 就填好。 */
        extern uint8_t mtk_mac_hw[6];
        memcpy(mtk_mac_hw, &address, IEEE80211_ADDR_LEN);
    }
    if (!IO80211SkywalkInterface::init(provider, reinterpret_cast<ether_addr *>(&address))) {
        XYLog("[AWDL] probe if: Skywalk superclass failed\n");
        return false;
    }
    XYLog("[AWDL] probe if: lightweight init done\n");
    return true;
}

bool AirportItlwmSkywalkInterface::
init(IOService *provider){    bool ret = IO80211InfraInterface::init();
    if (!ret) {
        XYLog("%s IO80211InfraInterface init failed\n", __PRETTY_FUNCTION__);
        return false;
    }
    instance = OSDynamicCast(AirportItlwm, provider);
    if (!instance) {
        XYLog("[SP5] native init: invalid controller provider\n");
        return false;
    }
    mtk_p_stage = 1;
    this->fHalService = instance->fHalService;
    this->scanSource = instance->scanSource;
#ifdef AIRPORT_WCL
    IOEthernetAddress address;
    IOReturn macResult = instance->getHardwareAddress(&address);
    if (macResult != kIOReturnSuccess) {
        XYLog("[SP5] native init: hardware MAC unavailable result=0x%x\n", macResult);
        return false;
    }
    mtk_p_stage = 2;
    XYLog("[SP5] native init: hardware MAC ready\n");
    memcpy(wclPermanentMAC, &address, sizeof(wclPermanentMAC));
    {
        /* 0.5.50：lladdr 纠偏用的硬件地址快照，必须在 init 就填好。 */
        extern uint8_t mtk_mac_hw[6];
        memcpy(mtk_mac_hw, &address, IEEE80211_ADDR_LEN);
    }
    if (!IO80211SkywalkInterface::init(provider, reinterpret_cast<ether_addr *>(&address))) {
        XYLog("[SP5] native init: Skywalk superclass failed\n");
        return false;
    }
    /*
     * 0.5.54：基类 init 结束后 agent 对象已经存在，立刻把硬件 MAC 提交进去。
     * 不做这一步，agent 里存的是全 0，airportd 送来「沿用当前 MAC」的关联请求时
     * 就会被苹果判成 Invalid MAC Address（0xe00002c2），join 走不到我们这里。
     */
    gMtkMacIface = this;
    seedMacAddressAgent("init");
    mtk_p_stage = 3;
    if (!initWCL()) {
        XYLog("[SP5] native init: WCL timer setup failed\n");
        return false;
    }
    mtk_p_stage = 4;
    /*
     * 0.4.97 诊断：27 的 loadHwChannels 第一步是
     *     routeIoctlToWcl(this, magic, 254, buf, 0x12d8)
     * 该函数读 this->[0x120]->[0xd8]，为 NULL 就直接返回哨兵 0xe082280f（放行）；
     * 非 NULL 则把 cmd 254 送进 WCL，只要回执不是 0xe082280f 就判死。
     * 所以我们只需要知道 this+0x120 到底是不是 NULL。
     *
     * 0.4.98 修正：这个对象没有 IORegistry 节点，setProperty 全部读不到，
     * 改写到全局变量，由 MtkLog 的 1 秒定时器发布到 PCI 设备属性上。
     * 0.4.97 的读数（日志里）已经证明 w120 非 NULL、槽 415 = isCommandProhibited，
     * 说明槽号映射没错；现在补上 [w120+0xd8] 与它周围的原值。
     */
    {
        uintptr_t *w120 = reinterpret_cast<uintptr_t *>(
            reinterpret_cast<char *>(this) + 0x120);
        uintptr_t glue = *w120;
        mtk_p_glue = glue;
        mtk_p_ifself = reinterpret_cast<uintptr_t>(this);
        if (glue) {
            /* 0xc0..0xdf：包含 0xd8 这个派发对象指针 */
            for (int i = 0; i < 4; ++i)
                mtk_p_glue4[i] = *reinterpret_cast<uintptr_t *>(glue + 0xc0 + i * 8);
            mtk_p_gd8 = *reinterpret_cast<uintptr_t *>(glue + 0xd8);
            if (mtk_p_gd8)
                mtk_p_gd8vt = *reinterpret_cast<uintptr_t *>(mtk_p_gd8);
        }

        uintptr_t base = (uintptr_t)&AirportItlwmSkywalkInterface::wclCountryUpdateThread;
        uintptr_t *vt = *reinterpret_cast<uintptr_t **>(this);
        SInt64 v415 = (SInt64)(vt[415] - base);

        /*
         * 找虚表末尾：我们是用 26 的头编的，27 的类可能多出若干虚函数。
         * 27 调 [vt+0xfb8]（槽 503）取信道，如果我们的表到 490 就结束，
         * 那一跳就是野指针。这里扫 400..559，记录第一个"不像内核代码地址"
         * 的槽（内核 text 都在 0xffffff80_00000000 ~ 0xffffff80_10000000）。
         */
        unsigned long end = 0, endval = 0;
        for (unsigned i = 400; i < 560; ++i) {
            uintptr_t v = vt[i];
            if (v < 0xffffff8000000000ULL || v >= 0xffffff8010000000ULL) {
                end = i; endval = (unsigned long)v;
                break;
            }
        }
        mtk_p_vtend = end;
        mtk_p_vtend_val = endval;
        for (int i = 0; i < 8; ++i)
            mtk_p_vtraw[i] = (unsigned long)vt[500 + i];

        /*
         * 0.5.24：0.5.23 的账本只剩一个说不清的地方 ——
         *   Gate bits 里 bit27 是置位的（我们的 isCommandProhibited(27) 被调到过），
         *   可 Chan sup=0（getSUPPORTED_CHANNELS 一次没进）。
         * 27 的回落 thunk（0xffffff8001f66f6a）只有两步能吞掉这次调用：
         *   A. safeMetaCast(iface, &IO80211InfraProtocol::gMetaClass @0x21bcee0) == NULL
         *      -> 直接 return 0xE082280E
         *   B. 跳 [vt+0xf20]（槽 484），而我们的表是从 26 头编的，484 未必是
         *      getSUPPORTED_CHANNELS，落到别的函数上就白跑。
         * 这里把两件事都留成证据：
         *   vt415/484/503 原值 —— 配合 kext 加载地址 + nm 偏移即可判定对位；
         *   mchain        —— 我们的元类往上 6 层，看 IO80211InfraProtocol 在不在链上。
         */
        mtk_p_vt415 = (uintptr_t)vt[415];
        mtk_p_vt484 = (uintptr_t)vt[484];
        mtk_p_vt503 = (uintptr_t)vt[503];
        {
            const OSMetaClass *mc = this->getMetaClass();
            char *w = mtk_p_mchain;
            int len = 0;
            mtk_p_mchain[0] = '\0';
            for (int i = 0; i < 6 && mc != NULL; ++i) {
                const char *cn = mc->getClassName();
                int n = snprintf(w + len, sizeof(mtk_p_mchain) - (size_t)len,
                    "%s%s", i ? "<-" : "", cn ? cn : "?");
                if (n <= 0)
                    break;
                len += n;
                if ((size_t)len >= sizeof(mtk_p_mchain))
                    break;
                mc = mc->getSuperClass();
            }
        }

        XYLog("[SPL98] stage=5 glue=%p gd8=%p gd8vt=%p vt415=%p vtend=%lu\n",
            (void *)glue, (void *)mtk_p_gd8, (void *)mtk_p_gd8vt, (void *)v415, end);
        XYLog("[SPV24] vt415=%p vt484=%p vt503=%p chain=%s\n",
            (void *)mtk_p_vt415, (void *)mtk_p_vt484, (void *)mtk_p_vt503,
            mtk_p_mchain);
        mtk_p_stage = 5;
    }

    /*
     * 0.4.99：候选属性名探测。
     * 27 的 thunk 用 getProperty(obj, key) 判断"这个驱动支持 hw 信道"，
     * key 名未知。这里只查不写，命中位图先告诉我们它到底存在不存在。
     * bit0-7 = 在本接口上命中；bit8-15 = 在 controller 上命中。
     */
    {
        static const char *keys[8] = {
            "IO80211SkywalkInterface", "IO80211InfraInterface",
            "IO80211Interface", "IO80211Controller",
            "IO80211SupportedChannels", "IO80211Channels",
            "IO80211HwChannels", "IO80211WCL",
        };
        unsigned long mask = 0;
        for (unsigned i = 0; i < 8; ++i) {
            if (this->getProperty(keys[i]) != NULL)
                mask |= (1UL << i);
            if (instance && instance->getProperty(keys[i]) != NULL)
                mask |= (1UL << (i + 8));
        }
        mtk_p_prop_mask = mask;
        XYLog("[SPL99] propmask=0x%lx\n", mask);
    }

    /*
     * 0.5.08：不猜 slide，直接在 IO80211 的代码段里扫 thunk 指纹。
     *
     * slide 有两种说法（0 或 vm_kernel_slide 给的那个值），任何"猜地址"的做法
     * 都可能读到未映射页把机器打死（0.4.99 已经吃过一次开不了机的亏）。
     *
     * 改成自证式：
     *   base = 0xffffff8001e80000 + vm_kernel_slide   —— IO80211Family 的 __TEXT
     *   在这 0x2fc4ce 字节里找 23 字节指纹
     *     55 48 89 e5 41 56 53 48 89 f3 49 89 fe 48 8b 07 be fe 00 00 00 ff 90 f8
     *   命中处 +0x24 是 `leaq disp32(%rip),%rsi`，
     *   目标 = 命中地址 + 0x2b + disp32 —— 全部由运行时真实字节算出，
     *   即使 a2x 把内核集合重排过也照样准。
     *
     * 扫描范围就是 IO80211 自己的 __TEXT，不会跨出映射边界。
     */
    {
        static const unsigned char sig[23] = {
            0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,
            0x89,0xf3,0x49,0x89,0xfe,0x48,0x8b,0x07,
            0xbe,0xfe,0x00,0x00,0x00,0xff,0x90
        };
        uintptr_t vmsl = (uintptr_t)vm_kernel_slide;
        int sane = (vmsl < 0x80000000ULL && (vmsl & 0xFFF) == 0);
        const unsigned char *base = (const unsigned char *)
            (0xffffff8001e80000ULL + (sane ? vmsl : 0));
        const unsigned long span = 0x2fc4ceUL;
        uintptr_t hit = 0, keyAddr = 0;

        for (unsigned long i = 0; i + 40 < span; i++) {
            const unsigned char *p = base + i;

            if (p[0] != 0x55 || p[1] != 0x48 || p[2] != 0x89 || p[3] != 0xe5)
                continue;
            if (memcmp(p, sig, sizeof(sig)) != 0)
                continue;

            hit = (uintptr_t)p;
            int32_t disp = *(const int32_t *)(p + 0x24 + 3);
            keyAddr = (uintptr_t)(p + 0x2b) + (intptr_t)disp;
            break;
        }

        snprintf(mtk_p_keysig, sizeof(mtk_p_keysig),
                 "vmsl=0x%lx sane=%d base=0x%lx hit=0x%lx key=0x%lx",
                 (unsigned long)vmsl, sane, (unsigned long)base,
                 (unsigned long)hit, (unsigned long)keyAddr);

        if (hit && keyAddr) {
            const char *p = (const char *)keyAddr;
            int n = 0, bad = 0;

            for (; n < 63; ++n) {
                char c = p[n];
                if (c == '\0')
                    break;
                if (c < 0x20 || c > 0x7e) { bad = 1; break; }
                mtk_p_key[n] = c;
            }
            mtk_p_key[n] = '\0';
            mtk_p_keyaddr = keyAddr;

            if (bad) { mtk_p_key[0] = '#'; mtk_p_key[1] = '\0'; }

            if (n >= 3 && mtk_p_key[0] != '#') {
                this->setProperty(mtk_p_key, kOSBooleanTrue);
                if (instance)
                    instance->setProperty(mtk_p_key, kOSBooleanTrue);
                mtk_p_keyset = 1;
            }
            XYLog("[SPK] hit=0x%lx key=0x%lx str=[%s] set=%lu\n",
                (unsigned long)hit, (unsigned long)keyAddr,
                mtk_p_key, mtk_p_keyset);
        } else {
            XYLog("[SPK] thunk fingerprint not found in IO80211 __TEXT\n");
        }
    }

    /*
     * 0.5.10：把 key 槽里的 16 字节按十六进制记下来（只读，不解引用）。
     *
     * 0.5.05 读 0xC9、0.5.08 读 '#' —— 两次都不可打印、且随启动变化，
     * 这更像"槽里存的是一个对象指针"而不是字符串。把它记下来就能确认。
     */
    /*
     * 0.5.11：把 key 槽读透 —— 槽里是一个对象（虚表指针 + 堆指针），
     * 所以这次读 32 字节十六进制，并且在槽本体和 +8 那个堆指针处各扫一遍
     * 最长可打印串。如果扫出来的是一个像属性名的串（首字符是字母），
     * 直接按这个名字在接口 / controller 上补一个 true，让 254 的下一个
     * getProperty 天然命中。全程只读 + setProperty，不动虚表。
     */
    if (mtk_p_keyaddr != 0) {
        const unsigned char *raw = (const unsigned char *)(uintptr_t)mtk_p_keyaddr;
        int i;

        for (i = 0; i < 32; i++)
            snprintf(mtk_p_key_alt2 + i * 2, 3, "%02x", raw[i]);
        mtk_p_key_alt2[64] = '\0';

        mtk_scan_ascii(raw, 64, mtk_p_keystr, sizeof(mtk_p_keystr));

        {
            uintptr_t p8 = *(const uintptr_t *)(raw + 8);
            /*
             * 只在内核堆窗口里解引用：0.5.10 实测这个值是
             * 0xffffff926405c7e0（kalloc 出来的堆块，32 字节对齐）。
             * 内核栈、guarded 区都在别的区间，窗口收紧一点，
             * 万一槽里存的不是堆指针就直接跳过，绝不去碰可能没映射的页。
             */
            if (p8 >= 0xffffffc000000000ULL && p8 < 0xffffffc000000000ULL
                && (p8 & 7) == 0) {
                mtk_p_keyderef = (unsigned long)p8;
                mtk_scan_ascii((const unsigned char *)p8, 64,
                               mtk_p_keydstr, sizeof(mtk_p_keydstr));
            }
        }

        if (mtk_p_keydstr[0] != '\0'
            && ((mtk_p_keydstr[0] >= 'A' && mtk_p_keydstr[0] <= 'Z')
                || (mtk_p_keydstr[0] >= 'a' && mtk_p_keydstr[0] <= 'z'))) {
            this->setProperty(mtk_p_keydstr, kOSBooleanTrue);
            if (instance)
                instance->setProperty(mtk_p_keydstr, kOSBooleanTrue);
            mtk_p_keyset = 1;
        }

        XYLog("[SPK11] slot str=[%s] deref=0x%lx str2=[%s] set=%lu\n",
              mtk_p_keystr, mtk_p_keyderef, mtk_p_keydstr, mtk_p_keyset);
    }

    /*
     * 0.5.10：给接口补 IO80211Channel。
     *
     * 27 走 loadHwChannels（命令 254）之前会 getProperty(iface, <key>)，
     * 取不到就直接返回 0xe082280e —— 我们的实现一次都没被调到（c254=0）。
     * 那个 key 槽里存的若是对象指针，最可能就是频道类属性。
     * 这里按驱动自己关联后写频道的那个格式先补一个，看 254 会不会放行。
     * boot-arg mtkchprop=0 可关掉，回退不用重编。
     */
    {
        int on = 1;
        PE_parse_boot_argn("mtkchprop", &on, sizeof(on));
        if (on) {
            this->setProperty("IO80211Channel", (UInt64)1, 32);
            this->setProperty("IO80211ChannelBandwidth", (UInt64)20, 32);
            if (instance) {
                instance->setProperty("IO80211Channel", (UInt64)1, 32);
                instance->setProperty("IO80211ChannelBandwidth", (UInt64)20, 32);
            }
            XYLog("[SPCH] IO80211Channel=1 chprop=%d\n", on);
        }
    }

    /*
     * 0.4.99：换私有虚表。
     * 415 换成闸门钩子（只放行 254），503/504/505 换成安全桩。
     * 其余槽原样拷贝，27 的其它调用路径不受影响。
     */
    {
        uintptr_t *oldvt = *reinterpret_cast<uintptr_t **>(this);
        const unsigned total = 512;   /* 覆盖到 511，够 503-505 */
        /*
         * 0.4.100：换表改成「默认关闭」。
         *
         * 0.4.99 的教训：这个 kext 放在 EFI/OC/Kexts 里由 OpenCore 每次开机注入，
         * 一旦换表在 init 里崩，就是「每次开机都崩」，没有第二次机会。
         * 所以默认完全不碰虚表；要实验时在 boot-args 里显式写 mtkgate=1，
         * 崩了下次开机去掉这个参数即可恢复，不需要进系统改文件。
         */
        int gateOn = 0;
        if (!(PE_parse_boot_argn("mtkgate", &gateOn, sizeof(gateOn)) && gateOn)) {
            XYLog("[SPL99] vtswap skipped (default off; add boot-arg mtkgate=1 to enable)\n");
            goto vtswap_done;
        }
        XYLog("[SPL99] vtswap requested via mtkgate=1\n");
        uintptr_t *nv = (uintptr_t *)IOMalloc(total * sizeof(uintptr_t));
        if (nv != NULL && oldvt != NULL) {
            memcpy(nv, oldvt, total * sizeof(uintptr_t));
            mtk_orig_gate = nv[415];
            nv[415] = (uintptr_t)&mtk_gate_hook;
            nv[503] = (uintptr_t)&mtk_slot503_hook;
            nv[504] = (uintptr_t)&mtk_slot503_hook;
            nv[505] = (uintptr_t)&mtk_slot503_hook;
            *reinterpret_cast<uintptr_t **>(this) = nv;
            mtk_p_vtswap = 1;
            mtk_p_vtlen = total;
            XYLog("[SPL99] vtswap ok orig415=%p\n", (void *)mtk_orig_gate);
        } else {
            XYLog("[SPL99] vtswap failed nv=%p old=%p\n", nv, (void *)oldvt);
        }
    }
vtswap_done:

    /*
     * 0.5.24：槽 484 对位修补（本轮的核心修复）。
     *
     * 证据链：
     *   1. 27 的 SUPPORTED_CHANNELS 回落 thunk（0xffffff8001f66f6a）
     *      过闸之后是 `jmpq *0xf20(%rax)` —— 槽 484。
     *   2. 我们这张表（用 26 头编的）槽位是：
     *        483 = getOP_MODE        (nm 0x3c70)
     *        484 = getRSSI           (nm 0x40d0)
     *        485 = getSUPPORTED_CHANNELS (nm 0x47e0)
     *      也就是说 27 要信道，落到的却是 getRSSI。
     *   3. getRSSI 在未关联时 `return 6;`，而 49-取证 里
     *      [GET SUPP CHANNELS] 9 次全部 err=6 —— 一字不差对上。
     *   4. 闸门位图 bit27 置位、Chan sup 恒为 0，也正好是
     *      "过了闸、跳错槽、我们的信道函数一次没进"。
     *
     * 做法：拷一份私有表，只把 484 指到原表的 485（我们的信道实现），
     * 其余槽位原样 —— 不动 415 闸门，也不动 503 以后，影响面最小。
     * boot-arg mtkvt484=0 可关闭（崩了下次开机去掉即可）。
     */
    /*
     * 0.5.25：只读采样 vtable 头部（不改任何东西，安全）。
     * Itanium ABI: vptr 指向 vtable+16，所以 vptr[-2]=offset_to_top、
     * vptr[-1]=type_info。27 的 OSMetaClass / dynamic_cast 全靠 vptr[-1]。
     */
    {
        uintptr_t *cv = *reinterpret_cast<uintptr_t **>(this);
        if (cv != NULL) {
            mtk_p_vt_hdr0 = cv[-2];
            mtk_p_vt_ti   = cv[-1];
        }
    }

    /*
     * 0.5.26：换 vptr 的两次崩溃，根因是【表长】，不是签名、也不是表头。
     *
     * 先把两条被证伪的假说钉死（省得以后再绕）：
     *
     *   1) 签名错配 —— 不成立。
     *      反汇编 27 的 SUPPORTED_CHANNELS 回落 thunk @0xffffff8001f66f6a：
     *          pushq %rbp; movq %rsi,%rbx; movq %rdi,%r14
     *          movl $0x1b,%esi ; callq *0xcf8(%rax)   ; vt[415](this,27)
     *          testl %eax,%eax ; jne 原样返回
     *          leaq gMetaClass(%rip),%rsi ; callq safeMetaCast
     *          movq 0xf20(%rax),%rax ; movq %r14,%rdi ; movq %rbx,%rsi
     *          jmpq *%rax                              ; vt[484](this, rsi)
     *      也就是说 27 认为 484 是 `IOReturn f(this, void*)` —— 只有一个
     *      指针参数，与我们的 getSUPPORTED_CHANNELS(apple80211_sup_channel_data*)
     *      完全同签名。错位是真的（484 vs 485），签名是对的。
     *
     *   2) 表头没拷贝 —— 0.5.25 已修（连 ovt[-2]/[-1] 一起搬），仍然崩。
     *
     *   3) 表长不够 —— 成立，且是唯一的解释。
     *      nm 显示本类 vtable 从 __ZTV28AirportItlwmSkywalkInterface 到
     *      __ZTVN28AirportItlwmSkywalkInterface9MetaClassE 是 0x1878 字节，
     *      即 781 项。0.5.24/0.5.25 都只拷了 512 项 —— 槽 512..780 落在
     *      IOMalloc 块的原始字节上。27 只要从任意一条路径（不止 ioctl
     *      回落那一条）调到这 269 格中的一格，就是 `call 垃圾` → 三重故障，
     *      盘上不留 panic，和两次实测完全对得上。
     *
     * 所以这一版：整表拷满 + 余量填安全桩 + 再改 484。
     *   mtkvt484=0  什么都不做（默认）
     *   mtkvt484=1  整表拷贝 + 484 ← 485（真正的实验档）
     *   mtkvt484=2  整表拷贝，484 不动（对照组：只验"换 vptr 这件事本身"安不安全）
     */
    {
        int lvl = 0;
        (void)PE_parse_boot_argn("mtkvt484", &lvl, sizeof(lvl));
        uintptr_t *ovt = *reinterpret_cast<uintptr_t **>(this);

        if (ovt == NULL) {
            XYLog("[SPV26] vtswap skipped: vptr NULL\n");
        } else if (lvl <= 0) {
            XYLog("[SPV26] vtswap off (mtkvt484=0). vt=%p v484=%p v485=%p\n",
                  (void *)ovt, (void *)ovt[484], (void *)ovt[485]);
        } else {
            size_t vtbytes = (size_t)(mtk_vt_next - mtk_vt_begin);
            size_t vtwords = vtbytes / sizeof(uintptr_t);
            if (vtwords < 520 || vtwords > 4096) {
                XYLog("[SPV26] vtable span implausible (%lu bytes) -> fallback 781\n",
                      (unsigned long)vtbytes);
                vtwords = 781;
            }

            const size_t MAXS = 1024;
            size_t bytes = (MAXS + 2) * sizeof(uintptr_t) + 64;
            char *raw = (char *)IOMalloc(bytes);
            if (raw == NULL) {
                XYLog("[SPV26] IOMalloc(%lu) failed, vptr unchanged\n",
                      (unsigned long)bytes);
            } else {
                uintptr_t *nb = (uintptr_t *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
                /* 整块先填安全桩：任何越界槽都只会返回 kIOReturnUnsupported */
                for (size_t i = 0; i < MAXS + 2; ++i)
                    nb[i] = (uintptr_t)mtk_vt_stub;
                /* 表头原样搬（实测都是 0），让 vptr[-2]/[-1] 保持自洽 */
                nb[0] = ovt[-2];
                nb[1] = ovt[-1];
                size_t cp = (vtwords > MAXS) ? MAXS : vtwords;
                /*
                 * 0.5.30：整段错位（不是单槽）。
                 *
                 * 0.5.26 用 `nb[484] = ovt[485]` 把 SUPPORTED_CHANNELS 接上了，
                 * 说明 27 的表在 484 处比我们【少一格】。作者当年在
                 * IO80211InfraInterface.h 里手写了两个占位：
                 *     476 setBT_COEX_FLAGS
                 *     477 _abi_27new        <- 纯占位，自己编的
                 * 27 实际只插了 1 格，所以 477 这一格是多余的 —— 它后面
                 * 每一格（478..782）在 27 眼里都前移了一位。
                 * 于是 27 的 730 setSCAN_REQ 落到我们的 729、682 getSCAN_RESULT
                 * 落到 681 …… 全是"签名相近的邻居函数"，不崩、但什么也不做。
                 * 这正好解释：信道能通（因为单独补了 484）、扫描全静默。
                 *
                 * 修法：整表按 mtkvtshift（默认 477）之后统一前移一格。
                 *   lvl=1 整表 + 整段前移（主实验档）
                 *   lvl=2 整表，不前移（对照档，已验证可开机）
                 *   lvl=3 整表 + 只补 484（0.5.26 的老做法，留作退路）
                 */
                int shiftAt = 477;
                (void)PE_parse_boot_argn("mtkvtshift", &shiftAt, sizeof(shiftAt));
                if (shiftAt < 0 || shiftAt > 782)
                    shiftAt = 477;
                /*
                 * 0.5.32：位移只在前半段成立。
                 *
                 * 实测两条锚点（都是运行期证据，不是推断）：
                 *   27 的 484 被调 17 次、supnum=41  → 27:484 = 我们:485（信道）
                 *   27 的 608 被调 31 次，带的负载是 110 个信道 + flags 的
                 *   扫描请求，而我们 609 是 setWCL_ASSOCIATE（assoc=31 正好对上）
                 *   → 27:608 = 我们:608 setWCL_SCAN_REQ，不是 609。
                 * 也就是 27 在 485..608 之间又插了一格，把 477 那一格的差值
                 * 抵掉了；从 608 起两边是 1:1 的。
                 * 目前整段 +1 的结果就是：**27 每次请求扫描，都落进关联解码器**
                 * 被拒（joinFail 全中），机场d 于是反复重试、永远不取结果。
                 *
                 * 0.5.33：默认值就是 608，不再依赖 boot-arg。
                 *
                 * 0.5.32 把 608 写进 NVRAM，结果这次启动 boot-args 里根本没有
                 * mtkvtbase —— OpenCore 的 config.plist 里有 NVRAM/Add/boot-args，
                 * 每次开机都会把它写回去，覆盖掉手工 nvram 设置。所以 0.5.32
                 * 实际跑的还是整段 +1，计数与 0.5.31 一模一样（608:27 assoc=27）。
                 *
                 * 那一轮的 trace 反而把 608 是 1:1 钉死了：
                 *   608:27 = SCAN_REQ（27 次扫描请求）
                 *   612:21 = SET_SCAN_HOME_AWAY_TIME（21 次扫描驻留配置）
                 * 27 先配驻留时间再发请求，只有 608..612 都是 1:1 才说得通。
                 * mtkvtbase 仍保留，方便以后试别的分段点。
                 */
                int base27 = 608;
                (void)PE_parse_boot_argn("mtkvtbase", &base27, sizeof(base27));
                if (base27 < 0 || base27 > 782)
                    base27 = 608;
                if (lvl == 1) {
                    /*
                     * 0.6.44：按名字修表，取代 0.5.30 的常量位移。
                     *
                     * 常量位移治不好（2026-12-09 实测 + RTW89 真值反推）：
                     * 我方手写头比 27 真实类少了若干方法，虚表被"压缩"，
                     * 偏移在 -1..-4 之间漂移。点网络时 27 依次调
                     *   setWCL_SCAN_ABORT(603) / getWCL_CHANNELS_INFO(535) /
                     *   getHW_SUPPORTED_CHANNELS(503) / setCIPHER_KEY(556)
                     * 全部落到签名不同的邻居函数上，按错误结构写调用者缓冲，
                     * 内核态无日志冻结。
                     *
                     * 修法：先 1:1 拷贝（<477 与 >=621 这两段本来是对的），
                     * 再按 kMtkVtSlotFix[] 把"27 的槽 R"改指"我方同名方法"，
                     * 最后把压缩区里我方确实没有的槽（500-502/532/553-555）
                     * 指向 mtk_vt_stub —— 它只返回 kIOReturnUnsupported，
                     * 绝不触碰任何缓冲。
                     */
                    memcpy(nb + 2, ovt, cp * sizeof(uintptr_t));
                    unsigned fixedN = 0, stubN = 0;
                    const size_t nfix = sizeof(kMtkVtSlotFix) / sizeof(kMtkVtSlotFix[0]);
                    for (size_t k = 0; k < nfix; ++k) {
                        unsigned R = kMtkVtSlotFix[k].realSlot;
                        unsigned O = kMtkVtSlotFix[k].ourSlot;
                        if (R < cp && O < vtwords) {
                            nb[2 + R] = ovt[O];
                            ++fixedN;
                        }
                    }
                    const size_t nstub = sizeof(kMtkVtStubSlots) / sizeof(kMtkVtStubSlots[0]);
                    for (size_t k = 0; k < nstub; ++k) {
                        unsigned R = kMtkVtStubSlots[k];
                        if (R != 0 && R < cp) {
                            nb[2 + R] = (uintptr_t)mtk_vt_stub;
                            ++stubN;
                        }
                    }
                    XYLog("[SPV29] name-based vtswap fixed=%u stubbed=%u cp=%zu\n",
                          fixedN, stubN, cp);
                    setProperty("SPV29Fixed", (UInt64)fixedN, 32);
                    setProperty("SPV29Stubbed", (UInt64)stubN, 32);
                } else if (lvl == 4) {
                    /* 0.5.30 的旧做法（常量位移），仅留作对照/回退 */
                    for (size_t i = 0; i < cp; ++i) {
                        size_t src;
                        if (i >= (size_t)shiftAt && (base27 == 0 || i < (size_t)base27))
                            src = i + 1;
                        else
                            src = i;
                        nb[2 + i] = (src < vtwords) ? ovt[src]
                                                    : (uintptr_t)mtk_vt_stub;
                    }
                } else {
                    memcpy(nb + 2, ovt, cp * sizeof(uintptr_t));
                    if (lvl == 3)
                        nb[2 + 484] = ovt[485];
                }
                /*
                 * 0.6.5：槽 531 是硬锚点，必须 1:1，不能参与位移。
                 *
                 * 运行期证据（不是推断）：SimpleMtkWlanVtMap 把"27 的第 N 格
                 * 实际落到我们哪个函数"整表打了出来，本轮实测：
                 *     529 -> getWCL_LOW_LATENCY_INFO
                 *     530 -> getWCL_BSS_INFO
                 *     531 -> getWCL_TRAFFIC_COUNTERS   <-- 错位了
                 * 而 Apple 的 0x1b1 handler（静态 0x1f6aad1）反汇编是干净的
                 * `mov rax,[r14]; mov rax,[rax+0x1098]; jmp rax`，
                 * 0x1098 = 531*8 —— 它要的就是"我们表里的 531"。
                 *
                 * 也就是说 27 的 531 号 = 我们的 531 号（WCL BSS_INFO），
                 * 位移在这一格必须已经归零；可当前 base27=608，把 531 也
                 * 位移成 ovt[532]，于是 Apple 拿到的是 traffic counters 的
                 * 返回值：bsi5=0、0x1b1 报错、airportd 关联成功后立刻放弃。
                 * 这与实测（g433=2、bsi5=0、join=2 后无 link）完全自洽。
                 *
                 * 只改这一格：其余位移保持原样，避免牵动 484（信道，已实测有效）。
                 */
                /* 0.6.44：这条只对旧的常量位移档（lvl==4）有意义。
                 * lvl==1 是按名字修表，531 已经被 kMtkVtSlotFix 正确指到
                 * 我方 getWCL_BSS_INFO(530)，这里再强制 ovt[531] 会把它改坏。 */
                if (lvl == 4 && cp > 531)
                    nb[2 + 531] = ovt[531];
                XYLog("[SPV27] lvl=%d shiftAt=%d base=%d v484=%p -> %p v608=%p -> %p\n",
                      lvl, shiftAt, base27, (void *)ovt[484], (void *)nb[2 + 484],
                      (void *)ovt[608], (void *)nb[2 + 608]);
                XYLog("[SPV28] v531 %p -> %p (ovt531=%p, forced 1:1)\n",
                      (void *)ovt[532], (void *)nb[2 + 531], (void *)ovt[531]);
                mtk_p_vt484fix = nb[2 + 484];
                mtk_p_vtlen = (unsigned)cp;
                /*
                 * 0.5.29：全槽位追踪（boot-arg mtkvtrace=1）。
                 *
                 * 目的：27 的前台扫描既不走 legacy setSCAN_REQ（sset=0），
                 * 也不走 WCL case 0（c0=0），ioctl 闸门位图里也没有 cmd 10。
                 * 与其继续猜"扫描是第几号槽"，不如把整张表换成 800 个透传
                 * 蹦床：每个蹦床把槽号记一次账，再原样 jmp 到 g_mtk_real[slot]。
                 * 行为与现在完全一致（所以一定能开机），但扫一次之后就能拿到
                 * "27 到底摸了哪几格"的完整清单。
                 *
                 * 必须在 484 已经补好之后再取基线，否则透传会把 484 的修复
                 * 覆盖掉，信道又会退回去。
                 */
                {
                    int tr = 0;
                    (void)PE_parse_boot_argn("mtkvtrace", &tr, sizeof(tr));
                    if (tr > 0 && cp > 0) {
                        unsigned n = (cp > 800) ? 800 : (unsigned)cp;
                        for (unsigned k = 0; k < n; ++k)
                            g_mtk_real[k] = nb[2 + k];
                        for (unsigned k = 0; k < n; ++k)
                            nb[2 + k] = (uintptr_t)mtk_tr_table[k];
                        mtk_p_vttrace = n;
                        XYLog("[SPVT] trace armed slots=%u\n", n);
                    }
                }
                /*
                 * 0.5.61：把 27 槽号 460..620 的落点记成"相对 mtk_vt_stub 的偏移"。
                 * 运行期地址会被 KASLR 平移，但两者同属 __TEXT，差值在盘上是常量；
                 * 拿这个差值回 nm 里对照，就能一句话钉死"27 的第 N 格到底是
                 * 我们的哪个函数"，不必再靠 boot-arg 反复试位移。
                 * 注意：这里必须在 trace 换表之后取，取到的才是真正会被执行的落点。
                 */
                if (cp > 620) {
                    for (int k = 460; k <= 620; ++k) {
                        /* trace 已换表时 nb[] 是蹦床，真值在 g_mtk_real[] 里 */
                        uintptr_t dst = mtk_p_vttrace ? g_mtk_real[k] : nb[2 + k];
                        g_mtk_vtmap[k - 460] = dst
                            ? (unsigned long)(dst - (uintptr_t)mtk_vt_stub) : 0;
                    }
                }
                XYLog("[SPV26] vt words=%lu copied=%lu slab=%p stub=%p\n",
                      (unsigned long)vtwords, (unsigned long)cp,
                      (void *)raw, (void *)mtk_vt_stub);
                XYLog("[SPV26] slot484 %p -> %p (lvl=%d) vptr %p -> %p\n",
                      (void *)ovt[484], (void *)nb[2 + 484], lvl,
                      (void *)ovt, (void *)(nb + 2));
                *reinterpret_cast<uintptr_t **>(this) = nb + 2;
                XYLog("[SPV26] vptr swapped, still alive\n");
            }
        }
    }
    XYLog("[SP5] native init: all steps ready\n");
#endif
    return ret;
}

//ifnet_t AirportItlwmSkywalkInterface::
//getBSDInterface()
//{
//    if (instance->bsdInterface)
//        return instance->bsdInterface->getIfnet();
//    return NULL;
//}

IOReturn AirportItlwmSkywalkInterface::
getSSID(struct apple80211_ssid_data *sd)
{
    struct ieee80211com * ic = fHalService->get80211Controller();
    mtk_p_rule_hit(2);   /* MTK_P_RULE_SSID */
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(sd, 0, sizeof(*sd));
        sd->version = APPLE80211_VERSION;
#ifdef AIRPORT_WCL
        /*
         * 0.6.24：ni_esslen 从来没有被赋值（节点是照 WCL join 请求建的），
         * 所以这里原本恒返回 ssid_len=0。补一条退路：节点为空时用
         * ic_des_essid —— beginWCLJoin 已经把 WCL 请求里的 SSID 抄在那儿。
         */
        unsigned slen = ic->ic_bss->ni_esslen;
        const uint8_t *ssrc = ic->ic_bss->ni_essid;
        if (slen == 0 || slen > IEEE80211_NWID_LEN) {
            slen = ic->ic_des_esslen;
            ssrc = ic->ic_des_essid;
        }
        if (slen > sizeof(sd->ssid_bytes))
            slen = sizeof(sd->ssid_bytes);
        sd->ssid_len = slen;
        if (slen)
            memcpy(sd->ssid_bytes, ssrc, slen);
#else
        memcpy(sd->ssid_bytes, ic->ic_des_essid, strlen((const char*)ic->ic_des_essid));
        sd->ssid_len = (uint32_t)strlen((const char*)ic->ic_des_essid);
#endif
        mtk_p_rule_result(2, (unsigned long)sd->ssid_len);
        mtk_ssid_get++;
        if (sd->ssid_len)
            mtk_ssid_get_ok++;
        return kIOReturnSuccess;
    }
    /*
     * 0.6.32：同 getBSSID，状态刚离开 RUN 时也照实给 SSID（优先 ic_des）。
     */
    {
        mtk_ssid_get++;
        unsigned slen = ic->ic_des_esslen;
        if (slen > 0 && slen <= IEEE80211_NWID_LEN) {
            memset(sd, 0, sizeof(*sd));
            sd->version = APPLE80211_VERSION;
            if (slen > sizeof(sd->ssid_bytes))
                slen = sizeof(sd->ssid_bytes);
            sd->ssid_len = slen;
            memcpy(sd->ssid_bytes, ic->ic_des_essid, slen);
            mtk_ssid_get_ok++;
            return kIOReturnSuccess;
        }
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getAUTH_TYPE(struct apple80211_authtype_data *ad)
{
    ad->version = APPLE80211_VERSION;
    ad->authtype_lower = current_authtype_lower;
    ad->authtype_upper = current_authtype_upper;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setAUTH_TYPE(struct apple80211_authtype_data *ad)
{
    current_authtype_lower = ad->authtype_lower;
    current_authtype_upper = ad->authtype_upper;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setCIPHER_KEY(struct apple80211_key *key)
{
	mtk_slot_note(556);
#ifdef AIRPORT_WCL
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(8), key);
#else

    XYLog("%s\n", __FUNCTION__);
    const char* keydump = hexdump(key->key, key->key_len);
    const char* rscdump = hexdump(key->key_rsc, key->key_rsc_len);
    const char* eadump = hexdump(key->key_ea.octet, APPLE80211_ADDR_LEN);
    static_assert(__offsetof(struct apple80211_key, key_ea) == 92, "struct corrupted");
    static_assert(__offsetof(struct apple80211_key, key_rsc_len) == 80, "struct corrupted");
    static_assert(__offsetof(struct apple80211_key, wowl_kck_len) == 100, "struct corrupted");
    static_assert(__offsetof(struct apple80211_key, wowl_kek_len) == 120, "struct corrupted");
    static_assert(__offsetof(struct apple80211_key, wowl_kck_key) == 104, "struct corrupted");
    if (keydump && rscdump && eadump)
        XYLog("Set key request: len=%d cipher_type=%d flags=%d index=%d key=%s rsc_len=%d rsc=%s ea=%s\n",
              key->key_len, key->key_cipher_type, key->key_flags, key->key_index, keydump, key->key_rsc_len, rscdump, eadump);
    else
        XYLog("Set key request, but failed to allocate memory for hexdump\n");
    
    if (keydump)
        IOFree((void*)keydump, 3 * key->key_len + 1);
    if (rscdump)
        IOFree((void*)rscdump, 3 * key->key_rsc_len + 1);
    if (eadump)
        IOFree((void*)eadump, 3 * APPLE80211_ADDR_LEN + 1);
    
    switch (key->key_cipher_type) {
        case APPLE80211_CIPHER_NONE:
            // clear existing key
//            XYLog("Setting NONE key is not supported\n");
            break;
        case APPLE80211_CIPHER_WEP_40:
        case APPLE80211_CIPHER_WEP_104:
            XYLog("Setting WEP key %d is not supported\n", key->key_index);
            break;
        case APPLE80211_CIPHER_TKIP:
        case APPLE80211_CIPHER_AES_OCB:
        case APPLE80211_CIPHER_AES_CCM:
            switch (key->key_flags) {
                case 4: // PTK
                    setPTK(key->key, key->key_len);
                    break;
                case 0: // GTK
                    setGTK(key->key, key->key_len, key->key_index, key->key_rsc);
                    break;
            }
            break;
        case APPLE80211_CIPHER_PMK:
            XYLog("Setting WPA PMK is not supported\n");
            break;
        case APPLE80211_CIPHER_MSK:
            XYLog("Setting MSK\n");
            ieee80211_pmksa_add(fHalService->get80211Controller(), IEEE80211_AKM_8021X,
                                fHalService->get80211Controller()->ic_bss->ni_macaddr, key->key, 0);
            break;
        case APPLE80211_CIPHER_PMKSA:
            XYLog("Setting WPA PMKSA\n");
            ieee80211_pmksa_add(fHalService->get80211Controller(), IEEE80211_AKM_8021X,
                                fHalService->get80211Controller()->ic_bss->ni_macaddr, key->key, 0);
            break;
    }
    //fInterface->postMessage(APPLE80211_M_CIPHER_KEY_CHANGED);
    return kIOReturnSuccess;
#endif
}

IOReturn AirportItlwmSkywalkInterface::
getPHY_MODE(struct apple80211_phymode_data *pd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    struct ieee80211_node *ni = ic->ic_bss;
    
    pd->version = APPLE80211_VERSION;
    pd->phy_mode = APPLE80211_MODE_11A
    | APPLE80211_MODE_11B
    | APPLE80211_MODE_11G
    | APPLE80211_MODE_11N;
    
    if (ic->ic_flags & IEEE80211_F_VHTON)
        pd->phy_mode |= APPLE80211_MODE_11AC;
    
    if (ic->ic_flags & IEEE80211_F_HEON)
        pd->phy_mode |= APPLE80211_MODE_11AX;

    /*
     * 0.4.62：当前生效的 PHY 直接看关联结果，而不是看 ic_curmode。
     *
     * 原来走 switch(ic_curmode)，而这一版驱动的 ic_curmode 在关联后是
     * IEEE80211_MODE_AUTO，于是永远报 APPLE80211_MODE_AUTO —— 系统信息里
     * 就显示不出 802.11ax，看起来像"只支持 Wi-Fi 5"。真正的依据是 BSS 节点
     * 的协商标志：HE 协商成功才算 11ax，其次 VHT、HT。
     */
    pd->active_phy_mode = APPLE80211_MODE_AUTO;
    if (ic->ic_state == IEEE80211_S_RUN && ni != NULL) {
        if ((ni->ni_flags & IEEE80211_NODE_HE) &&
            (ic->ic_flags & IEEE80211_F_HEON))
            pd->active_phy_mode = APPLE80211_MODE_11AX;
        else if ((ni->ni_flags & IEEE80211_NODE_VHT) &&
            (ic->ic_flags & IEEE80211_F_VHTON))
            pd->active_phy_mode = APPLE80211_MODE_11AC;
        else if (ni->ni_flags & IEEE80211_NODE_HT)
            pd->active_phy_mode = APPLE80211_MODE_11N;
        else if (ni->ni_chan != NULL &&
            IEEE80211_IS_CHAN_2GHZ(ni->ni_chan))
            pd->active_phy_mode = APPLE80211_MODE_11G;
        else
            pd->active_phy_mode = APPLE80211_MODE_11A;
    } else {
        switch (ic->ic_curmode) {
            case IEEE80211_MODE_11A:
                pd->active_phy_mode = APPLE80211_MODE_11A;
                break;
            case IEEE80211_MODE_11B:
                pd->active_phy_mode = APPLE80211_MODE_11B;
                break;
            case IEEE80211_MODE_11G:
                pd->active_phy_mode = APPLE80211_MODE_11G;
                break;
            case IEEE80211_MODE_11N:
                pd->active_phy_mode = APPLE80211_MODE_11N;
                break;
            case IEEE80211_MODE_11AC:
                pd->active_phy_mode = APPLE80211_MODE_11AC;
                break;
            case IEEE80211_MODE_11AX:
                pd->active_phy_mode = APPLE80211_MODE_11AX;
                break;
            default:
                pd->active_phy_mode = APPLE80211_MODE_AUTO;
                break;
        }
    }

    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getCHANNEL(struct apple80211_channel_data *cd)
{
    struct ieee80211com * ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(cd, 0, sizeof(apple80211_channel_data));
        cd->version = APPLE80211_VERSION;
        cd->channel.version = APPLE80211_VERSION;
        cd->channel.channel = ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);
        cd->channel.flags = ieeeChanFlag2apple(ic->ic_bss->ni_chan->ic_flags, ic->ic_bss->ni_chw);
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getSTATE(struct apple80211_state_data *sd)
{
    memset(sd, 0, sizeof(*sd));
    sd->version = APPLE80211_VERSION;
    sd->state = fHalService->get80211Controller()->ic_state;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getMCS_INDEX_SET(struct apple80211_mcs_index_set_data *ad)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(ad, 0, sizeof(*ad));
        ad->version = APPLE80211_VERSION;
        size_t size = min(ARRAY_SIZE(ic->ic_bss->ni_rxmcs), ARRAY_SIZE(ad->mcs_set_map));
        for (int i = 0; i < size; i++)
            ad->mcs_set_map[i] = ic->ic_bss->ni_rxmcs[i];
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getVHT_MCS_INDEX_SET(struct apple80211_vht_mcs_index_set_data *data)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_bss == NULL || ic->ic_curmode != IEEE80211_MODE_11AC) {
        return kIOReturnError;
    }
    memset(data, 0, sizeof(struct apple80211_vht_mcs_index_set_data));
    data->version = APPLE80211_VERSION;
    data->mcs_map = ic->ic_bss->ni_vht_mcsinfo.tx_mcs_map;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getMCS_VHT(struct apple80211_mcs_vht_data *data)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_bss == NULL || ic->ic_curmode != IEEE80211_MODE_11AC) {
        return kIOReturnError;
    }
    memset(data, 0, sizeof(struct apple80211_mcs_vht_data));
    data->version = APPLE80211_VERSION;
    data->guard_interval = (ieee80211_node_supports_vht_sgi80(ic->ic_bss) || ieee80211_node_supports_vht_sgi160(ic->ic_bss)) ? APPLE80211_GI_SHORT : APPLE80211_GI_LONG;
    data->index = ic->ic_bss->ni_txmcs;
    data->nss = fHalService->getDriverInfo()->getTxNSS();
    switch (ic->ic_bss->ni_chw) {
        case IEEE80211_CHAN_WIDTH_40:
            data->bw = 40;
            break;
        case IEEE80211_CHAN_WIDTH_80:
            data->bw = 80;
            break;
        case IEEE80211_CHAN_WIDTH_80P80:
        case IEEE80211_CHAN_WIDTH_160:
            data->bw = 160;
            break;
            
        default:
            data->bw = 20;
            break;
    }
    return kIOReturnSuccess;
}

/*
 * 0.4.64：HE 单流标称速率表（0.1 Mbps 为单位，0.8 µs GI）。
 *
 * 系统信息里的“Transmit Rate”来自 getRATE()，而 HE 分支原来直接读
 * ni_he_txrate_kbps —— net80211 里这个字段只被 memset 成 0，从来没有赋值，
 * 所以面板永远显示 0。这里按“协商带宽 + MCS + NSS”算标称 PHY 速率兜底，
 * 只用于上报，不参与真正的发送参数选择。
 */
static const uint16_t mwx_he_rate_1ss[4][12] = {
    /* 20 MHz */ {  86, 172, 259, 344,  516,  688,  774,  860, 1032, 1147,  1290, 1434 },
    /* 40 MHz */ { 172, 344, 516, 688, 1032, 1376, 1549, 1721, 2065, 2294,  2581, 2868 },
    /* 80 MHz */ { 360, 721,1081,1441, 2162, 2882, 3243, 3603, 4324, 4804,  5404, 6004 },
    /*160 MHz */ { 721,1441,2162,2882, 4324, 5765, 6485, 7206, 8647, 9607, 10809,12009 },
};

static int
mwx_chw_to_idx(uint8_t chw)
{
    switch (chw) {
    case IEEE80211_CHAN_WIDTH_40:    return 1;
    case IEEE80211_CHAN_WIDTH_80:    return 2;
    case IEEE80211_CHAN_WIDTH_80P80:
    case IEEE80211_CHAN_WIDTH_160:   return 3;
    default:                         return 0;
    }
}

/* 返回 kbps；mcs <= 0 时按 MCS11 处理，nss 至少 1。 */
static uint32_t
mwx_he_nominal_kbps(struct ieee80211_node *ni, int nss)
{
    int mcs = ni->ni_txmcs;

    /*
     * 0.4.65：本移植里 mira 只覆盖 legacy/HT/VHT，HE 走固件固定档，
     * 所以 ni_txmcs 一直是 0。按 MCS0 报会得到 72 Mbps 这种明显失真的值，
     * 这里按 MCS11 兜底 —— "Transmit Rate" 本来就是标称 PHY 速率。
     */
    if (mcs <= 0 || mcs > 11)
        mcs = 11;
    if (nss < 1)
        nss = 1;
    if (nss > 2)            /* MT7922 只有 2 条流 */
        nss = 2;
    return (uint32_t)mwx_he_rate_1ss[mwx_chw_to_idx(ni->ni_chw)][mcs] * 100 * nss;
}

/*
 * 0.4.64：把链路参数补到接口对象上。
 *
 * IO80211Family 写的 IO80211ChannelBandwidth 一直是 20（它是从扫描阶段的
 * 邻居节点算的，那时 ni_chw 还没解析出来），所以控制中心/面板看到的宽度不对。
 * 关联之后这里用 BSS 的真实 ni_chw 重写一遍。
 */
void
mwx_publish_link_props(IOService *iface, struct ieee80211com *ic, int nss)
{
    struct ieee80211_node *ni = ic->ic_bss;
    int bw = 20;

    if (iface == NULL || ni == NULL)
        return;

    switch (ni->ni_chw) {
    case IEEE80211_CHAN_WIDTH_40:  bw = 40;  break;
    case IEEE80211_CHAN_WIDTH_80:  bw = 80;  break;
    case IEEE80211_CHAN_WIDTH_80P80:
    case IEEE80211_CHAN_WIDTH_160: bw = 160; break;
    default:                       bw = 20;  break;
    }

    iface->setProperty("IO80211Channel",
        (UInt64)ieee80211_chan2ieee(ic, ni->ni_chan), 32);
    iface->setProperty("IO80211ChannelBandwidth", (UInt64)bw, 32);

    /* SP37：装完直接核对这几项，不用再挖 ioreg 树 */
    static uint32_t s_pub_count;    /* 0.4.65：用来判断属性是否被系统覆盖 */
    iface->setProperty("SP37Pub", (UInt64)++s_pub_count, 32);
    iface->setProperty("SP37Chw", (UInt64)ni->ni_chw, 8);
    iface->setProperty("SP37TxKbps",
        (UInt64)((ni->ni_flags & IEEE80211_NODE_HE) ?
                 mwx_he_nominal_kbps(ni, nss) : 0), 32);
    iface->setProperty("SP37RsnOn",
        (UInt64)((ic->ic_flags & IEEE80211_F_RSNON) ? 1 : 0), 8);
    iface->setProperty("SP37RsnIeLen",
        (UInt64)(ni->ni_rsnie ? (uint32_t)ni->ni_rsnie[1] + 2 : 0), 16);
}

IOReturn AirportItlwmSkywalkInterface::
getRATE_SET(struct apple80211_rate_set_data *ad)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(ad, 0, sizeof(*ad));
        ad->version = APPLE80211_VERSION;
        ad->num_rates = ic->ic_bss->ni_rates.rs_nrates;
        size_t size = min(ic->ic_bss->ni_rates.rs_nrates, ARRAY_SIZE(ad->rates));
        for (int i=0; i < size; i++) {
#ifdef AIRPORT_WCL
            struct apple80211_rate &apple_rate = ad->rates[i];
#else
            struct apple80211_rate apple_rate = ad->rates[i];
#endif
            apple_rate.version = APPLE80211_VERSION;
            apple_rate.rate = ic->ic_bss->ni_rates.rs_rates[i];
            apple_rate.flags = 0;
        }
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getOP_MODE(struct apple80211_opmode_data *od)
{
    mtk_p_rule_hit(1);   /* MTK_P_RULE_OPMODE */
    od->version = APPLE80211_VERSION;
    od->op_mode = APPLE80211_M_STA;
    mtk_p_rule_result(1, APPLE80211_M_STA);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getTXPOWER(struct apple80211_txpower_data *txd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(txd, 0, sizeof(*txd));
        txd->version = APPLE80211_VERSION;
        txd->txpower = ic->ic_txpower;
        txd->txpower_unit = APPLE80211_UNIT_PERCENT;
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getRATE(struct apple80211_rate_data *rd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_bss == NULL)
        return 6;
    int nss;
    int sgi;
    int index = 0;
    if (ic->ic_state == IEEE80211_S_RUN) {
        /*
         * 0.4.66：面板每次查速率都会走到这里，顺手把带宽/信道属性再写一遍。
         * 只在关联时写一次的话，会被 IO80211Family 覆盖回扫描阶段的 20MHz。
         */
        mwx_publish_link_props(this, ic,
            fHalService->getDriverInfo()->getTxNSS());
        memset(rd, 0, sizeof(*rd));
        rd->version = APPLE80211_VERSION;
        rd->num_radios = 1;
        sgi = ieee80211_node_supports_sgi(ic->ic_bss);
        if (ic->ic_bss->ni_flags & IEEE80211_NODE_HE) {
            /*
             * 0.4.64：ni_he_txrate_kbps 在 net80211 里从未被赋值（恒 0），
             * 固件也没有把当前 HE SU 速率回灌进来，所以先取其值，
             * 为 0 时按协商参数算标称速率，至少让面板显示真实量级。
             */
            uint32_t kbps = ic->ic_bss->ni_he_txrate_kbps;

            if (kbps == 0)
                kbps = mwx_he_nominal_kbps(ic->ic_bss,
                    fHalService->getDriverInfo()->getTxNSS());
            rd->rate[0] = kbps / 1000;
        } else if (ic->ic_curmode == IEEE80211_MODE_11AC) {
            if (sgi)
                index += 1;
            nss = fHalService->getDriverInfo()->getTxNSS();
            switch (ic->ic_bss->ni_chw) {
                case IEEE80211_CHAN_WIDTH_40:
                    index += 4;
                    break;
                case IEEE80211_CHAN_WIDTH_80:
                    index += 8;
                    break;
                case IEEE80211_CHAN_WIDTH_80P80:
                case IEEE80211_CHAN_WIDTH_160:
                    index += 12;
                    break;

                default:
                    break;
            }
            index += 2 * (nss - 1);
            const struct ieee80211_vht_rateset *rs = &ieee80211_std_ratesets_11ac[index];
            rd->rate[0] = rs->rates[ic->ic_bss->ni_txmcs % rs->nrates] / 2;
        } else if (ic->ic_curmode == IEEE80211_MODE_11N) {
            int is_40mhz = ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_40;
            if (sgi)
                index += 1;
            if (is_40mhz)
                index += (IEEE80211_HT_RATESET_MIMO4_SGI + 1);
            index += (ic->ic_bss->ni_txmcs / 16);
            nss = ic->ic_bss->ni_txmcs / 8 + 1;
            index += 2 * (nss - 1);
            rd->rate[0] = ieee80211_std_ratesets_11n[index].rates[ic->ic_bss->ni_txmcs % 8] / 2;
        } else
            rd->rate[0] = ic->ic_bss->ni_rates.rs_rates[ic->ic_bss->ni_txrate];
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getBSSID(struct apple80211_bssid_data *bd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    mtk_p_rule_hit(3);   /* MTK_P_RULE_BSSID */
    extern unsigned long mtk_bssinfo_hits[6];
    extern unsigned long mtk_bssinfo_rc[6];
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(bd, 0, sizeof(*bd));
        bd->version = APPLE80211_VERSION;
        memcpy(bd->bssid.octet, ic->ic_bss->ni_bssid, APPLE80211_ADDR_LEN);
        mtk_p_rule_result(3, 1);
        mtk_bssid_ok++;
        if (++mtk_bssinfo_hits[0] <= 6) {
            mtk_bssinfo_rc[0] = (unsigned long)kIOReturnSuccess;
            XYLog("[SP58] getBSSID ok bssid=%s\n", ether_sprintf(ic->ic_bss->ni_bssid));
        }
        return kIOReturnSuccess;
    }
    /*
     * 0.6.32：状态暂时离开 RUN 时，别急着回 6。核在关联刚建立/切换的那几
     * 毫秒里就会来问 BSSID，回 6 它就记成 "Bssid address is null"。只要
     * 我方链路还活着、joinBSSID 又不全 0，就照实给。
     */
    {
        bool any = false;
        for (int i = 0; i < IEEE80211_ADDR_LEN; i++)
            if (joinBSSID[i]) { any = true; break; }
        if (any && mtk_ni_bssid_fix > 0) {
            memset(bd, 0, sizeof(*bd));
            bd->version = APPLE80211_VERSION;
            memcpy(bd->bssid.octet, joinBSSID, APPLE80211_ADDR_LEN);
            mtk_bssid_miss++;
            if (++mtk_bssinfo_hits[0] <= 6) {
                mtk_bssinfo_rc[0] = (unsigned long)kIOReturnSuccess;
                XYLog("[SP58] getBSSID fallback state=%d bssid=%s\n",
                      ic->ic_state, ether_sprintf(joinBSSID));
            }
            return kIOReturnSuccess;
        }
    }
    mtk_bssid_miss++;
    if (++mtk_bssinfo_hits[0] <= 6) {
        mtk_bssinfo_rc[0] = 6;
        XYLog("[SP58] getBSSID miss state=%d\n", ic->ic_state);
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getRSSI(struct apple80211_rssi_data *rd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(rd, 0, sizeof(*rd));
        rd->num_radios = 1;
        rd->rssi_unit = APPLE80211_UNIT_DBM;
        rd->rssi[0] = rd->aggregate_rssi
        = rd->rssi_ext[0]
        = rd->aggregate_rssi_ext
        = -(0 - MWX_MIN_DBM - ic->ic_bss->ni_rssi);
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getRSN_IE(struct apple80211_rsn_ie_data *data)
{
	mtk_slot_note(536);
#ifdef AIRPORT_WCL
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(10), data);
#elif defined(USE_APPLE_SUPPLICANT)
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_bss == NULL || ic->ic_bss->ni_rsnie == NULL) {
        return kIOReturnError;
    }
    data->version = APPLE80211_VERSION;
    if (ic->ic_rsn_ie_override[1] > 0) {
        data->len = 2 + ic->ic_rsn_ie_override[1];
        memcpy(data->ie, ic->ic_rsn_ie_override, data->len);
    }
    else {
        data->len = 2 + ic->ic_bss->ni_rsnie[1];
        memcpy(data->ie, ic->ic_bss->ni_rsnie, data->len);
    }
    return kIOReturnSuccess;
#else
    return kIOReturnUnsupported;
#endif
}

IOReturn AirportItlwmSkywalkInterface::
setRSN_IE(struct apple80211_rsn_ie_data *data)
{
	mtk_slot_note(614);
#ifdef AIRPORT_WCL
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(9), data);
#elif defined(USE_APPLE_SUPPLICANT)
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (!data)
        return kIOReturnError;
    static_assert(sizeof(ic->ic_rsn_ie_override) == APPLE80211_MAX_RSN_IE_LEN, "Max RSN IE length mismatch");
    memcpy(ic->ic_rsn_ie_override, data->ie, APPLE80211_MAX_RSN_IE_LEN);
    if (ic->ic_state == IEEE80211_S_RUN && ic->ic_bss != nullptr)
        ieee80211_save_ie(data->ie, &ic->ic_bss->ni_rsnie);
    return kIOReturnSuccess;
#else
    return kIOReturnUnsupported;
#endif
}

IOReturn AirportItlwmSkywalkInterface::
getAP_IE_LIST(struct apple80211_ap_ie_data *data)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (!data)
        return kIOReturnError;
    if (ic->ic_bss == NULL || ic->ic_bss->ni_rsnie_tlv == NULL || ic->ic_bss->ni_rsnie_tlv_len == 0 || ic->ic_bss->ni_rsnie_tlv_len > data->len || ic->ic_bss->ni_rsnie_tlv_len > 1024)
        return kIOReturnError;
    data->version = APPLE80211_VERSION;
    data->len = ic->ic_bss->ni_rsnie_tlv_len;
    memcpy(data->ie_data, ic->ic_bss->ni_rsnie_tlv, data->len);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getNOISE(struct apple80211_noise_data *nd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state == IEEE80211_S_RUN) {
        memset(nd, 0, sizeof(*nd));
        nd->version = APPLE80211_VERSION;
        nd->num_radios = 1;
        nd->noise[0]
        = nd->aggregate_noise = -fHalService->getDriverInfo()->getBSSNoise();
        nd->noise_unit = APPLE80211_UNIT_DBM;
        return kIOReturnSuccess;
    }
    return 6;
}

IOReturn AirportItlwmSkywalkInterface::
getPOWERSAVE(struct apple80211_powersave_data *pd)
{
    pd->version = APPLE80211_VERSION;
    pd->powersave_level = APPLE80211_POWERSAVE_MODE_DISABLED;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getNSS(struct apple80211_nss_data *data)
{
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->nss = fHalService->getDriverInfo()->getTxNSS();
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setASSOCIATE(struct apple80211_assoc_data *ad)
{
    XYLog("%s [%s] mode=%d ad_auth_lower=%d ad_auth_upper=%d rsn_ie_len=%d%s%s%s%s%s%s%s\n", __FUNCTION__, ad->ad_ssid, ad->ad_mode, ad->ad_auth_lower, ad->ad_auth_upper, ad->ad_rsn_ie_len,
          (ad->ad_flags & 2) ? ", Instant Hotspot" : "",
          (ad->ad_flags & 4) ? ", Auto Instant Hotspot" : "",
          (ad->ad_rsn_ie[APPLE80211_MAX_RSN_IE_LEN] & 1) ? ", don't disassociate" : "",
          (ad->ad_rsn_ie[APPLE80211_MAX_RSN_IE_LEN] & 2) ? ", don't blacklist" : "",
          (ad->ad_rsn_ie[APPLE80211_MAX_RSN_IE_LEN] & 4) ? ", closed Network" : "",
          (ad->ad_rsn_ie[APPLE80211_MAX_RSN_IE_LEN] & 8) ? ", 802.1X" : "",
          (ad->ad_rsn_ie[APPLE80211_MAX_RSN_IE_LEN] & 0x20) ? ", force BSSID" : "");
    
    struct apple80211_rsn_ie_data rsn_ie_data;
    struct apple80211_authtype_data auth_type_data;
    struct ieee80211com *ic = fHalService->get80211Controller();

    if (!ad)
        return kIOReturnError;
    
    if (ic->ic_state < IEEE80211_S_SCAN)
        return kIOReturnSuccess;
    
    if (ic->ic_state == IEEE80211_S_ASSOC || ic->ic_state == IEEE80211_S_AUTH)
        return kIOReturnSuccess;

    if (ad->ad_mode != APPLE80211_AP_MODE_IBSS) {
        disassocIsVoluntary = false;
        auth_type_data.version = APPLE80211_VERSION;
        auth_type_data.authtype_upper = ad->ad_auth_upper;
        auth_type_data.authtype_lower = ad->ad_auth_lower;
        setAUTH_TYPE(&auth_type_data);
        rsn_ie_data.version = APPLE80211_VERSION;
        rsn_ie_data.len = ad->ad_rsn_ie[1] + 2;
        memcpy(rsn_ie_data.ie, ad->ad_rsn_ie, rsn_ie_data.len);
        setRSN_IE(&rsn_ie_data);

        associateSSID(ad->ad_ssid, ad->ad_ssid_len, ad->ad_bssid, ad->ad_auth_lower, ad->ad_auth_upper, ad->ad_key.key, ad->ad_key.key_len, ad->ad_key.key_index);
    }
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setDISASSOCIATE(struct apple80211_disassoc_data *ad)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211com *ic = fHalService->get80211Controller();

    if (ic->ic_state < IEEE80211_S_SCAN)
        return kIOReturnSuccess;
    
    if (ic->ic_state > IEEE80211_S_AUTH && ic->ic_bss != NULL)
        IEEE80211_SEND_MGMT(ic, ic->ic_bss, IEEE80211_FC0_SUBTYPE_DEAUTH, IEEE80211_REASON_AUTH_LEAVE);
    
    if (ic->ic_state == IEEE80211_S_ASSOC || ic->ic_state == IEEE80211_S_AUTH)
        return kIOReturnSuccess;
    
    disassocIsVoluntary = true;

    ieee80211_del_ess(ic, nullptr, 0, 1);
    ieee80211_deselect_ess(ic);
#ifdef USE_APPLE_SUPPLICANT
    ic->ic_rsn_ie_override[1] = 0;
#endif
    ic->ic_assoc_status = APPLE80211_STATUS_UNAVAILABLE;
    ic->ic_deauth_reason = APPLE80211_REASON_ASSOC_LEAVING;
    ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
    return kIOReturnSuccess;
}

/*
 * 0.5.22：27 的 ioctl 总闸门。
 *
 * 反汇编 __ZL21getSUPPORTED_CHANNELS @0xffffff8001f7eacb 得到的真实形状：
 *     routeIoctlToWcl(iface, 0xC02869C9, 27, buf, 0x12d8)
 *     cmp $0xE082280F,%eax        ; 只有“没有 WCL agent”才回落
 *     jne  return %eax            ; 其它错误原样上交
 *     callq *0xcf8(%vtable)       ; isCommandProhibited(iface, 27)
 *     testl %eax,%eax
 *     jne  return %eax            ; 非 0 = 禁止，直接返回
 *     safeMetaCast(iface, &IO80211InfraProtocol::gMetaClass)
 *     jmpq *0xf20(%vtable)        ; 真正的 handler（我们实现的那个）
 *
 * 基类实现对本驱动返回 6，于是 SUPPORTED_CHANNELS / OP_MODE 在到达我们
 * 之前就被判“禁止”：驱动程序侧 mtk_ch_sup_calls 一直是 0，airportd 拿到
 * 0 个信道后直接放弃扫描（Perform scan -> Completed scan duration=0.00s）。
 *
 * 我们就是这条链的最终实现者，拦自己没有意义：一律放行。
 * 计数记在 SimpleMtkWlanGate（gate=/last=/gate254=）上，重启后可直接验证。
 */
bool AirportItlwmSkywalkInterface::
isCommandProhibited(int command)
{
    ++mtk_p_gate;
    mtk_p_gate_last = (unsigned long)(unsigned)command;
    if (command >= 0 && command < 64)
        mtk_p_gate_bits |= (1UL << command);
    if (command >= 0 && command < 256)
        ++mtk_gate_hits[command];
    if (command == 0x1b1) {        /* 0.6.3：WCL BSS_INFO，直方图表外 */
        ++mtk_gate_433;
        /*
         * 0.6.4：这里必须分清"谁在问"。
         *
         * 0x1b1 的 handler（静态 0x1f6aad1）是：
         *   call [rax+0xcf8]           ; isCommandProhibited(this, 0x1b1)
         *   lea  rsi, &IO80211InfraProtocol::gMetaClass   ; 静态 0x21bcee0
         *   call OSMetaClassBase::safeMetaCast(rdi=this, rsi)
         *   jne  -> jmp [[this]+0x1098]  ; 槽 531 = getWCL_BSS_INFO
         * 注意 safeMetaCast 的第二个参数是**元类指针**（0xa54170 的符号就是
         * OSMetaClassBase::safeMetaCast(OSMetaClassBase*, OSMetaClass*)），
         * 判的是指针身份，不是类名字符串。
         *
         * 但闸门 415 不是只有这条链在用：legacy ioctl 路径同样会
         * `call [vt+0xcf8]` 之后跳别的槽。所以 g433>0 只证明"有人问过 433"，
         * 不证明问的人是 0x1b1 handler。区分办法只有取调用者返回地址：
         * 若它落在 0x1f6aaec（handler 里 call 的下一条），才是那条链。
         * 同时把 this / 虚表 / 链上元类 / Apple 的 gMetaClass 一起记下来，
         * 一次重启就能同时回答"进没进"和"指针等不等"。
         */
        unsigned long ra = (unsigned long)(uintptr_t)__builtin_return_address(0);
        int n = mtk_gate_433_n;
        bool dup = false;
        for (int i = 0; i < n; i++)
            if (mtk_gate_433_ra[i] == ra)
                dup = true;
        if (!dup && n < 2) {
            mtk_gate_433_self[n] = (unsigned long)(uintptr_t)this;
            mtk_gate_433_vt[n]   = (unsigned long)*reinterpret_cast<uintptr_t *>(this);
            mtk_gate_433_ra[n]   = ra;
            mtk_gate_433_n = n + 1;
            if (mtk_gate_433_gm == 0) {
                const OSMetaClass *mc = getMetaClass();
                const OSMetaClass *hit = nullptr;
                for (int k = 0; mc != nullptr && k < 12 && hit == nullptr; k++) {
                    const char *nm = mc->getClassName();
                    const char *want = "IO80211InfraProtocol";
                    if (nm != nullptr) {
                        int e = 0;
                        while (want[e] != 0 && nm[e] == want[e])
                            e++;
                        if (want[e] == 0 && nm[e] == 0)
                            hit = mc;
                    }
                    mc = mc->getSuperClass();
                }
                mtk_gate_433_mc = (unsigned long)(uintptr_t)hit;
                mtk_gate_433_gm = (unsigned long)(uintptr_t)&IO80211InfraProtocol::gMetaClass;
            }
        }
    }
    if (command == 254)
        ++mtk_p_gate254;
    return false;
}

/*
 * 0.5.23：把 27 挂在 iface->[0x120]->[0xd8] 的 WCL 派发对象摘掉（实验开关）。
 *
 * 0.5.22 的账本把问题钉死了：
 *   SimpleMtkWlanChan sup=0 ... wcl=1 wcllast=41
 *   SimpleMtkWlanRule vifrole=0/0  opmode=4/1
 * 而 airportd 那边同一时刻是：
 *   GET SUPP CHANNELS   err=6        （不是我们回的，我们一次没被调）
 *   GET VIRTUAL INTF ROLE err=-3903  （97 次全是这个）
 *   GET OP MODE         err=-3903
 * 三条请求恰好都是 routeIoctlToWcl() 的第一跳。routeIoctlToWcl 的形状是：
 *     agent = iface->[0x120]->[0xd8]
 *     if (agent) { r = sendIOUCToWcl(...); if (handled) return r; }
 *     return 0xE082280F;            // 没人接 → 才回落到 legacy 虚函数
 * 也就是说：27 给这个位置挂了一个 WCL 对象，它把请求接过去了（handled=1）、
 * 却回了个错误，于是 legacy 那一侧（我们实现得好好的 41 个信道、
 * getOP_MODE、getVIRTUAL_IF_ROLE）永远没机会跑。
 *
 * 把 agent 置 0 之后，这些请求会老老实实回落：
 *   SUPPORTED_CHANNELS → isCommandProhibited(27)=0 → getSUPPORTED_CHANNELS
 *   OP_MODE / VIRTUAL_IF_ROLE → 各自的 legacy 实现
 * 事件侧不受影响：postMessageInternal 对 agent==NULL 有专门的回落分支
 * （直接 postMessageSync 进用户态事件环，airportd 照样收得到）。
 *
 * 默认关闭，boot-args 加 mtknowcl=1 才生效 —— 万一 27 里还有别的路径
 * 裸解引用这个指针，可以立刻退回 0.5.22 的行为。
 */
void AirportItlwmSkywalkInterface::
mtkMaybeDetachWCL()
{
    static int enabled = -1;
    if (enabled < 0) {
        int v = 0;
        enabled = (PE_parse_boot_argn("mtknowcl", &v, sizeof(v)) && v != 0) ? 1 : 0;
        XYLog("[SPWC] mtknowcl=%d (1 = detach WCL dispatch object)\n", enabled);
    }
    if (!enabled)
        return;
    uintptr_t glue = *reinterpret_cast<uintptr_t *>(
        reinterpret_cast<char *>(this) + 0x120);
    /*
     * 0.5.24 修正：0.5.23 这里写的是
     *     glue <  0xffffff8000000000 || glue >= 0xffffff8040000000
     * 而取证里 glue 的真实值是 0xffffffaced59cd00 —— 27 的这个中间对象
     * 分配在堆区（0xffffffa_c...），根本不在内核 text 的那 1 GB 里，
     * 于是每一跳都被这行"安全判断"提前 return，wcloff 恒为 0，
     * 0.5.23 的摘除实验其实一次都没执行过。
     * 现在只要求是内核态规范地址（高 16 位 0xffff）且 8 字节对齐。
     */
    if (glue < 0xffffff8000000000ULL || glue >= 0xffffffc000000000ULL ||
        (glue & 0x7) != 0) {
        ++mtk_p_wcl_bad;
        return;
    }
    uintptr_t *slot = reinterpret_cast<uintptr_t *>(glue + 0xd8);
    uintptr_t cur = *slot;
    /* 活体采样：原来这两个值只在 init 里读一次，挂载发生在 start 之后，读不到 */
    mtk_p_glue = glue;
    mtk_p_gd8 = cur;
    mtk_p_ifself = reinterpret_cast<uintptr_t>(this);
    mtk_p_gd8vt = (cur >= 0xffffff8000000000ULL && cur < 0xffffffc000000000ULL)
        ? *reinterpret_cast<uintptr_t *>(cur) : 0;
    if (cur == 0)
        return;
    ++mtk_p_wcl_live;
    *slot = 0;
    ++mtk_p_wcl_detach;
    if (mtk_p_wcl_detach <= 4 || (mtk_p_wcl_detach % 60) == 0)
        XYLog("[SPWC] detach wcl agent=%p vt=%p (#%lu)\n",
            (void *)cur, (void *)mtk_p_gd8vt, mtk_p_wcl_detach);
}

IOReturn AirportItlwmSkywalkInterface::
getSUPPORTED_CHANNELS(struct apple80211_sup_channel_data *ad)
{
    mtk_ch_sup_calls++;
    if (!ad) {
        /*
         * 0.4.94：27 的 IO80211InfraInterface::loadChannelInfo() 会以 NULL 调用
         * 本槽位，内核日志里对应 `loadChannelInfo failed with e00002bc`
         * （kIOReturnError，正是旧代码 `if (!ad) return kIOReturnError;` 的返回值）。
         * 调用方既然传 NULL 就说明它不取回缓冲区，这里记一次并放行，
         * 让上层继续走它自己的填充路径，同时留下"确实被无参调用"的证据。
         */
        mtk_ch_sup_null++;
        static bool loggedNull = false;
        if (!loggedNull) {
            loggedNull = true;
            XYLog("SUPCH: called with NULL (27 loadChannelInfo probe)\n");
        }
        return kIOReturnSuccess;
    }
    ad->version = APPLE80211_VERSION;
    ad->num_channels = 0;
    struct ieee80211com *ic = fHalService->get80211Controller();
    /*
     * 0.4.94: 判据从 ic_freq 改为 ic_flags，必须与扫描路径一致。
     *
     * 扫描侧（MtkMwx.cpp 里统计 nsel、以及 ieee80211_channel_init）判定的
     * 都是 ic_flags != 0；只有本函数和 copyWCLChannels 额外要求 ic_freq。
     * 实测 ic_freq 全为 0 时：扫描仍能走 full=1 分支（channel_type=0，
     * 让固件用自有信道计划）正常工作、beacon 照收，但 airportd 通过本函数
     * 拿到 0 个信道后直接放弃扫描——SCAN 请求 1.4ms 就"完成"并返回空结果。
     *
     * 信道号用 ieee80211_chan2ieee()：它的实现是指针差值（索引即信道号），
     * 不依赖 ic_freq，因此在此判据下依然正确。
     */
    for (int i = 1; i <= IEEE80211_CHAN_MAX; i++) {
        struct ieee80211_channel *c = &ic->ic_channels[i];
        if (c->ic_flags == 0)
            continue;
        if (ad->num_channels >= APPLE80211_MAX_CHANNELS)
            break;
        ad->supported_channels[ad->num_channels].channel = ieee80211_chan2ieee(ic, c);
        ad->supported_channels[ad->num_channels].flags = ieeeChanFlag2appleScanFlagVentura(c->ic_flags);
        ad->num_channels++;
    }
    /* 一次性诊断：确认 ic_freq 到底是不是 0，以及位图状态 */
    mtk_ch_sup_num_last = (unsigned long)ad->num_channels;
    static bool logged = false;
    if (!logged) {
        logged = true;
        XYLog("%s: num=%u c1freq=%u c1flags=%x avail1=%d active1=%d\n",
            __FUNCTION__, (unsigned)ad->num_channels,
            (unsigned)ic->ic_channels[1].ic_freq,
            (unsigned)ic->ic_channels[1].ic_flags,
            isset(ic->ic_chan_avail, 1) ? 1 : 0,
            isset(ic->ic_chan_active, 1) ? 1 : 0);
    }
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getLOCALE(struct apple80211_locale_data *ld)
{
    if (!ld)
        return kIOReturnError;
    ld->version = APPLE80211_VERSION;
    ld->locale  = APPLE80211_LOCALE_FCC;
    
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getDEAUTH(struct apple80211_deauth_data *da)
{
    if (!da)
        return kIOReturnError;
    da->version = APPLE80211_VERSION;
    struct ieee80211com *ic = fHalService->get80211Controller();
    da->deauth_reason = ic->ic_deauth_reason;
//    XYLog("%s, %d\n", __FUNCTION__, da->deauth_reason);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getASSOCIATION_STATUS(struct apple80211_assoc_status_data *hv)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    
    if (!hv)
        return kIOReturnError;
    memset(hv, 0, sizeof(*hv));
    hv->version = APPLE80211_VERSION;
    if (ic->ic_state == IEEE80211_S_RUN)
        hv->status = APPLE80211_STATUS_SUCCESS;
    else
        hv->status = APPLE80211_STATUS_UNAVAILABLE;
//    XYLog("%s, %d\n", __FUNCTION__, hv->status);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setSCANCACHE_CLEAR(void *req)
{
    XYLog("%s\n", __FUNCTION__);
    struct ieee80211com *ic = fHalService->get80211Controller();
    //if doing background or active scan, don't free nodes.
    if ((ic->ic_flags & IEEE80211_F_BGSCAN) || (ic->ic_flags & IEEE80211_F_ASCAN))
        return kIOReturnSuccess;
    ieee80211_free_allnodes(ic, 0);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setDEAUTH(struct apple80211_deauth_data *da)
{
    XYLog("%s\n", __FUNCTION__);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getMCS(struct apple80211_mcs_data* md)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    if (ic->ic_state != IEEE80211_S_RUN ||  ic->ic_bss == NULL || !md)
        return 6;
    md->version = APPLE80211_VERSION;
    md->index = ic->ic_bss->ni_txmcs;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getLINK_CHANGED_EVENT_DATA(struct apple80211_link_changed_event_data *ed)
{
    if (ed == nullptr)
        return 16;
    
    struct ieee80211com *ic = fHalService->get80211Controller();
    
    bzero(ed, sizeof(apple80211_link_changed_event_data));
    ed->isLinkDown = !(instance->currentStatus & kIONetworkLinkActive);
    if (ed->isLinkDown) {
        ed->voluntary = disassocIsVoluntary;
        ed->reason = APPLE80211_LINK_DOWN_REASON_DEAUTH;
    } else
        ed->rssi = -(0 - MWX_MIN_DBM - ic->ic_bss->ni_rssi);
    XYLog("Link %s, reason: %d, voluntary: %d\n", ed->isLinkDown ? "down" : "up", ed->reason, ed->voluntary);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setSCAN_REQ(struct apple80211_scan_data *sd)
{
    struct ieee80211com *ic = fHalService->get80211Controller();
    /* 0.5.27：先记账 —— 27 到底有没有走这条 legacy 路 */
    ++mtk_p_scan_set_calls;
    mtk_p_scan_set_type = sd ? (unsigned long)sd->scan_type : 0xFFFFFFFFUL;
    XYLog("[SPSC] legacy setSCAN_REQ #%lu type=%lu\n",
          mtk_p_scan_set_calls, mtk_p_scan_set_type);
#if 0
    XYLog("%s Type: %u BSS Type: %u PHY Mode: %u Dwell time: %u Rest time: %u Num channels: %u SSID: %s BSSID: %s\n",
          __FUNCTION__,
          sd->scan_type,
          sd->bss_type,
          sd->phy_mode,
          sd->dwell_time,
          sd->rest_time,
          sd->num_channels,
          sd->ssid,
          ether_sprintf(sd->bssid.octet));
#endif
    if (fScanResultWrapping)
        return 22;
    if (ic->ic_state <= IEEE80211_S_INIT)
        return 22;
    if (sd->scan_type == APPLE80211_SCAN_TYPE_FAST || sd->scan_type == APPLE80211_SCAN_TYPE_PASSIVE) {
        if (scanSource) {
            scanSource->setTimeoutMS(100);
            scanSource->enable();
        }
        return kIOReturnSuccess;
    }
    ieee80211_begin_cache_bgscan(&ic->ic_ac.ac_if);
    if (scanSource) {
        scanSource->setTimeoutMS(100);
        scanSource->enable();
    }
    return kIOReturnSuccess;
}

extern OSDictionary *convertScanToDictionary(apple80211_scan_result *a1);

static int convertNodeToScanResult(MtkHalService *fHalService, struct ieee80211_node *fNextNodeToSend, apple80211_scan_result *result)
{
    bzero(result, sizeof(*result));
    result->version = APPLE80211_VERSION;
    if (fNextNodeToSend->ni_rsnie_tlv && fNextNodeToSend->ni_rsnie_tlv_len > 0) {
        result->asr_ie_len = fNextNodeToSend->ni_rsnie_tlv_len;
        memcpy(result->asr_ie_data, fNextNodeToSend->ni_rsnie_tlv, MIN(result->asr_ie_len, sizeof(result->asr_ie_data)));
    } else {
        result->asr_ie_len = 0;
    }
    result->asr_beacon_int = fNextNodeToSend->ni_intval;
    /*
     * 0.4.62：原来这里先按 result->asr_nrates 循环再赋值，而 bzero 之后它是 0，
     * 等于速率表永远是空的 —— 系统信息的"当前网络"就只剩 SSID/BSSID，
     * 速率、信道宽度全都显示不出来。顺序反过来，并夹住数组上限。
     */
    result->asr_nrates = (uint32_t)fNextNodeToSend->ni_rates.rs_nrates;
    {
        int nr = MIN((int)result->asr_nrates,
            (int)ARRAY_SIZE(result->asr_rates));

        for (int i = 0; i < nr; i++)
            result->asr_rates[i] = fNextNodeToSend->ni_rates.rs_rates[i];
    }
    result->asr_age = (uint32_t)(airport_up_time() - fNextNodeToSend->ni_age_ts);
    result->asr_cap = fNextNodeToSend->ni_capinfo;
    result->asr_channel.version = APPLE80211_VERSION;
    result->asr_channel.channel = ieee80211_chan2ieee(fHalService->get80211Controller(), fNextNodeToSend->ni_chan);
    /*
     * 0.4.62：走带宽感知的转换，别再用 Ventura 那个写死 20MHz 的版本。
     * 扫描到的邻居节点可能还没解析出 ni_chw（0），这时退回 20MHz，
     * 当前关联的 BSS 一定有真实值（80MHz 会报成 APPLE80211_C_FLAG_80MHZ）。
     */
    result->asr_channel.flags = ieeeChanFlag2apple(
        fNextNodeToSend->ni_chan->ic_flags, fNextNodeToSend->ni_chw);
    if (!(result->asr_channel.flags &
        (APPLE80211_C_FLAG_20MHZ | APPLE80211_C_FLAG_40MHZ |
         APPLE80211_C_FLAG_80MHZ | APPLE80211_C_FLAG_160MHZ)))
        result->asr_channel.flags |= APPLE80211_C_FLAG_20MHZ;
    result->asr_noise = -fHalService->getDriverInfo()->getBSSNoise();
    result->asr_rssi = -(0 - MWX_MIN_DBM - fNextNodeToSend->ni_rssi);
    memcpy(result->asr_bssid, fNextNodeToSend->ni_bssid, IEEE80211_ADDR_LEN);
    /*
     * 0.6.28：ni_esslen 全工程没有任何赋值点（节点是照固件/请求建的），
     * 所以 CNO/扫描结果里的 SSID 一直是空的。当前关联的 BSS 用
     * ic_des_essid 兜底，否则 CURRENT_NETWORK 交给 27 的永远是"没名字"。
     */
    {
        unsigned slen = fNextNodeToSend->ni_esslen;
        const uint8_t *ssrc = fNextNodeToSend->ni_essid;
        if (slen == 0 || slen > IEEE80211_NWID_LEN) {
            ieee80211com *icc = fHalService->get80211Controller();
            slen = (icc != nullptr && icc->ic_des_esslen <= IEEE80211_NWID_LEN)
                       ? icc->ic_des_esslen : 0;
            ssrc = icc != nullptr ? icc->ic_des_essid : nullptr;
        }
        result->asr_ssid_len = uint8_t(slen);
        if (slen != 0 && ssrc != nullptr)
            memcpy(&result->asr_ssid, ssrc, slen);
    }
    return 0;
}

IOReturn AirportItlwmSkywalkInterface::
getCURRENT_NETWORK(apple80211_scan_result *sr)
{
    if (fHalService->get80211Controller()->ic_state != IEEE80211_S_RUN || fHalService->get80211Controller()->ic_bss == NULL)
        return kIOReturnError;
    convertNodeToScanResult(fHalService, fHalService->get80211Controller()->ic_bss, sr);
    /* 0.4.64：顺手把信道/带宽/速率刷到接口属性上 */
    mwx_publish_link_props(this, fHalService->get80211Controller(),
        fHalService->getDriverInfo()->getTxNSS());
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getCOLOCATED_NETWORK_SCOPE_ID(apple80211_colocated_network_scope_id *as)
{
    if (!as)
        return kIOReturnBadArgument;
    as->version = APPLE80211_VERSION;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getSCAN_RESULT(struct apple80211_scan_result *sr)
{
    ++mtk_p_scan_get_calls;
    if (fNextNodeToSend == NULL) {
        if (fScanResultWrapping) {
            fScanResultWrapping = false;
            mtk_p_scan_get_rc = 5;
            return 5;
        } else {
            fNextNodeToSend = RB_MIN(ieee80211_tree, &fHalService->get80211Controller()->ic_tree);
            if (fNextNodeToSend == NULL) {
                mtk_p_scan_get_rc = 5;
                return 5;
            }
        }
    }
//    XYLog("%s ni_bssid=%s ni_essid=%s channel=%d flags=%d asr_cap=%d asr_nrates=%d asr_ssid_len=%d asr_ie_len=%d asr_rssi=%d\n", __FUNCTION__, ether_sprintf(fNextNodeToSend->ni_bssid), fNextNodeToSend->ni_essid, ieee80211_chan2ieee(ic, fNextNodeToSend->ni_chan), ieeeChanFlag2apple(fNextNodeToSend->ni_chan->ic_flags, -1), fNextNodeToSend->ni_capinfo, fNextNodeToSend->ni_rates.rs_nrates, fNextNodeToSend->ni_esslen, fNextNodeToSend->ni_rsnie_tlv == NULL ? 0 : fNextNodeToSend->ni_rsnie_tlv_len, fNextNodeToSend->ni_rssi);
    convertNodeToScanResult(fHalService, fNextNodeToSend, sr);
    ++mtk_p_scan_get_sent;
    
    fNextNodeToSend = RB_NEXT(ieee80211_tree, &HalService->get80211Controller()->ic_tree, fNextNodeToSend);
    if (fNextNodeToSend == NULL)
        fScanResultWrapping = true;

    mtk_p_scan_get_rc = 0;
    return kIOReturnSuccess;
}

#ifdef AIRPORT_WCL
IOReturn AirportItlwmSkywalkInterface::getHW_ADDR(apple80211_hw_mac_address *data)
{
    if (!data) return kIOReturnBadArgument;
    /*
     * 0.5.54：wclPermanentMAC 理论上在 init 就填好了，但这里再兜一层 ——
     * 27 打开 Wi-Fi 面板时会问 HW MAC，回全 0 的话它后面填关联参数也全 0。
     */
    uint8_t mac[IEEE80211_ADDR_LEN];
    memcpy(mac, wclPermanentMAC, IEEE80211_ADDR_LEN);
    if (mtk_addr_is_zero(mac))
        memcpy(mac, mtk_mac_hw, IEEE80211_ADDR_LEN);
    AirportWCL::HardwareAddress value;
    if (!AirportWCL::copyHardwareAddress(mac, value)) return kIOReturnNotReady;
    memcpy(data, &value, sizeof(value));
    return kIOReturnSuccess;
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportItlwmSkywalkInterface::setMacAddress(ether_addr &address)
{
    return instance->setHardwareAddress(&address, IEEE80211_ADDR_LEN);
}
#else
IOReturn AirportItlwmSkywalkInterface::setMacAddress(mloAddrArray &addresses)
{
    return instance->setHardwareAddress(&addresses, IEEE80211_ADDR_LEN);
}
#endif

/*
 * 0.5.48：接口层 MAC 一律钉死为硬件地址（见 hpp 里的说明）。
 *
 * 这几个变量由 MtkLog 的 1 秒发布器读取，输出到 SimpleMtkWlanMac。
 */
unsigned long mtk_mac_if_set;
unsigned long mtk_mac_if_refused;
unsigned long mtk_mac_if_get;
uint8_t       mtk_mac_if_last[6];
uint8_t       mtk_mac_hw[6];

static bool mtk_addr_is_zero(const uint8_t *a)
{
    for (int i = 0; i < IEEE80211_ADDR_LEN; ++i)
        if (a[i]) return false;
    return true;
}

IOReturn AirportItlwmSkywalkInterface::setHardwareAddress(ether_addr *addr)
{
    ether_addr hw;

    /* 优先用 init() 里存下的硬件地址；万一还没有，就直接问控制器。 */
    memcpy(&hw, wclPermanentMAC, IEEE80211_ADDR_LEN);
    if (mtk_addr_is_zero(reinterpret_cast<const uint8_t *>(&hw)) && instance) {
        IOEthernetAddress ea;
        if (instance->getHardwareAddress(&ea) == kIOReturnSuccess)
            memcpy(&hw, &ea, IEEE80211_ADDR_LEN);
    }
    memcpy(mtk_mac_hw, &hw, IEEE80211_ADDR_LEN);
    mtk_mac_if_set++;

    bool same = true;
    if (addr) {
        memcpy(mtk_mac_if_last, addr, IEEE80211_ADDR_LEN);
        same = IEEE80211_ADDR_EQ(addr, &hw);
    }
    if (!same) {
        mtk_mac_if_refused++;
        if (mtk_mac_if_refused == 1 || (mtk_mac_if_refused % 50) == 0) {
            XYLog("[SP38] if MAC request %02x:%02x:%02x:%02x:%02x:%02x refused x%lu,"
                  " keep hw %02x:%02x:%02x:%02x:%02x:%02x\n",
                  mtk_mac_if_last[0], mtk_mac_if_last[1], mtk_mac_if_last[2],
                  mtk_mac_if_last[3], mtk_mac_if_last[4], mtk_mac_if_last[5],
                  mtk_mac_if_refused,
                  mtk_mac_hw[0], mtk_mac_hw[1], mtk_mac_hw[2],
                  mtk_mac_hw[3], mtk_mac_hw[4], mtk_mac_hw[5]);
        }
    }

    /*
     * 不管 27 要什么，交给基类的永远是硬件地址。
     * 即使基类这次没能落盘（接口还没 ready），也回成功：
     * 27 的私有地址逻辑拿到 success 就不会再重放请求。
     */
    (void)IO80211SkywalkInterface::setHardwareAddress(&hw);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::getHardwareAddress(ether_addr *addr)
{
    mtk_mac_if_get++;
    if (!addr)
        return kIOReturnBadArgument;
    memcpy(addr, mtk_mac_hw, IEEE80211_ADDR_LEN);
    return kIOReturnSuccess;
}

/*
 * 0.5.55：把 IO80211 MacAddressAgent 里「已提交的覆盖地址」清回全 0。
 *
 * 0.5.54 的判断是错的（以为 agent 里是 0 才失败）。反汇编
 * MacAddressAgent::setMacAddress(0xffffff8001fe2d14) 的真实判定是：
 *
 *   if ((ivars[0x29] & 1) == 0 && arg4 == 0 &&
 *       memcmp(ivars + 0x20, req, 6) == 0)   -> 直接 Success（不做零检查）
 *   if (req 全 0)                           -> Invalid MAC Address (0xe00002c2)
 *   if (req[0] & 1)                         -> Invalid（组播位）
 *
 * 也就是说 ivars+0x20 存的是「私有/覆盖 MAC」，没覆盖时必须全 0；
 * 这样 airportd「关闭私有地址」时下发的全 0 SET_MAC_ADDRESS 才会
 * 与已存值相等，从而走 Success 快捷路径。
 *
 * 本机现在这个字段是非 0 的（历史私有地址尝试留下的），于是全 0 请求
 * 落到 Invalid 分支，WCL 的 handleJoinRequest 0.4 秒就失败。
 *
 * 所以这里做的是「清 0」而不是「写入硬件 MAC」。硬件 MAC 由
 * mtk_mac_enforce() 在 ifnet 层每秒纠偏，不依赖这个 agent。
 */
void AirportItlwmSkywalkInterface::seedMacAddressAgent(const char *tag)
{
    if (!gMtkMacIface)
        return;

    char *self = reinterpret_cast<char *>(gMtkMacIface);
    uintptr_t glue = *reinterpret_cast<uintptr_t *>(self + 0x120);
    if (glue < 0xffffff8000000000ULL || glue >= 0xffffffc000000000ULL) {
        XYLog("[SP55] clear(%s): glue invalid\n", tag ? tag : "?");
        return;
    }
    uintptr_t agent = *reinterpret_cast<uintptr_t *>(glue + 0x50);
    if (agent < 0xffffff8000000000ULL || agent >= 0xffffffc000000000ULL) {
        XYLog("[SP55] clear(%s): fMacAddressAgent null\n", tag ? tag : "?");
        return;
    }
    uintptr_t ivars = *reinterpret_cast<uintptr_t *>(agent + 0x10);
    if (ivars < 0xffffff8000000000ULL || ivars >= 0xffffffc000000000ULL) {
        XYLog("[SP55] clear(%s): ivars invalid\n", tag ? tag : "?");
        return;
    }

    uint8_t *slot = reinterpret_cast<uint8_t *>(ivars + 0x20);
    uint8_t old[IEEE80211_ADDR_LEN];
    memcpy(old, slot, IEEE80211_ADDR_LEN);

    bool zero = true;
    for (int i = 0; i < IEEE80211_ADDR_LEN; ++i) {
        if (old[i]) {
            zero = false;
            break;
        }
    }

    mtk_agent_seed++;
    unsigned char *flagp = reinterpret_cast<unsigned char *>(ivars + 0x29);
    unsigned char flagOld = *flagp;
    if (!zero) {
        uint8_t z[IEEE80211_ADDR_LEN] = {0, 0, 0, 0, 0, 0};
        memcpy(slot, z, IEEE80211_ADDR_LEN);
        mtk_agent_rc = 1;
    } else {
        mtk_agent_rc = 0;
    }
    /*
     * 0.5.56：ivars[0x29] bit0 一旦置位，判定逻辑会跳过「请求 == 已存 → Success」
     * 这条快捷路径，全 0 请求就必然落到 Invalid 分支。这里把这个 bit 清掉，
     * 让它恢复成「相等就放过」的行为（该位在这段代码里只有这一个用途）。
     */
    if (flagOld & 1) {
        *flagp = (unsigned char)(flagOld & ~1);
        mtk_agent_rc |= 2;
    }
    if (mtk_agent_seed <= 4 || !zero || (flagOld & 1)) {
        XYLog("[SP55] clear(%s) x%lu flag=0x%02x->0x%02x"
              " old=%02x:%02x:%02x:%02x:%02x:%02x"
              " new=%02x:%02x:%02x:%02x:%02x:%02x\n",
              tag ? tag : "?", mtk_agent_seed,
              flagOld, *flagp,
              old[0], old[1], old[2], old[3], old[4], old[5],
              slot[0], slot[1], slot[2], slot[3], slot[4], slot[5]);
    }
}

extern "C" void mtk_seed_mac_agent_on_power(void)
{
    if (gMtkMacIface)
        gMtkMacIface->seedMacAddressAgent("powerOn");
}

/*
 * 0.5.55：只读探针 —— 把 IO80211MacAddressAgent 的内部状态读出来。
 *
 * 反汇编 static（io80211.bin, base=0xffffff8001e80000）得到的结论：
 *   agent  = *(void **)(glue + 0x50)      // glue = *(void **)(this + 0x120)
 *   ivars  = *(void **)(agent + 0x10)
 *   ivars+0x08  = role 上限（cmp role, [ivars+8] 越界返回 0xe00002e2）
 *   ivars+0x20  = 已提交的 6 字节 MAC
 *   ivars+0x29  = 标志位，bit0 为 1 时跳过「请求==已存 → 直接成功」的快捷路径
 *
 * MacAddressAgent::setMacAddress(role, req, flag) 的判定顺序：
 *   1) 若 ivars[0x29]&1 == 0 且 flag == 0，且 memcmp(ivars+0x20, req, 6) == 0
 *      → 直接返回 Success（不做零检查）
 *   2) req 全 0 → Invalid MAC Address(0xe00002c2)
 *   3) req[0]&1（组播位）→ Invalid
 * 因此「全 0 请求」只有在 ivars+0x20 也全 0 且 bit0 为 0 时才会成功。
 *
 * out[0]=valid 1=ivars 读到
 * out[1]=status 1=有 glue 2=有 agent 4=有 ivars
 * out[2]=agent 指针 out[3]=ivars 指针
 * out[4]=ivars[0x29]  out[5]=ivars[8]  out[6]=(uint64)ivars+0x20 前 6 字节
 */
extern "C" void mtk_agent_probe(unsigned long *out)
{
    for (int i = 0; i < 8; ++i)
        out[i] = 0;
    if (!gMtkMacIface)
        return;

    char *self = reinterpret_cast<char *>(gMtkMacIface);
    uintptr_t glue = *reinterpret_cast<uintptr_t *>(self + 0x120);
    if (glue < 0xffffff8000000000ULL || glue >= 0xffffffc000000000ULL)
        return;
    out[1] = 1;

    uintptr_t agent = *reinterpret_cast<uintptr_t *>(glue + 0x50);
    if (agent < 0xffffff8000000000ULL || agent >= 0xffffffc000000000ULL)
        return;
    out[1] = 2;
    out[2] = agent;

    uintptr_t ivars = *reinterpret_cast<uintptr_t *>(agent + 0x10);
    if (ivars < 0xffffff8000000000ULL || ivars >= 0xffffffc000000000ULL)
        return;
    out[1] = 4;
    out[3] = ivars;

    out[0] = 1;
    out[4] = *reinterpret_cast<unsigned char *>(ivars + 0x29);
    out[5] = *reinterpret_cast<uint32_t *>(ivars + 0x08);
    uint64_t mac = 0;
    memcpy(&mac, reinterpret_cast<void *>(ivars + 0x20), 6);
    out[6] = (unsigned long)mac;

    /*
     * 自愈（0.5.57 起改为「无条件」）：
     *
     * 0.5.55/0.56 只在「存的值 == 硬件 MAC」时才清。实测本机存的是
     * ag=xx:xx:xx:xx:xx:xx —— 一个本地管理位（bit1）为 1 的随机私有地址，
     * 是早先私有地址尝试提交成功的残留。airportd 的 join 请求里 MAC 是全 0，
     * 与这个残值不相等 → 落到 Invalid MAC Address 分支。
     *
     * 所以只要不是全 0 就清掉，让 agent 永远处于「没有覆盖」状态，
     * 全 0 请求才能命中 memcmp 相等那条快捷路径。
     * 硬件 MAC 由 ifnet 层每秒纠偏，不依赖这里。
     */
    if (mac != 0) {
        uint8_t z[6] = {0, 0, 0, 0, 0, 0};
        memcpy(reinterpret_cast<void *>(ivars + 0x20), z, 6);
        out[7] = 1;
        out[6] = 0;
        if (mtk_agent_heal < 5) {
            XYLog("[SP57] agent override cleared old=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  (unsigned)((mac >> 40) & 0xff), (unsigned)((mac >> 32) & 0xff),
                  (unsigned)((mac >> 24) & 0xff), (unsigned)((mac >> 16) & 0xff),
                  (unsigned)((mac >> 8) & 0xff), (unsigned)(mac & 0xff));
        }
    }
    if (out[4] & 1) {
        unsigned char *flagp = reinterpret_cast<unsigned char *>(ivars + 0x29);
        *flagp = (unsigned char)(*flagp & ~1);
        out[4] = *flagp;
        out[7] |= 2;
    }
    if (out[7])
        mtk_agent_heal++;
}

#endif

#ifndef AIRPORT_WCL
IOReturn AirportItlwmSkywalkInterface::getHW_ADDR(apple80211_hw_mac_address *)
{
    return kIOReturnUnsupported;
}
#endif

/*
 * 0.5.17：随机（私有）MAC —— 明确「不支持」，不是「假装修下了」。
 *
 * 0.4.67 的写法是回 Success 但不改地址：27 以为设置成功，界面里
 * “轮换/固定”照常显示，而且每次扫描后会重放同一个请求，
 * 驱动每次都假装成功，两边状态长期不一致。
 *
 * 现在回 kIOReturnUnsupported：
 *   - 27 不会重试，界面按“不支持”处理；
 *   - 固件侧永远不会因为换 MAC 而重启 HAL
 *     （MT7922 上 MAC_ENABLE 超时就是这么卡死的）；
 *   - 网卡始终用硬件 MAC，getHardwareAddress / getHW_ADDR 都读 ic_myaddr。
 * 计数记在接口属性 SP38PrivSet 上，重启后能确认 27 到底问过几次。
 */
IOReturn AirportItlwmSkywalkInterface::setPRIVATE_MAC(apple80211_private_mac_data *)
{
    static unsigned long refused;
    refused++;
    setProperty("SP38PrivSet", (UInt64)refused, 64);
    if (refused == 1 || (refused % 20) == 0)
        XYLog("[SP13] setPRIVATE_MAC refused x%lu (random MAC unsupported)\n", refused);
    return kIOReturnUnsupported;
}
