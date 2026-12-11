// Modified 2026-10-25: SP7 delay native link/beacon notification until real RUN and port.
// Modified 2026-10-25: SP6 bounded native scan scope and stale completion handling.
// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
// Modified by the RZ616/Tahoe derivative on 2026-10-22; see MODIFICATIONS.md.
//
//  WCL.cpp
//  AirportItlwm
//
//  Created by laobamac on 2026/10/1.
//  Copyright © 2026 laobamac. All rights reserved.
//

#ifdef AIRPORT_WCL
#include "../AirportItlwmV2.hpp"
#include "../AirportItlwmSkywalkInterface.hpp"
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>   /* 0.5.21：mtkfakewcl 开关 */
#include <MtkScanPlan.hpp>
#include <kern/clock.h>
#include <net80211/ieee80211_node.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_priv.h>
#include <libkern/c++/OSSymbol.h>      /* 0.5.83：按名字取 Apple 的元类 */
#include <mach/vm_prot.h>              /* 0.5.83：VM_PROT_* */
#include <mach/boolean.h>

extern IOCommandGate *_fCommandGate;

/* 0.5.71：setCurrentApAddress 的调用次数（定义在 MtkLog.cpp，属性 SP71Cbss） */
extern unsigned long mtk_p_cbss_seen;

/* 0.5.54：把硬件地址重新提交给 IO80211 的 MacAddressAgent（定义在接口 cpp） */
extern "C" void mtk_seed_mac_agent_on_power(void);

/* 0.4.94：信道入口计数（定义在 MtkLog.cpp），作为属性发布，抗日志刷屏 */
extern "C" {
extern unsigned long mtk_ch_ctry_calls;
extern unsigned long mtk_ch_ctry_null;
extern unsigned long mtk_ch_info_calls;
extern unsigned long mtk_ch_valid_calls;
extern unsigned long mtk_ch_valid_last;
extern unsigned long mtk_ch_copy_calls;
extern unsigned long mtk_ch_copy_last;
extern unsigned long mtk_ch_wcl_calls;
extern unsigned long mtk_ch_wcl_last;
extern unsigned long mtk_ch_avail;
extern unsigned long mtk_ch_active;

/* 0.5.58：当前 BSS 取值账本 */
unsigned long mtk_bssinfo_hits[6];
unsigned long mtk_bssinfo_rc[6];
unsigned long mtk_bssinfo_fix;
/*
 * 0.5.75：谁拆的链路。0.5.74 的"容忍"桩在 27 每次关联时都会把已经建好的
 * 链路拆掉（运行期证据：assoc response status=0、port=1、beacon=1 之后紧接
 * 两条 "[SP6] native leave state=3"，随后 RUN -> SCAN），而 596/598 的命中数
 * 恰好等于 join 次数。这里给每条拆链路径打来源号，并把桩改成只记账。
 */
unsigned mtk_leave_src;

/*
 * 0.6.24：BSS 记录里 SSID 的来源与结果。
 *
 * 现场：0.6.23 已经拿到校园网地址（192.0.2.10）、网关通、外网通、
 * SP10Bytes 2.4MB，但 wdutil 里 SSID/BSSID 都是 None，SimpleMtkWlanRule
 * 显示 ssid=0/0（getSSID 从未被调用）。而 wdutil 又能读出同一块记录里的
 * 信道与 RSSI —— 说明 27 读的是 BeaconMetadata，只是 ssidLength 是 0。
 * 根因：ni_esslen 全工程没有任何赋值，节点是照 WCL 请求建的，SSID 只在
 * ic_des_essid 里。这里把实际取到的来源记下来，供 5 秒发布器落属性。
 */
unsigned mtk_seed_ssid_src;              /* 0=ni_bss 1=ic_des 2=两处都空 */
unsigned long long mtk_cbssid8;          /* 0.6.32：seed 时 ic_bss->ni_bssid 前 8 字节 */
unsigned long mtk_bssid_ok;              /* 0.6.32：getBSSID 命中 RUN 的次数 */
unsigned long mtk_bssid_miss;            /* 0.6.32：getBSSID 因 state!=RUN 直接返回 6 的次数 */
unsigned long mtk_ssid_get;              /* 0.6.32：getSSID 被调用次数 */
unsigned long mtk_ssid_get_ok;           /* 0.6.32：getSSID 返回成功次数 */
extern "C" int mtk_ni_bssid_fix = 1;     /* 0.6.32：把 joinBSSID 写进 ni_bssid/ni_macaddr */
unsigned mtk_seed_ssid_len;
unsigned long long mtk_seed_ssid8;
unsigned mtk_seed_ie_len;                /* 0.6.26：seed 出来的 IE 区长度 */
static unsigned mtk_474_skip;            /* 0.6.27：被拦下的"无 BSSID"474 次数 */
static unsigned mtk_dup_join_n;          /* 0.6.30：被识别为重复 join 的次数 */
static unsigned mtk_474_del_ssidlen = 0xffffU;  /* 0.6.30：委托 474 前 ic_bss->ni_esslen */
static unsigned mtk_474_inject_n;        /* 0.6.31：补 BSSID 后委托 474 的次数 */

/*
 * 0.6.25：交付快照。27 这一轮问了 6 次 0x1b1（bsi=433:0/0/6/0），记录里
 * SSID 已经是 Campus_net（SP88 证据），但界面仍然 SSID=None、BSSID=None。
 * 与其猜格式，不如把"最后一次交出去的字节"原样留下：
 *   iel = ieLength（偏移 0）        sl = ssidLength（偏移 0x26）
 *   fl  = flags（偏移 0x30）        s8 = ssid 前 8 字节
 *   ie0/ie1 = IE 区（hdr 之后）前 16 字节
 * 27 的 getWCL_BSS_INFO 名字里就带 beacon，core 很可能是按 IE 解析 SSID 的；
 * ie0 若为 0 就说明我们给的是"没有 IE 的信标"，这一条当场就能证伪或证实。
 */
unsigned mtk_bss_dump_valid;
unsigned mtk_bss_dump_ielen;
unsigned mtk_bss_dump_ssidlen;
unsigned mtk_bss_dump_flags;
unsigned long long mtk_bss_dump_ssid8;
unsigned long long mtk_bss_dump_ie0;
unsigned long long mtk_bss_dump_ie1;
}

/*
 * 0.5.58：IO80211Family 的 updateBss 只认返回缓冲 +0x29 起的 6 字节当当前
 * BSSID（反汇编 updateBss@2726：取 BSS 信息 → memcmp(buf+0x29, 全 0, 6)
 * → 相等就判 "Bssid address is null" 并主动断链）。BeaconMetadata 的 bssid
 * 正好在 0x29，所以这里保证这一处任何情况下都不为空。
 */
static bool mtk_bssinfo_fix_bssid(void *buf, size_t len, const uint8_t *fallback)
{
    if (!buf || !fallback || len < 0x2f)
        return false;
    uint8_t *p = static_cast<uint8_t *>(buf);
    for (int i = 0; i < 6; i++)
        if (p[0x29 + i])
            return false;
    for (int i = 0; i < 6; i++)
        if (!fallback[i])
            return false;
    memcpy(p + 0x29, fallback, 6);
    mtk_bssinfo_fix++;
    return true;
}

static void mtk_bssinfo_note(int tag, IOReturn rv, const void *buf, size_t len)
{
    if (tag < 0 || tag >= 6)
        return;
    mtk_bssinfo_hits[tag]++;
    mtk_bssinfo_rc[tag] = (unsigned long)rv;
    if (mtk_bssinfo_hits[tag] > 6)
        return;
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    bool have = p && len > 0x2e;
    XYLog("[SP58] bssget tag=%d rc=0x%x len=%lu b29=%02x:%02x:%02x:%02x:%02x:%02x\n",
          tag, (unsigned)rv, (unsigned long)len,
          have ? p[0x29] : 0, have ? p[0x2a] : 0, have ? p[0x2b] : 0,
          have ? p[0x2c] : 0, have ? p[0x2d] : 0, have ? p[0x2e] : 0);
}

/*
 * macOS 27 WCL diagnostics.
 *
 * On 27 airportd only talks to the driver through the WCL command gate, so an
 * empty network list ("无网络") can come from four very different places:
 * airportd never issuing a command, decodeScan/decodeJoin rejecting the
 * request because the apple80211 structures changed layout, beacons never
 * being published, or the scan-done event being lost.  Counting each of them
 * and dumping the raw scan request lets a single boot tell them apart.
 *
 * Published as the "SimpleMtkWlanWcl" property (see mtk_wcl_report below),
 * which survives the 64 KB driver log ring being flooded by RX/scan output.
 */
#define MTKWCL_CMD_SLOTS	32
static uint32_t mtk_wcl_cmd_hits[MTKWCL_CMD_SLOTS];

/*
 * 0.6.46：槽位记账（P0 探针）。
 *
 * 死锁时 watchdog 也会停摆，所以只能靠"进入方法就先记账、由 watchdog 每秒
 * 发布"的方式留下最后痕迹。cmdMask 只覆盖走 wclCommand 的调用，
 * getWCL_BSS_INFO / getWCL_CHANNELS_INFO 等纯内存 getter 完全看不到；
 * 这里在**每个 27 可达方法入口**都记一笔，并单独发布 SimpleMtkWlanSlots。
 *
 *   last = 最后进入的槽号    seq = 累计进入次数
 * 看点：卡死后 last 指向的就是"进去就死"的那个槽。
 */
unsigned mtk_slot_last;
unsigned long mtk_slot_seq;

/*
 * 0.6.51：SSID 快照改"闸门内只写内存，闸门外再 setProperty"。
 *
 * 二分证据（analysis/freeze-trace*.log，2026-12-10）：
 *   - 点网络 → 603 → wclCommand case 4 → finishWCLScan → mtk_publish_ssids
 *     → setProperty  ............ 必冻（603 首次命中即断）
 *   - 同一路径跳过 publish_ssids（lvl=3）... 45 秒 / 603 命中 28 次，不冻
 *   - 完全没点网络、603 一次未调（01:00-01:01）... 照样挂
 *     ↑ 说明还有第二个触发点：watchdog → notifyBackgroundWCLScan
 *       → finishWCLScan → 同一句 setProperty
 *
 * 两处共用同一个根因：**闸门上下文里 setProperty 要拿注册表锁**，
 * 而点击/扫描时 airportd 正在遍历注册表 → 互相等 → 无 panic 整机挂死
 * （0.6.17/0.6.18 已记录过同一死法）。
 *
 * 所以这里只落地数据，由 watchdog 的 mtk_wcl_report（不在闸门里）发布。
 */
static char mtk_ssids_buf[700];
static volatile unsigned mtk_ssids_pending;

/*
 * 0.6.60：mtk_tl_pub 原来在闸门里做 19 次 setProperty（SP6TL 以及 SP88/SP91/
 * SP93-98/SP89Bss 系列），同样是"闸门内拿注册表锁"的死锁形态。现在改为只
 * 拼进这块缓冲，由 watchdog 的 mtk_wcl_report（闸门外）一次性发布成 SP99TL。
 */
static char mtk_tl_dbg_buf[900];
static volatile unsigned mtk_tl_dbg_pending;

/*
 * 0.6.61：通用的"闸门内只记录、闸门外再 setProperty"存储。
 * 覆盖 WCL 各回调里剩下的 28 处调试属性写入（持 gate 时拿注册表锁会死锁）。
 */
struct MtkPendProp { char key[32]; UInt64 val; unsigned bits; char sval[96]; unsigned isstr; };
static MtkPendProp mtk_pp[64];
static volatile unsigned mtk_pp_n;

static void mtk_pp_u64(const char *k, UInt64 v, unsigned bits)
{
    unsigned i = mtk_pp_n;
    if (i >= 64) return;
    size_t kl = strlen(k);
    if (kl >= sizeof(mtk_pp[i].key)) kl = sizeof(mtk_pp[i].key) - 1;
    memcpy(mtk_pp[i].key, k, kl); mtk_pp[i].key[kl] = 0;
    mtk_pp[i].val = v;
    mtk_pp[i].bits = bits ? bits : 32;
    mtk_pp[i].isstr = 0;
    mtk_pp_n = i + 1;
}

static void mtk_pp_str(const char *k, const char *v)
{
    unsigned i = mtk_pp_n;
    if (i >= 64) return;
    size_t kl = strlen(k);
    if (kl >= sizeof(mtk_pp[i].key)) kl = sizeof(mtk_pp[i].key) - 1;
    memcpy(mtk_pp[i].key, k, kl); mtk_pp[i].key[kl] = 0;
    size_t vl = v ? strlen(v) : 0;
    if (vl >= sizeof(mtk_pp[i].sval)) vl = sizeof(mtk_pp[i].sval) - 1;
    if (vl) memcpy(mtk_pp[i].sval, v, vl);
    mtk_pp[i].sval[vl] = 0;
    mtk_pp[i].isstr = 1;
    mtk_pp_n = i + 1;
}

/*
 * 0.6.52：SP75Opt 同样改为"闸门/虚函数内只写内存，watchdog 再发布"。
 *
 * 风险来源（2026-12-10 审计）：mtk_opt_dump 的调用者全是 **27 直接调的虚槽**，
 * 不需要点网络、也不经过我们的闸门：
 *   591 setROAM_CACHE_UPDATE / 592 setPM_MODE / 594 setREALTIME_QOS_MSCS
 *   595 setSENSING_ENABLE    / 596 setSENSING_DISABLE / 598 setWCL_REASSOC
 *   599..602 漫游相关        / 604 setWCL_REAL_TIME_MODE  …约 24 个槽
 * 27 在 Wi-Fi 开启时会周期性调它们（漫游/省电/感知），每次都
 * setProperty → 拿注册表锁。与 airportd 的注册表遍历互等即可整机挂死，
 * **完全匹配"开着 Wi-Fi 过一会就死机"**（无需任何点击）。
 *
 * 顺带修好一个老问题：原来 setProperty 的目标是接口对象 `this`，
 * 而它没有 IORegistry 节点（0.4.98 已记录），属性根本读不到；
 * 改由 mtk_wcl_report 发到 pciNub 之后，ioreg 才真能看见。
 */
static char mtk_opt_buf[360];
static volatile unsigned mtk_opt_pending;

/*
 * 0.6.50：603(setWCL_SCAN_ABORT) 冻结的二分工具。
 *
 * 实测（analysis/freeze-trace.log，两次一致）：27 第一次调用 603 的同一瞬间
 * 整机冻结，cmdMask 0xb001→0xb011、603 命中 1 次、之后 seq 停止增长。
 * 0.6.49 已移除 finishWCLScan 里的 mtk_mac_enforce()（ifnet 全局锁），
 * **冻结依旧** → 元凶在 603 路径的别处。
 *
 * 603 的完整路径：
 *   setWCL_SCAN_ABORT → mtkGateRun(wclCommand,4) → wclCommand case 4
 *                     → finishWCLScan()  [闸门内]
 *
 * 用 boot-arg mtkstub603=N 逐级切断（默认 0 = 不干预）：
 *   1  连闸门都不取，直接返回成功      → 区分"取闸门"与"闸门内"
 *   2  取闸门，但 case 4 不调 finishWCLScan → 区分"闸门内分发"与"finishWCLScan 体"
 *   3  调 finishWCLScan，但跳过 mtk_publish_ssids（闸门内 setProperty）
 *
 * 另加 boot-arg mtkfake603=N（秒）：让 watchdog 每 N 秒自己走一遍 603 路径，
 * 这样**不用点网络也能复现**，可以纯靠 boot-arg 二分。
 */
static int mtk_stub603 = -1;
static int mtk_fake603 = -1;

static inline int mtkStub603()
{
    if (mtk_stub603 < 0) {
        int v = 0;
        mtk_stub603 = (PE_parse_boot_argn("mtkstub603", &v, sizeof(v)) && v > 0) ? v : 0;
        XYLog("[SP50] mtkstub603=%d\n", mtk_stub603);
    }
    return mtk_stub603;
}

static int mtk_cur_level = -1;
static int mtk_cycle603 = -1;
unsigned mtk_slot_level;   /* 当前生效的 stub 级别，随 SimpleMtkWlanSlots 发布 */

int mtkCycle603()
{
    if (mtk_cycle603 < 0) {
        int v = 0;
        mtk_cycle603 = (PE_parse_boot_argn("mtkcycle603", &v, sizeof(v)) && v > 0) ? v : 0;
        XYLog("[SP50] mtkcycle603=%d\n", mtk_cycle603);
    }
    return mtk_cycle603;
}

/* 手动级别（mtkstub603）优先；fake 循环开启时用动态级别 */
static inline int mtkLevel603()
{
    return mtk_cur_level >= 0 ? mtk_cur_level : mtkStub603();
}

int mtkFake603()
{
    if (mtk_fake603 < 0) {
        int v = 0;
        mtk_fake603 = (PE_parse_boot_argn("mtkfake603", &v, sizeof(v)) && v > 0) ? v : 0;
        XYLog("[SP50] mtkfake603=%d\n", mtk_fake603);
    }
    return mtk_fake603;
}
static unsigned mtk_slot_hits[704];

/* 0.6.46：点击后的快速发布窗口（200ms），由 watchdog 读取并递减 */
unsigned long mtk_fastpub_ticks;

/*
 * 0.6.54：细粒度"代码点"，只记内存、不写 NVRAM。
 *
 * 放弃 NVRAM 的原因（实测）：用 weak_import 引用 PEWriteNVRAMProperty 后，
 * OpenCore 的 Prelinked injection 直接报 "Invalid Parameter"，kext 装不进去
 * （opencore-2026-12-10-133212.txt:85）。而 0.6.52 的符号集是完全能注入的，
 * 差别只有这一个新符号 —— 所以任何新增外部符号都可能让 OC 拒绝。
 *
 * 因此改成：代码点只写 RAM 的 mtk_step_code，由 watchdog 的
 * mtk_wcl_report 发布到 ioreg 的 SimpleMtkWlanSlots（gc= 字段），
 * 再由用户态落盘轮询器（analysis/freeze_poller.sh）每 2~3 秒落盘。
 * 这样冻死后重启，读 freeze-trace.log 最后一行即有 gc 值。
 *
 * 零新增符号：不引入任何新的未定义符号，保证 OC 能注入。
 *
 * 编码：
 *   490/531/535/603/608/609/612… = 27 的虚表槽号
 *   9001.. = finishWCLScan 内部步骤
 *   9010.. = wclCommand 内部分支
 *   9020/9021/9022 = mtkGateRun 走判断 / runAction / 返回
 *   9101.. = probe / start 启动阶段
 */
volatile unsigned mtk_step_code;    /* 最后进入的代码点 */
volatile unsigned long mtk_step_seq;

static void mtk_nv_bc(unsigned code)
{
    mtk_step_code = code;
    ++mtk_step_seq;
}

void mtk_slot_note(unsigned slot)
{
    if (slot < 704) {
        mtk_slot_hits[slot]++;
        mtk_slot_last = slot;
        mtk_slot_seq++;
        mtk_nv_bc(slot);
    }
}

extern "C" void mtk_nv_mark(unsigned code) { mtk_nv_bc(code); }

static uint32_t mtk_wcl_scan_req, mtk_wcl_scan_decode_fail;
static uint32_t mtk_wcl_join_req, mtk_wcl_join_decode_fail;
static uint32_t mtk_wcl_beacons, mtk_wcl_scandone;
static int      mtk_wcl_last_status;
/* 0.5.33：SCAN_REQ 的返回码。槽位接对之后，下一步要看 27 的请求进
 * beginWCLScan 后被哪条前置条件挡回去（NotReady/Busy/Unsupported）。 */
static uint32_t mtk_wcl_scan_rv_cnt, mtk_wcl_scan_rv_ok;
static int      mtk_wcl_scan_rv_last;
static uint32_t mtk_wcl_scan_wides;
/*
 * 0.5.52：27 的扫描管理器一旦被回 kIOReturnBusy，就认为"还有一次扫描在飞"，
 * 之后再也不下发新的 SCAN_REQ —— 实测 sreq 会永久冻结在这个值上，菜单
 * 开着也不涨。sab = 27 主动 abort 的次数，szb = 我们为了腾位置而中止
 * 手上那次扫描的次数（理想情况下 szb 应恒为 0）。
 */
static uint32_t mtk_wcl_scan_aborts, mtk_wcl_scan_steals;
static uint32_t mtk_wcl_scan_idle_kick;   /* 0.6.9：SCAN 状态空转时被请求补跑的轮数 */
/*
 * 0.5.53：扫描请求被我们以"错误码"打回去的次数，按原因分开记。
 * 27 收不到 ScanDone 时会死等 10 秒再报 -3905，随后扫描管理器停摆 ——
 * 这三个计数一旦涨，就说明是我们把请求吞了。
 */
static uint32_t mtk_wcl_scan_busy_hits;   /* 原先回 Busy 的分支 */
static uint32_t mtk_wcl_scan_state_hits;  /* AUTH/ASSOC 期间 */
static uint32_t mtk_wcl_scan_nr_hits;     /* 接口未 IFF_RUNNING */
static uint32_t mtk_wcl_scan_ans;         /* 因不能扫而补发的 ScanDone 条数 */
/* 0.5.53：最后一次扫描请求的信道范围（27 关联前只发 2.4GHz 子集，
 * 那个子集的扫描每次都在 27 那里 10 秒超时，得看清它到底给了哪些信道）。 */
static uint32_t mtk_wcl_last_chq, mtk_wcl_last_chmin, mtk_wcl_last_chmax;
static uint8_t  mtk_wcl_scan_raw[0x60];
static uint32_t mtk_wcl_scan_raw_len;

/*
 * The beacon counter used to sit on the first line of publishWCLBeacon, so a
 * non-zero value proved nothing: every early return after it still counted.
 * Split it into a funnel so one boot shows exactly which filter drops the
 * frames that airportd needs to build its network list.
 *
 * Stage codes: 1 no node, 2 ssid too long, 3 bad IEs, 4 no channel,
 *              5 channel out of range, 6 allocation failed.
 */
static uint32_t mtk_wcl_bcn_drop[8];
static uint32_t mtk_wcl_bcn_posted;
/*
 * 0.5.36：区分"27 自己发了扫描请求期间发的信标"和"我们后台扫描自己发的"。
 * 27 的 WCL 若只在有活动扫描请求时收结果，那么 bcnIn 里绝大部分应该落在
 * bcnScan 之外 —— 这一个数就能证伪/证实"没有活动请求被丢弃"的猜测。
 */
static uint32_t mtk_wcl_bcn_in_scan;

/* Raw join request.  airportd only sends this when the user picks a network,
 * so the layout has to be captured from a real request: decodeJoin's offsets
 * are hard-coded for the 26 structures and 27 may have moved them. */
static uint8_t  mtk_wcl_join_raw[0x2cc];
static uint32_t mtk_wcl_join_raw_len;

/* Unsolicited scan-done events posted for airportd's benefit (see
 * finishWCLScan).  Kept separate from mtk_wcl_scandone because that one also
 * counts the aborts the command gate generates. */
static uint32_t mtk_wcl_unsol_done;
static uint64_t mtk_wcl_last_unsol_ns;

/*
 * 0.5.42：一次"27 要的扫描"到底是怎么结束的。
 *
 * 驱动自己的日志环证明固件的扫描是健康的：scan done #283..#297 连续上报，
 * 每轮 complete_ch=41、seq 与请求完全一致。而 27 那边每一次扫描都在
 * 整整 20 秒后拿到失败（error=-3905 duration=20.35s），20 秒正好是我们
 * beginWCLScan 里臂上的 scanSource 超时。也就是说"扫描确实扫完了"和
 * "27 收到超时"同时成立 —— 差别只能出在 IEEE80211_EVT_SCAN_DONE 有没有
 * 落到 scanPending 那条分支上。
 *
 * 这几个计数把三种可能彻底拆开，一次开机就能判：
 *
 *   sdE = handleWCLEvent 收到 SCAN_DONE 的次数
 *         0  → end_scan 根本没派发到我们（wmx/handler 接线问题）
 *   sdH = 收到时 scanPending 仍为真、判定成功（正常路径）
 *   sdS = 被 scanSkipCompletion 吃掉一次
 *   sdT = 20 秒超时收尾且 scanCompleted 仍为假的次数
 *   sdR = 因为"扫描期间确实收到过信标"而提前收尾的次数
 */
static uint32_t mtk_sd_events, mtk_sd_hits, mtk_sd_skips;
static uint32_t mtk_sd_timeouts, mtk_sd_rescued;
static uint32_t mtk_sd_bcn_base;
static uint64_t mtk_sd_start_ns;
static uint32_t mtk_sd_last_ms;
/*
 * 0.5.46：完成事件有没有把 27 的扫描标识回带。
 *
 * 只发 4 字节 status 时，27 读到 identifier=0，把它当成"驱动自己内部
 * 扫完"，于是请求方继续等（每次 20 秒兜底），攒够次数后整个扫描通道
 * 停摆。sdI = 带 id 的完成次数，sid = 最后一次的 id。
 */
/*
 * 0.5.47：完成事件只能发 4 字节（27 的 scanDoneEventHandler 校验长度，
 * 收到 8 字节直接丢弃，见 WCL.hpp 的说明）。这 4 字节是扫描标识。
 *
 * 可是标识到底在 apple80211ScanRequest 的哪个偏移上，一直没实证过：
 * 0.5.46 按偏移 0 读，拿到的是 1（很像结构版本号），而解码失败的那几次
 * 偏移 0 是 0xe00002eb 这类垃圾。所以这里把每个成功解析的请求头 0x58
 * 字节留两份（当前 + 上一次），下一次重启后对比两次请求就能看出哪个
 * dword 在递增 —— 那个才是 27 的扫描标识。
 */
static uint8_t  mtk_req_hdr[0x58];
static uint8_t  mtk_req_hdr_prev[0x58];
static uint32_t mtk_req_hdr_have;
static uint32_t mtk_sd_ids, mtk_sd_last_id;
/* 0.5.47：wclScanId 取自请求头哪个字节偏移（0 = 第一个 dword）。 */
static uint32_t mtk_sd_id_off;
static int      mtk_sd_last_status;

/*
 * 0.5.45：airportd 的扫描为什么"20 秒后才失败"。
 *
 * 0.5.44 的 corecapture 日志里，每一次机场发起扫描，都在我们的 20 秒兜底
 * 之后被 airportd 记成 "Completed scan ... error=-3905 duration=20.29s"；
 * 同时 IO80211PeerManager 每 5 秒打印一条
 *
 *   setScanningState: _scanningState:0x0, source:DriverInternalScanDone
 *
 * 也就是说：我们发的 ScanDone 被 27 归类成"驱动自己内部扫描结束"，而机场
 * 要的那次扫描的完成通知它从没收到。原因就在旧版 notifyBackgroundWCLScan
 * 里那句无条件 finishWCLScan()：只要当前没有我们记账的 pending 扫描，它就
 * 每 5 秒往 WCL 灌一个"扫描完成"。这些无关的完成会把机场的扫描管理状态
 * 搅乱，也让 P2P 侧一直以为驱动内部刚扫完。
 *
 * 0.5.45 起：只有机场真的要过扫描（sreq>0，本机实测 18 次）才收尾，绝不再
 * 自发送假的完成；真收尾仍然走 IEEE80211_EVT_SCAN_DONE → 状态机 → 定时器
 * 归零这条路，或者 12 秒后按"已经投递过信标"兜底。
 */

/*
 * 0.5.43：为什么只有 Campus_net 这一条在 WCL 缓存里"没有安全信息"。
 *
 * 内核 corecapture 的 Scan Updated 记录（1088 条）把网络按安全字段分成了
 * 两组，界限干净得不像巧合：
 *
 *   enc=0x8 akm=0x4   OnePlus/DIRECT-Redmi/中文名热点 …… 188 条，全部正常
 *   enc=0x1 akm=0x0   Campus_net                          1504 条，一条不剩
 *
 * 也就是说我们交给 WCL 的信标里，只有这一个网络被解析成"无 AKM"。而它
 * 正是用户要连的那个。27 的点击流程要先在扫描缓存里找到与已保存配置
 * 安全类型相符的候选，找不到就不发关联 —— 这跟实测 assoc=0、定向扫描
 * 为 0、ASSOC 请求在 airportd 内部排 120 秒完全吻合。
 *
 * 这里把两条 RSN IE 抓出来：A = 收到的原始 RSN IE，B = 经
 * selectWPA2TransitionMode 改写后真正发出去的 RSN IE。两者一对比就能
 * 判断是"改写写坏了"还是"别处弄丢的"。
 */
static uint32_t mtk_wcl_rsn_captured, mtk_wcl_rsn_rewrites;
/* 0.5.44：帧里没有 RSN IE、但 net80211 已经解析出 RSN 时补发的次数。 */
static uint32_t mtk_wcl_rsn_injected;

/*
 * 0.5.44：把"这条信标到底带了哪些 IE"变成证据。
 *
 * 27 的扫描缓存把 Campus_net 记成 enc=0x1 akm=0（无加密），其余网络都是
 * enc=0x8 akm=0x4。到底是帧里没有 RSN IE（AP 真的是开放网络），还是有
 * RSN IE 而字段没被 27 读出来，只看 IE 编号序列就能定案：
 *   rsn=1            → IE 48 在，问题在我们的上报字段
 *   rsn=0 mb=1       → 只有 Multi-BSSID(71)，安全参数要靠继承
 *   rsn=0 mb=0       → 帧里确实没有，AP 就是开放的
 */
#define MTK_PB_SLOTS 4

struct mtk_pb_slot {
	uint8_t  used;
	uint8_t  bssid[6];
	uint8_t  ch;
	uint8_t  rsn;
	uint8_t  mb;
	uint8_t  wpa;
	uint8_t  ssidLen;
	uint16_t cap;
	uint16_t ieLen;
	uint32_t akm;
	uint32_t proto;
	uint8_t  nIds;
	uint8_t  ids[20];
	uint8_t  rsnLen;
	uint8_t  rsnHex[26];
	char     ssid[21];
};

static struct mtk_pb_slot mtk_pb[MTK_PB_SLOTS];
static uint32_t mtk_pb_tot, mtk_pb_norsn, mtk_pb_withrsn, mtk_pb_mb;

static bool
mtk_has_ie(const uint8_t *ies, size_t length, uint8_t id)
{
	if (ies == nullptr)
		return false;
	for (size_t off = 0; off + 2 <= length; ) {
		size_t size = size_t(ies[off + 1]) + 2;
		if (size > length - off)
			return false;
		if (ies[off] == id)
			return true;
		off += size;
	}
	return false;
}

static void
mtk_probe_ies(const ieee80211_node *node, const uint8_t *ies, size_t length,
    unsigned channel)
{
	struct mtk_pb_slot *pb;
	int i, slot = -1, freeSlot = -1;
	bool hasRsn = mtk_has_ie(ies, length, 48);

	mtk_pb_tot++;
	if (hasRsn)
		mtk_pb_withrsn++;
	else
		mtk_pb_norsn++;

	/* 有 RSN 的进 2/3 号槽做对照，没有的进 0/1 号槽，同一 BSSID 只记一次。 */
	int base = hasRsn ? 2 : 0;
	for (i = 0; i < MTK_PB_SLOTS; i++) {
		if (mtk_pb[i].used &&
		    IEEE80211_ADDR_EQ(mtk_pb[i].bssid, node->ni_bssid)) {
			slot = i;
			break;
		}
		if (!mtk_pb[i].used && freeSlot < 0 && i >= base && i < base + 2)
			freeSlot = i;
	}
	if (slot < 0)
		slot = freeSlot;
	if (slot < 0)
		return;
	pb = &mtk_pb[slot];
	bzero(pb, sizeof(*pb));
	pb->used = 1;
	memcpy(pb->bssid, node->ni_bssid, 6);
	pb->ch = (uint8_t)(channel > 0xff ? 0xff : channel);
	pb->cap = node->ni_capinfo;
	pb->ieLen = (uint16_t)(length > 0xffff ? 0xffff : length);
	pb->akm = node->ni_rsnakms;
	pb->proto = node->ni_rsnprotos;
	pb->ssidLen = node->ni_esslen < 20 ? node->ni_esslen : 20;
	for (i = 0; i < pb->ssidLen; i++) {
		uint8_t c = node->ni_essid[i];
		pb->ssid[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
	}
	for (size_t off = 0; off + 2 <= length; ) {
		size_t size = size_t(ies[off + 1]) + 2;
		if (size > length - off)
			break;
		switch (ies[off]) {
		case 48:
			pb->rsn = 1;
			pb->rsnLen = (uint8_t)(size > sizeof(pb->rsnHex) ? sizeof(pb->rsnHex) : size);
			memcpy(pb->rsnHex, ies + off, pb->rsnLen);
			break;
		case 71:
			pb->mb = 1;
			mtk_pb_mb++;
			break;
		case 221:
			pb->wpa = 1;
			break;
		default:
			break;
		}
		if (pb->nIds < sizeof(pb->ids))
			pb->ids[pb->nIds++] = ies[off];
		off += size;
	}
}
static uint8_t  mtk_wcl_rsn_a[48], mtk_wcl_rsn_b[48], mtk_wcl_rsn_a0[48];
static uint32_t mtk_wcl_rsn_a_len, mtk_wcl_rsn_b_len, mtk_wcl_rsn_a0_len;
static uint32_t mtk_wcl_rsn_akm, mtk_wcl_rsn_proto, mtk_wcl_rsn_cipher;
static uint32_t mtk_wcl_rsn_cap, mtk_wcl_rsn_esslen;
static char     mtk_wcl_rsn_ssid[33];

/* 0.6.28：投给 27 的信标里 SSID 是从哪来的。
 * fix=节点字段为空、从原始 IE 里补上的条数；len=最后一条的 SSID 长度；
 * zero=连 IE 里也没有 SSID 的条数（隐藏网络）。 */
static uint32_t mtk_bcn_ssid_fix, mtk_bcn_ssid_len, mtk_bcn_ssid_zero;
static uint32_t mtk_bcn_flags;

static uint32_t
mtk_ie_copy(const uint8_t *ies, size_t length, uint8_t id, uint8_t *out,
    uint32_t outMax)
{
	if (ies == nullptr)
		return 0;
	for (size_t off = 0; off + 2 <= length; ) {
		size_t size = size_t(ies[off + 1]) + 2;
		if (size > length - off)
			return 0;
		if (ies[off] == id) {
			uint32_t n = size > outMax ? outMax : (uint32_t)size;
			memcpy(out, ies + off, n);
			return n;
		}
		off += size;
	}
	return 0;
}

/* 扫描期间已经投递给 27 的信标数（本次请求累计）。0 表示这次扫描
 * 一条结果都没有，不能当成功收尾。 */
static uint32_t
mtk_sd_progress(void)
{
	if (mtk_wcl_bcn_in_scan < mtk_sd_bcn_base)
		return 0;
	return mtk_wcl_bcn_in_scan - mtk_sd_bcn_base;
}

/*
 * 0.5.31：虚函数入口计数（与虚表槽号无关，直接证明"27 到底调了哪个函数"）。
 *
 * 追踪器给的是槽号，但"我们的表第 N 槽 = 27 的第几槽"一直是推断 ——
 * 位移假设和"27 的表与我们一致"这两种可能都能解释已有现象，导致每轮
 * 都在猜。这里改成在函数体里自己记账：谁被调过，一目了然。
 *
 *   sreq  = setWCL_SCAN_REQ()      27 主动要一次前台扫描
 *   assoc = setWCL_ASSOCIATE()     27 要关联某个网络
 *   bg    = setWCL_CONFIG_BGSCAN() 27 下发后台扫描配置
 *   bgp   = setWCL_CONFIG_BG_PARAMS()
 */
static uint32_t mtk_wcl_sreq_hits, mtk_wcl_assoc_hits;
static uint32_t mtk_wcl_bgcfg_hits, mtk_wcl_bgpar_hits;
static uint8_t  mtk_wcl_bgcfg_raw[0x60];
static uint32_t mtk_wcl_bgcfg_len;
/* 0.5.34：定向扫描（带 SSID）的证据。点到具体网络时 27 若真的发起连接，
 * 第一步一定是带着 SSID 的扫描；这里记次数与最后一次的 SSID。 */
static uint8_t  mtk_wcl_scan_ssid[33];
static uint32_t mtk_wcl_scan_ssid_len, mtk_wcl_scan_dir;

extern "C" void
mtk_wcl_cmd_seen(uintptr_t cmd)
{
	if (cmd < MTKWCL_CMD_SLOTS)
		mtk_wcl_cmd_hits[cmd]++;
}

extern "C" void
mtk_wcl_scan_result(bool decoded, const void *req, size_t len)
{
	mtk_wcl_scan_req++;
	if (!decoded) {
		mtk_wcl_scan_decode_fail++;
		if (req != NULL) {
			if (len > sizeof(mtk_wcl_scan_raw))
				len = sizeof(mtk_wcl_scan_raw);
			memcpy(mtk_wcl_scan_raw, req, len);
			mtk_wcl_scan_raw_len = (uint32_t)len;
		}
	}
}

extern "C" void
mtk_wcl_join_result(bool decoded, const void *req, size_t len)
{
	mtk_wcl_join_req++;
	if (decoded)
		return;
	mtk_wcl_join_decode_fail++;
	if (req != NULL) {
		if (len > sizeof(mtk_wcl_join_raw))
			len = sizeof(mtk_wcl_join_raw);
		memcpy(mtk_wcl_join_raw, req, len);
		mtk_wcl_join_raw_len = (uint32_t)len;
	}
}

extern "C" void mtk_wcl_beacon_hit(void) { mtk_wcl_beacons++; }

extern "C" void
mtk_wcl_beacon_drop(int stage)
{
	if (stage >= 0 && stage < (int)(sizeof(mtk_wcl_bcn_drop) / sizeof(mtk_wcl_bcn_drop[0])))
		mtk_wcl_bcn_drop[stage]++;
}

extern "C" void mtk_wcl_beacon_posted(void) { mtk_wcl_bcn_posted++; }
extern "C" void mtk_wcl_beacon_in_scan(int yes) { if (yes) mtk_wcl_bcn_in_scan++; }

extern "C" void mtk_wcl_unsol_hit(void) { mtk_wcl_unsol_done++; }

/*
 * A beacon that never leaves the driver and a beacon that leaves but is
 * discarded by airportd look identical from every counter above, because the
 * return value of postMessage was never inspected.  Record it, together with
 * the lifecycle notifications that tell airportd the radio may be powered.
 */
static uint32_t mtk_wcl_post_ok, mtk_wcl_post_fail;
static uint32_t mtk_wcl_ready_evt, mtk_wcl_avail_post;
static uint32_t mtk_wcl_power_on, mtk_wcl_power_off;
/*
 * 0.5.61：关联成功后是否已经把 link up 交给 IO80211 核。
 * 用文件级静态量而不是成员变量 —— 加成员会改变
 * AirportItlwmSkywalkInterface 的对象布局，而这个工程是
 * 增量链接（build_gate.sh 只重编 9 个 .o，其余复用）,
 * 未重编的旧 .o 仍按旧偏移取成员，会静默写坏内存。
 * 全系统只有一个会 join 的接口实例，静态量足够。
 */
static bool mtk_wcl_up_reported;

extern "C" void
mtk_wcl_post(int rv)
{
	if (rv == 0)
		mtk_wcl_post_ok++;
	else
		mtk_wcl_post_fail++;
}

extern "C" void mtk_wcl_ready_event(void) { mtk_wcl_ready_evt++; }
extern "C" void mtk_wcl_avail_event(void) { mtk_wcl_avail_post++; }
extern "C" void mtk_wcl_power(int on)
{
	if (on)
		mtk_wcl_power_on++;
	else
		mtk_wcl_power_off++;
}

/*
 * 27 polls the associate entry point every few seconds with a buffer that
 * carries no candidate at all: only its 8 byte header is non-zero, the
 * remaining 708 bytes are zeros.  decodeJoin rejects that, beginWCLJoin
 * answered kIOReturnBadArgument, and airportd retried forever -- which appears
 * to wedge its request scheduler (no scan request, no scan result query, no
 * BSS list).  Such a request asks for nothing, so it can be accepted.
 */
static uint32_t mtk_wcl_join_empty_hits;

extern "C" int
mtk_wcl_join_is_empty(const void *req, size_t len)
{
	const uint8_t *p = (const uint8_t *)req;
	size_t i;

	if (p == NULL || len <= 8)
		return 0;
	for (i = 8; i < len; i++)
		if (p[i] != 0)
			return 0;
	return 1;
}

extern "C" void mtk_wcl_join_empty(void) { mtk_wcl_join_empty_hits++; }

/* DriverAvailable was only ever posted once, at boot.  airportd restarts on
 * its own and then never learns the driver is usable again, so re-announce it
 * from the watchdog (see reannounceWCLDriver). */
static uint64_t mtk_wcl_last_avail_ns;

/*
 * 0.5.21：把这些"人造事件"默认关掉。
 *
 * 27 的取证里出现了一个很硬的自相矛盾：
 *   驱动每隔 10 秒重播一次 DriverAvailable（airportd 日志里
 *   DRIVER_AVAILABLE/55 三分钟 18 次），同时每 5 秒补一个无源 ScanDone
 *   （done=51 / u=11），但 airportd 从来没发过一次真正的扫描
 *   （WCL 账本 scan=0，airportd 侧一条 SCAN 请求都没有）。
 * 它只干一件事：每 10 秒重新 "发现"一次驱动，然后重问一遍
 * GET VIRTUAL INTF ROLE（err=-3903），循环不止。
 *
 * 也就是说这两个补丁事件在 26 上是拐杖，在 27 上把 airportd 的状态机
 * 一直按在"重新初始化"里，它永远走不到发扫描那一步。
 * 默认关闭，需要旧行为时 boot-args 加 mtkfakewcl=1。
 */
static int mtk_wcl_fake_events = -1;

static int
mtk_wcl_fake_allowed(void)
{
	if (mtk_wcl_fake_events < 0) {
		int v = 0;
		mtk_wcl_fake_events =
		    (PE_parse_boot_argn("mtkfakewcl", &v, sizeof(v)) && v) ? 1 : 0;
	}
	return mtk_wcl_fake_events;
}

extern "C" void
mtk_wcl_scandone_hit(int status)
{
	mtk_wcl_scandone++;
	mtk_wcl_last_status = status;
}

extern "C" void
mtk_wcl_scan_start(int rv)
{
	mtk_wcl_scan_rv_cnt++;
	mtk_wcl_scan_rv_last = rv;
	if (rv == 0)
		mtk_wcl_scan_rv_ok++;
}

extern "C" void
mtk_wcl_scan_widened(void)
{
	mtk_wcl_scan_wides++;
}

static uint32_t
rh_dw(const uint8_t *p, unsigned off)
{
	return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) |
	    ((uint32_t)p[off + 2] << 16) | ((uint32_t)p[off + 3] << 24);
}

#ifdef AIRPORT_WCL
/* 0.6.8：选网诊断计数器，定义在 mtk80211/openbsd/net80211/ieee80211_node.c。 */
extern unsigned mtk_idle_stops;
extern unsigned mtk_sel_rounds, mtk_sel_nulls, mtk_sel_nodes, mtk_sel_ssid,
    mtk_sel_bssid, mtk_sel_refused, mtk_sel_fail, mtk_sel_ch, mtk_sel_deslen,
    mtk_sel_deschan, mtk_sel_desreq;
extern int mtk_sel_rssi;
extern uint8_t mtk_sel_desbssid[6];
extern char mtk_sel_dessid[36];
#endif

extern "C" void
mtk_wcl_report(IOService *target, int state, unsigned nodes)
{
	char buf[1536];	unsigned long long mask = 0;
	unsigned total = 0;
	size_t off;
	int i;

	if (target == NULL)
		return;
	for (i = 0; i < MTKWCL_CMD_SLOTS; i++) {
		if (mtk_wcl_cmd_hits[i] != 0) {
			mask |= 1ULL << i;
			total += mtk_wcl_cmd_hits[i];
		}
	}
	off = (size_t)snprintf(buf, sizeof(buf),
	    "cmdMask=0x%llx c0=%u c12=%u c13=%u tot=%u ok=%u fail=%u "
	    "rdy=%u avail=%u pw=%u/%u "
	    "scan=%u decFail=%u done=%u st=%d "
	    "join=%u joinFail=%u jEmpty=%u state=%d nodes=%u "
	    "bcnIn=%u bcnPost=%u d1=%u d2=%u d3=%u d4=%u d5=%u d6=%u u=%u fk=%d "
	    "sdE=%u sdH=%u sdS=%u sdT=%u sdR=%u sdSt=0x%x sdMs=%u sdI=%u sid=%u sdOff=%u sab=%u szb=%u sxb=%u sxs=%u sxn=%u sxA=%u chq=%u ch=%u-%u raw=",
	    mask, mtk_wcl_cmd_hits[0], mtk_wcl_cmd_hits[12],
	    mtk_wcl_cmd_hits[13], total, mtk_wcl_post_ok, mtk_wcl_post_fail,
	    mtk_wcl_ready_evt, mtk_wcl_avail_post,
	    mtk_wcl_power_on, mtk_wcl_power_off,
	    mtk_wcl_scan_req, mtk_wcl_scan_decode_fail, mtk_wcl_scandone,
	    mtk_wcl_last_status, mtk_wcl_join_req, mtk_wcl_join_decode_fail,
	    mtk_wcl_join_empty_hits,
	    state, nodes, mtk_wcl_beacons, mtk_wcl_bcn_posted,
	    mtk_wcl_bcn_drop[1], mtk_wcl_bcn_drop[2], mtk_wcl_bcn_drop[3],
	    mtk_wcl_bcn_drop[4], mtk_wcl_bcn_drop[5], mtk_wcl_bcn_drop[6],
	    mtk_wcl_unsol_done, mtk_wcl_fake_allowed(),
	    mtk_sd_events, mtk_sd_hits, mtk_sd_skips, mtk_sd_timeouts,
	    mtk_sd_rescued, (unsigned)mtk_sd_last_status, mtk_sd_last_ms,
	    mtk_sd_ids, mtk_sd_last_id, mtk_sd_id_off,
	    mtk_wcl_scan_aborts, mtk_wcl_scan_steals,
	    mtk_wcl_scan_busy_hits, mtk_wcl_scan_state_hits,
	    mtk_wcl_scan_nr_hits, mtk_wcl_scan_ans,
	    mtk_wcl_last_chq, mtk_wcl_last_chmin, mtk_wcl_last_chmax);
	for (i = 0; i < (int)mtk_wcl_scan_raw_len && off + 3 < sizeof(buf); i++)
		off += (size_t)snprintf(buf + off, sizeof(buf) - off, "%02x",
		    mtk_wcl_scan_raw[i]);
	if (mtk_wcl_scan_raw_len == 0)
		(void)snprintf(buf + off, sizeof(buf) - off, "none");
	/*
	 * 0.5.47：最近两次请求的头部 dword（各取 0x00..0x5c）。两次对比，
	 * 递增的那个 dword 就是 27 的扫描标识。
	 */
	if (mtk_req_hdr_have != 0 && off + 16 < sizeof(buf)) {
		static const unsigned kDwords = 24;
		off += (size_t)snprintf(buf + off, sizeof(buf) - off,
		    " hdr=%u cur=", mtk_req_hdr_have);
		for (i = 0; (unsigned)i < kDwords && off + 10 < sizeof(buf); i++)
			off += (size_t)snprintf(buf + off, sizeof(buf) - off,
			    "%08x%c", rh_dw(mtk_req_hdr, (unsigned)i * 4),
			    (unsigned)i + 1 == kDwords ? ' ' : ',');
		off += (size_t)snprintf(buf + off, sizeof(buf) - off, "prv=");
		for (i = 0; (unsigned)i < kDwords && off + 10 < sizeof(buf); i++)
			off += (size_t)snprintf(buf + off, sizeof(buf) - off,
			    "%08x%c", rh_dw(mtk_req_hdr_prev, (unsigned)i * 4),
			    (unsigned)i + 1 == kDwords ? ' ' : ',');
	}
    if (off < sizeof(buf) - 4)
        off += (size_t)snprintf(buf + off, sizeof(buf) - off,
            " sreq=%u assoc=%u bg=%u bgp=%u sok=%u srv=0x%x w=%u sdir=%u bcnScan=%u ik=%u sssid=",
            mtk_wcl_sreq_hits, mtk_wcl_assoc_hits,
            mtk_wcl_bgcfg_hits, mtk_wcl_bgpar_hits,
            mtk_wcl_scan_rv_ok, (unsigned)mtk_wcl_scan_rv_last,
            mtk_wcl_scan_wides, mtk_wcl_scan_dir, mtk_wcl_bcn_in_scan,
            mtk_wcl_scan_idle_kick);
    for (uint32_t i = 0; i < mtk_wcl_scan_ssid_len && off + 2 < sizeof(buf); ++i) {
        unsigned char c = mtk_wcl_scan_ssid[i];
        buf[off++] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
    }
    if (mtk_wcl_scan_ssid_len == 0 && off + 5 < sizeof(buf))
        off += (size_t)snprintf(buf + off, sizeof(buf) - off, "none");
    if (off + 6 < sizeof(buf))
        off += (size_t)snprintf(buf + off, sizeof(buf) - off, " bgr=");
	for (i = 0; i < (int)mtk_wcl_bgcfg_len && off + 3 < sizeof(buf); i++)
		off += (size_t)snprintf(buf + off, sizeof(buf) - off, "%02x",
		    mtk_wcl_bgcfg_raw[i]);
	if (mtk_wcl_bgcfg_len == 0 && off + 3 < sizeof(buf))
		(void)snprintf(buf + off, sizeof(buf) - off, "none");
	/*
	 * 0.6.8：选网诊断（见 ieee80211_node.c 里的 mtk_sel_*）。
	 * r=轮数 n=没选中 N=节点数 S=ESSID命中 B=BSSID命中 X=目标被拒次数
	 * f=最近拒绝码 c/r=被拒候选信道与 rssi req=join_requested
	 * dc=目标信道 ds=目标 ESSID db=目标 BSSID
	 */
	if (off + 220 < sizeof(buf))
		off += (size_t)snprintf(buf + off, sizeof(buf) - off,
		    " sel=r%u/n%u idle=%u N%u S%u B%u X%u f0x%x c%u r%d req=%u dc=%u ds=%s"
		    " db=%02x:%02x:%02x:%02x:%02x:%02x",
		    mtk_sel_rounds, mtk_sel_nulls, mtk_idle_stops, mtk_sel_nodes,
		    mtk_sel_ssid,
		    mtk_sel_bssid, mtk_sel_refused, mtk_sel_fail, mtk_sel_ch,
		    mtk_sel_rssi, mtk_sel_desreq, mtk_sel_deschan, mtk_sel_dessid,
		    mtk_sel_desbssid[0], mtk_sel_desbssid[1], mtk_sel_desbssid[2],
		    mtk_sel_desbssid[3], mtk_sel_desbssid[4], mtk_sel_desbssid[5]);
	/*
	 * 0.6.46：槽位记账快照。last 是最后进入的槽 —— 卡死时它就是元凶。
	 * 只列 460..703 里命中过的，够看且不会把属性撑爆。
	 */
	{
		char sbuf[640]; size_t so = 0; int k;
		so += (size_t)snprintf(sbuf + so, sizeof(sbuf) - so,
		    "last=%u seq=%lu lvl=%u gc=%u gs=%lu n=",
		    mtk_slot_last, mtk_slot_seq, mtk_slot_level,
		    mtk_step_code, mtk_step_seq);
		for (k = 460; k < 704 && so + 24 < sizeof(sbuf); k++)
			if (mtk_slot_hits[k])
				so += (size_t)snprintf(sbuf + so, sizeof(sbuf) - so,
				    "%d:%u,", k, mtk_slot_hits[k]);
		target->setProperty("SimpleMtkWlanSlots", sbuf);
	}
	/* 0.6.51：SSID 快照在这里落地（watchdog 线程，不在 commandGate 内） */
	if (mtk_ssids_pending) {
		mtk_ssids_pending = 0;
		target->setProperty("SimpleMtkWlanSsids", mtk_ssids_buf);
	}

	/* 0.6.61：闸门内记录的那批调试属性在这里落地（闸门外） */
	if (mtk_pp_n) {
		unsigned pn = mtk_pp_n; mtk_pp_n = 0;
		for (unsigned pi = 0; pi < pn; pi++) {
			if (mtk_pp[pi].isstr) {
				OSString *pv = OSString::withCString(mtk_pp[pi].sval);
				if (pv) { target->setProperty(mtk_pp[pi].key, pv); pv->release(); }
			} else {
				target->setProperty(mtk_pp[pi].key, mtk_pp[pi].val, mtk_pp[pi].bits);
			}
		}
	}

	/* 0.6.60：SP6TL 等 19 个调试属性改为这里统一发布（闸门外） */
	if (mtk_tl_dbg_pending) {
		mtk_tl_dbg_pending = 0;
		target->setProperty("SP99TL", mtk_tl_dbg_buf);
	}

	/* 0.6.52：SP75Opt 同理（原来发到无注册表节点的接口对象，ioreg 读不到） */
	if (mtk_opt_pending) {
		mtk_opt_pending = 0;
		target->setProperty("SP75Opt", mtk_opt_buf);
	}

	target->setProperty("SimpleMtkWlanWcl", buf);

	/*
	 * 0.5.43：RSN IE 抓包。A 是收到的原始 RSN IE，B 是改写后真正发给
	 * 27 的那条。内核缓存把 Campus_net 记成 enc=0x1/akm=0，其余网络都正常，
	 * 这两串十六进制就能直接指出是不是 selectWPA2TransitionMode 写坏了。
	 */
	{
		char rsn[700];
		size_t ro = 0;
		int k;

		ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro,
		    "cap=0x%04x akm=0x%x proto=0x%x ci=0x%x sl=%u rw=%u ssid=",
		    mtk_wcl_rsn_cap, mtk_wcl_rsn_akm, mtk_wcl_rsn_proto,
		    mtk_wcl_rsn_cipher, mtk_wcl_rsn_esslen, mtk_wcl_rsn_rewrites);
		for (k = 0; k < 32 && mtk_wcl_rsn_ssid[k] != 0 && ro + 2 < sizeof(rsn); k++)
			rsn[ro++] = (mtk_wcl_rsn_ssid[k] >= 0x20 && mtk_wcl_rsn_ssid[k] < 0x7f)
			    ? mtk_wcl_rsn_ssid[k] : '.';
		if (ro + 8 < sizeof(rsn))
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, " a=%u:",
			    mtk_wcl_rsn_a_len);
		for (k = 0; k < (int)mtk_wcl_rsn_a_len && ro + 3 < sizeof(rsn); k++)
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, "%02x",
			    mtk_wcl_rsn_a[k]);
		if (ro + 8 < sizeof(rsn))
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, " b=%u:",
			    mtk_wcl_rsn_b_len);
		for (k = 0; k < (int)mtk_wcl_rsn_b_len && ro + 3 < sizeof(rsn); k++)
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, "%02x",
			    mtk_wcl_rsn_b[k]);
		if (ro + 8 < sizeof(rsn))
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, " a0=%u:",
			    mtk_wcl_rsn_a0_len);
		for (k = 0; k < (int)mtk_wcl_rsn_a0_len && ro + 3 < sizeof(rsn); k++)
			ro += (size_t)snprintf(rsn + ro, sizeof(rsn) - ro, "%02x",
			    mtk_wcl_rsn_a0[k]);
		target->setProperty("SimpleMtkWlanRsn", rsn);
	}

	/*
	 * 0.5.44：每条信标的 IE 编号序列。IDS 里有 48 说明 RSN 在帧里；
	 * 只有 71 说明是 Multi-BSSID，安全参数靠继承；两者都没有就是开放网络。
	 */
	{
		char ie[1400];
		size_t io = 0;
		int k, j;

		io += (size_t)snprintf(ie + io, sizeof(ie) - io,
		    "tot=%u rsn=%u norsn=%u mb=%u inj=%u",
		    mtk_pb_tot, mtk_pb_withrsn, mtk_pb_norsn, mtk_pb_mb,
		    mtk_wcl_rsn_injected);
		for (k = 0; k < MTK_PB_SLOTS; k++) {
			struct mtk_pb_slot *pb = &mtk_pb[k];

			if (!pb->used || io + 32 >= sizeof(ie))
				continue;
			io += (size_t)snprintf(ie + io, sizeof(ie) - io,
			    " | %s %02x:%02x:%02x:%02x:%02x:%02x ch=%u cap=0x%04x "
			    "len=%u akm=0x%x pr=0x%x rsn=%u mb=%u wpa=%u ids=",
			    pb->ssidLen ? pb->ssid : "(hidden)",
			    pb->bssid[0], pb->bssid[1], pb->bssid[2],
			    pb->bssid[3], pb->bssid[4], pb->bssid[5],
			    pb->ch, pb->cap, pb->ieLen, pb->akm, pb->proto,
			    pb->rsn, pb->mb, pb->wpa);
			for (j = 0; j < (int)pb->nIds && io + 6 < sizeof(ie); j++)
				io += (size_t)snprintf(ie + io, sizeof(ie) - io,
				    j ? ",%u" : "%u", pb->ids[j]);
			if (pb->rsn != 0 && io + 8 < sizeof(ie)) {
				io += (size_t)snprintf(ie + io, sizeof(ie) - io,
				    " hex=");
				for (j = 0; j < (int)pb->rsnLen && io + 3 < sizeof(ie); j++)
					io += (size_t)snprintf(ie + io,
					    sizeof(ie) - io, "%02x", pb->rsnHex[j]);
			}
		}
		target->setProperty("SimpleMtkWlanIe", ie);
	}

	/* The join request is too big for the text property above, so publish it
	 * as raw data.  "ioreg -a" renders it as base64, which is lossless. */
	if (mtk_wcl_join_raw_len != 0) {
		OSData *raw = OSData::withBytes(mtk_wcl_join_raw, mtk_wcl_join_raw_len);
		if (raw != NULL) {
			target->setProperty("SimpleMtkWlanWclJoin", raw);
			raw->release();
		}
	}
}

struct AirportItlwmSkywalkInterface::CountryUpdate {
    AirportItlwmSkywalkInterface *interface;
    AirportItlwm *controller;
    IOCommandGate *gate;
    IO80211WorkQueue *queue;
    thread_call_t call;
};

void AirportItlwmSkywalkInterface::deferWCLCountryUpdate()
{
    auto queue = instance->getWorkQueue();
    if (wclStopping || !_fCommandGate || !queue)
        return;
    auto update = static_cast<CountryUpdate *>(IOMalloc(sizeof(CountryUpdate)));
    if (!update)
        return;
    update->call = thread_call_allocate(wclCountryUpdateThread, update);
    if (!update->call) {
        IOFree(update, sizeof(*update));
        return;
    }
    update->interface = this;
    update->controller = instance;
    update->gate = _fCommandGate;
    update->queue = queue;
    retain();
    instance->retain();
    update->gate->retain();
    queue->retain();
    thread_call_enter(update->call);
}

void AirportItlwmSkywalkInterface::wclCountryUpdateThread(void *arg, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    // Native country notifications synchronously query WCL. Holding the gate
    // is necessary, but executing on the driver's workloop thread is forbidden.
    update->gate->runAction(wclCountryUpdateGated, update);
    thread_call_free(update->call);
    update->interface->release();
    update->controller->release();
    update->gate->release();
    update->queue->release();
    IOFree(update, sizeof(*update));
}

IOReturn AirportItlwmSkywalkInterface::wclCountryUpdateGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto update = static_cast<CountryUpdate *>(arg);
    if (update->interface->wclStopping)
        return kIOReturnNotReady;
    if (!update->queue->inGate() || update->queue->onThread())
        return kIOReturnNotPermitted;
    update->interface->postMessage(APPLE80211_M_COUNTRY_CODE_CHANGED, nullptr, 0, false);
    return kIOReturnSuccess;
}

bool AirportItlwmSkywalkInterface::initWCL()
{
    joinTimer = IOTimerEventSource::timerEventSource(this, wclJoinTimeout);
    if (!joinTimer)
        return false;
    return instance->getWorkQueue()->addEventSource(joinTimer) == kIOReturnSuccess;
}

/*
 * 0.5.00：airportd 的电源/接口查询入口。
 *
 * 之前这六个虚函数一个都没实现，全部落到基类空桩：
 *   - airportd 发 [GET POWER] 收到 err=45 (kIOReturnUnsupported)
 *   - 系统设置里 Wi-Fi 恒定显示"关闭"，/usr/sbin/networksetup 认得出 en1，
 *     但 CoreWLAN 侧拿不到接口名（wdutil: Interface Name = (null)）
 *
 * 现在的做法：自己维护一份状态，WCL 的 on/off 回调打进来，查询直接读。
 * 这只是"让上层看得见这块网卡"，真正射频开关还是要走固件。
 */
void AirportItlwmSkywalkInterface::powerOnNotification(void)
{
    XYLog("[SP50] powerOnNotification (was %d)\n", sp50PowerOn);
    sp50PowerOn = true;
    sp50InterfaceEnabled = true;
    setProperty("SP50Power", "on");
    publishCountryCode();
    /*
     * 0.5.54：27 上电时会重建/重配 MAC agent，这里再提交一次硬件地址，
     * 保证后续关联请求（MAC 全 0 = 沿用当前）拿到的是真实地址。
     */
    mtk_seed_mac_agent_on_power();
}

/*
 * 0.5.34：监管域。
 *
 * 27 上 80211 的 IO80211CountryCode 一直是 "00"、IO80211Locale "Unknown"，
 * 于是它只肯扫"世界通用"的 5GHz 信道（实测 SCAN_REQ 里只有 36..173 共 27 个），
 * 2.4GHz 全部被当成未授权。点一个 2.4GHz 的网络时，airportd 在把关联请求
 * 交给驱动之前就判死 —— 这正好是"转圈后无法加入，而驱动侧 assoc 一直是 0"。
 *
 * 这里把有效的监管域写到接口属性上：boot-arg itlwm_cc=XX 优先，
 * 其次固件自己的国家码，固件给不出（空 / ZZ / 00）时用 CN 兜底。
 */
void AirportItlwmSkywalkInterface::publishCountryCode(void)
{
    char cc[3] = {0, 0, 0};
    (void)PE_parse_boot_argn("itlwm_cc", cc, sizeof(cc));
    if (cc[0] == 0) {
        const char *fw = fHalService->getDriverInfo()->getFirmwareCountryCode();
        if (fw != NULL && fw[0] != 0 &&
            !(fw[0] == 'Z' && fw[1] == 'Z') &&
            !(fw[0] == '0' && fw[1] == '0')) {
            cc[0] = fw[0];
            cc[1] = fw[1];
            cc[2] = 0;
        } else {
            cc[0] = 'C';
            cc[1] = 'N';
            cc[2] = 0;
        }
    }
    if (cc[0] >= 'a' && cc[0] <= 'z')
        cc[0] = (char)(cc[0] - 'a' + 'A');
    if (cc[1] >= 'a' && cc[1] <= 'z')
        cc[1] = (char)(cc[1] - 'a' + 'A');
    setProperty("IO80211CountryCode", cc);
    setProperty("IO80211Locale", cc);
    XYLog("[SPCC] country code published as %s\n", cc);
}

void AirportItlwmSkywalkInterface::powerOffNotification(void)
{
    XYLog("[SP50] powerOffNotification (was %d)\n", sp50PowerOn);
    sp50PowerOn = false;
    sp50InterfaceEnabled = false;
    setProperty("SP50Power", "off");
}

bool AirportItlwmSkywalkInterface::isInterfaceEnabled(void)
{
    /* 只在状态翻转时打日志，这个方法调用频率很高 */
    static bool lastState;
    if (lastState != sp50InterfaceEnabled) {
        XYLog("[SP50] isInterfaceEnabled -> %d\n", sp50InterfaceEnabled);
        lastState = sp50InterfaceEnabled;
    }
    return sp50InterfaceEnabled;
}

ether_addr *AirportItlwmSkywalkInterface::getSelfMacAddr(void)
{
    /*
     * 0.5.54：wclPermanentMAC 万一还是全 0（init 时控制器没给），
     * 就用 MtkLog 每秒纠偏用的那份硬件地址兜底 —— 苹果这层拿它去填
     * 关联请求里的 MAC，回 0 会被 MacAddressAgent 判成 Invalid。
     */
    const uint8_t *p = reinterpret_cast<const uint8_t *>(wclPermanentMAC);
    bool zero = true;
    for (int i = 0; i < IEEE80211_ADDR_LEN; ++i) {
        if (p[i]) { zero = false; break; }
    }
    if (!zero)
        return reinterpret_cast<ether_addr *>(wclPermanentMAC);

    extern uint8_t mtk_mac_hw[6];
    static ether_addr sFallback;
    memcpy(&sFallback, mtk_mac_hw, IEEE80211_ADDR_LEN);
    return &sFallback;
}

void AirportItlwmSkywalkInterface::enableDatapath(void)
{
    XYLog("[SP50] enableDatapath\n");
}

void AirportItlwmSkywalkInterface::disableDatapath(void)
{
    XYLog("[SP50] disableDatapath\n");
}

void AirportItlwmSkywalkInterface::stopWCL()
{
    // Pending country tasks must observe shutdown under the same gate.
    /*
     * 0.6.44：闸门重入保护。
     *
     * stopWCLGated 内部会调 updateWCLLinkQuality(true)，而它又走
     * _fCommandGate->runAction(...)。如果 stopWCL() 本来就已经在这个
     * workloop 的闸门里（free()/睡眠/卸载路径都可能），那次 runAction
     * 就是在等自己 —— 整机静默卡死，没有任何日志。
     * 这里和 updateWCLLinkQuality 都加了 inGate() 判断，已经在闸门里
     * 就直接调用 gated 体。
     */
    {
        auto q0 = instance ? instance->getWorkQueue() : nullptr;
        if (_fCommandGate && q0 && q0->inGate())
            (void)stopWCLGated(nullptr, this, nullptr, nullptr, nullptr);
        else if (_fCommandGate)
            _fCommandGate->runAction(stopWCLGated, this);
    }
    /* 先把挂到 27 命令表里的槽位收回来，再宣布停止。 */
    mtkUnhookWCLChannel();
    wclStopping = true;
    if (joinTimer) {
        joinTimer->cancelTimeout();
        if (joinTimer->getWorkLoop())
            joinTimer->getWorkLoop()->removeEventSource(joinTimer);
        OSSafeReleaseNULL(joinTimer);
    }
    if (scanSource)
        scanSource->cancelTimeout();
    scanPending = joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    if (fHalService) {
        ieee80211com *ic = fHalService->get80211Controller();
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_join_channel = 0;
        ic->ic_wcl_scan_requested = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    }
}

// Called under the controller gate. Keep the native interface alive for wake.
void AirportItlwmSkywalkInterface::pauseWCLForSleep()
{
    XYLog("[SP5] WCL sleep pause scan=%d join=%d deferred=%d linked=%d\n",
          scanPending, joinPending, joinDeferred, wclLinkIndicated);
    wclDriverReady = false;
    wclSleepPending = true;
    // Complete accepted requests before clearing their state. Otherwise WCL can
    // retain a pending scan/join that has no producer after system sleep.
    finishWCLScan(kIOReturnAborted);
    finishWCLJoin(1, 0, kIOReturnAborted);
    if (joinTimer) joinTimer->cancelTimeout();
    if (scanSource) scanSource->cancelTimeout();
    auto ic = fHalService->get80211Controller();
    // A full sleep ends any internal private-address reconfiguration phase.
    // Its next READY is a real driver recovery and must notify native WCL.
    ic->ic_wcl_mac_reconfig = false;
    ic->ic_wcl_scan_requested = ic->ic_wcl_scan_active = false;
    ic->ic_wcl_join_requested = false;
    ic->ic_wcl_join_channel = 0;
    if (wclLinkIndicated) {
        AirportWCL::LinkStatusEvent link = {};
        memcpy(link.bssid, joinBSSID, sizeof(link.bssid));
        link.inSleep = 1;
        link.reason = 255;
        instance->postMessage(this, AirportWCL::LinkStatus, &link, sizeof(link), true);
    }
    scanPending = scanCompleted = scanSkipCompletion = false;
    wclScanId = 0;
    joinPending = joinDeferred = false;
    assocNotified = firstBeaconNotified = portAuthorized = false;
    wclLinkIndicated = wclBssValid = false;
    lastWclScanMs = 0;
    wclAssociatedBeacons = 0;
    wclLqmBeacons = wclLqmReportedBeacons = 0;
    bzero(wclBssInfo, sizeof(wclBssInfo));
    bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
}

IOReturn AirportItlwmSkywalkInterface::stopWCLGated(
    OSObject *, void *arg, void *, void *, void *)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(arg);
    self->portAuthorized = false;
    self->updateWCLLinkQuality(true);
    self->wclStopping = true;
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::updateWCLLinkQuality(bool force)
{
    if (!_fCommandGate)
        return;
    /*
     * 0.6.44：这是本项目最可能造成"点网络后整机卡死"的一处。
     *
     * updateWCLLinkQualityGated 的第一句就要求 queue->inGate()，也就是说
     * 它本来就只能在闸门里跑。可是调用者里有一批**已经在闸门里**：
     *   - stopWCLGated（自己就在闸门内）
     *   - leaveWCLNetwork / abortWCLJoin（由 wclCommand 的 case 2/3 进入闸门）
     *   - setWCL_LINK_STATE_UPDATE（27 在 WCL 线程上调，通常持闸）
     *   - handleWCLEvent 的 DEAUTH / BEACON 分支（取决于 27 的调用线程）
     * 这些路径再 runAction 就是"在闸门里等闸门"——IOCommandGate 不可重入，
     * 于是整机静默冻住，既没有 panic 也没有日志，和实测现象完全一致。
     *
     * 已经在闸门里就直接调用 gated 体；否则保持原来的异步派发。
     */
    auto q = instance ? instance->getWorkQueue() : nullptr;
    if (q && q->inGate()) {
        (void)updateWCLLinkQualityGated(nullptr, this,
                reinterpret_cast<void *>(uintptr_t(force)), nullptr, nullptr);
        return;
    }
    _fCommandGate->runAction(updateWCLLinkQualityGated, this,
                            reinterpret_cast<void *>(uintptr_t(force)));
}

IOReturn AirportItlwmSkywalkInterface::updateWCLLinkQualityGated(
    OSObject *, void *arg0, void *arg1, void *, void *)
{
    auto self = static_cast<AirportItlwmSkywalkInterface *>(arg0);
    if (self->wclStopping || !self->fHalService)
        return kIOReturnNotReady;
    auto queue = self->instance->getWorkQueue();
    if (!queue || !queue->inGate())
        return kIOReturnNotPermitted;
    auto interface = self->mExpansionData ? self->getBSDInterface() : nullptr;
    if (!interface) {
        self->wclLinkQualityInterface = nullptr;
        self->wclReportedLinkQuality = -2;
        return kIOReturnNotReady;
    }
    auto ic = self->fHalService->get80211Controller();
    int quality = -2;
    if (self->portAuthorized && self->linkState() == kIO80211NetworkLinkUp &&
        (ifnet_flags(interface) & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING) &&
        ic && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss &&
        IEEE80211_ADDR_EQ(ic->ic_bss->ni_bssid, self->joinBSSID)) {
        int rssi = MWX_MIN_DBM + ic->ic_bss->ni_rssi;
        quality = rssi >= -70 ? 100 : (rssi >= -85 ? 50 : 20);
    }
    if (arg1 || quality != self->wclReportedLinkQuality ||
        interface != self->wclLinkQualityInterface) {
        self->setLQM(static_cast<unsigned long long>(static_cast<long long>(quality)));
        self->wclReportedLinkQuality = quality;
        self->wclLinkQualityInterface = interface;
    }
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::free()
{
    if (joinTimer)
        stopWCL();
    IO80211InfraProtocol::free();
}

/*
 * 0.5.77：27 的「取当前 BSS」（命令 0x1b1 / 0x1b2）从来没有到过驱动。
 *
 * 反汇编 IO80211Family 的 updateBss（0xffffff8001e898be）：
 *     buf = IOMalloc(0x844)
 *     getBssInfo(this, 0x1b1, 1, 0, 0, buf, 0x844)      // 0x1e87a32
 *     if (rv) log "Fail to get bss info"; return rv
 *     if (!memcmp(buf + 0x29, zero, 6)) log "Bssid address is null"; return 0xe00002bc
 * 也就是说 0x29 起这 6 字节空了，它就判「没 BSS」并让 NET_MANAGER 走
 * LEAVE_NETWORK → DEAUTH。运行期一直是这条（22:58:04.518 同一毫秒三行）。
 *
 * 命令并没有「发给我们」——它进的是 Apple WCL 自己的通道分发：
 *     0x1e854f2：mask = core->masks[class][cmd]
 *                bits = mask & ~(1 << class);  bits == 0 → 直接 return 0（成功、什么都没做）
 *     0x1e853f8：对 bits 里每个通道 i，call core->chan[i].fn(core->chan[i].ctx, class, pkt, arg)
 * 我们一个通道都没注册，所以 mask[0x1b1] 为 0，命令被静默吞掉，返回 0，
 * 于是 updateBss 拿到一块全 0 的缓冲 —— 这正是 "Bssid address is null" 的来源。
 *
 * 修法：在 WCL 核心的命令通道表里占用一个空槽，把 0x1b1/0x1b2 的掩码位打开，
 * 让这两条命令落到我们自己这里，直接把 wclBssInfo（bssid 恰在 +0x29）填出去。
 * 指针链：iface+0x120 → wcl；wcl+0x18 → {u32 class, void *dev}；dev+0x10 → core
 * （core+0x008/0x4c8/0x988/0xb82/0xbdc 是 class0..4 的命令掩码表，
 *   core+0xbe8 起是 4 个 {ctx, fn, arg} 通道表项，步长 24）
 * boot-arg mtkchancb=0 可关。
 */
struct MtkWclPkt {
    uint32_t hdr;
    uint32_t pad0;
    uint64_t arg8;
    uint64_t arg10;
    uint64_t len;
    void    *buf;
    uint8_t  flag;
};

static unsigned mtk_chcb_state;          /* 0 未尝试 1 已挂 2 放弃 */
static unsigned mtk_chcb_try;
static unsigned long mtk_chcb_dbg[8];
static unsigned long mtk_chcb_hit[4];
/* 0..80：挂上去的位置留档，停止/卸载时要把掩码位和槽位收回来。 */
static void    *mtk_chcb_core;
static uint32_t mtk_chcb_cls = 0xff;
static int      mtk_chcb_slot = -1;
/*
 * 0.5.87：这一位是"我们自己点上去的"标记。表里的槽位是 Apple 自己注册的，
 * 我们只加了掩码位，卸载时只能撤自己加的位，绝不能动槽位内容 —— 否则是在
 * 注销 Apple 自己的通道。
 */
static bool     mtk_chcb_added;
/* 0.5.88：点亮的掩码表基址（相对表结构）与个数，卸载时按它撤位。 */
static uint32_t mtk_chcb_bases[2];
static int      mtk_chcb_nb;
/*
 * 0.5.90：wclCommand 拿到的第一个参数 target —— 也就是"这次是谁把我叫起来
 * 的"。它不等于我们的接口对象（0.5.88 已实测 12 格 ctx 没有一个等于 this），
 * 但极可能就是表里登记的那个 ctx。拿它跟 12 格做**纯指针比较**，就能认出
 * 自己那一格，完全不必去读别人的对象体。
 */
static void    *mtk_wcl_disp_ctx;
/* 0.5.91：入口收到不像内核指针的 a0 的次数（用于确认参数约定被换掉）。 */
static uint32_t mtk_wcl_badarg;

static inline bool mtk_chcb_kptr(const void *p)
{
    return reinterpret_cast<uintptr_t>(p) >= 0xffffff8000000000ULL;
}

/*
 * 0.5.93：真要解引用一个"对象指针"时的严格校验。
 * 0.5.92 只比了下界，万一某个字段其实不是指针（例如 0xffffff80_00000abc
 * 这样的数字），解引用就是页错 → 直接挂。这里再加对齐和上界两道。
 */
static inline bool mtk_chcb_obj(const void *p)
{
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    if (v < 0xffffff8000000000ULL || v >= 0xffffffff00000000ULL)
        return false;
    return (v & 7u) == 0;
}

static inline uintptr_t mtk_chcb_q(const void *base, unsigned off)
{
    return *reinterpret_cast<const uintptr_t *>(
        reinterpret_cast<const uint8_t *>(base) + off);
}

/*
 * 0.5.95：把这条链的探索整体推迟到开机 45 秒之后。
 *
 * 0.5.81~0.5.94 一直在开机当刻就去走 self+0x120 那条链（wclCommand 每次进来
 * 都走一遍，实测 try 到 64）。开机阶段 Apple 自己还在拼这些对象，任何一环
 * 落地成"看起来像内核地址、其实是半成品/已释放"的值，解引用就是页错。内核
 * 里页错不是返回错误码，是直接 panic —— 而且 boot-args 里带着 debug=0x145
 * （DB_HALT，panic 就停在屏幕上），所以永远不会落盘、永远查不到报告。
 *
 * 落到 45 秒之后：链必然已经稳定，开机路径与"没有这个钩子"完全等价。
 */
static inline bool mtk_boot_settled(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns >= (45ULL * 1000ULL * 1000ULL * 1000ULL);
}

/*
 * 0.5.93：取一个已知的内核数据符号地址，用来反推本次开机的 KASLR slide。
 * 拿到 slide 才能把 H（运行时地址）换算成静态地址，再去 27.2 的符号表里
 * 查出"这个虚函数到底是谁"。_kernel_map 是内核导出的变量，取它的地址走
 * GOT，拿到的是内核里真实地址，不是我们 kext 里的 stub。
 */
extern struct _vm_map *mtk_kernel_map_probe __asm("_kernel_map")
    __attribute__((weak_import));

/*
 * 顺着内核对象取一个指针成员：目标不是内核地址就当没有。
 * 链条再长，任何一环断了都返回 nullptr，不会把垃圾当对象往下读。
 */
static inline uint8_t *mtk_chcb_deref(const void *base, size_t off)
{
    if (base == nullptr)
        return nullptr;
    void *v = *reinterpret_cast<void *const *>(
        reinterpret_cast<const uint8_t *>(base) + off);
    return mtk_chcb_kptr(v) ? reinterpret_cast<uint8_t *>(v) : nullptr;
}

/*
 * 0.5.81：把 0.5.80 的两个错误假设按反汇编纠正。
 *
 * 0.5.80 的四个候选取值都是合法内核指针，walk 却全判 0 —— 原因是我把
 * 「pair 里那个 u32」当成了掩码表编号（只允许 0..4），实际上它是**通道序号**：
 *
 *   getBssInfo(this):
 *     pkt.hdr = (cmd << 16) | ((mode ^ 1) & 1)     // 0x1e87a7d
 *     pair = *(this + 0x18)                        // 0x1e87a9a
 *     dev  = *(pair + 8)                           // 0x1e87a9f
 *     cls  = *(u32 *)pair                          // 0x1e87aa3
 *     call 0x1e855e0(dev, cls, &pkt)
 *
 *   0x1e855e0 → 0x1e854f2(dev, cls, pkt):
 *     base = bases[hdr & 0xffff]        // 表号来自 hdr 低 16 位，不是 cls
 *     mask = *(u16 *)(*(dev+0x10) + base + cmd*2)
 *     bits = mask & ~(1 << cls)         // cls 只用来排除"发送者自己"那一格
 *     bits==0 → return 0（静默成功、什么都不做）
 *
 *   0x1e85568 里 class 的跳表是 0..4 → base 8/0x4c8/0x988/0xb82/0xbdc，
 *   但 cmd 上界分别是 0x25f/0x25f/0xfc/0x2c/3；0x1b1 只有前两张表装得下。
 *   而 getBssInfo 的 mode 恒为 1（0x1e87a1d `mov edx,1`），low16 = mode^1 = 0
 *   → 用的就是 0x8 那张表。mode=0 的调用点会落到 0x4c8，所以两张都点亮。
 *
 *   通道表：注册函数 0x1e8579e 写 core+idx*24+{0xbe8,0xbf0,0xbf8}，
 *   分发函数 0x1e853f8 从 *(dev+0x10) 取 core 再按位调用 fn(ctx, cls, &pkt, arg)。
 *   索引上界 0xc（12 项），所以 cls 的合法范围是 0..11。
 *
 * 自检顺序：obj → pair → cls<=11 → dev → core → core+0 → 12 个 fn。
 * stage 直接报出来，失败一次就知道断在哪一级，不用再猜。
 */
__attribute__((unused))
static bool mtk_chcb_walk(void *obj, uint32_t *clsOut, void **coreOut,
                          int *stageOut, void **devOut)
{
    int st = 1;
    uint32_t cls = 0xff;
    void *dev = nullptr;
    void *core = nullptr;
    do {
        if (clsOut == nullptr || coreOut == nullptr || !mtk_chcb_kptr(obj))
            break;                                  /* 1 obj */
        uint8_t *o = reinterpret_cast<uint8_t *>(obj);
        void *pair = *reinterpret_cast<void **>(o + 0x18);
        st = 2;
        if (!mtk_chcb_kptr(pair))
            break;
        cls = *reinterpret_cast<uint32_t *>(pair);
        st = 3;
        if (cls > 11)                               /* 通道索引 0..11 */
            break;
        dev = *reinterpret_cast<void **>(reinterpret_cast<uint8_t *>(pair) + 8);
        st = 4;
        if (!mtk_chcb_kptr(dev))
            break;
        core = *reinterpret_cast<void **>(reinterpret_cast<uint8_t *>(dev) + 0x10);
        st = 5;
        if (!mtk_chcb_kptr(core) || (reinterpret_cast<uintptr_t>(core) & 7) != 0)
            break;
        uint8_t *c = reinterpret_cast<uint8_t *>(core);
        void *f0 = *reinterpret_cast<void **>(c);
        st = 6;
        if (f0 != nullptr && !mtk_chcb_kptr(f0))
            break;
        st = 7;
        bool bad = false;
        for (int i = 0; i < 12; i++) {
            void *fn = *reinterpret_cast<void **>(c + 0xbe8 + i * 24 + 8);
            if (fn != nullptr && !mtk_chcb_kptr(fn)) {
                bad = true;
                break;
            }
        }
        if (bad)
            break;
        st = 0;
        *clsOut = cls;
        *coreOut = core;
        if (stageOut != nullptr)
            *stageOut = 0;
        if (devOut != nullptr)
            *devOut = dev;
        return true;
    } while (0);

    if (stageOut != nullptr)
        *stageOut = st;
    if (devOut != nullptr)
        *devOut = dev;
    return false;
}

IOReturn AirportItlwmSkywalkInterface::mtkChanCallback(void *ctx, uint32_t cls,
    void *pktp, void *arg)
{
    (void)cls;
    (void)arg;
    auto self = static_cast<AirportItlwmSkywalkInterface *>(ctx);
    auto pkt = static_cast<MtkWclPkt *>(pktp);
    if (self == nullptr || pkt == nullptr)
        return kIOReturnSuccess;
    /*
     * 27 传进来的是 0x30 字节的栈上副本（hdr / +8 / +0x10 / +0x18=len /
     * +0x20=buf / +0x28=flag），不是原始报文，所以这里只能是只读。
     */
    uint32_t cmd = pkt->hdr >> 16;
    uint8_t *buf = static_cast<uint8_t *>(pkt->buf);
    size_t len = static_cast<size_t>(pkt->len);
    /*
     * len 完全来自 27 的报文。正常恒为 0x844，但这里是内核态替别人写缓冲，
     * 一旦这个字段是脏的就会直接写穿内核内存，所以超过 0x2000 一律丢弃。
     */
    if (cmd != 0x1b1 || buf == nullptr || len < 0x2f || len > 0x2000)
        return kIOReturnSuccess;

    if (!self->wclBssValid)
        self->seedWCLBssInfo();
    if (self->wclBssValid) {
        size_t n = sizeof(self->wclBssInfo);
        if (n > len)
            n = len;
        memcpy(buf, self->wclBssInfo, n);
        if (len > n)
            bzero(buf + n, len - n);
    } else {
        /* 没种子成功就别把上次的残留灌过去：只给 bssid，其余清零。 */
        bzero(buf, len);
    }
    /*
     * 这条路可能比关联收尾更早（27 在 LINK_UP 当刻就问），那时 joinBSSID
     * 还是 6 个 0。退回到 ieee80211com 的当前 BSS，别把零 BSSID 填进去 ——
     * 那等于替 27 制造 "Bssid address is null"。
     */
    uint8_t bssid[6] = {};
    memcpy(bssid, self->joinBSSID, 6);
    bool zero = true;
    for (int i = 0; i < 6; i++) {
        if (bssid[i]) {
            zero = false;
            break;
        }
    }
    if (zero && self->fHalService) {
        ieee80211com *ic0 = self->fHalService->get80211Controller();
        if (ic0 && ic0->ic_bss)
            memcpy(bssid, ic0->ic_bss->ni_bssid, 6);
    }
    memcpy(buf + 0x29, bssid, 6);

    unsigned long hit = ++mtk_chcb_hit[0];
    if (hit <= 3 || (hit & 0x3f) == 0) {
        self->setProperty("SPwlHit", (UInt64)hit, 32);
        XYLog("[SPwl] 0x1b1 hit=%lu len=%zu bssid=%s valid=%d\n",
              hit, len, ether_sprintf(bssid),
              self->wclBssValid ? 1 : 0);
    }
    mtk_bssinfo_note(1, kIOReturnSuccess, buf, len);
    /* 回 0 = "没意见"，结果由其余通道决定；回非 0 会变成整条命令的结果。 */
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::mtkHookWCLChannel()
{
    if (mtk_chcb_state == 1)
        return;
    /* 0.5.95：开机早期一律不碰（见 mtk_boot_settled 的注释）。 */
    if (!mtk_boot_settled())
        return;

    int want = 1;
    (void)PE_parse_boot_argn("mtkchancb", &want, sizeof(want));
    if (want <= 0) {
        mtk_chcb_state = 2;
        return;
    }
    /*
     * 0.5.91：把"点掩码位"这一步彻底关进闸门。
     *
     * 0.5.90 第一次真的去写掩码表，结果 27 起不来，而 27 卷上没有任何 panic
     * 报告 —— 说明是写下去之后立刻出事（0x1b1 被分发到一个参数约定和我们
     * 假设不同的入口，a2 不是调用者的 0x844 缓冲，一写就是内核内存乱写）。
     *
     * 默认 dry=1：只算、只报告、一个字节不写。要动手必须显式 mtkwclset=1，
     * 而且 0x1b1 的处理器改成"只记参数、直接返回 unsupported"，先看清 27 到底
     * 传了什么进来，再决定怎么填。
     */
    int setmask = 0;
    (void)PE_parse_boot_argn("mtkwclset", &setmask, sizeof(setmask));
    bool dry = (setmask <= 0);
    /*
     * 早期命令可能在指针链接好之前就来了，所以失败**永不锁死**：每次命令入口
     * 都会再试。0.5.78 是"试 6 次就放弃"，而关联收尾那一次显式调用正好落在
     * 放弃之后 —— 那版等于自己把唯一的救命时机关掉了。
     * 非成功路径只在头 3 次和每 32 次时组字符串，292 条命令也不会拖慢。
     */
    unsigned tryNo = ++mtk_chcb_try;
    /*
     * 0.5.95：探针跑够次数就收手。之前是"永不放弃"，于是每条命令都要走一遍
     * 裸指针链 —— 单次读可能没事，但 wifid 一天发几万条命令，等于把"偶发读到
     * 坏指针"变成一个必然事件。改成上限 400 次（落位后本来也不会再走）。
     */
    if (tryNo > 400) {
        mtk_chcb_state = 2;
        return;
    }
    bool verbose = (tryNo <= 3) || ((tryNo & 0x1f) == 0);

    uint8_t *ib = reinterpret_cast<uint8_t *>(this);
    /*
     * 0.5.82：不再猜偏移。下面这条链是逐条反汇编核出来的，每一环都有
     * 明确的写入指令佐证（注释里的地址都在 io80211 里）：
     *
     *   0x1ffa77e  glue = IO80211Glue::withOptions(self)
     *              [self+0x120] 是 host 对象，glue 存在 host+0xd8
     *   0x1e908d6  IO80211Glue::initWithOptions(glue, self)
     *   0x1e83c48  CommonGlue::initWithOptions(obj, desc):
     *              [obj+0x10] = 表结构; [表结构+0x10] = desc[0x10]
     *              glue 的 desc[0x10] 是 P，所以 P = *(*(glue+0x10)+0x10)
     *   0x1e87f88  initWithOptions(P, desc):
     *              [P+0x18] = Q; [Q+0x10] = desc[0x10] = glue
     *              [Q+8]    = 0x1e852d0(P) = CORE
     *   0x1e8533e  [CORE+0x10] = 表结构 T
     *   0x1e87a9a  getBssInfo: pair = *(this+0x18)，而这个 this 就是 P
     *              → pair = Q, cls = *(u32*)Q, dev = *(Q+8) = CORE
     *   0x1e85568  entry = *(dev+0x10) + base + cmd*2
     *              → 掩码表在 T+0x008（hdrLow=0 时），注册表在 T+0xbe8
     *   0x1e85600  test byte [T+0xd08], 1 —— bit0=1 时 0x1b1 会直接
     *              返回 0xe00002bc，所以必须先确认它是 0 再动手。
     */
    uint8_t *c1    = mtk_chcb_deref(ib,  0x120);
    uint8_t *glue  = mtk_chcb_deref(c1,  0xd8);
    uint8_t *tbG   = mtk_chcb_deref(glue, 0x10);
    uint8_t *pObj  = mtk_chcb_deref(tbG, 0x10);
    uint8_t *qObj  = mtk_chcb_deref(pObj, 0x18);
    uint8_t *coreO = mtk_chcb_deref(qObj, 8);
    uint8_t *tbl   = mtk_chcb_deref(coreO, 0x10);

    uint32_t cls  = (qObj != nullptr)
        ? *reinterpret_cast<uint32_t *>(qObj) : 0xffu;
    uint8_t  flag = (tbl != nullptr) ? tbl[0xd08] : 0xffu;
    void *core = tbl;

    char msg[2048];
    size_t o = 0;
    /* snprintf 返回的是"本该写多少"，不夹住就会和 sizeof(msg)-o 下溢。 */
#define MTKAPP(...) do { \
        if (o < sizeof(msg) - 1) { \
            int n_ = snprintf(msg + o, sizeof(msg) - o, __VA_ARGS__); \
            if (n_ > 0) o += (size_t)n_; \
            if (o >= sizeof(msg) - 1) o = sizeof(msg) - 1; \
        } \
    } while (0)
    MTKAPP("try=%u c1=%lx glue=%lx tbG=%lx P=%lx Q=%lx C=%lx T=%lx cls=%u fl=%u",
        mtk_chcb_try, (unsigned long)c1, (unsigned long)glue,
        (unsigned long)tbG, (unsigned long)pObj, (unsigned long)qObj,
        (unsigned long)coreO, (unsigned long)tbl, cls, (unsigned)flag);
    /*
     * 0.5.86：这里原本有一段 0.5.85 加的 vt=/m= 诊断，它会去读八个候选对象
     * 的首字、以及 tbl+0x36a / tbl+0x82a 两个半字。只要 tbl 是误判（不是真的
     * 表结构），0x82a 就可能落在未映射页上 —— 在命令入口这种早期路径上做
     * 无保护解引用，代价是整机起不来。诊断信息改由离线符号表提供，这里删掉。
     */
    if (core == nullptr || pObj == nullptr || qObj == nullptr || coreO == nullptr) {
        /* 链条断了：每一环的值都已经在 msg 里，断在哪里一眼能看出来。 */
        MTKAPP(" stop=chain");
        if (verbose) {
            OSString *s0 = OSString::withCString(msg);
            if (s0 != nullptr) {
                mtk_pp_str("SPwlChan", s0->getCStringNoCopy());
                s0->release();
            }
            XYLog("[SPwl] chain broken %s\n", msg);
        }
        return;
    }
    if ((flag & 1) != 0) {
        /*
         * 表结构自带"受限模式"标志。0x1e85600 对 hdrLow=0 且 bit0=1 的报文
         * 直接返回 0xe00002bc，这时注册槽和掩码位都没意义 —— 碰了只会更糟。
         */
        MTKAPP(" stop=flag");
        if (verbose) {
            OSString *s0 = OSString::withCString(msg);
            if (s0 != nullptr) {
                mtk_pp_str("SPwlChan", s0->getCStringNoCopy());
                s0->release();
            }
            XYLog("[SPwl] table restricted %s\n", msg);
        }
        return;
    }

    uint8_t *c = tbl;
    MTKAPP(" used=chain self=%lx", (unsigned long)reinterpret_cast<uintptr_t>(this));
    for (int i = 0; i < 12; i++) {
        void **t = reinterpret_cast<void **>(c + 0xbe8 + i * 24);
        MTKAPP(" c%d=%lx/%lx", i, (unsigned long)t[0], (unsigned long)t[1]);
    }

    /*
     * 0.5.88：掩码表基址不再写死。
     *
     * 0.5.87 想用"cmd 0 的掩码位认出自己"，实测 z0=0 z1=0 —— 0x008 / 0x4c8
     * 对这张表根本不成立（或者这张表压根不是分发表）。好在四条校验全不成立，
     * 一个字节都没写。这次换成正向反推，不猜偏移：
     *
     *   1) 先在 12 格里找"我们"：ctx == this，或 == host / glue（Apple 也可能
     *      登记的是宿主对象）。找到就是自己的通道号 idx。
     *   2) 把**已经收到过的命令**当指纹：这些命令一定是"我这一位被点亮"才发
     *      过来的，所以在真正的掩码表里，B + cmd*2 那个 u16 必定含 (1<<idx)。
     *      把 B 从 0 扫到 kMaxB，同时对上全部指纹的 B 就是基址候选。
     *   3) 只在"至少 3 个指纹、候选不超过 2 个"时才写；其余情况只报告。
     * 所有读都落在 0..0xd08 内（tbl[0xd08] 之前就已是可读的），没有越界。
     */
    /*
     * 0.5.89：身份比对改成两级。
     *
     * 0.5.88 实测 idx=-1：12 格的 ctx 没有一个等于我们的接口对象（self），
     * 也没有等于 host / glue —— 说明 Apple 登记进表的是**包装对象**，它内部
     * 再指回我们。于是第二级把每格 ctx 的前 0x80 字节当指针数组扫一遍，
     * 看哪一格里有字段指向 this / host / glue。
     *
     * 反汇编佐证（0x1e87a9a 起）：
     *   pair = *(this+0x18); cls = *(u32*)pair; dev = *(pair+8)
     *   sendMessage(dev, cls, pkt)  → bits = mask & ~(1<<cls)，cls 是发送方
     * 所以掩码位代表"接收方"，必须认准我们自己那一格，不能拿 cls 顶替。
     * 扫描范围 12×16 次读，全部是 Apple 自己写进表的合法对象，安全。
     */
    const uintptr_t me = reinterpret_cast<uintptr_t>(this);
    int idx = -1, who = -1, off = -1;
    const uintptr_t ident[4] = { me, reinterpret_cast<uintptr_t>(c1),
                                 reinterpret_cast<uintptr_t>(glue),
                                 reinterpret_cast<uintptr_t>(tbG) };
    for (int k = 0; k < 4 && idx < 0; k++) {
        if (ident[k] == 0)
            continue;
        for (int i = 0; i < 12; i++) {
            void **t2 = reinterpret_cast<void **>(c + 0xbe8 + i * 24);
            if (reinterpret_cast<uintptr_t>(t2[0]) == ident[k]) {
                idx = i;
                who = k;
                break;
            }
        }
    }
    /*
     * 0.5.90：第二级改成"直接用调度时传进来的 target 比对"。
     *
     * 0.5.89 打算把每格 ctx 的前 0x80 字节当指针数组扫，找指回 this 的字段 ——
     * 那是**读别人的对象体**，一旦某格对象只有 0x30 字节且正好落在页尾，就会
     * 越界读。这条链上已经因为越界/写保护黑过一次屏，不值得再赌。
     *
     * 而 wclCommand 的第一个参数 target 就是分发时用的那个 ctx：直接和 12 格
     * 做指针相等比较，零越界、零副作用。命中即 who=8。
     * 只有它也不命中时，才退回到"扫对象体"，并且只扫 0..0x38（覆盖 0x30 大小
     * 的常见对象）、首字还必须像内核代码指针（vtable），否则跳过该格不读。
     */
    if (idx < 0 && mtk_wcl_disp_ctx != nullptr) {
        for (int i = 0; i < 12; i++) {
            void **t2 = reinterpret_cast<void **>(c + 0xbe8 + i * 24);
            if (t2[0] == mtk_wcl_disp_ctx) {
                idx = i;
                who = 8;
                break;
            }
        }
    }
    if (idx < 0 && !dry) {
        for (int i = 0; i < 12 && idx < 0; i++) {
            void **t2 = reinterpret_cast<void **>(c + 0xbe8 + i * 24);
            uint8_t *ctx = reinterpret_cast<uint8_t *>(t2[0]);
            if (ctx == nullptr || !mtk_chcb_kptr(ctx))
                continue;
            /* 首字不是内核地址 → 这格不像 OSObject，整格跳过，不做任何读。 */
            uintptr_t vt0 = *reinterpret_cast<uintptr_t *>(ctx);
            if (vt0 < 0xffffff8000000000ULL || vt0 >= 0xffffffff00000000ULL)
                continue;
            for (int o = 0; o <= 0x38 && idx < 0; o += 8) {
                uintptr_t v = *reinterpret_cast<uintptr_t *>(ctx + o);
                for (int k = 0; k < 3; k++) {
                    if (ident[k] != 0 && v == ident[k]) {
                        idx = i;
                        who = k;
                        off = o;
                        break;
                    }
                }
            }
        }
    }
    uint32_t seen[8];
    int nseen = 0;
    for (int i = 0; i < MTKWCL_CMD_SLOTS && nseen < 8; i++) {
        if (mtk_wcl_cmd_hits[i] != 0)
            seen[nseen++] = static_cast<uint32_t>(i);
    }
    MTKAPP(" idx=%d who=%d off=%d nseen=%d tgt=%lx slf=%lx eq=%d", idx, who, off, nseen,
           (unsigned long)reinterpret_cast<uintptr_t>(mtk_wcl_disp_ctx),
           (unsigned long)reinterpret_cast<uintptr_t>(this),
           reinterpret_cast<uintptr_t>(this) == reinterpret_cast<uintptr_t>(mtk_wcl_disp_ctx) ? 1 : 0);
    for (int k = 0; k < nseen; k++)
        MTKAPP(" s%u", seen[k]);
    /*
     * 0.5.94：换到"管理器"这一侧。
     *
     * 0.5.93 的 km 给出 slide=0x17400000。把 V 换算成静态地址 0xffffff8005340760，
     * 减去 kmutil 报的驱动装载基址 0xffffff80052a5000 得 +0x9b760 —— 正是
     * __ZTV12AirportItlwm+0x10。也就是说 runAction 的 target 是**控制器**对象，
     * 不是 Skywalk 接口；Tw=*(target+0x10) 取的是控制器字段，ma/mb/H=0 全是
     * 假线索，上一版那一段到此作废。
     *
     * updateBss 0x1e898fd..0x1e89909 已写明真正的入口：
     *   rax = *(manager+0x20); rax = *(rax+8); rax = *(rax+0x18); r13 = *(rax)
     * getBssInfo 0x1e87a9a 用 pair = *(manager+0x18) 取 {cls, dev}，再
     * sendMessage(dev, cls, msg)。而 manager 就是 12 格 FSM 里的一个
     * （IOKitDiagnostics: WCLNetManager=1 / WCLFsmManager=12）。所以直接找：
     *   p = *(ctx+0x18) 是 {u32 cls, , dev}，cls<64 才继续；
     *   dev = *(p+8)；T = *(dev+0x10)；
     *   T+0xbe8 的槽函数必须还是那个共用 thunk（与 c 是同一张表）。
     * 命中即管理器，再取 flg / D / F / H。全程只读，一个字节都不写。
     */
    if (dry) {
        /*
         * 0.6.2：元类链。
         *
         * 0x1b1 的处理函数（静态 0x1f6aad1，__TEXT 里逐条读过）只有两道闸：
         *     rax = *this; esi = 0x1b1; call *(rax+0xcf8)     // isCommandProhibited
         *     if (eax) return;                                 // 我们一律回 false，放行
         *     rsi = "IO80211InfraProtocol"; rdi = this;
         *     call safeMetaCast                                // 0x0a54170
         *     if (!rax) return 0xE082280E;                     // ← 只剩这一关
         *     jmp *(*(*this)+0x1098)(this, buf)                // 槽 531
         *
         * safeMetaCast 是按**类名字符串**沿元类链走的。它失败时返回非 0，
         * updateBss 会打 "Fail to get bss info"（0x1e89abc）；只有成功但缓冲
         * 没被填，才会打到 "Bssid address is null"。bsi5 一直是 0，所以先确认
         * 这条链上到底有没有 IO80211InfraProtocol，以及槽 531 里装的是谁。
         * 全程只读类对象与虚表，不碰实例内存。
         */
        {
            extern unsigned long mtk_p_gate;
            static const char kIP[] = "IO80211InfraProtocol";
            const OSMetaClass *mc = getMetaClass();
            char chain[128];
            int used = 0;
            int hasIP = 0;
            chain[0] = 0;
            for (int k = 0; mc != nullptr && k < 8; k++) {
                const char *nm = mc->getClassName();
                if (nm != nullptr) {
                    int e = 0;
                    while (kIP[e] != 0 && nm[e] == kIP[e])
                        e++;
                    if (kIP[e] == 0 && nm[e] == 0)
                        hasIP = 1;
                    int w = snprintf(chain + used, sizeof(chain) - used, "%s%s",
                                     k ? "<" : "", nm);
                    if (w > 0 && used + w < (int)sizeof(chain))
                        used += w;
                }
                mc = mc->getSuperClass();
            }
            uintptr_t vt0 = *reinterpret_cast<uintptr_t *>(this);
            uintptr_t s415 = mtk_chcb_obj(reinterpret_cast<void *>(vt0))
                ? mtk_chcb_q(reinterpret_cast<void *>(vt0), 0xcf8) : 0;
            uintptr_t s531 = mtk_chcb_obj(reinterpret_cast<void *>(vt0))
                ? mtk_chcb_q(reinterpret_cast<void *>(vt0), 0x1098) : 0;
            MTKAPP(" MC has=%d gate=%lu s415=%lx s531=%lx chain=%s",
                   hasIP, (unsigned long)mtk_p_gate,
                   (unsigned long)s415, (unsigned long)s531, chain);
        }
        uintptr_t fn12 = mtk_chcb_q(c + 0xbe8, 8);
        int cand = 0;
        for (int i = 0; i < 12 && cand < 2; i++) {
            uintptr_t ctx = mtk_chcb_q(c + 0xbe8 + i * 24, 0);
            if (!mtk_chcb_obj(reinterpret_cast<void *>(ctx)))
                continue;
            uintptr_t pr = mtk_chcb_q(reinterpret_cast<void *>(ctx), 0x18);
            if (!mtk_chcb_obj(reinterpret_cast<void *>(pr)))
                continue;
            uint32_t cls2 = *reinterpret_cast<uint32_t *>(pr);
            if (cls2 >= 64)
                continue;
            uintptr_t dev = mtk_chcb_q(reinterpret_cast<void *>(pr), 8);
            if (!mtk_chcb_obj(reinterpret_cast<void *>(dev)))
                continue;
            uintptr_t tb = mtk_chcb_q(reinterpret_cast<void *>(dev), 0x10);
            if (!mtk_chcb_obj(reinterpret_cast<void *>(tb)))
                continue;
            unsigned flg2 = *(reinterpret_cast<uint8_t *>(tb) + 0xd08);
            bool same = (mtk_chcb_q(reinterpret_cast<void *>(tb), 0xbe8 + 8) == fn12);
            MTKAPP(" F%d cls=%u dev=%lx T=%lx flg=%x same=%d",
                   i, cls2, (unsigned long)dev, (unsigned long)tb, flg2, same ? 1 : 0);
            if (same) {
                uintptr_t d2 = mtk_chcb_q(reinterpret_cast<void *>(tb), 0);
                uintptr_t f2 = mtk_chcb_obj(reinterpret_cast<void *>(d2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(d2), 0) : 0;
                uintptr_t h2 = mtk_chcb_obj(reinterpret_cast<void *>(f2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(f2), 0x128) : 0;
                MTKAPP(" DH D=%lx F=%lx H=%lx", (unsigned long)d2,
                       (unsigned long)f2, (unsigned long)h2);
                /*
                 * 0.5.96：H 的真名是 CommonGlue::sendMessage(CommonGlueMessage&)，
                 * 静态反汇编（0x1e83cda）只有五行：
                 *   rax = *(D+0x10); rdi = *(rax+0x10); if(!rdi) return -536870212;
                 *   rax = *(rdi); jmp *(rax+0x120)
                 * 也就是说 0x1b1 真正的接收者是 *(*(D+8*2)+8*2) 那个对象，槽位是
                 * +0x120（不是 +0x128）。而 0x1e88272 在跳过来之前已经把那块
                 * 6 qword 报文拼好了：
                 *   [0]=cmd(0x1b1) [4]=(mode!=2) [5]=(mode==0) [6]=(mode!=2)
                 *   [0x18]=len(0x844) [0x20]=buf(调用者的 0x844 缓冲) [0x28]=0
                 * 所以只要拿到 f120 的真名，就知道该覆盖哪个虚函数；这里仍然
                 * 全程只读，一个字节都不写。
                 */
                uintptr_t hh = mtk_chcb_obj(reinterpret_cast<void *>(d2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(d2), 0x10) : 0;
                uintptr_t r2 = mtk_chcb_obj(reinterpret_cast<void *>(hh))
                    ? mtk_chcb_q(reinterpret_cast<void *>(hh), 0x10) : 0;
                uintptr_t v2 = mtk_chcb_obj(reinterpret_cast<void *>(r2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(r2), 0) : 0;
                uintptr_t f120 = mtk_chcb_obj(reinterpret_cast<void *>(v2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(v2), 0x120) : 0;
                uintptr_t f128 = mtk_chcb_obj(reinterpret_cast<void *>(v2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(v2), 0x128) : 0;
                MTKAPP(" RH h=%lx r=%lx vt=%lx f120=%lx f128=%lx eqs=%d eqc=%d eqd=%d",
                       (unsigned long)hh, (unsigned long)r2, (unsigned long)v2,
                       (unsigned long)f120, (unsigned long)f128,
                       r2 == reinterpret_cast<uintptr_t>(this) ? 1 : 0,
                       r2 == reinterpret_cast<uintptr_t>(c) ? 1 : 0,
                       r2 == d2 ? 1 : 0);
                /*
                 * 0.5.97：r 是 **IO80211Glue**（vt=__ZTV11IO80211Glue+0x10），
                 * f120 = CommonGlue::receiveMessage。它的后半段（0x1e83e83）
                 * 才是真正干活的地方：
                 *   x   = *(*(glue+0x10)+8)      —— 驱动接口对象
                 *   buf = x->vt[0x158]()          —— 它给的内部缓冲
                 *   memcpy(buf, rsi_msg[0x20], rsi_msg[0x18])   // 调用者的 0x844
                 *   rv  = glue->vt[0x130](&local)// 真正的处理器
                 *   memcpy(rsi_msg[0x20], buf2, min(len))       // 再拷回去
                 * 所以「谁该填 0x1b1」= glue 的 0x130 调到了驱动那边的哪个虚函数。
                 * 这里把 x / 它的 vtable / 0x118、0x130、0x158 三个槽位，以及
                 * glue 自己的 0x130、0x158 全部打出来；只读。
                 */
                uintptr_t g10i = mtk_chcb_obj(reinterpret_cast<void *>(r2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(r2), 0x10) : 0;
                uintptr_t x2 = mtk_chcb_obj(reinterpret_cast<void *>(g10i))
                    ? mtk_chcb_q(reinterpret_cast<void *>(g10i), 8) : 0;
                uintptr_t vx = mtk_chcb_obj(reinterpret_cast<void *>(x2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(x2), 0) : 0;
                uintptr_t fx118 = mtk_chcb_obj(reinterpret_cast<void *>(vx))
                    ? mtk_chcb_q(reinterpret_cast<void *>(vx), 0x118) : 0;
                uintptr_t fx130 = mtk_chcb_obj(reinterpret_cast<void *>(vx))
                    ? mtk_chcb_q(reinterpret_cast<void *>(vx), 0x130) : 0;
                uintptr_t fx158 = mtk_chcb_obj(reinterpret_cast<void *>(vx))
                    ? mtk_chcb_q(reinterpret_cast<void *>(vx), 0x158) : 0;
                uintptr_t g130 = mtk_chcb_obj(reinterpret_cast<void *>(v2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(v2), 0x130) : 0;
                uintptr_t g158 = mtk_chcb_obj(reinterpret_cast<void *>(v2))
                    ? mtk_chcb_q(reinterpret_cast<void *>(v2), 0x158) : 0;
                MTKAPP(" RX x=%lx vx=%lx f118=%lx f130=%lx f158=%lx g130=%lx g158=%lx eqx=%d",
                       (unsigned long)x2, (unsigned long)vx, (unsigned long)fx118,
                       (unsigned long)fx130, (unsigned long)fx158,
                       (unsigned long)g130, (unsigned long)g158,
                       x2 == reinterpret_cast<uintptr_t>(this) ? 1 : 0);
                /*
                 * 0.5.98：x 是 IO80211StaticBufferPool（vx=__ZTV23IO80211StaticBufferPool），
                 * f118 = getBuffer、f130 = resetPool（给 receiveMessage 用的临时缓冲池），
                 * g130 = **IO80211Glue::receiveMessageInternal**，g158 是析构，与链路无关。
                 *
                 * receiveMessageInternal 只有两条路（0x1e91b8c）：
                 *   ifp = *(*(glue+0x18))
                 *   f4&1（=mode!=2）成立 → apple80211RouteInternal(
                 *         edi=0xc02869c9(f5=1)/0x802869c8(f5=0), esi=cmd,
                 *         rdx=ifp, rcx=报文[0x20]=调用者的 0x844 缓冲)
                 *   否则 → 走 *(*(*(*(glue+0x18)+8)+0x120)+0xb18) 那个虚函数
                 * 我们这条 mode=1 → f4=1、f5=1 → 0xc02869c9。
                 *
                 * RouteInternal 里按 cmd 查表：
                 *   base = 0x2074e9e + 0x135df2 = 静态 0x21aac90
                 *   handler = table[(cmd-1)]，调用约定 handler(ifp, buf)
                 * 这里把静态表项读出来（先按 km 算 slide，再按链式修复解指针），
                 * 就知道 0x1b1 到底被派给哪个函数了。只读。
                 */
                /*
                 * 0.5.99：0.5.98 在这里读过 glue+0x18 与静态表 0x21aac90 的内容，
                 * 结果登录界面直接冻住（鼠标不动、无 panic、不落盘）—— 说明那次
                 * 解引用踩到了未映射页或别人正在改的对象，运行期读这条路必须停。
                 *
                 * 表本身已经离线读出来了（27 卷 BootKernelExtensions.kc，
                 * 文件偏移 = 静态地址 - 0xffffff8000000000 - 0x1000000）：
                 *   table = 静态 0xffffff80021aac90（__DATA），项宽 8 字节，
                 *   取值形如 0x0040000001e6aad1 → 目标 = 0xffffff8000000000|低32位
                 *   idx=432 (cmd 0x1b1) → 静态 0xffffff8001e6aad1（__TEXT）
                 * 后续要定位处理函数，一律走离线反汇编，不再进内核读内存。
                 */
            }
            cand++;
        }
        if (cand == 0)
            MTKAPP(" Fnone");
        MTKAPP(" fn12=%lx km=%lx", (unsigned long)fn12,
               (unsigned long)reinterpret_cast<uintptr_t>(&mtk_kernel_map_probe));
    }
    /* dry 时一旦认出格子就立刻上报，不等第 32 次。 */
    if (dry && idx >= 0)
        verbose = true;

    if (idx < 0 || nseen < 3) {
        MTKAPP(" stop=ident");
        if (verbose) {
            OSString *s1 = OSString::withCString(msg);
            if (s1 != nullptr) {
                mtk_pp_str("SPwlChan", s1->getCStringNoCopy());
                s1->release();
            }
            XYLog("[SPwl] identity missing %s\n", msg);
        }
        return;
    }
    const uint32_t need = 1u << idx;
    const int kMaxB = 0xd08 - 0x1b1 * 2 - 2;
    int ncand = 0;
    int cand[2] = { -1, -1 };
    for (int B = 0; B <= kMaxB; B += 2) {
        bool ok2 = true;
        for (int k = 0; k < nseen; k++) {
            uint32_t cc = seen[k];
            if (B + static_cast<int>(cc) * 2 + 2 > 0xd08) {
                ok2 = false;
                break;
            }
            uint16_t v = *reinterpret_cast<uint16_t *>(c + B + cc * 2);
            if ((v & need) == 0) {
                ok2 = false;
                break;
            }
        }
        if (!ok2)
            continue;
        if (ncand < 2)
            cand[ncand] = B;
        ncand++;
    }
    MTKAPP(" ncand=%d B0=%x B1=%x", ncand, cand[0], cand[1]);
    if (ncand < 1 || ncand > 2) {
        MTKAPP(" stop=cand");
        if (verbose) {
            OSString *s2 = OSString::withCString(msg);
            if (s2 != nullptr) {
                mtk_pp_str("SPwlChan", s2->getCStringNoCopy());
                s2->release();
            }
            XYLog("[SPwl] mask base ambiguous %s\n", msg);
        }
        return;
    }
    /*
     * 只开 0x1b1。0x1b2 语义不明（有可能是 setter，清它的缓冲会毁输入），
     * 保持不碰 —— 它现在也没人处理，与改动前一致。
     */
    mtk_chcb_nb = 0;
    bool wrote = false;
    if (!dry) {
        for (int k = 0; k < ncand; k++) {
            uint16_t *p = reinterpret_cast<uint16_t *>(c + cand[k] + 0x1b1 * 2);
            if ((*p & need) != 0)
                continue;
            *p = static_cast<uint16_t>(*p | need);
            mtk_chcb_bases[mtk_chcb_nb++] = static_cast<uint32_t>(cand[k]);
            wrote = true;
        }
    }
    __sync_synchronize();
    mtk_chcb_added = wrote;
    /*
     * dry 时**不置 state=1**：保持"每次命令入口都重算"，这样属性里的 idx/ncand
     * 会随命令流量持续刷新，不会被第一次的空结果锁死。
     */
    if (dry) {
        MTKAPP(" dry=1 nb=%d", ncand);
        if (verbose) {
            OSString *s3 = OSString::withCString(msg);
            if (s3 != nullptr) {
                mtk_pp_str("SPwlChan", s3->getCStringNoCopy());
                s3->release();
            }
            XYLog("[SPwl] dry-run %s\n", msg);
        }
        return;
    }
    mtk_chcb_state = 1;
    mtk_chcb_core = core;
    mtk_chcb_cls = static_cast<uint32_t>(idx);
    mtk_chcb_slot = idx;
    MTKAPP(" hooked=%s bit=%d nb=%d", wrote ? "yes" : "already", idx,
           mtk_chcb_nb);
    OSString *s2 = OSString::withCString(msg);
    if (s2 != nullptr) {
        mtk_pp_str("SPwlChan", s2->getCStringNoCopy());
        s2->release();
    }
    XYLog("[SPwl] channel hooked %s\n", msg);
#undef MTKAPP
}

/*
 * 0.5.87：只撤自己点的那一位。
 *
 * 0.5.80~0.5.86 的版本在这里会把槽位的 ctx/fn 清空 —— 那是"槽位是我们抢的"
 * 时代的做法。现在槽位是 Apple 自己注册的，清它等于注销 Apple 的通道，下一次
 * 发命令就会跳到空指针。所以 0.5.87 之后只在 mtk_chcb_added 为真时清掩码位，
 * 槽位内容一个字节都不动。
 */
void AirportItlwmSkywalkInterface::mtkUnhookWCLChannel()
{
    if (mtk_chcb_state != 1)
        return;
    mtk_chcb_state = 2;
    int slot = mtk_chcb_slot;
    void *core0 = mtk_chcb_core;
    uint32_t cls = mtk_chcb_cls;
    if (mtk_chcb_added && core0 != nullptr && slot >= 0 && slot < 12) {
        uint8_t *cc = reinterpret_cast<uint8_t *>(core0);
        for (int k = 0; k < mtk_chcb_nb && k < 2; k++) {
            uint16_t *p = reinterpret_cast<uint16_t *>(
                cc + mtk_chcb_bases[k] + 0x1b1 * 2);
            *p = static_cast<uint16_t>(*p & ~(1u << slot));
        }
        __sync_synchronize();
    }
    mtk_chcb_nb = 0;
    mtk_chcb_added = false;
    XYLog("[SPwl] unhooked slot=%d cls=%u\n", slot, cls);
    mtk_chcb_slot = -1;
    mtk_chcb_core = nullptr;
    /* 归零而不是锁死：睡眠/唤醒后 wclCommand 重新进来时要能再挂一次。 */
    mtk_chcb_try = 0;
    mtk_chcb_state = 0;
}

/* ==========================================================================
 * 0.5.83：给 27 的 WCLNetManager::updateBss 补一条真实的「当前 BSS」
 *
 * 事实链（26B123 逐条反汇编，每一环都有写入指令佐证）：
 *   0x1e898be  WCLNetManager::updateBss(bool,bool,bool,int,reason&)
 *   0x1e8992a    call getBssInfo(this, 0x1b1, 1, 0, 0, buf, 0x844)
 *   0x1e8993b    memcmp(buf+0x29, 全 0, 6)   ← BSSID 为空就整条关联作废
 *   0x1e89967    WCLScanCacheStore::updateOrAddBeacon(*(BeaconMetaData*)buf, buf+0x44)
 *
 * 所以 0x844 就是 BeaconMetadata(0x44) + 0x800 字节 IE，和我们 seeded 的
 * wclBssInfo 是同一个布局；而 27 只肯从它自己那条 0x1b1 命令里取，从不调
 * getWCL_BSS_INFO（0.5.71 的运行时计数器已经证死：槽 5/6/7/16/17 全 0）。
 *
 * 做法：只把 updateBss 里那一条 call 的 rel32 改成我们的函数。不碰任何函数
 * 入口，不需要蹦床，也不需要可执行内核堆。我们的函数先照常调原 getBssInfo，
 * 再在 BSSID 仍为 0 时把真实记录填进去，返回值原样透传。
 * ========================================================================== */

extern "C" {
/*
 * 注意：SDK 的 <mach/vm_map.h> 里 vm_protect 是按用户态 MIG 声明的那一份
 * （vm_map_t = mach_port_t，32 位），签名不能用。内核里的真身是
 * vm_protect(vm_map_t=struct _vm_map*, vm_map_offset_t, vm_map_size_t,
 *            boolean_t, vm_prot_t)，这里按它的 ABI 另起一个名字绑同一个符号。
 *
 * 三个都用 weak_import：万一某个符号不在内核导出表里，驱动仍然能加载，
 * 只是补丁不生效并在 SPub* 里写明原因。"装不上驱动"不能成为失败模式。
 */
extern struct _vm_map *mtk_kernel_map __asm("_kernel_map")
    __attribute__((weak_import));
extern kern_return_t mtk_vm_protect(struct _vm_map *, uint64_t, uint64_t,
                                    boolean_t, int) __asm("_vm_protect")
    __attribute__((weak_import));
extern const OSMetaClass *mtk_meta_by_name(const OSSymbol *)
    __asm("__ZN11OSMetaClass20getMetaClassWithNameEPK8OSSymbol")
    __attribute__((weak_import));
/*
 * 0.5.85：vm_protect 在 27 上对内核代码段直接回 KERN_PROTECTION_FAILURE(2)，
 * 所以要留第二条和第三条路。这两个是 OSKext 的公开成员，SimpleBCM 就是靠
 * 它们把刚注册的镜象从可写切成只读的（Loader.cpp: bcmProtectKext），
 * 也就是说它们必定在内核导出表里。
 */
extern OSObject *mtk_kext_lookup(const char *)
    __asm("__ZN6OSKext24lookupKextWithIdentifierEPKc")
    __attribute__((weak_import));
extern int mtk_kext_vmattr(OSObject *, bool, bool)
    __asm("__ZN6OSKext15setVMAttributesEbb")
    __attribute__((weak_import));
}

namespace {

typedef IOReturn (*MtkGetBssInfoFn)(void *, uint32_t, uint32_t, uint32_t,
                                    uint32_t, void *, size_t);

MtkGetBssInfoFn mtk_ub_orig = nullptr;
uint64_t mtk_ub_calls = 0;
uint64_t mtk_ub_fills = 0;
uint64_t mtk_ub_fails = 0;
AirportItlwmSkywalkInterface *mtk_ub_iface = nullptr;
bool mtk_ub_done = false;

/*
 * updateBss 开头 24 字节，在整份 IO80211Family 镜像里唯一（离线 count=1）。
 * 注意第 13 字节是 0x53 而不是 0x41 0x53 —— 0.5.83 就是在这里多写了一个
 * 0x41，导致整段签名右移一字节、hits 永远 0。改之前先数一遍。
 */
const uint8_t mtk_ub_sig[24] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
    0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28, 0x4c, 0x89, 0x4d,
    0xb0, 0x45, 0x89, 0xc7,
};

/* 在 [lo,hi) 里找签名，命中不止一次就当不可信。 */
uintptr_t mtk_ub_scan(uintptr_t lo, uintptr_t hi, int *hits)
{
    uintptr_t found = 0;
    int n = 0;
    *hits = 0;
    if (hi <= lo || (hi - lo) > 0x400000ULL)
        return 0;
    for (uintptr_t a = lo; a + sizeof(mtk_ub_sig) <= hi; a++) {
        if (memcmp(reinterpret_cast<const void *>(a), mtk_ub_sig,
                   sizeof(mtk_ub_sig)) == 0) {
            if (n == 0)
                found = a;
            if (++n > 1)
                break;
        }
    }
    *hits = n;
    return (n == 1) ? found : 0;
}

}  /* namespace */

static IOReturn mtk_updatebss_hook(void *self, uint32_t cmd, uint32_t mode,
                                   uint32_t a4, uint32_t a5, void *buf, size_t len)
{
    IOReturn rv = kIOReturnError;
    if (mtk_ub_orig != nullptr)
        rv = mtk_ub_orig(self, cmd, mode, a4, a5, buf, len);

    if (cmd != 0x1b1 || buf == nullptr || len < 0x844)
        return rv;

    mtk_ub_calls++;
    /*
     * 0.5.86：这里不再调 setProperty。这条钩子是在 wifid 自己的命令线程上
     * 同步执行的，往 IORegistry 写属性要拿注册表锁 —— 早期启动阶段一旦和
     * 正在遍历注册表的线程撞上就是整机挂死（黑屏、无 panic 日志），正好是
     * 0.5.85 那次的现象。计数改用统一日志输出，事后 log show 一样能看。
     */
    if (mtk_ub_calls <= 4 || (mtk_ub_calls & 0x1f) == 0)
        XYLog("[SPub] hook n=%llu cmd=%x len=%zu\n", mtk_ub_calls, cmd,
              len);
    uint8_t *b = static_cast<uint8_t *>(buf);
    bool zero = true;
    for (int i = 0; i < 6; i++) {
        if (b[0x29 + i] != 0) {
            zero = false;
            break;
        }
    }
    if (!zero)
        return rv;          /* Apple 自己已经填了，别动 */

    AirportItlwmSkywalkInterface *iface = mtk_ub_iface;
    if (iface == nullptr || !iface->mtkFillBeaconMeta(buf, len)) {
        /* 进来了但填不出来：多半是 joinBSSID 和 ic_bss 两处 BSSID 都还是 0。 */
        mtk_ub_fails++;
        if (mtk_ub_fails <= 4 || (mtk_ub_fails & 0x1f) == 0)
            XYLog("[SPub] fill failed n=%llu/%llu\n", mtk_ub_fails,
                  mtk_ub_calls);
        return rv;
    }

    mtk_ub_fills++;
    if (mtk_ub_fills <= 4 || (mtk_ub_fills & 0x1f) == 0) {
        XYLog("[SPub] 0x1b1 filled n=%llu/%llu bssid=%s rv=%x\n",
              mtk_ub_fills, mtk_ub_calls, ether_sprintf(b + 0x29), rv);
    }
    /*
     * 填成功就必须让 updateBss 往下走：它在 0x1e89933 用 test eax,eax 判成败，
     * 非 0 就直接记 "Fail to get bss info" 返回，连 BSSID 检查都到不了。
     * 所以这里覆盖掉原返回值（原值已经在上面打过日志）。
     */
    return kIOReturnSuccess;
}

/*
 * 0.6.40：SSID 正文自检 + 从原始 IE 重取。
 *
 * 0.6.28 只覆盖了 ssidLen == 0 的情况。本 fork 的 ni_essid 没有赋值点，
 * 但如果某处把 ni_esslen 写成 7 而 ni_essid 仍是全 0，产出的就是
 * "长度对、内容空" —— 27 的 IO80211BSSBeacon::setSSID 因此一直拒绝覆盖
 * （内核每秒刷 setSSID@1411: Attempt to overwrite valid SSID with (7,)），
 * IO80211BssManager 里也就永远没有 SSID，airportd 拿不到名字。
 *
 * 这里只做一件事：长度合法但字节全 0 时，改从 IE 0 取正文。
 * 不动结构、不动偏移；取到了才补 flags 的 bit1|bit2。
 */
static bool mtkSsidBodyValid(const uint8_t *ssid, size_t len)
{
    if (ssid == nullptr || len == 0 || len > IEEE80211_NWID_LEN)
        return false;
    for (size_t i = 0; i < len; i++) {
        if (ssid[i] != 0)
            return true;
    }
    return false;
}

/* 从 IE 缓冲区里取 SSID（id 0）正文。返回长度，0 = 没取到。 */
static size_t mtkSsidFromIe(const uint8_t *ies, size_t length,
    uint8_t *out, size_t outMax)
{
    if (ies == nullptr || out == nullptr || outMax == 0)
        return 0;
    for (size_t off = 0; off + 2 <= length; ) {
        size_t sz = size_t(ies[off + 1]) + 2;
        if (sz > length - off)
            break;
        if (ies[off] == 0) {
            size_t n = ies[off + 1];
            if (n == 0 || n > outMax)
                return 0;
            memcpy(out, ies + off + 2, n);
            return n;
        }
        off += sz;
    }
    return 0;
}

/*
 * 对一份完整的 BeaconMetadata 缓冲（结构 + 尾部 IE 区）做 SSID 自检。
 * len 是整块缓冲字节数，用来给 IE 区划边界。返回 true = 修过。
 */
unsigned long mtk_ssid_repair_count;

static bool mtkRepairBeaconSsid(void *buf, size_t len)
{
    if (buf == nullptr || len < sizeof(AirportWCL::BeaconMetadata))
        return false;
    auto *meta = static_cast<AirportWCL::BeaconMetadata *>(buf);
    if (mtkSsidBodyValid(meta->ssid, meta->ssidLength))
        return false;

    const size_t hdr = sizeof(AirportWCL::BeaconMetadata);
    size_t ieAvail = meta->ieLength;
    if (ieAvail > 0x800)
        ieAvail = 0x800;
    if (ieAvail > len - hdr)
        ieAvail = len - hdr;

    uint8_t tmp[IEEE80211_NWID_LEN];
    size_t n = mtkSsidFromIe(static_cast<const uint8_t *>(buf) + hdr,
        ieAvail, tmp, sizeof(tmp));
    if (n == 0)
        return false;

    meta->ssidLength = uint8_t(n);
    memcpy(meta->ssid, tmp, n);
    meta->flags |= AirportWCL::SSIDPresent | AirportWCL::SSIDValid;
    mtk_ssid_repair_count++;
    if (mtk_ssid_repair_count <= 5 || (mtk_ssid_repair_count & 0x3f) == 0) {
        XYLog("[SPssid] repair n=%lu len=%zu bssid=%s\n",
              mtk_ssid_repair_count, n, ether_sprintf(meta->bssid));
    }
    return true;
}

/*
 * 把真实记录填进 0x844 的 BeaconMetadata 缓冲。
 * 优先用关联时抓到的那一帧（wclBssInfo）；没有就用 net80211 的 ic_bss 现攒，
 * 至少要保证 +0x29 的 6 字节 BSSID 非 0 —— updateBss 只看这一处。
 */
bool AirportItlwmSkywalkInterface::mtkFillBeaconMeta(void *buf, size_t len)
{
    if (buf == nullptr || len < sizeof(wclBssInfo))
        return false;

    uint8_t *raw = static_cast<uint8_t *>(buf);
    auto *meta = reinterpret_cast<AirportWCL::BeaconMetadata *>(buf);
    ieee80211com *ic = (fHalService != nullptr) ? fHalService->get80211Controller() : nullptr;
    ieee80211_node *ni = (ic != nullptr) ? ic->ic_bss : nullptr;

    if (wclBssValid) {
        memcpy(raw, wclBssInfo, sizeof(wclBssInfo));
    } else if (ni != nullptr) {
        bzero(raw, sizeof(wclBssInfo));
        uint8_t esslen = (ni->ni_esslen > 32) ? 32 : ni->ni_esslen;
        meta->ssidLength = esslen;
        memcpy(meta->ssid, ni->ni_essid, esslen);
        unsigned ch = (ni->ni_chan != nullptr && ni->ni_chan != IEEE80211_CHAN_ANYC)
                          ? ieee80211_chan2ieee(ic, ni->ni_chan) : 0;
        meta->channel = static_cast<uint8_t>(ch);
        meta->channelSpec = static_cast<uint16_t>(
            ch | ((ni->ni_chan != nullptr && IEEE80211_IS_CHAN_5GHZ(ni->ni_chan)) ? 0xd000 : 0x1000));
        meta->rssi = MWX_MIN_DBM + ni->ni_rssi;
        meta->interval = ni->ni_intval;
        meta->capability = ni->ni_capinfo;
        meta->flags = AirportWCL::SSIDPresent | AirportWCL::RSSIValid |
            (esslen != 0 ? AirportWCL::SSIDValid : 0U);
        meta->ieLength = 0;
        memcpy(meta->bssid, ni->ni_bssid, 6);
    } else {
        return false;
    }

    /*
     * 0.6.40：两条来源都过一遍 SSID 正文自检。
     * 快照分支是整段 memcpy，万一里面是"长度 7、正文全 0"，27 会一直
     * 拒绝覆盖，系统的 BssManager 里就没有名字。
     */
    mtkRepairBeaconSsid(raw, len);

    /* ieLength 不能越过 0x800，否则 updateOrAddBeacon 会读到缓冲外。 */
    if (meta->ieLength > 0x800)
        meta->ieLength = 0x800;

    /* BSSID 一律以 joinBSSID 为准，退回 ic_bss；两个都是 0 就放弃。 */
    uint8_t bssid[6];
    memcpy(bssid, joinBSSID, 6);
    bool zero = true;
    for (int i = 0; i < 6; i++) {
        if (bssid[i]) {
            zero = false;
            break;
        }
    }
    if (zero && ni != nullptr)
        memcpy(bssid, ni->ni_bssid, 6);
    zero = true;
    for (int i = 0; i < 6; i++) {
        if (bssid[i]) {
            zero = false;
            break;
        }
    }
    if (zero)
        return false;
    memcpy(raw + 0x29, bssid, 6);
    return true;
}

/*
 * 0.6.0：内核代码段的写入办法。
 *
 * 0.5.84 试过 vm_protect(FALSE, R|W|X)，27 上直接回 2（KERN_PROTECTION_FAILURE）；
 * 0.5.85 试过 OSKext::setVMAttributes，那次没进系统（当时 boot-args 是
 * debug=0x145，带 DB_HALT，panic 会停在屏幕上，所以什么记录也没落下）。
 * 这次换 x86 最底层的一条：内核代码段在页表里是只读页（PTE 的 R/W=0），而
 * CR0.WP 决定"监督态写操作要不要遵守那个只读位"。临时清 WP 写 5 个字节、
 * 立刻恢复 CR0 —— 不改 VM 权限、不改段属性，事后不留痕迹。写完读回比对，
 * 写不进去就原封不动退回到旧的三条路。
 */
static inline uint64_t mtk_cr0_read(void)
{
    uint64_t v;
    __asm__ __volatile__("movq %%cr0, %0" : "=r"(v));
    return v;
}

static inline void mtk_cr0_write(uint64_t v)
{
    __asm__ __volatile__("movq %0, %%cr0" : : "r"(v) : "memory");
}

/* 改完代码序列化一次：别的核再执行到这段时看到的必须是新指令。 */
static inline void mtk_cpu_serialize(void)
{
    __asm__ __volatile__("cpuid" : : "a"(0) : "rbx", "rcx", "rdx", "memory");
}

void AirportItlwmSkywalkInterface::mtkPatchUpdateBss()
{
    mtk_ub_iface = this;
    if (mtk_ub_done)
        return;
    mtk_ub_done = true;

    /*
     * 0.5.86：默认**不动手**，必须显式 mtkub=1 才进写入流程。
     * 0.5.85 在 27 上开不了机（进 26 关掉 [47] 才救回来），而代码里唯一
     * 会写内核代码段的就是这里 —— 风险必须由一次明确的启动参数来承担，
     * 不能默认打开。驱动本身（扫描/关联/WCL 钩子）不受影响。
     */
    int want = 0;
    (void)PE_parse_boot_argn("mtkub", &want, sizeof(want));
    if (want <= 0) {
        setProperty("SPubPatched", (UInt64)0, 32);
        setProperty("SPubGated", (UInt64)1, 32);
        XYLog("[SPub] gated off (boot-arg mtkub=1 to enable)\n");
        return;
    }
    if (mtk_kernel_map == nullptr || mtk_vm_protect == nullptr || mtk_meta_by_name == nullptr) {
        /* 三个里任何一个没导出就干净退出：数据段地址各自记一位。 */
        uint64_t mask = (mtk_kernel_map != nullptr ? 1u : 0u)
                      | (mtk_vm_protect != nullptr ? 2u : 0u)
                      | (mtk_meta_by_name != nullptr ? 4u : 0u);
        setProperty("SPubSym", (UInt64)mask, 32);
        XYLog("[SPub] missing kpi mask=%llu\n", mask);
        return;
    }

    /*
     * 基准：用 Apple 自己的元类注册表拿 IO80211SkywalkInterface 的元类地址。
     * 它必定落在 IO80211Family 镜像内，和 updateBss 同 slide，所以
     * "updateBss - gMetaClass" 这个镜像内偏移与 KASLR 无关。
     */
    uintptr_t meta = 0;
    OSSymbolConstPtr sym = OSSymbol::withCString("IO80211SkywalkInterface");
    if (sym != nullptr) {
        const OSMetaClass *mc = mtk_meta_by_name(sym);
        if (mc != nullptr)
            meta = reinterpret_cast<uintptr_t>(mc);
        sym->release();
    }
    setProperty("SPubMeta", (UInt64)meta, 64);
    if (meta == 0) {
        XYLog("[SPub] meta lookup failed\n");
        return;
    }

    uintptr_t guess = meta - 0x335e42;      /* 0x1e898be - 0x21bf700，26B123 */
    int hits = 0;
    uintptr_t found = 0;
    /*
     * 先用精确地址验证：guess 本身就该是 updateBss 的入口。命中就不必扫，
     * 这样即使签名在未来版本里漂了，SPubMeta 也能立刻告诉我们真相。
     */
    if (memcmp(reinterpret_cast<const void *>(guess), mtk_ub_sig,
               sizeof(mtk_ub_sig)) == 0) {
        found = guess;
        hits = 1;
    } else {
        found = mtk_ub_scan(guess - 0x40000, guess + 0x40000, &hits);
    }
    setProperty("SPubHits", (UInt64)hits, 32);
    if (found == 0) {
        XYLog("[SPub] updateBss not located hits=%d meta=%lx\n", hits,
              (unsigned long)meta);
        return;
    }
    setProperty("SPubFound", (UInt64)found, 64);

    uint8_t *site = reinterpret_cast<uint8_t *>(found + 0x6c);
    int32_t rel = 0;
    memcpy(&rel, site + 1, 4);
    uintptr_t tgt = reinterpret_cast<uintptr_t>(site) + 5 + rel;
    if (site[0] != 0xE8 || tgt != found - 0x1e8c) {
        XYLog("[SPub] site check failed op=%02x tgt=%lx want=%lx\n",
              site[0], (unsigned long)tgt, (unsigned long)(found - 0x1e8c));
        return;
    }

    int32_t newRel = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&mtk_updatebss_hook) -
        (reinterpret_cast<uintptr_t>(site) + 5));
    /* rel32 只有 ±2GB，越界说明我们的函数和 Apple 的代码离得太远，不能硬改。 */
    if (newRel > 0x7f000000 || newRel < -0x7f000000) {
        setProperty("SPubFar", (UInt64)(uint64_t)(int64_t)newRel, 64);
        XYLog("[SPub] rel32 out of range %d\n", newRel);
        return;
    }
    uintptr_t page = reinterpret_cast<uintptr_t>(site) & ~static_cast<uintptr_t>(0xFFF);
    uint8_t bytes[5] = { 0xE8, 0, 0, 0, 0 };
    memcpy(bytes + 1, &newRel, 4);

    /*
     * 0.6.0 第一步：CR0.WP。
     * 先把"原函数"挂好再动字节 —— 反过来的话，补丁一落地就有一段窗口是
     * fn 已生效而 mtk_ub_orig 还是空的。
     */
    mtk_ub_orig = reinterpret_cast<MtkGetBssInfoFn>(found - 0x1e8c);
    {
        uint64_t cr0 = mtk_cr0_read();
        mtk_cr0_write(cr0 & ~(1ULL << 16));
        memcpy(site, bytes, 5);
        __sync_synchronize();
        mtk_cr0_write(cr0);
        mtk_cpu_serialize();
        bool stuck = (memcmp(site, bytes, 5) == 0);
        setProperty("SPubC4", (UInt64)(stuck ? 1 : 0), 32);
        if (stuck) {
            setProperty("SPubWay", (UInt64)4, 32);
            setProperty("SPubPatched", (UInt64)1, 32);
            setProperty("SPubSite", (UInt64)reinterpret_cast<uintptr_t>(site), 64);
            XYLog("[SPub] patched way=4(cr0.wp) updateBss=%lx site=%lx hook=%lx\n",
                  (unsigned long)found, (unsigned long)site,
                  (unsigned long)reinterpret_cast<uintptr_t>(&mtk_updatebss_hook));
            return;
        }
        XYLog("[SPub] cr0.wp write did not stick, falling back\n");
    }

    /*
     * 0.5.84 实测：直接 vm_protect(FALSE, R|W|X) 回 kr=2（KERN_PROTECTION_FAILURE）。
     * 内核代码段的 max_protection 只有 R|X，所以三条路依次试：
     *   1) 先把 max_protection 抬到 R|W|X，再设当前权限 —— 这是"权限不够"
     *      最常见的原因，先抬上限往往就够了。
     *   2) OSKext::setVMAttributes(kext,false,false)：OSKext 自己知道镜像里
     *      哪些段该是 RW，它走的是"合法"的换权限路径。
     *   两条都失败就一个字节都不改，只把每个 kr 记下来。
     */
    kern_return_t kr1 = mtk_vm_protect(mtk_kernel_map, page, 0x1000, FALSE,
                                       VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    setProperty("SPubKern", (UInt64)kr1, 32);
    int way = 0;
    if (kr1 == KERN_SUCCESS) {
        way = 1;
    } else {
        kern_return_t kr2 = mtk_vm_protect(mtk_kernel_map, page, 0x1000, TRUE,
                                           VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
        setProperty("SPubK2", (UInt64)kr2, 32);
        if (kr2 == KERN_SUCCESS) {
            kern_return_t kr3 = mtk_vm_protect(mtk_kernel_map, page, 0x1000, FALSE,
                                               VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
            setProperty("SPubK3", (UInt64)kr3, 32);
            if (kr3 == KERN_SUCCESS)
                way = 2;
        }
        if (way == 0 && mtk_kext_lookup != nullptr && mtk_kext_vmattr != nullptr) {
            OSObject *kx = mtk_kext_lookup("com.apple.iokit.IO80211Family");
            setProperty("SPubKe", (UInt64)reinterpret_cast<uintptr_t>(kx), 64);
            if (kx != nullptr) {
                int r1 = mtk_kext_vmattr(kx, false, false);
                setProperty("SPubK4", (UInt64)r1, 32);
                if (r1 == KERN_SUCCESS)
                    way = 3;
                kx->release();
            }
            if (way == 0)
                XYLog("[SPub] no write path kr=%d\n", kr1);
        }
    }

    if (way != 0) {
        /* 先挂好"原函数"再改字节：反过来的话，补丁一落地就有一段窗口是
         * fn 已生效而 mtk_ub_orig 还是空的。 */
        mtk_ub_orig = reinterpret_cast<MtkGetBssInfoFn>(found - 0x1e8c);
        memcpy(site, bytes, 5);
        __sync_synchronize();
        if (way == 3) {
            OSObject *kx = mtk_kext_lookup("com.apple.iokit.IO80211Family");
            if (kx != nullptr) {
                (void)mtk_kext_vmattr(kx, true, false);
                kx->release();
            }
        } else {
            (void)mtk_vm_protect(mtk_kernel_map, page, 0x1000, FALSE,
                                 VM_PROT_READ | VM_PROT_EXECUTE);
        }
        setProperty("SPubWay", (UInt64)way, 32);
        setProperty("SPubPatched", (UInt64)1, 32);
        setProperty("SPubSite", (UInt64)reinterpret_cast<uintptr_t>(site), 64);
        XYLog("[SPub] patched way=%d updateBss=%lx site=%lx hook=%lx\n", way,
              (unsigned long)found, (unsigned long)site,
              (unsigned long)reinterpret_cast<uintptr_t>(&mtk_updatebss_hook));
        return;
    }
    XYLog("[SPub] all write paths failed, nothing changed\n");
}

/*
 * 0.6.6：0x1b1（取当前 BSS）的填充体，唯一一份。
 *
 * 0.6.5 把私有虚表的槽 531 改成 1:1 之后，Apple 的 0x1b1 handler 第一次
 * 真的跳到了 getWCL_BSS_INFO —— 而它里面有 `_fCommandGate->runAction(...)`，
 * 这条链本身就跑在持有该 gate 的 WCL 线程上，于是自锁、开机卡死在跑码。
 * 和 0.5.61 那次（从 WCL 事件线程调 setLinkState）是同一个死法。
 *
 * 所以：填充只做纯内存操作，绝不取 gate。
 *   - 没关联上（wclBssValid=0 且 joinBSSID 全 0）时直接返回 NotReady，
 *     一个字节都不写调用者的缓冲；
 *   - 有关联记录才按 0x844（BeaconMetadata 0x44 + 0x800 IE）拷贝。
 */
IOReturn AirportItlwmSkywalkInterface::mtkWclBssInfoFill(void *a2)
{
    if (a2 == nullptr)
        return kIOReturnBadArgument;
    /* 0.6.6：开机 45s 内一律不碰（与 mtkHookWCLChannel 同一闸门）。
     * 开机阶段的 0x1b1 拿了也没用（还没关联），但一旦它踩到未初始化状态
     * 就是又一次进不去系统。启动期这条路径保持惰性。 */
    if (!mtk_boot_settled())
        return kIOReturnNotReady;
    if (!wclBssValid)
        seedWCLBssInfo();
    if (!wclBssValid) {
        mtk_bssinfo_note(3, kIOReturnNotReady, nullptr, 0);
        return kIOReturnNotReady;
    }
    /* 0.6.40：交付前对快照本体做一次 SSID 正文自检，坏数据不进 27。 */
    mtkRepairBeaconSsid(wclBssInfo, sizeof(wclBssInfo));
    memcpy(a2, wclBssInfo, sizeof(wclBssInfo));
    mtk_bssinfo_fix_bssid(a2, sizeof(wclBssInfo), joinBSSID);
    mtk_bssinfo_note(3, kIOReturnSuccess, a2, sizeof(wclBssInfo));
    /*
     * 0.6.25：把交付内容留一份快照（纯读，不起任何分配、不写属性）。
     */
    {
        const uint8_t *raw = static_cast<const uint8_t *>(wclBssInfo);
        const size_t hdr = sizeof(AirportWCL::BeaconMetadata);
        const size_t ieSz = sizeof(AirportWCL::BeaconMetadata);
        mtk_bss_dump_valid = 1;
        mtk_bss_dump_ielen = unsigned(raw[0]) | (unsigned(raw[1]) << 8) |
                             (unsigned(raw[2]) << 16) | (unsigned(raw[3]) << 24);
        mtk_bss_dump_ssidlen = raw[offsetof(AirportWCL::BeaconMetadata, ssidLength)];
        mtk_bss_dump_flags = unsigned(raw[offsetof(AirportWCL::BeaconMetadata, flags)]) |
                             (unsigned(raw[offsetof(AirportWCL::BeaconMetadata, flags) + 1]) << 8) |
                             (unsigned(raw[offsetof(AirportWCL::BeaconMetadata, flags) + 2]) << 16) |
                             (unsigned(raw[offsetof(AirportWCL::BeaconMetadata, flags) + 3]) << 24);
        mtk_bss_dump_ssid8 = 0;
        for (unsigned i = 0; i < 8; i++)
            mtk_bss_dump_ssid8 |= (unsigned long long)
                raw[offsetof(AirportWCL::BeaconMetadata, ssid) + i] << (56 - i * 8);
        mtk_bss_dump_ie0 = mtk_bss_dump_ie1 = 0;
        if (hdr + 16 <= sizeof(wclBssInfo)) {
            for (unsigned i = 0; i < 8; i++) {
                mtk_bss_dump_ie0 |= (unsigned long long)raw[hdr + i] << (56 - i * 8);
                mtk_bss_dump_ie1 |= (unsigned long long)raw[hdr + 8 + i] << (56 - i * 8);
            }
        }
        (void)ieSz;
    }
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::wclCommand(OSObject *target, void *a0, void *a1, void *a2, void *)
{
    /*
     * 0.5.91：先验 a0 是不是内核指针，再当对象用。
     *
     * 0.5.90 把掩码位点起来之后 27 起不来，最可能就是这条入口被用另一套参数
     * 约定调用了（反汇编 0x1e854a6 的分发是 fn(entry[0], 发送方通道号,
     * &报文副本, entry[0x10])），此时 a0 会是个小整数，直接解引用就是野指针。
     * 宁可直接返回 unsupported，也不要在启动早期读垃圾地址。
     */
    {
        uintptr_t sp = reinterpret_cast<uintptr_t>(a0);
        if (sp < 0xffffff8000000000ULL || sp >= 0xffffffff00000000ULL) {
            mtk_wcl_badarg++;
            XYLog("[SPwl] bad self=%lx cmd=%lu tgt=%lx n=%u\n",
                  (unsigned long)sp, (unsigned long)reinterpret_cast<uintptr_t>(a1),
                  (unsigned long)reinterpret_cast<uintptr_t>(target),
                  (unsigned)mtk_wcl_badarg);
            return kIOReturnUnsupported;
        }
    }
    auto self = static_cast<AirportItlwmSkywalkInterface *>(a0);
    if (self->wclStopping || !self->instance || self->instance->systemSleeping)
        return kIOReturnNotReady;
    /*
     * 0.5.90：把"谁叫的"记下来。identity 认不出自己时，这个 target 就是表里
     * 那个 ctx 的直接证据（纯指针比较，不读对方内存）。
     */
    mtk_wcl_disp_ctx = target;
    mtk_nv_bc(9091);   /* wclCommand 入口(已过 self 校验) */
    self->mtkHookWCLChannel();
    mtk_nv_bc(9092);   /* mtkHookWCLChannel 返回 */
    mtk_wcl_cmd_seen(uintptr_t(a1));
    mtk_nv_bc(9093);   /* 即将 dispatch, cmd=a1 */
    switch (uintptr_t(a1)) {
        case 13: return self->copyWCLChannels(a2);
        case 14: return self->copyWCLTrafficCounters(a2);
        case 15:
            return self->fHalService->setScanHomeAwayTime(
                AirportWCL::read32(static_cast<const uint8_t *>(a2)));
        case 18: {
            if (self->wclStopping || !self->instance || self->instance->systemSleeping)
                return kIOReturnAborted;
            auto *req = static_cast<AirportWCL::JoinRequest *>(a2);
            if (!req)
                return kIOReturnBadArgument;
            return self->startWCLJoin(*req);
        }
        case 12:
            self->handleWCLEvent(int(uintptr_t(a2)), nullptr);
            return kIOReturnSuccess;
        case 11: self->clearWCLPMKSA(); return kIOReturnSuccess;
        case 8: return self->installWCLKey(static_cast<apple80211_key *>(a2));
        case 9: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), true);
        case 10: return self->accessWCLRSN(static_cast<apple80211_rsn_ie_data *>(a2), false);
        case 0: return self->beginWCLScan(static_cast<apple80211ScanRequest *>(a2));
        case 1: return self->beginWCLJoin(static_cast<apple80211AssocCandidates *>(a2));
        case 2: mtk_leave_src = 2; return self->abortWCLJoin();
        case 3: mtk_leave_src = 3; return self->leaveWCLNetwork();
        case 6: return self->copyWCLExtendedBss(a2);
        case 7:
            if (!a2)
                return kIOReturnBadArgument;
            if (!self->wclBssValid || !self->wclAssociatedBeacons) {
                mtk_bssinfo_note(4, kIOReturnNotReady, nullptr, 0);
                return kIOReturnNotReady;
            }
            memcpy(a2, self->wclBeaconInfo, sizeof(self->wclBeaconInfo));
            mtk_bssinfo_note(4, kIOReturnSuccess, a2, sizeof(self->wclBeaconInfo));
            return kIOReturnSuccess;
        /*
         * 0.5.87：掩码位点起来之后，27 的 updateBss 那条
         *   getBssInfo(this, 0x1b1, 1, 0, 0, buf, 0x844)
         * 才会真的发到我们这里。a2 就是调用者的 0x844 缓冲
         * （BeaconMetadata 0x44 + 0x800 字节 IE），填真实记录即可 —— 这条
         * 路径不需要改任何内核代码，之前一直没走到只是因为掩码表里 0x1b1
         * 那一位是 0，27 根本没把命令发出来。
         */
        case 0x1b1: {
            /*
             * 0.5.91：只记参数，**不写** a2。
             *
             * 反汇编 0x1e854a6 显示分发给表的调用是
             *   fn(entry[0], 发送方通道号, &报文副本, entry[0x10])
             * 也就是说这类入口拿到的 a2 未必是调用者那块 0x844 缓冲。0.5.90
             * 直接按"a2 = BeaconMetadata*"写了 0x844 字节，27 就起不来了。
             * 所以先只把指针值记下来，返回 unsupported，让 27 走原来的失败
             * 分支（Bssid null），至少不破坏内存。
             */
            if (!a2)
                return kIOReturnBadArgument;
            uintptr_t p2 = reinterpret_cast<uintptr_t>(a2);
            XYLog("[SPub] 0x1b1 seen a0=%lx a1=%lu a2=%lx tgt=%lx\n",
                  (unsigned long)reinterpret_cast<uintptr_t>(a0),
                  (unsigned long)reinterpret_cast<uintptr_t>(a1),
                  (unsigned long)p2,
                  (unsigned long)reinterpret_cast<uintptr_t>(target));
            /*
             * 0.5.96：统一日志在这台机器上不一定捞得到，同样一份数据另存成
             * 属性，ioreg 里直接能看，省一次重启。
             */
            {
                static unsigned s1b1;
                char b1[320];
                int n1 = snprintf(b1, sizeof(b1), "n=%u a0=%lx a1=%lx a2=%lx tgt=%lx",
                                  ++s1b1, (unsigned long)reinterpret_cast<uintptr_t>(a0),
                                  (unsigned long)reinterpret_cast<uintptr_t>(a1),
                                  (unsigned long)p2,
                                  (unsigned long)reinterpret_cast<uintptr_t>(target));
                /*
                 * a2 到底是"报文结构"还是"0x844 缓冲本身"？只读前 6 个 qword：
                 *   - q0 若等于 0x1b1，就是 0x1e88272 拼的那块
                 *     {cmd,f4,f5,f6,pad, q8, q10, len, buf, 0}，真缓冲在 q4；
                 *   - q0..q5 全 0，说明它本身就是调用者 IOMallocZero 的那块
                 *     BeaconMetadata（那时 updateBss 刚分配，还没人填）。
                 * 8 个 qword 都在 Apple 自己传进来的指针上读，不越界。
                 */
                if (p2 >= 0xffffff8000000000ULL && p2 < 0xffffffff00000000ULL &&
                    (p2 & 7) == 0 && n1 > 0 && n1 < (int)sizeof(b1)) {
                    n1 += snprintf(b1 + n1, sizeof(b1) - n1, " q=");
                    for (int qi = 0; qi < 6 && n1 > 0 && n1 < (int)sizeof(b1) - 20; qi++)
                        n1 += snprintf(b1 + n1, sizeof(b1) - n1, "%lx,",
                                       (unsigned long)mtk_chcb_q(a2, qi * 8));
                }
                OSString *q1 = n1 > 0 ? OSString::withCString(b1) : nullptr;
                if (q1 != nullptr) {
                    mtk_pp_str("SPwl1b1", q1->getCStringNoCopy());
                    q1->release();
                }
            }
            return kIOReturnUnsupported;
        }
        case 5: {
            return self->mtkWclBssInfoFill(a2);
        }
        /*
         * 0.5.60：27 的 WCL 在 LINK_UP 里取「当前 BSS」用的是它自己的 0x1b1，
         * 从不经过 getWCL_BSS_INFO。反汇编 IO80211Family 的 LINK_UP 处理
         * (0x1e8c2dc) 得到缓冲布局：
         *   getBssInfo(self, 0x1b1, 1, 0, 0, buf, 0x844) → memcmp(buf+0x29, 全0)
         *   之后还会 getBssInfo(self, 0x1b2, 1, 0, 0, p+0x78, 0x38)，
         *   并用 [rax+0x28]->[+0x10]+0x48 这一位决定要不要再走下一条命令。
         * 这里把 0x844 的 BeaconMetadata 直接按 wclBssInfo 填好交出去即可。
         */
        case 16:
            return self->copyRaisedBss(a2);
        case 17:
            /*
             * 0.5.61：0x1b2 的 0x38 字节原本原样返回，调用方拿到的是
             * IOMalloc 块里的残留字节。既然我们没有任何真值可填，就明确
             * 交一块全 0（而不是"未定义"），至少行为可复现。
             */
            if (a2)
                bzero(a2, 0x38);
            return kIOReturnSuccess;
        case 4:
            if (mtkLevel603() == 2) {
                /* 0.6.50：取了闸门但不进 finishWCLScan */
                XYLog("[SP50] 603 stub=2 (gate, no finishWCLScan)\n");
                return kIOReturnSuccess;
            }
            /*
             * 0.6.56：模仿 Realtek（RTW89）的薄前端 —— abort 只是"停掉扫描并返回"，
             * 不跑 finishWCLScan 的全套（cancelTimeout→postMessage(ScanDone)→
             * resumeWCLJoin→publish_ssids…）。实测那串就是点击瞬间的挂死点。
             */
            self->finishWCLScanAbortLight();
            return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

IOReturn AirportItlwmSkywalkInterface::mtkGateRun(IOCommandGate::Action act,
                                                  void *a0, void *a1)
{
    mtk_nv_bc(9023);   /* mtkGateRun 入口 */
    if (_fCommandGate == nullptr)
        return kIOReturnNotReady;
    auto q = instance ? instance->getWorkQueue() : nullptr;
    mtk_nv_bc(9020);   /* mtkGateRun 判断 inGate */
    if (q != nullptr && q->inGate()) {
        /* 已经在这把闸门里（27 的 WCL 调用栈）—— 直接跑 gated 体，绝不再等自己 */
        static unsigned long nInline;
        if (++nInline <= 5 || (nInline & 0xff) == 0)
            XYLog("[SP46] gate-inline #%lu\n", nInline);
        return act(nullptr, this, a0, a1, nullptr);
    }
    mtk_nv_bc(9021);   /* 即将 runAction（可能阻塞） */
    IOReturn rv = _fCommandGate->runAction(act, this, a0, a1);
    mtk_nv_bc(9022);   /* runAction 返回 */
    return rv;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SCAN_REQ(apple80211ScanRequest *request)
{
	mtk_slot_note(608);
    mtk_wcl_sreq_hits++;
    IOReturn rv = mtkGateRun(wclCommand, nullptr, request);
    mtk_wcl_scan_start((int)rv);
    return rv;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SCAN_ABORT(void *)
{
	mtk_slot_note(603);
    /* 0.5.52：27 每次准备 join 之前都会先中止扫描，这个计数能证明
     * "join 走到了中止扫描这一步"，从而判断它卡在中止之前还是之后。 */
    mtk_wcl_scan_aborts++;
    if (mtkLevel603() == 1) {
        /* 0.6.50：连闸门都不取 —— 用来区分"取闸门时卡住"与"闸门内卡住" */
        XYLog("[SP50] 603 stub=1 (no gate)\n");
        return kIOReturnSuccess;
    }
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(4), nullptr);
}

/*
 * 0.6.50：由 watchdog 定时触发，走与 setWCL_SCAN_ABORT 完全相同的路径。
 * 这样不点网络也能复现冻结，二分只靠改 boot-arg。
 */
void AirportItlwmSkywalkInterface::mtkFakeScanAbort()
{
    static unsigned cyc;
    int level;
    if (mtkCycle603() > 0) {
        /*
         * 每次 fake 推进一级：1 → 2 → 3，循环。
         * **故意不含 0（完整路径）** —— 那一级已知必冻（实测两次），
         * 放进来只会让机器白冻一次。三级都跑完还不冻，
         * 就能反推元凶是 level 3 相比 level 0 唯一多出来的那一步：
         * mtk_publish_ssids() 的闸门内 setProperty。
         */
        level = (int)(cyc++ % 3) + 1;
    } else {
        level = mtkStub603();
    }
    mtk_cur_level = level;
    mtk_slot_level = (unsigned)level;
    mtk_slot_note(603);
    mtk_wcl_scan_aborts++;
    XYLog("[SP50] fake 603 level=%d\n", level);
    if (level == 1)
        return;                     /* 连闸门都不取 */
    (void)mtkGateRun(wclCommand, reinterpret_cast<void *>(4), nullptr);
}

/*
 * 0.5.74：27 的 ioctl → 虚表槽在 477..607 这一段有 ±1 的不确定，而
 * 425(WCL_LEAVE_NETWORK) / 438(WCL_JOIN_ABORT) / 428(ROAM_LOCK) /
 * 430(ROAM_PROFILE) 全挤在这一段，现在一律回 0xe00002c7，后果是：
 *   - LEAVE 收不到 → joinPending 永远为真 → 之后每个 join 都被以 busy 拒掉
 *     （实测 state 长期卡在 SCAN，join 计数只涨不落地）；
 *   - JOIN_ABORT 收不到 → WCLJoinManager 只能等 10 秒 abort timeout 才回 idle。
 * 这里把这段相邻槽统一成"容忍"语义：真有未收尾的 join/scan 才拆链路，
 * 已连上时绝不动；并按槽号记账到 SP74Opt，一轮重启就能反推 27 的真实落点。
 */
static unsigned mtk_opt_hit[24];

static void mtk_opt_bump(unsigned slot)
{
    if (slot >= 584 && slot < 584 + 24)
        ++mtk_opt_hit[slot - 584];
}

static void mtk_opt_dump(IORegistryEntry *target)
{
    char b[360];
    int n = 0;
    for (unsigned i = 0; i < 24 && n < (int)sizeof(b) - 16; ++i) {
        if (!mtk_opt_hit[i])
            continue;
        n += snprintf(b + n, sizeof(b) - n, "%u:%u ", 584 + i, mtk_opt_hit[i]);
    }
    if (n <= 0)
        snprintf(b, sizeof(b), "none");
    /* 0.6.52：只写内存，不 setProperty（调用者是 27 直接调的虚槽） */
    memcpy(mtk_opt_buf, b, sizeof(mtk_opt_buf));
    mtk_opt_buf[sizeof(mtk_opt_buf) - 1] = 0;
    mtk_opt_pending = 1;
    (void)target;
}

IOReturn AirportItlwmSkywalkInterface::mtkWclOptNoop(unsigned slot)
{
    mtk_opt_bump(slot);
    mtk_opt_dump(this);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::mtkWclOptLeave(unsigned slot)
{
    /*
     * 0.5.75：这里原来在 joinPending 时真调 leaveWCLNetwork()，本意是"容忍
     * 落错槽的 LEAVE"。实测这等于自杀：27 在关联收尾阶段会连续调
     * SENSING_DISABLE(596)/REASSOC(598)，而我们刚在 assoc response 里把
     * portAuthorized 置 1，此时 joinPending 仍为真，于是这两次调用把
     * status=0 的关联拆掉，链路退回 SCAN —— 这正是"转圈之后连不上"。
     * 收尾这件事已经有 joinTimer(30s) 和 startWCLJoin 的 stale 分支兜底，
     * 桩只记账，不碰链路。
     */
    mtk_opt_bump(slot);
    mtk_opt_dump(this);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::mtkWclOptAbort(unsigned slot)
{
    mtk_opt_bump(slot);
    mtk_opt_dump(this);
    /* 同上：一律回"已处理"，绝不在这里拆链。 */
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_ASSOCIATE(apple80211AssocCandidates *request)
{
	mtk_slot_note(609);
	mtk_nv_bc(9081);   /* setWCL_ASSOCIATE 入口 */
    mtk_wcl_assoc_hits++;
    mtk_nv_bc(9082);   /* 即将 mtkGateRun(assoc) */
    IOReturn rvA = mtkGateRun(wclCommand, reinterpret_cast<void *>(1), request);
    mtk_nv_bc(9083);   /* mtkGateRun(assoc) 返回 */
    return rvA;
}

#if __IO80211_TARGET == __MAC_15_2
IOReturn AirportItlwmSkywalkInterface::setWCL_JOIN_ABORT(void *)
#else
IOReturn AirportItlwmSkywalkInterface::setWCL_JOIN_ABORT(apple80211_wcl_abort_join *)
#endif
{
    mtk_opt_bump(606);
    mtk_slot_note(606);
    mtk_opt_dump(this);
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(2), nullptr);
}

IOReturn AirportItlwmSkywalkInterface::setWCL_LEAVE_NETWORK(apple80211_leave_network *)
{
	mtk_slot_note(597);
    mtk_opt_bump(597);
    mtk_opt_dump(this);
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(3), nullptr);
}

IOReturn AirportItlwmSkywalkInterface::beginWCLScan(apple80211ScanRequest *request)
{
    AirportWCL::ScanRequest scan;
    bool decoded = AirportWCL::decodeScan(request, 0x1550, scan);
    mtk_wcl_scan_result(decoded, request, 0x60);
    if (!decoded)
        return kIOReturnBadArgument;
    if (scan.ssidLength != 0 && scan.ssidLength <= 32) {
        memcpy(mtk_wcl_scan_ssid, scan.ssid, scan.ssidLength);
        mtk_wcl_scan_ssid[scan.ssidLength] = 0;
        mtk_wcl_scan_ssid_len = scan.ssidLength;
        ++mtk_wcl_scan_dir;
    }
    ieee80211com *ic = fHalService->get80211Controller();
    if (!(ic->ic_if.if_flags & IFF_RUNNING)) {
        mtk_wcl_scan_nr_hits++;
        wclScanId = 0;
        {
            AirportWCL::ScanDonePayload done = scan.identifier;
            mtk_wcl_scan_ans++;
            mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone,
                                               &done, sizeof(done), true));
        }
        return kIOReturnSuccess;
    }
    /*
     * 0.5.52：这里原本对"已有一笔扫描在飞"直接回 kIOReturnBusy。27 收到
     * Busy 后会把这次请求记成"仍在进行"，扫描管理器就此停摆，连菜单打开
     * 都不再发新的 SCAN_REQ（实测 sreq 冻结）。改为先把手上的扫描按
     * aborted 收尾，再接受新请求，绝不让 27 悬着。
     */
    if (scanPending) {
        mtk_wcl_scan_steals++;
        finishWCLScan(kIOReturnAborted);
    }
    /*
     * 0.5.53：joinPending / BGSCAN 也不再回 Busy —— 同一类死锁。27 在关联
     * 前会连着发扫描，任何一次被 Busy 打回都会让它等满 10 秒（实测
     * "cache-assisted scan request ... took 10.016s err=-3905"），关联随后
     * 一直挂到 120 秒超时。这里只记账，照常往下走。
     */
    if (joinPending || (ic->ic_flags & IEEE80211_F_BGSCAN))
        mtk_wcl_scan_busy_hits++;
    if (ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC) {
        mtk_wcl_scan_state_hits++;
        mtk_wcl_scan_ans++;
        wclScanId = 0;
        {
            AirportWCL::ScanDonePayload done = scan.identifier;
            mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone,
                                               &done, sizeof(done), true));
        }
        return kIOReturnSuccess;
    }
    if (scan.channelCount) {
        bool usable = false;
        bool has24 = false;
        for (unsigned channel = 1; channel <= IEEE80211_CHAN_MAX; ++channel)
            if (ic->ic_channels[channel].ic_flags &&
                AirportWCL::scanChannelSelected(scan.channels, true, channel)) {
                usable = true;
                if (channel <= 14)
                    has24 = true;
            }
        /*
         * 0.5.53：请求里的信道一个都不可用（例如 27 只给了 5GHz 而监管域
         * 尚未生效）。原来直接回 kIOReturnUnsupported，27 就是干等 10 秒；
         * 现在放开成全信道，保证这次扫描一定有结果、一定有 ScanDone。
         */
        if (!usable) {
            scan.channelCount = 0;
            memset(scan.channels, 0, sizeof(scan.channels));
            mtk_wcl_scan_widened();
        }
        /*
         * 0.5.33：27 的扫描请求只带 5GHz（实测 36..173 共 27 个信道，
         * 而机器周围 ch1 上有一堆 -45~-78 dBm 的 AP）。如果照单全收，
         * 2.4GHz 的自家路由永远扫不到。这里只在“请求里一个 2.4GHz 信道
         * 都没有、且不是定向 SSID 扫描”时放开成全信道，并用 swide 记账。
         */
        if (!has24 && scan.ssidLength == 0) {
            scan.channelCount = 0;
            memset(scan.channels, 0, sizeof(scan.channels));
            mtk_wcl_scan_widened();
        }
    }
    /* 0.5.53：把这次请求的信道范围记进账本（chq=个数 ch=最小-最大）。 */
    mtk_wcl_last_chq = scan.channelCount;
    mtk_wcl_last_chmin = 0;
    mtk_wcl_last_chmax = 0;
    for (uint32_t k = 0; k < scan.channelCount && k < sizeof(scan.channels); ++k) {
        uint32_t c = scan.channels[k];
        if (c == 0)
            continue;
        if (mtk_wcl_last_chmin == 0 || c < mtk_wcl_last_chmin)
            mtk_wcl_last_chmin = c;
        if (c > mtk_wcl_last_chmax)
            mtk_wcl_last_chmax = c;
    }
    scanPending = true;
    scanCompleted = false;
    /* 0.5.47：先把这次请求头留证（见 mtk_req_hdr 的注释），再记 27 的标识。 */
    memcpy(mtk_req_hdr_prev, mtk_req_hdr, sizeof(mtk_req_hdr));
    memcpy(mtk_req_hdr, request, sizeof(mtk_req_hdr));
    if (mtk_req_hdr_have < 2)
        mtk_req_hdr_have++;
    /* 0.5.46：记住 27 这次扫描的标识，收尾时必须原样回带。 */
    wclScanId = scan.identifier;
    /* 0.6.11：带时间戳，用来算 27 相邻两次请求的间隔（毫秒，开机起）。 */
    XYLog("[SP7] scan req t=%llu id=%llu type=%u ssidlen=%u chq=%u state=%d run=%d\n",
          (unsigned long long)airport_up_time(),
          (unsigned long long)scan.identifier, scan.type, scan.ssidLength,
          scan.channelCount, ic->ic_state, (int)ic->ic_wcl_scan_running);
    /*
     * 0.5.47：标识到底在哪个 dword，还没实证。两次请求之间唯一变化的那个
     * dword 极可能就是它 —— 只有恰好一处变化、且值像个小序号时才采用，
     * 免得把时间戳之类的东西当标识发出去。sd_off 记录最后用了哪个偏移。
     */
    mtk_sd_id_off = 0;
    if (mtk_req_hdr_have >= 2) {        int changed = 0, hit = -1;
        for (int k = 0; k < 24; k++)
            if (rh_dw(mtk_req_hdr, (unsigned)k * 4) !=
                rh_dw(mtk_req_hdr_prev, (unsigned)k * 4)) {
                changed++;
                hit = k;
            }
        if (changed == 1 && hit > 0) {
            uint32_t v = rh_dw(mtk_req_hdr, (unsigned)hit * 4);
            if (v != 0 && v < 0x01000000) {
                wclScanId = v;
                mtk_sd_id_off = (uint32_t)hit * 4;
            }
        }
    }
    clock_get_uptime(&mtk_sd_start_ns);
    /* 从这一刻开始，publishWCLBeacon 里落进 bcn_in_scan 的就是"这次扫描
     * 已经交给 27 的结果"。收尾时用它判断这次扫描到底有没有产出。 */
    mtk_sd_bcn_base = mtk_wcl_bcn_in_scan;
    scanSkipCompletion = ic->ic_state == IEEE80211_S_SCAN &&
        ((scan.type != 2 && scan.ssidLength != 0) ||
         ic->ic_wcl_scan_ssid_length != 0 || ic->ic_des_esslen != 0);
    ic->ic_wcl_scan_requested = true;
    ic->ic_wcl_scan_active = scan.type != 2;
    ic->ic_wcl_scan_ssid_length = scan.type == 2 ? 0 : scan.ssidLength;
    memcpy(ic->ic_wcl_scan_ssid, scan.ssid, sizeof(scan.ssid));
    ic->ic_wcl_scan_restricted = scan.channelCount != 0;
    memcpy(ic->ic_wcl_scan_channels, scan.channels, sizeof(scan.channels));
    uint64_t now = airport_up_time();
    /* airportd wipes the node cache right after a join (setSCANCACHE_CLEAR).
     * Only short-circuit from a cache that still holds other networks:
     * answering from an empty cache reports success with zero results and
     * the Wi-Fi pane then shows "no networks" until a real scan slips past
     * the 15s window. ic_nnodes counts ic_bss itself, so > 2 means at least
     * two neighbour networks are cached. */
    if (ic->ic_nnodes > 2 &&
        ic->ic_state == IEEE80211_S_RUN && lastWclScanMs != 0 &&
        now - lastWclScanMs < 15000) {
        /* airportd can request background scans in a tight loop on this
         * card. Return the cached results without taking the radio away. */
        scanPending = false;
        scanCompleted = false;
        ic->ic_wcl_scan_requested = false;
        {
            AirportWCL::ScanDonePayload done = wclScanId;
            if (done != 0) {
                mtk_sd_ids++;
                mtk_sd_last_id = done;
            }
            instance->postMessage(this, AirportWCL::ScanDone, &done,
                                  sizeof(done), true);
            wclScanId = 0;
        }
        return kIOReturnSuccess;
    }
    lastWclScanMs = now;
    scanSource->setTimeoutMS(20000);
    if (ic->ic_state == IEEE80211_S_RUN) {
        ieee80211_begin_cache_bgscan(&ic->ic_if);
        if (!(ic->ic_flags & IEEE80211_F_BGSCAN)) {
            scanPending = false;
            ic->ic_wcl_scan_requested = false;
            scanSource->cancelTimeout();
            /* 0.5.53：不能扫也要回一条 ScanDone，别再让 27 空等 10 秒。 */
            mtk_wcl_scan_busy_hits++;
            mtk_wcl_scan_ans++;
            {
                AirportWCL::ScanDonePayload done = scan.identifier;
                mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone,
                                                   &done, sizeof(done), true));
            }
            wclScanId = 0;
            return kIOReturnSuccess;
        }
    } else if (ic->ic_state != IEEE80211_S_SCAN || !ic->ic_wcl_scan_running) {
        int error;
        if (ic->ic_state == IEEE80211_S_SCAN) {
            /*
             * 0.6.9：状态停在 SCAN，但实际一轮都没在跑（空闲时我们不再
             * 自转，见 ieee80211_end_scan 的 AIRPORT_WCL 分支）。27 只在
             * state != SCAN 时才会自己发起扫描，所以这里必须补一轮，
             * 否则这次请求会一直空等到 20 秒兜底。
             */
            ieee80211_reset_scan(&ic->ic_if);
            ieee80211_next_scan(&ic->ic_if);
            mtk_wcl_scan_idle_kick++;
            error = 0;
        } else {
            error = ic->ic_newstate(ic, IEEE80211_S_SCAN, -1);
        }
        if (error) {
            scanPending = false;
            ic->ic_wcl_scan_requested = false;
            scanSource->cancelTimeout();
            mtk_wcl_scan_state_hits++;
            mtk_wcl_scan_ans++;
            {
                AirportWCL::ScanDonePayload done = scan.identifier;
                mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone,
                                                   &done, sizeof(done), true));
            }
            wclScanId = 0;
            return kIOReturnSuccess;
        }
    }
    /* Mirror the scan scope the firmware was actually given: a scan that
     * silently covers too few channels is otherwise invisible from here. */
    uint32_t diag = ic->ic_wcl_scan_diag;
    mtk_pp_u64("SP7ScanChannels", (UInt64)(diag & 0xff), 32);
    mtk_pp_u64("SP7Scan5GHz", (UInt64)((diag >> 8) & 0xff), 32);
    mtk_pp_u64("SP7ScanJoinCh", (UInt64)((diag >> 16) & 0xff), 32);
    mtk_pp_u64("SP7ScanFlags", (UInt64)((diag >> 24) & 0xff), 32);
    return kIOReturnSuccess;
}

/*
 * 0.5.35：把"我们到底把什么 SSID 交给了 27"变成可读的证据。
 *
 * 27 的菜单能看到网络、点下去却一个关联请求都不发，最合理的解释是
 * 它拿到的 network record 不完整 —— 而记录里最关键的就是 SSID 本体。
 * net80211 只在 ieee80211_input() 里写 ni_essid/ni_esslen，本 fork 的
 * 扫描节点如果来自固件结果而不是帧解析，这两个字段就一直是 0，
 * 27 只会看到一堆"有信道、有加密方式、没名字"的隐藏网络。
 *
 * 这里只读，不改任何行为：每次扫描结束把前 6 个节点摊开。
 */
static void
mtk_publish_ssids(ieee80211com *ic, IOService *target)
{
    char body[640];
    char buf[700];
    size_t off = 0;
    int shown = 0, total = 0;
    struct ieee80211_node *ni;

    if (ic == NULL || target == NULL)
        return;
    body[0] = 0;
    RB_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        char ess[33];
        int len = (int)ni->ni_esslen;

        total++;
        if (shown >= 6 || off >= sizeof(body) - 96)
            continue;
        if (len < 0)
            len = 0;
        if (len > 32)
            len = 32;
        memcpy(ess, ni->ni_essid, (size_t)len);
        ess[len] = 0;
        for (int k = 0; k < len; k++)
            if (ess[k] < 0x20 || ess[k] > 0x7e)
                ess[k] = '?';
        off += (size_t)snprintf(body + off, sizeof(body) - off,
            "%s{len=%d ch=%d rssi=%d cap=0x%04x ie=%u} ",
            len ? ess : "(empty)", len,
            ieee80211_chan2ieee(ic, ni->ni_chan),
            (int)ni->ni_rssi, (unsigned)ni->ni_capinfo,
            (unsigned)ni->ni_rsnie_tlv_len);
        shown++;
    }
    snprintf(buf, sizeof(buf), "total=%d shown=%d %s", total, shown, body);
    /* 0.6.51：只写内存（本函数在闸门内被调用），发布交给 mtk_wcl_report */
    memcpy(mtk_ssids_buf, buf, sizeof(mtk_ssids_buf));
    mtk_ssids_buf[sizeof(mtk_ssids_buf) - 1] = 0;
    mtk_ssids_pending = 1;
    (void)target;
}

/*
 * 0.6.56：轻量扫描中止（模仿 Realtek 的 setWCL_SCAN_ABORT 转发语义）。
 *
 * 只做状态清理，然后立刻返回：
 *   - 不 postMessage(ScanDone)
 *   - 不 resumeWCLJoin
 *   - 不 publish_ssids（不 setProperty）
 *   - 不 cancel 之外的任何阻塞操作
 * 真正的扫描完成通知仍由 notifyBackgroundWCLScan / 正常 finishWCLScan 负责。
 */
void AirportItlwmSkywalkInterface::finishWCLScanAbortLight()
{
    mtk_nv_bc(9030);                 /* 轻量 abort 进入 */
    scanPending = false;
    scanCompleted = false;
    wclScanId = 0;
    if (scanSource)
        scanSource->cancelTimeout();
    if (fHalService) {
        ieee80211com *ic = fHalService->get80211Controller();
        if (ic)
            ic->ic_wcl_scan_requested = false;
    }
    mtk_nv_bc(9031);                 /* 轻量 abort 完成 */
}

void AirportItlwmSkywalkInterface::finishWCLScan(IOReturn status)
{
    mtk_nv_bc(9001);   /* finishWCLScan 进入 */
    /*
     * 0.6.48：**这里不再调 mtk_mac_enforce()**（只做这一处最小改动）。
     *
     * 实测证据（analysis/freeze-trace-20261210-0012.log）：
     * 27 第一次调用 setWCL_SCAN_ABORT(603) 的同一瞬间整机冻结 ——
     * cmdMask 0xb001 → 0xb011、603 命中 1 次、之后 seq 停止增长。
     * 调用链 setWCL_SCAN_ABORT → mtkGateRun(wclCommand,4) →
     * wclCommand case 4 → finishWCLScan()，**全程持有 commandGate**。
     *
     * mtk_mac_enforce() 走 ifnet_find_by_name / ifnet_set_lladdr，
     * 两者都拿 ifnet 全局锁且可睡眠。MtkLog.cpp 早已写明这个死法：
     * 我们持 gate 等 ifnet 锁，wifid/configd 持 ifnet 锁等我们的 gate
     * → ABBA 死锁，无 panic、无日志、整机冻结。
     *
     * lladdr 纠正已由 MtkLog.cpp 的独立 1 秒定时器（gMtkMacTimer，不在闸门里）
     * 负责，这里没必要再冒一次险。
     *
     * 注意：0.6.48 还把 mtk_publish_ssids 的 setProperty 也移出了闸门，
     * 那一处属于"理论高危"（注册表锁），实测未证实；本版**保留原样**，
     * 以便把变量控制在一处。
     */

    mtk_sd_last_status = (int)status;
    if (mtk_sd_start_ns != 0) {
        uint64_t now = 0;
        clock_get_uptime(&now);
        mtk_sd_last_ms = (uint32_t)((now - mtk_sd_start_ns) / 1000000ULL);
        mtk_sd_start_ns = 0;
    }
    mtk_wcl_scandone_hit((int)status);
    mtk_nv_bc(9002);   /* 即将 publish_ssids */
    if (mtkLevel603() == 3) {
        /* 0.6.50：跳过闸门内的 setProperty（注册表锁） */
        XYLog("[SP50] 603 stub=3 (skip publish_ssids)\n");
    } else {
        mtk_publish_ssids(fHalService->get80211Controller(), this);
    }
    mtk_nv_bc(9003);   /* publish_ssids 返回 */
    if (!scanPending) {
        /*
         * macOS 27's airportd never issues beginWCLScan -- its command bitmap
         * carries no bit 0 -- so scanPending is never set and the early return
         * below meant the driver's own background scan was never announced.
         * The network list then stays empty however many beacons arrive.
         * Announce each finished background scan instead, rate limited so the
         * UI is not refreshed on every channel pass.
         */
        if (!wclStopping && instance && !instance->systemSleeping &&
            mtk_wcl_fake_allowed()) {
            uint64_t now = 0;
            clock_get_uptime(&now);
            if (mtk_wcl_last_unsol_ns == 0 ||
                now - mtk_wcl_last_unsol_ns > 5000000000ULL) {
                mtk_wcl_last_unsol_ns = now;
                {
                    AirportWCL::ScanDonePayload done = 0;
                    mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone,
                                                       &done, sizeof(done), true));
                }
                mtk_wcl_unsol_hit();
            }
        }
        return;
    }
    scanPending = false;
    scanCompleted = false;
    scanSource->cancelTimeout();
    fHalService->get80211Controller()->ic_wcl_scan_requested = false;
    mtk_nv_bc(9004);   /* 即将 postMessage(ScanDone) */
    {
        AirportWCL::ScanDonePayload done = wclScanId;
        if (done != 0) {
            mtk_sd_ids++;
            mtk_sd_last_id = done;
        }
        wclScanId = 0;
        mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanDone, &done,
                                           sizeof(done), true));
    }
    // Clear/notify the scan before dispatching an association waiting on it.
    mtk_nv_bc(9005);   /* 即将 resumeWCLJoin */
    resumeWCLJoin();
    mtk_nv_bc(9006);   /* finishWCLScan 结束 */
}

void AirportItlwmSkywalkInterface::completeWCLScan()
{
    if (wclStopping)
        return;
    if (scanPending && !scanCompleted) {
        /*
         * 0.5.42：超时到了，但这一次扫描到底有没有扫？
         *
         * 20 秒是 beginWCLScan 臂上的兜底超时，不是"扫描花的时间"。
         * 如果这段时间里信标已经一帧帧投递给 27 了，那它手上就有结果，
         * 这次扫描是成功的 —— 报 kIOReturnTimeout 只会让 27 把整个
         * 网络列表判死，并让它后面排队的 ASSOC 一直等下去（实测
         * airportd 的 ASSOC 就是这样排满 120 秒然后超时的）。
         */
        if (mtk_sd_progress() != 0) {
            mtk_sd_rescued++;
            finishWCLScan(kIOReturnSuccess);
            return;
        }
        mtk_sd_timeouts++;
    }
    finishWCLScan(scanCompleted ? kIOReturnSuccess : kIOReturnTimeout);
}

/*
 * On 27 airportd never issues beginWCLScan, and the scanSource timeout that
 * would call completeWCLScan is only armed inside beginWCLScan -- so nothing
 * ever announced the driver's own background scan and the Wi-Fi list stayed
 * empty no matter how many beacons were published.  The controller watchdog
 * drives this instead; the announce inside finishWCLScan is rate limited, so a
 * one second tick costs nothing.  A scan airportd actually asked for is left
 * alone here and completed by its own timeout.
 */
void AirportItlwmSkywalkInterface::notifyBackgroundWCLScan()
{
    if (wclStopping || !mtk_wcl_fake_allowed())
        return;
    if (scanPending) {
        /*
         * 0.5.45：机场要的这次扫描，优先让固件的真实收尾（SCAN_DONE）来
         * 结束，那条路一来就是完整的一轮 41 信道结果。只有在固件收尾
         * 迟迟不到（超过 12 秒）而结果其实已经在往外投递时，才提前收尾，
         * 免得把机场拖到 20 秒兜底。
         */
        uint64_t now = 0;
        clock_get_uptime(&now);
        if (!scanCompleted && mtk_sd_start_ns != 0 &&
            now - mtk_sd_start_ns > 12000000000ULL &&
            mtk_sd_progress() >= 8) {
            mtk_sd_rescued++;
            finishWCLScan(kIOReturnSuccess);
        }
        return;
    }
    /* 没有待收尾的扫描就什么都不做：这里以前每 5 秒发一个假 ScanDone，
     * 27 会把它当成 "DriverInternalScanDone"，反而搅乱机场的扫描状态。 */
    return;
}

/*
 * The boot time DriverAvailable is a one shot.  airportd restarts on its own
 * (its request scheduler is rebuilt from scratch) and then has no idea the
 * driver is usable -- every command it issues afterwards is a probe, never a
 * scan.  Repeat the announcement on a slow timer so a restarted airportd can
 * pick the interface up again without a reboot.
 *
 * 0.5.35：只在 airportd "还没开始干活" 时才重播。
 *
 * 27 的日志里 `driver available` 每 10 秒一条，从开机到用户点击从未间断；
 * 而点击之后 airportd 只留下一句 `AutoJoin DISABLED (join=yes)`，
 * 再没有任何关联动作。刚点下去就被重新"发现"一次驱动，最可能的结果是
 * airportd 把尚未完成的 join 状态机整体丢掉（对它来说等于驱动重启过）。
 * 一旦 27 已经下发过扫描请求（说明它认得这个驱动），这条重播就没有意义了，
 * 继续发只会打断它的请求序列。
 */
void AirportItlwmSkywalkInterface::reannounceWCLDriver()
{
    if (wclStopping || !instance || instance->systemSleeping || !wclDriverReady)
        return;
    if (!mtk_wcl_fake_allowed())
        return;
    /* 27 已经开始扫了 —— 不再需要"喂"它驱动可用性 */
    if (mtk_wcl_sreq_hits > 0)
        return;
    uint64_t now = 0;
    clock_get_uptime(&now);
    if (mtk_wcl_last_avail_ns != 0 && now - mtk_wcl_last_avail_ns < 10000000000ULL)
        return;
    mtk_wcl_last_avail_ns = now;
    AirportWCL::DriverAvailability event = {};
    event.version = 3;
    event.available = 1;
    event.reason = 0xe0821803;
    mtk_wcl_post(instance->postMessage(this, AirportWCL::DriverAvailable,
                                       &event, sizeof(event), true));
    mtk_wcl_avail_event();
}

void AirportItlwmSkywalkInterface::publishWCLBeacon(const ieee80211_node *node, const uint8_t *ies, size_t length)
{
    mtk_wcl_beacon_hit();
    if (!node) { mtk_wcl_beacon_drop(1); return; }
    if (node->ni_esslen > 32) { mtk_wcl_beacon_drop(2); return; }
    if (!AirportWCL::validIEs(ies, length)) { mtk_wcl_beacon_drop(3); return; }
    ieee80211com *ic = fHalService->get80211Controller();
    if (!node->ni_chan || node->ni_chan == IEEE80211_CHAN_ANYC) {
        mtk_wcl_beacon_drop(4);
        return;
    }
    unsigned channel = ieee80211_chan2ieee(ic, node->ni_chan);
    if (!channel || channel > 196) { mtk_wcl_beacon_drop(5); return; }
    /* 先按原始帧记账，再决定要不要补 RSN —— 账本必须反映 27 真正收到的字节
     * 之前的样子，否则查不出是谁把安全参数弄丢的。 */
    mtk_probe_ies(node, ies, length, channel);
    /*
     * 0.5.44：帧里没有 RSN IE、但 net80211 已经从同一条帧解析出 RSN 时补上。
     * 27 的扫描缓存把 WPA2 网络记成 enc=0x1/akm=0 时，join 的候选校验
     * 找不到匹配项，关联请求根本不会下发。
     */
    size_t extra = 0;
    if (!mtk_has_ie(ies, length, 48) && node->ni_rsnie != NULL) {
        size_t rl = size_t(node->ni_rsnie[1]) + 2;
        if (rl >= 4 && rl <= 257)
            extra = rl;
    }
    size_t size = sizeof(AirportWCL::BeaconMetadata) + length + extra;
    auto metadata = static_cast<AirportWCL::BeaconMetadata *>(IOMalloc(size));
    if (!metadata) { mtk_wcl_beacon_drop(6); return; }
    *metadata = {};
    metadata->ieLength = uint32_t(length);
    metadata->channelSpec = uint16_t(channel | (IEEE80211_IS_CHAN_5GHZ(node->ni_chan) ? 0xd000 : 0x1000));
    metadata->channel = channel;
    /*
     * 0.6.28：SSID 必须从原始 IE 里再取一次。
     *
     * 本 fork 的扫描节点是按固件结果建的，net80211 只在 ieee80211_input()
     * 里写 ni_essid/ni_esslen —— 整个工程没有任何赋值点，所以这里恒为 0。
     * 0.6.27 的实测印证了这一点：bcnIn=2335 bcnPost=2335、d1..d6 全 0，
     * 2335 条信标一条没丢地交给了 27，可每条的 ssidLength 都是 0，
     * 27 的扫描缓存里就是"有信道、有 RSSI、没名字"，界面只能显示未连接。
     * 原始 IE 缓冲区里本来就有 SSID(id 0)，直接解析最可靠。
     */
    size_t ssidLen = node->ni_esslen;
    const uint8_t *ssidSrc = node->ni_essid;
    uint8_t ssidFromIe[IEEE80211_NWID_LEN];
    /*
     * 0.6.40：判定条件从"长度为 0 / 超长"改成"正文无效"。
     * 本 fork 的 ni_essid 没有赋值点：只要某处把 ni_esslen 写成 7，
     * 这里就会产出"长度 7、正文全 0"——正是内核里 setSSID@1411
     * 一直拒绝覆盖的那一份。长度对不代表内容对，必须查字节。
     */
    if (!mtkSsidBodyValid(ssidSrc, ssidLen)) {
        ssidLen = 0;
        size_t n = mtkSsidFromIe(ies, length, ssidFromIe, sizeof(ssidFromIe));
        if (n != 0) {
            ssidLen = n;
            ssidSrc = ssidFromIe;
            mtk_bcn_ssid_fix++;
        }
    }
    metadata->ssidLength = uint8_t(ssidLen);
    if (ssidLen != 0)
        memcpy(metadata->ssid, ssidSrc, ssidLen);
    mtk_bcn_ssid_len = uint32_t(ssidLen);
    if (ssidLen == 0)
        mtk_bcn_ssid_zero++;
    memcpy(metadata->bssid, node->ni_bssid, 6);
    metadata->rssi = MWX_MIN_DBM + node->ni_rssi;
    metadata->interval = node->ni_intval;
    metadata->capability = node->ni_capinfo;
    metadata->flags = AirportWCL::SSIDPresent | AirportWCL::RSSIValid |
        (ssidLen != 0 ? AirportWCL::SSIDValid : 0U);
    mtk_bcn_flags = metadata->flags;
    memcpy(metadata + 1, ies, length);
    if (extra != 0) {
        memcpy(reinterpret_cast<uint8_t *>(metadata + 1) + length,
            node->ni_rsnie, extra);
        length += extra;
        metadata->ieLength = uint32_t(length);
        mtk_wcl_rsn_injected++;
    }
    if (!mtk_wcl_rsn_a0_len) {
        uint32_t n = mtk_ie_copy(ies, length, 48, mtk_wcl_rsn_a0,
            sizeof(mtk_wcl_rsn_a0));
        if (n != 0)
            mtk_wcl_rsn_a0_len = n;
    }
    metadata->ieLength = uint32_t(AirportWCL::selectWPA2TransitionMode(
        reinterpret_cast<uint8_t *>(metadata + 1), length));
    if (metadata->ieLength != length) {
        /* A/B 必须来自同一帧，否则对比没有意义：改写前的原始 IE 从 ies
         * 取，改写后的从 metadata 尾部取。 */
        mtk_wcl_rsn_rewrites++;
        mtk_wcl_rsn_a_len = mtk_ie_copy(ies, length, 48, mtk_wcl_rsn_a,
            sizeof(mtk_wcl_rsn_a));
        mtk_wcl_rsn_b_len = mtk_ie_copy(
            reinterpret_cast<uint8_t *>(metadata + 1), metadata->ieLength, 48,
            mtk_wcl_rsn_b, sizeof(mtk_wcl_rsn_b));
        mtk_wcl_rsn_captured = 1;
        mtk_wcl_rsn_akm = node->ni_rsnakms;
        mtk_wcl_rsn_proto = node->ni_rsnprotos;
        mtk_wcl_rsn_cipher = node->ni_rsncipher;
        mtk_wcl_rsn_cap = node->ni_capinfo;
        mtk_wcl_rsn_esslen = node->ni_esslen;
        bzero(mtk_wcl_rsn_ssid, sizeof(mtk_wcl_rsn_ssid));
        memcpy(mtk_wcl_rsn_ssid, node->ni_essid,
            node->ni_esslen < 32 ? node->ni_esslen : 32);
    }
    size_t messageSize = sizeof(*metadata) + metadata->ieLength;
    if (assocNotified && IEEE80211_ADDR_EQ(node->ni_bssid, joinBSSID)) {
        wclBssValid = messageSize <= sizeof(wclBssInfo);
        if (wclBssValid) {
            bzero(wclBssInfo, sizeof(wclBssInfo));
            memcpy(wclBssInfo, metadata, messageSize);
        }
    }
    mtk_wcl_beacon_in_scan(scanPending ||
        fHalService->get80211Controller()->ic_wcl_scan_requested);
    /*
     * 0.6.41 实验 A 结论（已实测）：sync 由 true 改成 false 后，
     * 27 的 wdutil "Scan Cache Count" 仍然恒为 0（bcnIn=129 bcnPost=129）。
     *
     * 0.6.43 反汇编查明：postMessageInternal 在 sync==false 时直接走回落
     * 分支、根本不进 WCL，所以那次实验本来就测不出东西；sync 必须保持 true。
     * 另外 postMessage 的返回值恒为 0（邮局只入队就返回），下面的
     * mtk_wcl_post 只记调用次数，不能当交付证据。
     *
     * 真正的判据是 MtkLog 的 SimpleMtkWlanGlue 属性：
     *   glue=0        27 没挂 WCL 派发对象，ScanResult 全走回落
     *   gate=0        对象在但未就绪，事件丢在 routeEventToWcl 第一句
     *   gate>0        事件进过 WCL，问题在缓存核心
     */
    mtk_wcl_post(instance->postMessage(this, AirportWCL::ScanResult, metadata,
                                       messageSize, true));
    mtk_wcl_beacon_posted();
    IOFree(metadata, size);
}

void AirportItlwmSkywalkInterface::clearWCLPMKSA()
{
    auto ic = fHalService->get80211Controller();
    ieee80211_pmk *pmk;
    while ((pmk = TAILQ_FIRST(&ic->ic_pmksa))) {
        TAILQ_REMOVE(&ic->ic_pmksa, pmk, pmk_next);
        explicit_bzero(pmk, sizeof(*pmk));
        ::free(pmk);
    }
}

IOReturn AirportItlwmSkywalkInterface::setCLEAR_PMKSA_CACHE(void *)
{
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(11), nullptr);
}

IOReturn AirportItlwmSkywalkInterface::installWCLKey(apple80211_key *key)
{
    static_assert(sizeof(apple80211_key) == 0x94, "WCL cipher key layout");
    if (!key || !AirportWCL::validCipherKey(key->key_cipher_type, key->key_len,
            key->key_flags, key->key_index, key->key_rsc_len))
        return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    auto ni = ic->ic_bss;
    if (!ic->ic_wcl_enterprise || !ni || ic->ic_state != IEEE80211_S_RUN)
        return kIOReturnNotReady;
    if (key->key_cipher_type == APPLE80211_CIPHER_PMK ||
        key->key_cipher_type == APPLE80211_CIPHER_PMKSA ||
        key->key_cipher_type == APPLE80211_CIPHER_MSK) {
        // WCL's native user-client rejects PTK/GTK, and delivers a PMK/MSK
        // instead. Use the existing net80211 four-way/group-key handshake.
        if (!ieee80211_is_8021x_akm((enum ieee80211_akm)ni->ni_rsnakms))
            return kIOReturnBadArgument;
        uint8_t any = 0;
        for (auto byte : key->key_ea.octet) any |= byte;
        if (any && !IEEE80211_ADDR_EQ(key->key_ea.octet, ni->ni_bssid))
            return kIOReturnBadArgument;
        auto pmk = ieee80211_pmksa_add(ic, (enum ieee80211_akm)ni->ni_rsnakms,
                                     ni->ni_macaddr, key->key, 0);
        IOReturn result = pmk ? kIOReturnSuccess : kIOReturnNoMemory;
        return result;
    }
    return kIOReturnUnsupported;
}

IOReturn AirportItlwmSkywalkInterface::accessWCLRSN(apple80211_rsn_ie_data *data, bool write)
{
    if (!data) return kIOReturnBadArgument;
    auto ic = fHalService->get80211Controller();
    if (write) {
        if (!AirportWCL::validRSNOverride(data->ie, data->len))
            return kIOReturnBadArgument;
        // net80211 constructs negotiated IEs for its own key handshake.
        return kIOReturnUnsupported;

    }
    const uint8_t *ie = ic->ic_bss ? ic->ic_bss->ni_rsnie : nullptr;
    if (!ie) return kIOReturnNotReady;
    size_t length = size_t(ie[1]) + 2;
    if (length > sizeof(data->ie)) return kIOReturnBadArgument;
    bzero(data, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->len = length;
    memcpy(data->ie, ie, length);
    return kIOReturnSuccess;
}

struct AsyncWclJoin {
    AirportItlwmSkywalkInterface *interface;
    AirportItlwm *controller;
    IOCommandGate *gate;
    IO80211WorkQueue *queue;
    IOCommandGate::Action action;
    thread_call_t call;
    AirportWCL::JoinRequest join;
};

static void wclAsyncJoinThread(void *arg, void *)
{
    auto *ctx = static_cast<AsyncWclJoin *>(arg);
    if (ctx && ctx->gate && ctx->interface && ctx->action) {
        ctx->gate->runAction(ctx->action,
                             ctx->interface,
                             reinterpret_cast<void *>(18),
                             &ctx->join);
    }
    if (ctx) {
        explicit_bzero(&ctx->join, sizeof(ctx->join));
        if (ctx->call)
            thread_call_free(ctx->call);
        if (ctx->interface)
            ctx->interface->release();
        if (ctx->controller)
            ctx->controller->release();
        if (ctx->gate)
            ctx->gate->release();
        if (ctx->queue)
            ctx->queue->release();
        IOFree(ctx, sizeof(*ctx));
    }
}

IOReturn AirportItlwmSkywalkInterface::beginWCLJoin(apple80211AssocCandidates *request)
{
    mtk_nv_bc(9095);   /* beginWCLJoin 入口 */
    AirportWCL::JoinRequest join;
    bool decoded = AirportWCL::decodeJoin(request, 0x2cc, join);
    mtk_nv_bc(9096);   /* decodeJoin 返回 */
    mtk_wcl_join_result(decoded, request, 0x2cc);
    mtk_nv_bc(9097);   /* mtk_wcl_join_result 返回 */
    /*
     * 0.5.75：把候选区原始字节留一份（0x200..0x240），一次启动就能确认
     * 27 到底把 bssid 放在 0x21c 还是别处。只在第一次关联时抓取。
     */
    static bool mtk_raw_dumped;
    if (decoded && !mtk_raw_dumped && request) {
        mtk_raw_dumped = true;
        const uint8_t *p = reinterpret_cast<const uint8_t *>(request);
        char hex[2 * 64 + 1];
        int n = 0;
        for (unsigned i = 0x200; i < 0x240 && n < (int)sizeof(hex) - 3; ++i)
            n += snprintf(hex + n, sizeof(hex) - n, "%02x", p[i]);
        /* 0.6.60：不再在闸门内 setProperty（注册表锁）；改记代码点 */
        (void)hex;
        mtk_nv_bc(9060);
    }
    if (!decoded) {
        /* An empty request asks for nothing; see mtk_wcl_join_is_empty. */
        if (mtk_wcl_join_is_empty(request, 0x2cc)) {
            mtk_wcl_join_empty();
            return kIOReturnSuccess;
        }
        return kIOReturnBadArgument;
    }
    /*
     * 关键修复：异步化 setWCL_ASSOCIATE。
     * 不在 macOS 27 WCL 同步调用栈内直接跑 ic_newstate / reset_scan / next_scan，
     * 而是拷贝请求投递到 thread_call，立即返回 kIOReturnSuccess。
     */
    auto queue = instance ? instance->getWorkQueue() : nullptr;
    if (wclStopping || !_fCommandGate || !queue) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnOffline;
    }
    auto *ctx = static_cast<AsyncWclJoin *>(IOMalloc(sizeof(AsyncWclJoin)));
    if (!ctx) {
        explicit_bzero(&join, sizeof(join));
        return kIOReturnNoMemory;
    }
    bzero(ctx, sizeof(*ctx));
    ctx->call = thread_call_allocate(wclAsyncJoinThread, ctx);
    if (!ctx->call) {
        explicit_bzero(&join, sizeof(join));
        IOFree(ctx, sizeof(*ctx));
        return kIOReturnNoMemory;
    }
    ctx->interface = this;
    ctx->controller = instance;
    ctx->gate = _fCommandGate;
    ctx->queue = queue;
    ctx->action = wclCommand;
    ctx->join = join;
    explicit_bzero(&join, sizeof(join));
    retain();
    instance->retain();
    ctx->gate->retain();
    queue->retain();
    thread_call_enter(ctx->call);
    return kIOReturnSuccess;
}

#ifdef AIRPORT_WCL
/*
 * 0.6.12：常驻 ioreg 的 join 时间线。
 *
 * 为什么需要：日志环只有 8KB，空闲扫描每 5.5 秒吐十几行，一次 join 的全过程
 * 一两分钟就滚没了 —— 之前几轮都因为这个只能靠猜。这里把 join 各个阶段的
 * 绝对毫秒（开机以来，和 airport_up_time / mwx_now_ms 同一时钟）汇成一个
 * 字符串属性 SP6TL 写进 ioreg，随时可读，不受日志环影响。
 *
 * 字段：
 *   j=收到 join 请求  ch=目标信道  s=end_scan 选中  a=收到关联完成事件
 *   p=port 授权      l=LinkStatus 投递  f=ConnectComplete 投递  fs=其 status
 *   x=leave 发生     xs=leave 来源   bv=wclBssValid  bn=关联后收到的 beacon 数
 * 任何一个环节没打上就是 0 —— 直接指出卡在哪一步。
 */
struct MtkJoinTimeline {
    unsigned long long j, k, a, p, l, f, x;
    unsigned ch, fs, xs, bv, bn;
    /* 0.6.14：同一毫秒内分辨顺序用的标记 */
    unsigned px;    /* leave 发生瞬间正在投递的是哪条消息（0=不在投递中） */
    unsigned st;    /* leave 发生瞬间 ic_state */
    unsigned lu;    /* handleWCLLink(up=true) 调用次数 */
    unsigned cr;    /* completeWCLJoinIfReady 上一次被挡的原因码 */
    unsigned cs;    /* 记 cr 那一刻的 ic_state */
};
static MtkJoinTimeline mtk_tl;

/*
 * 0.6.18：诊断数据先进静态内存，只由 5 秒发布器写属性。
 *
 * 0.6.17 的教训：在 setLinkStatus（命令闸门上下文）和 474 槽里直接
 * setProperty(字符串) 会做 OSString 分配 + 注册表加锁，开机早期与
 * configd/IOKit 初始化互相等待 —— 整机静默卡死，屏幕上没有 panic，
 * 内核日志一行都没有。这里热路径只做 memcpy 和自增。
 */
struct MtkDiag {
    unsigned n474, upN, downN, abortN;
    unsigned w[4];                       /* 474 载荷前 16 字节 */
    unsigned s474, p474, l474;           /* 474 调用瞬间 state/port/lnk */
    unsigned long long t474, upT, downT, abortT;
    unsigned long long downLr;
    unsigned long long lr474;            /* 0.6.21：谁调的 474 槽 */
    unsigned abortPend, abortInd, abortPort, abortSt, abortBV, abortBN;
    unsigned muteN;                      /* 0.6.21：被抑制的早期 down 次数 */
    unsigned long long muteT;
};
static MtkDiag mtk_dg;

extern "C" void mtk_diag_note_474(const unsigned char *b, int st, int port,
                                 int lnk, unsigned long long t,
                                 unsigned long long lr)
{
    if (b)
        memcpy(mtk_dg.w, b, sizeof(mtk_dg.w));
    ++mtk_dg.n474;
    mtk_dg.s474 = (unsigned)st;
    mtk_dg.p474 = (unsigned)port;
    mtk_dg.l474 = (unsigned)lnk;
    mtk_dg.t474 = t;
    mtk_dg.lr474 = lr;
}

/*
 * 0.6.21：join 刚刚完成时，Apple 自己的 474 实现会把链路按下去
 *（实测 lr 落在 Apple 映像，delta -50MB）。抑制次数与时刻记在这里，
 * 供 properties 读取；热路径只做自增。
 */
extern "C" void mtk_diag_note_mute(unsigned long long t)
{
    ++mtk_dg.muteN;
    mtk_dg.muteT = t;
}

/*
 * 0.6.22：mtkholdlink 只在 startImpl 里解析一次，存这里。
 * 0.6.21 是在 setLinkStatus（start() 里就会走）内部调 PE_parse_boot_argn，
 * 结果整机在开机早期静默冻结 —— 和 0.6.17 在同一条路径上放字符串 setProperty
 * 是同一类问题：这条路径上不能新增需要拿锁/解析的调用。
 */
extern "C" int mtk_hold_link = 1;

/*
 * 0.6.23：链路"应当保持"的标志。
 *   join 收尾（finishWCLJoin）置 1，leaveWCLNetwork 置 0。
 * setLinkStatus 用它在**任意时刻**拦住强制 down，不再只看 2.5 秒窗口。
 * 0.6.22 只拦窗口内的 down，而 27 的 abort 是 6 分钟后才到的（SP79T=360296），
 * 窗口早过了，于是 abort -> leave -> INIT，链路变空壳：ic_state=1，
 * 数据帧在 mwx_start 里因为 state!=RUN 被静默丢弃（DHCP 五个 DISCOVER 全部落空）。
 */
extern "C" int mtk_link_alive = 0;

/*
 * 0.6.23：abort 之后保留链路（默认 1）。
 * 0.6.22 用的是这条路径里现调 PE_parse_boot_argn，而 0.6.21 已经证明
 * 在连接流程里做解析能把整机冻在开机阶段；改为 startImpl 解析一次存全局。
 */
extern "C" int mtk_keep_abort = 1;

/*
 * 0.6.30：同一个网的重复 join 不拆链（默认 1）。
 *
 * 0.6.29 实测：`SP79AbortN=14 / SP77N=14 / SP71Cbss=14` 三个计数完全相等，
 * `SP75LeaveSrc=5` —— 每次都是 27 又发一遍 join，startWCLJoin 看到
 * `ic_state==RUN` 就先 leaveWCLNetwork()，把 mtk_link_alive 清 0、state 打回
 * SCAN；紧接着那条"无 BSSID 的 474"因为 alive 已为 0 不再被拦，原样交给
 * Apple，currentBSS 被清空 -> airportd 认为没关联 -> 10 秒后再发 join。
 * 自己把自己踢下线，14 轮，SSID 永远没机会落地。
 *
 * 所以：请求的 SSID/BSSID 与当前链路完全一致时，直接把它当成"重复的 join"
 * 回一个 ConnectComplete，链路一个字节都不动。只有目标不同才真拆。
 */
extern "C" int mtk_dup_join = 1;

/*
 * 0.6.31：把"无 BSSID 的 474"补好再委托（默认 1）。
 * 0 = 退回 0.6.27 的整条吞掉行为（mtk474inject=0）。
 */
extern "C" int mtk_474_inject = 1;

/* join 成功收尾的时刻（0 = 还没成功过），供 setLinkStatus 判断抑制窗口 */
extern "C" unsigned long long mtk_tl_join_finish(void)
{
    return mtk_tl.f;
}

extern "C" void mtk_diag_note_link(int up, unsigned long long t, unsigned long long lr)
{
    if (up) {
        ++mtk_dg.upN;
        mtk_dg.upT = t;
    } else {
        ++mtk_dg.downN;
        mtk_dg.downT = t;
        mtk_dg.downLr = lr;
    }
}

extern "C" void mtk_diag_note_abort(int pend, int ind, int port, int st,
                                    int bv, unsigned bn, unsigned long long t)
{
    ++mtk_dg.abortN;
    mtk_dg.abortPend = (unsigned)pend;
    mtk_dg.abortInd = (unsigned)ind;
    mtk_dg.abortPort = (unsigned)port;
    mtk_dg.abortSt = (unsigned)st;
    mtk_dg.abortBV = (unsigned)bv;
    mtk_dg.abortBN = bn;
    mtk_dg.abortT = t;
}

extern "C" void mtk_diag_publish(void *svc)
{
    IOService *s = reinterpret_cast<IOService *>(svc);
    if (s == nullptr)
        return;
    s->setProperty("SP77N", (UInt64)mtk_dg.n474, 32);
    s->setProperty("SP77T", (UInt64)mtk_dg.t474, 64);
    s->setProperty("SP77W0", (UInt64)mtk_dg.w[0], 32);
    s->setProperty("SP77W1", (UInt64)mtk_dg.w[1], 32);
    s->setProperty("SP77W2", (UInt64)mtk_dg.w[2], 32);
    s->setProperty("SP77W3", (UInt64)mtk_dg.w[3], 32);
    s->setProperty("SP77S", (UInt64)mtk_dg.s474, 32);
    s->setProperty("SP77P", (UInt64)mtk_dg.p474, 32);
    s->setProperty("SP77L", (UInt64)mtk_dg.l474, 32);
    s->setProperty("SP78UpN", (UInt64)mtk_dg.upN, 32);
    s->setProperty("SP78UpT", (UInt64)mtk_dg.upT, 64);
    s->setProperty("SP78DownN", (UInt64)mtk_dg.downN, 32);
    s->setProperty("SP78DownT", (UInt64)mtk_dg.downT, 64);
    s->setProperty("SP78DownLr", (UInt64)mtk_dg.downLr, 64);
    s->setProperty("SP79AbortN", (UInt64)mtk_dg.abortN, 32);
    s->setProperty("SP79Ind", (UInt64)mtk_dg.abortInd, 32);
    s->setProperty("SP79Port", (UInt64)mtk_dg.abortPort, 32);
    s->setProperty("SP79St", (UInt64)mtk_dg.abortSt, 32);
    s->setProperty("SP79BV", (UInt64)mtk_dg.abortBV, 32);
    s->setProperty("SP79BN", (UInt64)mtk_dg.abortBN, 32);
    s->setProperty("SP79T", (UInt64)mtk_dg.abortT, 64);
    s->setProperty("SP77Lr", (UInt64)mtk_dg.lr474, 64);
    s->setProperty("SP81N", (UInt64)mtk_dg.muteN, 32);
    s->setProperty("SP81T", (UInt64)mtk_dg.muteT, 64);
    /* 本函数自身地址：配合 tools/kcd/lr.py 把返回地址解析到符号 */
    s->setProperty("SP80Anchor", (UInt64)(uintptr_t)(void *)&mtk_diag_publish, 64);
}
/*
 * 0.6.14：当前正在投递的消息标签。
 *   1=Assoc 块里的 FirstBeacon(212)  2=Assoc 块里的 LinkStatus(216)
 *   3=AssocComplete(211)             4=complete 里的 LinkStatus
 *   5=complete 里的 FirstBeacon
 * 27 的 abort（cmd 2）如果是同步回来的，leaveWCLNetwork 里读到的 px
 * 就直接指出是哪一条消息把它惹走的。
 */
static unsigned mtk_post_tag;

extern unsigned long long mtk_tl_sel_ms;
extern unsigned mtk_tl_sel_ok;

static void
mtk_tl_pub(AirportItlwmSkywalkInterface *o, unsigned bv, unsigned bn)
{
    if (!o)
        return;
    mtk_tl.bv = bv;
    mtk_tl.bn = bn;
    char b[512];
    int n = snprintf(b, sizeof(b),
             "j=%llu ch=%u s=%llu so=%u k=%llu a=%llu p=%llu l=%llu f=%llu fs=%u x=%llu xs=%u bv=%u bn=%u px=%u st=%u lu=%u cr=%u cs=%u",
             mtk_tl.j, mtk_tl.ch, mtk_tl_sel_ms, mtk_tl_sel_ok, mtk_tl.k,
             mtk_tl.a, mtk_tl.p, mtk_tl.l, mtk_tl.f, mtk_tl.fs,
             mtk_tl.x, mtk_tl.xs, mtk_tl.bv, mtk_tl.bn,
             mtk_tl.px, mtk_tl.st, mtk_tl.lu, mtk_tl.cr, mtk_tl.cs);
    /*
     * 0.6.19：把 474 槽 / 链路翻转 / abort 现场塞进这条**本来就存在**的字符串。
     *
     * 0.6.18 把它们交给 5 秒发布器落属性，实测读到的是过期快照
     * （SP79T=141382，但 xs=2 + x=147205 说明 abortWCLJoin 确实在 147205 跑过），
     * 关键那一毫秒反而看不到。这条字符串是在 WCL 消息上下文里直接写的，
     * SP6TL 从 0.6.12 起一直这么写、没有出过事，加字段不增加新的调用类型。
     */
    /*
     * 0.6.20：开机 45 秒内**一个字都不加**，让早期启动行为与 0.6.18 完全一致
     *（0.6.18 今天开了三次机都正常，0.6.19 只在启动早期多写了这几十个字节，
     * 却卡在跑码、无 panic、内核日志零行）。点连接一定发生在 100 秒之后，
     * 所以这个门不会影响任何需要的数据。
     */
    if (n > 0 && (size_t)n < sizeof(b) && airport_up_time() >= 45000ULL)
        snprintf(b + n, sizeof(b) - (size_t)n,
                 " n4=%u t4=%llu m0=%08x%08x m1=%08x%08x dn=%u dt=%llu dl=%llx ab=%u"
                 " l4=%llx mn=%u",
                 mtk_dg.n474, mtk_dg.t474, mtk_dg.w[0], mtk_dg.w[1],
                 mtk_dg.w[2], mtk_dg.w[3], mtk_dg.downN, mtk_dg.downT,
                 mtk_dg.downLr, mtk_dg.abortN, mtk_dg.lr474, mtk_dg.muteN);
    /* 统一拼成一条，写进静态缓冲（不 setProperty，避免闸门内注册表锁） */
    {
        size_t off = 0;
        off += (size_t)snprintf(mtk_tl_dbg_buf + off, sizeof(mtk_tl_dbg_buf) - off, "%s", b);
        if (airport_up_time() >= 45000ULL && off < sizeof(mtk_tl_dbg_buf)) {
            off += (size_t)snprintf(mtk_tl_dbg_buf + off, sizeof(mtk_tl_dbg_buf) - off,
                " | ssl=%llu sss=%llu ss8=%llx sil=%llu sk474=%llu"
                " bsl=%llu bsf=%llu bsz=%llu bfl=%llu dj=%llu dsl=%llu"
                " ijn=%llu cb8=%llx bok=%llu bms=%llu gs=%llu gok=%llu",
                (unsigned long long)mtk_seed_ssid_len, (unsigned long long)mtk_seed_ssid_src,
                (unsigned long long)mtk_seed_ssid8, (unsigned long long)mtk_seed_ie_len,
                (unsigned long long)mtk_474_skip,
                (unsigned long long)mtk_bcn_ssid_len, (unsigned long long)mtk_bcn_ssid_fix,
                (unsigned long long)mtk_bcn_ssid_zero, (unsigned long long)mtk_bcn_flags,
                (unsigned long long)mtk_dup_join_n, (unsigned long long)mtk_474_del_ssidlen,
                (unsigned long long)mtk_474_inject_n, (unsigned long long)mtk_cbssid8,
                (unsigned long long)mtk_bssid_ok, (unsigned long long)mtk_bssid_miss,
                (unsigned long long)mtk_ssid_get, (unsigned long long)mtk_ssid_get_ok);
        }
        if (airport_up_time() >= 45000ULL && off < sizeof(mtk_tl_dbg_buf)) {
            (void)snprintf(mtk_tl_dbg_buf + off, sizeof(mtk_tl_dbg_buf) - off,
                " | bss v=%u iel=%u sl=%u fl=%08x s8=%016llx ie=%016llx%016llx bn=%u",
                mtk_bss_dump_valid, mtk_bss_dump_ielen, mtk_bss_dump_ssidlen,
                mtk_bss_dump_flags, (unsigned long long)mtk_bss_dump_ssid8,
                (unsigned long long)mtk_bss_dump_ie0, (unsigned long long)mtk_bss_dump_ie1, bn);
        }
        mtk_tl_dbg_pending = 1;
    }
}
#endif

IOReturn AirportItlwmSkywalkInterface::startWCLJoin(AirportWCL::JoinRequest &join)
{
    auto auth = AirportWCL::classifyLegacyAuth(join);
    bool personal = auth == AirportWCL::LegacyAuth::Personal;
    bool enterprise = auth == AirportWCL::LegacyAuth::Enterprise;
    bool supported = auth != AirportWCL::LegacyAuth::Invalid;
    ieee80211com *ic = fHalService->get80211Controller();
    // Only defer requests actually submitted by native WCL. Never save/replay
    // a previous network or initiate association without a new native request.
    // Wake initialization and pending scans can race the same way as a MAC
    // restart; consume one request once both lifecycle and scan are ready.
    if (supported && !joinPending && (ic->ic_if.if_flags & IFF_UP) &&
        (!wclDriverReady || ic->ic_wcl_mac_reconfig || scanPending)) {
        deferredJoin = join;
        memcpy(joinBSSID, join.bssid, sizeof(joinBSSID));
        explicit_bzero(&join, sizeof(join));
        joinDeferred = joinPending = true;
        joinTimer->setTimeoutMS(30000);
        XYLog("[SP5] WCL native join deferred ready=%d mac=%d scan=%d sleep_cycle=%d\n",
              wclDriverReady, ic->ic_wcl_mac_reconfig, scanPending, wclSleepPending);
        return kIOReturnSuccess;
    }
    /*
     * 0.5.74：以前 `joinPending` 为真就直接回 busy。一旦 LEAVE 没能到达
     * 我们（27 把它落在相邻槽，回的 0xe00002c7），joinPending 就永远清不掉，
     * 之后每个 join 都被拒 → state 死死卡在 SCAN，airportd 每 10 秒报一次
     * "Auto-join association timeout"。所以新 join 一律先收尾旧的：
     * 新的关联请求本来就应当取代旧请求。
     */
    if (joinPending && !wclStopping) {
        mtk_nv_bc(9061);   /* stale join 收尾 */
        mtk_leave_src = 4;
        leaveWCLNetwork();
    }
    if (!supported || !(ic->ic_if.if_flags & IFF_RUNNING) || joinPending || scanPending) {
        explicit_bzero(&join, sizeof(join));
        XYLog("[SP5] WCL native join rejected supported=%d running=%d join=%d scan=%d ready=%d\n",
              supported, !!(ic->ic_if.if_flags & IFF_RUNNING), joinPending, scanPending, wclDriverReady);
        return !supported ? kIOReturnUnsupported : kIOReturnBusy;
    }
    if (ic->ic_state == IEEE80211_S_RUN || ic->ic_state == IEEE80211_S_AUTH || ic->ic_state == IEEE80211_S_ASSOC) {
        /*
         * 0.6.30：先判断这是不是"同一个网的重复 join"。
         * 判据全部是纯比较，不分配、不取 gate、不写属性。
         */
        bool dupJoin = false;
        if (mtk_dup_join > 0 && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss != nullptr &&
            join.ssidLength > 0 && join.ssidLength <= IEEE80211_NWID_LEN) {
            const uint8_t *cur = nullptr;
            unsigned curLen = 0;
            if (ic->ic_bss->ni_esslen > 0 && ic->ic_bss->ni_esslen <= IEEE80211_NWID_LEN) {
                cur = ic->ic_bss->ni_essid;
                curLen = ic->ic_bss->ni_esslen;
            } else if (ic->ic_des_esslen > 0 && ic->ic_des_esslen <= IEEE80211_NWID_LEN) {
                cur = ic->ic_des_essid;
                curLen = ic->ic_des_esslen;
            }
            if (cur != nullptr && curLen == join.ssidLength &&
                memcmp(cur, join.ssid, curLen) == 0 &&
                memcmp(join.bssid, joinBSSID, sizeof(joinBSSID)) == 0)
                dupJoin = true;
        }
        if (dupJoin) {
            unsigned before = mtk_link_alive;
            ++mtk_dup_join_n;
            mtk_link_alive = 1;
            memcpy(joinBSSID, join.bssid, sizeof(joinBSSID));
            explicit_bzero(&join, sizeof(join));
            joinPending = true;
            XYLog("[SP93] duplicate join -> keep link alive=%u n=%u state=%d\n",
                  before, mtk_dup_join_n, ic->ic_state);
            finishWCLJoin(0, 0, kIOReturnSuccess);
            return kIOReturnSuccess;
        }
        mtk_leave_src = 5;
        leaveWCLNetwork();
    }
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    clearWCLPMKSA();
    ic->ic_flags &= ~(IEEE80211_F_AUTO_JOIN | IEEE80211_F_PSK);
    ic->ic_wcl_enterprise = enterprise;
    mtk_wcl_up_reported = false;   /* 0.5.61：新一轮 join，核侧 link 尚未上报 */

    if (personal || enterprise) {
        ieee80211_wpaparams wpa = {};
        wpa.i_enabled = 1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA_PSK))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA1;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA2 | APPLE80211_AUTHTYPE_WPA2_PSK |
                              APPLE80211_AUTHTYPE_SHA256_PSK | APPLE80211_AUTHTYPE_SHA256_8021X))
            wpa.i_protos |= IEEE80211_WPA_PROTO_WPA2;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA_PSK | APPLE80211_AUTHTYPE_WPA2_PSK))
            wpa.i_akms |= IEEE80211_WPA_AKM_PSK;
        if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2))
            wpa.i_akms |= IEEE80211_WPA_AKM_8021X;
        if (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_PSK)
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_PSK;
        if (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_8021X)
            wpa.i_akms |= IEEE80211_WPA_AKM_SHA256_8021X;
        wpa.i_ciphers = IEEE80211_WPA_CIPHER_CCMP | IEEE80211_WPA_CIPHER_TKIP;
        if (join.rsnLength >= 8 && join.rsn[0] == IEEE80211_ELEMID_RSN &&
            join.rsn[4] == 0 && join.rsn[5] == 0x0f && join.rsn[6] == 0xac) {
            if (join.rsn[7] == 2) wpa.i_groupcipher = IEEE80211_WPA_CIPHER_TKIP;
            if (join.rsn[7] == 4) wpa.i_groupcipher = IEEE80211_WPA_CIPHER_CCMP;
        }
        int error = ieee80211_ioctl_setwpaparms(ic, &wpa);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
        if (personal) {
            memcpy(ic->ic_psk, join.key, sizeof(ic->ic_psk));
            ic->ic_flags |= IEEE80211_F_PSK;
        } else if (join.keyLength == IEEE80211_PMK_LEN) {
            bool cached = true;
            if (join.upperAuth & (APPLE80211_AUTHTYPE_WPA | APPLE80211_AUTHTYPE_WPA2))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_8021X, join.bssid, join.key, 0) != nullptr;
            if (cached && (join.upperAuth & APPLE80211_AUTHTYPE_SHA256_8021X))
                cached = ieee80211_pmksa_add(ic, IEEE80211_AKM_SHA256_8021X, join.bssid, join.key, 0) != nullptr;
            if (!cached) {
                clearWCLPMKSA();
                explicit_bzero(&join, sizeof(join));
                return kIOReturnNoMemory;
            }
        }
    } else if (auth == AirportWCL::LegacyAuth::Wep) {
        ieee80211_nwkey keys = {};
        keys.i_wepon = IEEE80211_NWKEY_WEP;
        keys.i_defkid = join.keyIndex + 1;
        keys.i_key[join.keyIndex].i_keylen = join.keyLength;
        keys.i_key[join.keyIndex].i_keydat = join.key;
        int error = ieee80211_ioctl_setnwkeys(ic, &keys);
        if (error && error != ENETRESET) {
            explicit_bzero(&join, sizeof(join));
            return kIOReturnBadArgument;
        }
    }
    ic->ic_des_esslen = join.ssidLength;
    memcpy(ic->ic_des_essid, join.ssid, sizeof(ic->ic_des_essid));
    memcpy(ic->ic_des_bssid, join.bssid, 6);
    memcpy(joinBSSID, join.bssid, 6);
    ic->ic_flags |= IEEE80211_F_DESBSSID;
    // Use the channel provided by THIS native request, never a previous SSID.
    unsigned target = MtkScanPlan::joinChannel(join.channelSpec);
    if (target && (!ic->ic_channels[target].ic_flags || isclr(ic->ic_chan_active, target) ||
        (!!IEEE80211_IS_CHAN_5GHZ(&ic->ic_channels[target]) != (target > 14))))
        target = 0;
    ic->ic_wcl_join_channel = target;
    mtk_nv_bc(9062);   /* join 目标信道已定 */
    XYLog("[SP6] native join channel spec=0x%x target=%u state=%d\n",
          join.channelSpec, target, ic->ic_state);
    ic->ic_wcl_join_requested = true;
    ic->ic_wcl_scan_requested = false;
    current_authtype_lower = join.lowerAuth;
    current_authtype_upper = join.upperAuth;
    explicit_bzero(&join, sizeof(join));
    wclBssValid = false;
    joinPending = true;
#ifdef AIRPORT_WCL
    /* 0.6.12：新一轮 join 开始，把上一次的时间线整体重置。 */
    mtk_tl.j = airport_up_time();
    mtk_tl.ch = target;
    mtk_tl.k = mtk_tl.a = mtk_tl.p = mtk_tl.l = mtk_tl.f = mtk_tl.x = 0;
    mtk_tl.fs = mtk_tl.xs = 0;
    mtk_tl_sel_ms = 0;
    mtk_tl_sel_ok = 0;
    mtk_tl_pub(this, 0, 0);
#endif
    mtk_nv_bc(9063);   /* join 参数已就绪，即将 newstate(SCAN) */
    assocNotified = firstBeaconNotified = portAuthorized = false;
    wclAssociatedBeacons = 0;
    bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
    disassocIsVoluntary = false;
    joinTimer->setTimeoutMS(30000);
    XYLog("WCL join start: state=%d flags=0x%08x esslen=%d personal=%d enterprise=%d bssid=%s\n",
          ic->ic_state, ic->ic_flags, ic->ic_des_esslen, personal, enterprise,
          ether_sprintf(joinBSSID));
    mtk_nv_bc(9064);   /* 即将 ic_newstate(SCAN) */
    if (ic->ic_newstate(ic, IEEE80211_S_SCAN, -1)) {
        joinPending = false;
        joinTimer->cancelTimeout();
        ic->ic_wcl_join_requested = false;
        ic->ic_wcl_join_channel = 0;
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
        return kIOReturnError;
    }
    mtk_nv_bc(9065);   /* ic_newstate(SCAN) 返回成功 */
    /*
     * 0.6.11：join 一律踢一轮"定向扫描"，不再只在空闲时才踢。
     *
     * 0.6.10 只在 !ic_wcl_scan_running 时踢，而 27 在 join 前刚发过扫描，
     * 那一刻手上基本必有一轮 41 通道的全扫在跑，于是这一脚永远踢不出去，
     * join 只能等全扫收尾。实测一轮 5.5 秒（SP16ScanExecMs=5493）、四十一
     * 个通道，而且期间 27 还会插新的扫描请求把这一轮重置，conn#2 光扫描
     * 段就花了 113 秒，远超它 10.8 秒的预算。
     *
     * join 带目标信道时 MtkScanPlan::selected 只放行 joinChannel 这一格，
     * 固件那边 req_chans=1，一有回报就收尾，几百毫秒就能 end_scan 选网。
     */
    {
        int was_running = ic->ic_wcl_scan_running ? 1 : 0;

        mtk_nv_bc(9066);   /* 即将 ieee80211_reset_scan */
        ieee80211_reset_scan(&ic->ic_if);
        mtk_nv_bc(9067);   /* reset_scan 返回 */
        mtk_nv_bc(9068);   /* 即将 ieee80211_next_scan */
        ieee80211_next_scan(&ic->ic_if);
        mtk_nv_bc(9069);   /* next_scan 返回 */
        if (was_running)
            ++mtk_wcl_scan_idle_kick;
        XYLog("[SP6] join kick t=%llu ch=%u running=%d state=%d\n",
              (unsigned long long)airport_up_time(),
              ic->ic_wcl_join_channel, was_running, ic->ic_state);
#ifdef AIRPORT_WCL
        mtk_tl.k = airport_up_time();
        mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
    }
    mtk_nv_bc(9070);   /* startWCLJoin 结束 */
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::resumeWCLJoin()
{
    XYLog("WCL resume deferred join: deferred=%d stopping=%d\n", joinDeferred, wclStopping);
    auto ic = fHalService->get80211Controller();
    if (!joinDeferred || wclStopping || instance->systemSleeping || !wclDriverReady ||
        scanPending || ic->ic_wcl_mac_reconfig || !(ic->ic_if.if_flags & IFF_RUNNING))
        return;
    XYLog("[SP5] WCL dispatch accepted native join after readiness\n");
    AirportWCL::JoinRequest join = deferredJoin;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinDeferred = joinPending = false;
    joinTimer->cancelTimeout();
    IOReturn status = startWCLJoin(join);
    explicit_bzero(&join, sizeof(join));
    if (status != kIOReturnSuccess) {
        joinPending = true;
        finishWCLJoin(1, 0, status);
    }
}

void AirportItlwmSkywalkInterface::finishWCLJoin(uint16_t status, uint16_t reason, IOReturn driverStatus)
{
    if (!joinPending)
        return;
    XYLog("[SP5] WCL join finish status=%u reason=%u driver=0x%x assoc=%d beacon=%d port=%d\n",
          status, reason, (unsigned)driverStatus, assocNotified, firstBeaconNotified, portAuthorized);
    mtk_pp_u64("SP5JoinStatus", (UInt64)status, 32);
    mtk_pp_u64("SP5JoinReason", (UInt64)reason, 32);
    mtk_pp_u64("SP5JoinDriverStatus", (UInt64)(UInt32)driverStatus, 32);
#ifdef AIRPORT_WCL
    mtk_tl.f = airport_up_time();
    mtk_tl.fs = status;
    if (status == 0)
        mtk_link_alive = 1;   /* 0.6.23：join 成功，链路应当保持到有人主动 leave */
    mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
    AirportWCL::ConnectionEvent event = {};
    event.status = status;
    event.reason = reason;
    memcpy(event.peers[0].bssid, joinBSSID, 6);
    event.peers[0].driverStatus = driverStatus;
    joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    instance->postMessage(this, AirportWCL::ConnectComplete, &event, sizeof(event), true);
    /* Whether the join succeeded or failed, stop constraining later scans:
     * MtkScanPlan locks every scan to ic_wcl_join_channel while
     * ic_wcl_join_requested stays set, and nothing else cleared it after a
     * successful join. */
    ieee80211com *ic = fHalService->get80211Controller();
    ic->ic_wcl_join_requested = false;
    ic->ic_wcl_join_channel = 0;
    if (status) {
        portAuthorized = false;
        mtk_wcl_up_reported = false;   /* 0.5.61：失败要允许下一次重新上报 */
        updateWCLLinkQuality(true);
        clearWCLPMKSA();
        ic->ic_wcl_enterprise = false;
        explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    }
}

void AirportItlwmSkywalkInterface::wclJoinTimeout(OSObject *owner, IOTimerEventSource *)
{
    auto self = OSDynamicCast(AirportItlwmSkywalkInterface, owner);
    if (self && !self->wclStopping) {
        auto ic = self->fHalService->get80211Controller();
        /*
         * 0.6.13：0.6.12 在这里加的两段全部撤掉。
         *
         * 撤掉的原因不是逻辑不对，而是**位置**不对：
         *   joinTimer 绑在 WCL 自己的 workloop（initWCL 的 addEventSource），
         *   而 STA_ASSOC_DONE 事件也在这条 workloop 线程上跑。在事件回调里
         *   给它 setTimeoutMS()，等于在自己的 workloop 线程上等自己处理完，
         *   直接自锁 —— 0.6.12 装上去卡跑码、无 panic 就是这么来的。
         *   （同 0.5.61：在命令闸门里同步调 setLinkState 自锁。）
         *
         * 所以这里恢复纯"超时即失败"的语义，一点副作用都不加。
         * "缺 beacon 就不收尾"这个真问题，改在 completeWCLJoinIfReady 里解决
         * —— 那里本来就在同一线程顺序执行，不需要定时器介入。
         */
        XYLog("[SP5] WCL join timeout state=%d mgt_timer=%d deferred=%d pending=%d assoc=%d beacon=%d port=%d\n",
              ic->ic_state, ic->ic_mgt_timer, self->joinDeferred, self->joinPending,
              self->assocNotified, self->firstBeaconNotified, self->portAuthorized);
        self->finishWCLJoin(1, 1004, kIOReturnTimeout);
        mtk_leave_src = 6;
        self->leaveWCLNetwork();
    }
}

IOReturn AirportItlwmSkywalkInterface::leaveWCLNetwork()
{
    ieee80211com *ic = fHalService->get80211Controller();
    XYLog("[SP6] native leave t=%llu src=%u state=%d pending=%d deferred=%d assoc=%d beacon=%d port=%d\n",
          (unsigned long long)airport_up_time(),
          mtk_leave_src, ic->ic_state, joinPending, joinDeferred, assocNotified,
          firstBeaconNotified, portAuthorized);
    mtk_pp_u64("SP75LeaveSrc", (UInt64)mtk_leave_src, 32);
#ifdef AIRPORT_WCL
    mtk_tl.x = airport_up_time();
    mtk_tl.xs = mtk_leave_src;
    /* 0.6.14：这一毫秒是谁把 abort 惹回来的 */
    mtk_tl.px = mtk_post_tag;
    mtk_tl.st = (unsigned)ic->ic_state;
    mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
    XYLog("[SP6] leave px=%u state=%d pending=%d assoc=%d beacon=%d port=%d\n",
          mtk_tl.px, ic->ic_state, joinPending, assocNotified,
          firstBeaconNotified, portAuthorized);
#endif
    mtk_leave_src = 0;
    mtk_pp_u64("SP6LeaveAssoc", (UInt64)(assocNotified ? 1 : 0), 32);
    mtk_pp_u64("SP6LeaveBeacon", (UInt64)(firstBeaconNotified ? 1 : 0), 32);
    mtk_pp_u64("SP6LeavePort", (UInt64)(portAuthorized ? 1 : 0), 32);
    portAuthorized = false;
    mtk_link_alive = 0;   /* 0.6.23：主动离开，之后 setLinkStatus 不再拦 down */
    mtk_wcl_up_reported = false;   /* 0.5.61 */
    updateWCLLinkQuality(true);
    joinPending = false;
    joinDeferred = false;
    explicit_bzero(&deferredJoin, sizeof(deferredJoin));
    joinTimer->cancelTimeout();
    ic->ic_wcl_join_requested = false;
    ic->ic_wcl_join_channel = 0;
    wclAssociatedBeacons = 0;
    wclBssValid = false;
    disassocIsVoluntary = true;
    ic->ic_deauth_reason = IEEE80211_REASON_AUTH_LEAVE;
    if (ic->ic_state > IEEE80211_S_SCAN)
        ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
    ieee80211_disable_rsn(ic);
    ieee80211_disable_wep(ic);
    explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
    clearWCLPMKSA();
    ic->ic_wcl_enterprise = false;
    ic->ic_flags &= ~(IEEE80211_F_PSK | IEEE80211_F_DESBSSID);
    ic->ic_des_esslen = 0;
    bzero(ic->ic_des_essid, sizeof(ic->ic_des_essid));
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::abortWCLJoin()
{
    /*
     * 0.6.16：abort 到来时 join 是否已经收尾，直接决定该不该拆链路。
     * pending=0 说明 ConnectComplete 已经投出去了 —— 这次 abort 很可能是
     * 27 在收掉"已完成的 join 任务"，此时拆链路就是自毁。
     */
    XYLog("[SP79] abortWCLJoin pending=%d indicated=%d port=%d state=%d bv=%d bn=%u\n",
          joinPending, wclLinkIndicated, portAuthorized,
          fHalService->get80211Controller()->ic_state,
          wclBssValid, wclAssociatedBeacons);
    mtk_pp_u64("SP79AbortPending", (UInt64)(joinPending ? 1 : 0), 32);
    mtk_diag_note_abort(joinPending, wclLinkIndicated, portAuthorized,
                        fHalService->get80211Controller()->ic_state,
                        wclBssValid, wclAssociatedBeacons, airport_up_time());
    /*
     * 0.6.16：候选修法，默认关（boot-arg mtkkeeponabort=1 打开）。
     *
     * 假设：join 已经收完（pending=0、ConnectComplete 已投），27 这时发来的
     * abort 只是在收掉"已完成的 join 任务"，不是要断网。此时若照旧拆链路，
     * 就是自己把刚刚建好的链路掐掉 —— 与观测到的 port=1 → 立刻 down 完全吻合。
     * 打开后只在"已完成且链路仍在"时跳过拆链路，其余情况行为不变。
     */
    /*
     * 0.6.23：join 已经收完（pending=0、ConnectComplete 已投、port 已授权）
     * 之后的 abort 一律视为"27 在回收已完成的 join 任务"，不拆链路。
     * 0.6.22 这条只在 boot-arg mtkkeeponabort=1 时生效，且解析就放在这条
     * 路径里；现在默认打开、解析挪到 startImpl。
     */
    if (mtk_keep_abort > 0 && !joinPending && wclLinkIndicated && portAuthorized) {
        XYLog("[SP79] abort after completed join -> keep link (keep=%d)\n", mtk_keep_abort);
        mtk_link_alive = 1;
        instance->postMessage(this, AirportWCL::JoinAbortComplete, nullptr, 0, true);
        return kIOReturnSuccess;
    }
    leaveWCLNetwork();
    instance->postMessage(this, AirportWCL::JoinAbortComplete, nullptr, 0, true);
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::handleWCLLink(bool up)
{
    if (wclStopping)
        return;
    portAuthorized = up;
#ifdef AIRPORT_WCL
    if (up) {
        ++mtk_tl.lu;
        mtk_pp_u64("SP6LnkUp", (UInt64)mtk_tl.lu, 32);
    }
#endif
    if (!up && wclLinkIndicated) {
        AirportWCL::LinkStatusEvent event = {};
        memcpy(event.bssid, joinBSSID, sizeof(event.bssid));
        event.reason = 255;
        wclLinkIndicated = false;
        wclBssValid = false;
        instance->postMessage(this, AirportWCL::LinkStatus, &event, sizeof(event), true);
    }
    if (up) {
        seedWCLBssInfo();
        completeWCLJoinIfReady();
    }
    /*
     * 关键修复：handleWCLLink 在 _fWorkloop 闸门内执行，
     * 严禁同步调用 mwx_publish_link_props() 做 7 次 setProperty()（抢 IORegistry 锁）。
     */
    updateWCLLinkQuality(true);
}

// SP7: MCU waits can deliver a real beacon while RUN setup is still executing.
// Cache that frame, but notify native WCL only after RUN setup is complete.
bool AirportItlwmSkywalkInterface::seedWCLBssInfo()
{
    if (wclBssValid)
        return true;
    ieee80211com *ic = fHalService->get80211Controller();
    if (!ic || !ic->ic_bss)
        return false;
    bool bssidZero = true;
    for (int i = 0; i < 6; i++)
        if (joinBSSID[i]) { bssidZero = false; break; }
    if (bssidZero)
        return false;
    unsigned channel = 0;
    bool is5g = false;
    if (ic->ic_bss->ni_chan && ic->ic_bss->ni_chan != IEEE80211_CHAN_ANYC) {
        channel = ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);
        is5g = IEEE80211_IS_CHAN_5GHZ(ic->ic_bss->ni_chan);
    }
    AirportWCL::BeaconMetadata metadata = {};
    metadata.channelSpec = uint16_t(channel | (is5g ? 0xd000 : 0x1000));
    metadata.channel = uint8_t(channel);
    /*
     * 0.6.24：SSID 取值的真实来源。
     *
     * 节点是照 WCL 的 join 请求建的，ni_essid/ni_esslen 从来没被填过
     *（全工程只有一处比较、没有赋值），所以这里原本写进去的 ssidLength
     * 恒为 0 —— 27 读到的 BeaconMetadata 有信道有 RSSI、就是没有 SSID，
     * 界面于是显示"未连接"，尽管 DHCP 已经拿到地址、外网也通。
     *
     * 真正的 SSID 在 ic_des_essid/ic_des_esslen（beginWCLJoin 第 3683 行
     * 已经从 WCL 请求里抄好了）。这里按 ni_bss → ic_des 的顺序取，并且
     * 顺手把节点补上，让 getSSID 等读 ni_essid 的路径也能拿到。
     */
    unsigned esslen = 0;
    const uint8_t *ess = nullptr;
    if (ic->ic_bss->ni_esslen > 0 && ic->ic_bss->ni_esslen <= IEEE80211_NWID_LEN) {
        esslen = ic->ic_bss->ni_esslen;
        ess = ic->ic_bss->ni_essid;
    } else if (ic->ic_des_esslen > 0 && ic->ic_des_esslen <= IEEE80211_NWID_LEN) {
        esslen = ic->ic_des_esslen;
        ess = ic->ic_des_essid;
        mtk_seed_ssid_src = 1;
        ic->ic_bss->ni_esslen = esslen;
        memcpy(ic->ic_bss->ni_essid, ess, esslen);
    } else {
        mtk_seed_ssid_src = 2;
    }
    if (esslen > sizeof(metadata.ssid))
        esslen = sizeof(metadata.ssid);
    metadata.ssidLength = uint8_t(esslen);
    if (ess && esslen)
        memcpy(metadata.ssid, ess, esslen);
    mtk_seed_ssid_len = esslen;
    mtk_seed_ssid8 = 0;
    for (unsigned i = 0; i < esslen && i < 8; i++)
        mtk_seed_ssid8 |= (unsigned long long)ess[i] << (56 - i * 8);
    memcpy(metadata.bssid, joinBSSID, 6);
    metadata.rssi = MWX_MIN_DBM + ic->ic_bss->ni_rssi;
    metadata.interval = ic->ic_bss->ni_intval;
    metadata.capability = ic->ic_bss->ni_capinfo;
    metadata.flags = AirportWCL::SSIDPresent | AirportWCL::RSSIValid |
        (esslen != 0 ? AirportWCL::SSIDValid : 0U);
    /*
     * 0.6.26：补 IE 区。
     *
     * 0.6.25 实测（SP89Bss）：`v=1 iel=0 sl=7 fl=00004002 s8=445a555f6e657400
     * ie=0000…` —— 头里 SSID 明明是 Campus_net、长度 7，但 ieLength=0、IE 区
     * 全 0。27 判定"当前是哪个网"不是读 ssid/ssidLength 这两个字段，而是像
     * 解析信标一样走 IE 区（占位 +0x44 起，长度 0x800）。我们交的是一封没有
     * 正文的信标，所以它解析出空 SSID，界面显示"未连接"。
     *
     * 这里补最小但合法的三元素：SSID(0) / Supported Rates(1) / DS(3)。
     * 顺序和内容都按 802.11 规范来，长度全部自洽，避免解析中途报错。
     */
    uint8_t ies[64];
    size_t ien = 0;
    if (esslen > 0 && esslen <= IEEE80211_NWID_LEN) {
        ies[ien++] = 0;                 /* SSID */
        ies[ien++] = uint8_t(esslen);
        memcpy(ies + ien, ess, esslen);
        ien += esslen;
    }
    {
        static const uint8_t rates[8] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
        ies[ien++] = 1;                 /* Supported Rates */
        ies[ien++] = sizeof(rates);
        memcpy(ies + ien, rates, sizeof(rates));
        ien += sizeof(rates);
    }
    if (channel > 0 && channel <= 0xff) {
        ies[ien++] = 3;                 /* DS Parameter */
        ies[ien++] = 1;
        ies[ien++] = uint8_t(channel);
    }
    metadata.ieLength = uint32_t(ien);
    bzero(wclBssInfo, sizeof(wclBssInfo));
    memcpy(wclBssInfo, &metadata, sizeof(metadata));
    if (ien && sizeof(metadata) + ien <= sizeof(wclBssInfo))
        memcpy(reinterpret_cast<uint8_t *>(wclBssInfo) + sizeof(metadata), ies, ien);
    /*
     * 0.6.32：BSSID 也必须落到节点上。
     *
     * `getBSSID()`（AirportItlwmSkywalkInterface.cpp:1860）读的是
     * `ic->ic_bss->ni_bssid`，而本 fork 的 WCL 关联路径从来没有把
     * join.bssid 写进节点 —— 只在 3891 行写了 `ic->ic_des_bssid`。
     * 于是核取到的 BSSID 恒为 00:00:00:00:00:00，airportd 一路
     * "Bssid address is null" -> 未关联，SSID 也就永远不显示。
     * 这里先把原值记下来（判断是不是真的全 0），再按 joinBSSID 覆盖。
     */
    mtk_cbssid8 = 0;
    for (int i = 0; i < 8; i++)
        mtk_cbssid8 |= (unsigned long long)ic->ic_bss->ni_bssid[i] << (56 - i * 8);
    if (mtk_ni_bssid_fix > 0) {
        memcpy(ic->ic_bss->ni_bssid, joinBSSID, 6);
        memcpy(ic->ic_bss->ni_macaddr, joinBSSID, 6);
    }
    mtk_seed_ie_len = ien;
    wclBssValid = true;
    if (!wclAssociatedBeacons)
        wclAssociatedBeacons = 1;
    XYLog("[SP58] bss seed bssid=%s ch=%u ssid_len=%u src=%u ssid8=%016llx state=%d\n",
          ether_sprintf(joinBSSID), channel, metadata.ssidLength,
          mtk_seed_ssid_src, mtk_seed_ssid8, ic->ic_state);
    return true;
}

/*
 * 0.5.60：回应 27 WCL 的内部「取当前 BSS」（0x1b1，0x844 字节）。
 * 缓冲必须是完整的 BeaconMetadata + 0x800 的 IE 区，bssid 落在 +0x29。
 */
IOReturn AirportItlwmSkywalkInterface::copyRaisedBss(void *buf)
{
    mtk_bssinfo_hits[1]++;   /* tag 1 = 0x1b1 内部取 BSS */
    if (!buf)
        return kIOReturnBadArgument;
    size_t len = sizeof(wclBssInfo);
    if (!wclBssValid)
        seedWCLBssInfo();
    if (wclBssValid) {
        memcpy(buf, wclBssInfo, len);
    } else {
        uint8_t *p = static_cast<uint8_t *>(buf);
        uint8_t *slot = p + offsetof(AirportWCL::BeaconMetadata, bssid);
        bzero(buf, len);
        memcpy(slot, joinBSSID, 6);
    }
    mtk_bssinfo_fix_bssid(buf, len, joinBSSID);
    mtk_bssinfo_note(1, kIOReturnSuccess, buf, len);
    return kIOReturnSuccess;
}

void AirportItlwmSkywalkInterface::completeWCLJoinIfReady()
{
    auto ic = fHalService->get80211Controller();
    /*
     * 0.6.13：开放网不再把"收到真实 beacon"当成收尾的必要条件。
     *
     * 实测（0.6.11/0.6.12 两轮一致）：auth=0 → assoc resp=0 aid=19 →
     * port=1 → LinkStatus(216) up=1 全部走通，但固件报
     * beacon_2g=0 beacon_5g=0，关联后 wclAssociatedBeacons 一直是 0。
     * 于是这里的第一道门 !wclAssociatedBeacons 永远把后续全挡住，
     * finishWCLJoin 一次都不跑、ConnectComplete 一次都不投，
     * Apple 用满 10.8s 就 abort（leave src=2）。
     *
     * 开放网本来就不需要 EAPOL，beacon 只是附加证据，拿它当门槛是错的。
     * 加密网仍保留 beacon 门槛（要它带起 802.1X/EAPOL）。
     *
     * 注意：**不要**用 joinTimer 去做"到点了就补一次完成"——joinTimer 绑在
     * WCL 自己的 workloop 上，事件回调也在这条线程，重设它会自锁（0.6.12
     * 卡跑码的根因）。这里必须保持纯顺序判断，不碰任何定时器。
     */
    const bool protectedNetwork =
        (ic->ic_flags & (IEEE80211_F_RSNON | IEEE80211_F_WEPON)) != 0;
    const bool beaconReady = wclAssociatedBeacons != 0;
    /*
     * 0.6.14：这里原来一挡就静默返回，ioreg 只能看到 f=0 却不知道被哪一条
     * 挡住。改成先算出原因码再决定，并把码和当时的 ic_state 挂到 SP6TL。
     *   10=stopping 11=没在 join 12=assoc 未通知 13=状态不是 RUN
     *   14=BSS 无效 15=加密网缺 beacon 16=开放网未授权  0=放行
     */
    unsigned code = 0;
    if (wclStopping)                                                  code = 10;
    else if (!joinPending)                                            code = 11;
    else if (!assocNotified)                                          code = 12;
    else if (ic->ic_state != IEEE80211_S_RUN)                         code = 13;
    else if (!wclBssValid)                                            code = 14;
    else if (protectedNetwork && !beaconReady)                         code = 15;
    else if (!protectedNetwork && !portAuthorized)                     code = 16;
#ifdef AIRPORT_WCL
    mtk_tl.cr = code;
    mtk_tl.cs = (unsigned)ic->ic_state;
    mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
    if (code)
        return;
    if (!firstBeaconNotified) {
        /*
         * 0.6.15：顺序改成 212 → 216。
         *
         * 0.6.14 之前这里是 216 先投、212 后投，跟上面 0.5.76 的注释
         * （"212 必须先于 216"）自相矛盾。以前 212/216 主要由
         * STA_ASSOC_DONE 那段提前投，这条路径很少被走到，矛盾没暴露；
         * 0.6.15 把提前投递关掉之后，这里成了唯一来源，顺序必须对。
         *
         * 27 收到 216 的同一个调用栈里就 updateBss()，取的是它自己由 212
         * 建立的那份记录；212 没到就是 "Bssid address is null" → 主动断开。
         */
        firstBeaconNotified = true;
        AirportWCL::FirstBeaconEvent beacon = {};
        memcpy(beacon.peer.bssid, joinBSSID, sizeof(beacon.peer.bssid));
        mtk_post_tag = 5;
        instance->postMessage(this, AirportWCL::FirstBeacon, &beacon, sizeof(beacon), true);
        mtk_post_tag = 0;
        // Respect a native abort/leave even if delivered during notification.
        if (!joinPending || wclStopping)
            return;
        AirportWCL::LinkStatusEvent link = {};
        memcpy(link.bssid, joinBSSID, sizeof(link.bssid));
        link.up = 1;
        link.reason = 255;
        wclLinkIndicated = true;
        XYLog("[SP7] native link/beacon ready state=%d port=%d frames=%u\n",
              ic->ic_state, portAuthorized, wclAssociatedBeacons);
        mtk_post_tag = 4;
        instance->postMessage(this, AirportWCL::LinkStatus, &link, sizeof(link), true);
        mtk_post_tag = 0;
#ifdef AIRPORT_WCL
        mtk_tl.l = airport_up_time();
        mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
        if (!joinPending || wclStopping || (!protectedNetwork && !portAuthorized))
            return;
    }
    if (joinPending && !wclStopping)
        finishWCLJoin(0, 0, kIOReturnSuccess);
}

void AirportItlwmSkywalkInterface::handleWCLEvent(int code, void *data)
{
    if (wclStopping)
        return;
    // Firmware initialization runs on systq, outside the native PostOffice gate.
    // Serialize only lifecycle notifications; never run synchronous WCL ioctls here.
    if ((code == IEEE80211_EVT_DRIVER_RESET_BEGIN || code == IEEE80211_EVT_DRIVER_READY ||
         code == IEEE80211_EVT_DRIVER_STOPPED) && !instance->getWorkQueue()->inGate()) {
        _fCommandGate->runAction(wclCommand, this, reinterpret_cast<void *>(12),
                                reinterpret_cast<void *>(uintptr_t(code)));
        return;
    }
    ieee80211com *ic = fHalService->get80211Controller();
    switch (code) {
        case IEEE80211_EVT_COUNTRY_CODE_UPDATE:
            deferWCLCountryUpdate();
            break;
        case IEEE80211_EVT_DRIVER_RESET_BEGIN: {
            wclDriverReady = false;
            XYLog("[SP5] WCL reset begin sleep_cycle=%d mac_reconfig=%d\n",
                  wclSleepPending, ic->ic_wcl_mac_reconfig);
            portAuthorized = false;
            updateWCLLinkQuality(true);
            if (ic->ic_wcl_mac_reconfig) {
                break;
            }
            uint32_t reset = 0; // Native resetInterfacesBegin.
            instance->postMessage(this, AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            break;
        }
        case IEEE80211_EVT_DRIVER_READY:
        case IEEE80211_EVT_DRIVER_STOPPED: {
            bool ready = code == IEEE80211_EVT_DRIVER_READY;
            wclDriverReady = ready;
            mtk_wcl_ready_event();
            XYLog("[SP5] WCL lifecycle ready=%d sleep_cycle=%d deferred=%d scan=%d mac_reconfig=%d\n",
                  ready, wclSleepPending, joinDeferred, scanPending, ic->ic_wcl_mac_reconfig);
            if (!ready) {
                finishWCLScan(ic->ic_wcl_mac_reconfig ? kIOReturnAborted : kIOReturnOffline);
                // A native private-MAC restart may straddle an already
                // accepted deferred association. Its READY consumes that one
                // request; real stop/sleep/abort still completes and clears it.
                if (!(ic->ic_wcl_mac_reconfig && joinDeferred))
                    finishWCLJoin(1, 0, kIOReturnOffline);
                portAuthorized = false;
                updateWCLLinkQuality(true);
                ic->ic_wcl_join_requested = false;
                ic->ic_wcl_join_channel = 0;
                clearWCLPMKSA();
                ic->ic_wcl_enterprise = false;
                explicit_bzero(ic->ic_psk, sizeof(ic->ic_psk));
            }
            // An address application is requested by WCL itself, not a new
            // adapter reset. Replaying firmware-load events here rotates the
            // scan MAC again and recursively restarts the card.
            if (AirportWCL::consumeMacReconfiguration(ic->ic_wcl_mac_reconfig, ready)) {
                if (ready)
                    resumeWCLJoin();
                break;
            }
            if (ready) {
                uint32_t reset = 1; // Native resetInterfacesComplete, only after HAL success.
                instance->postMessage(this, AirportWCL::ResetInterface, &reset, sizeof(reset), true);
            }
            AirportWCL::DriverAvailability event = {};
            event.version = 3;
            event.available = ready;
            event.reason = ready ? 0xe0821803 : 0xe0821804;
            mtk_wcl_post(instance->postMessage(this, AirportWCL::DriverAvailable,
                                               &event, sizeof(event), true));
            mtk_wcl_avail_event();
            if (ready) {
                wclSleepPending = false;
                resumeWCLJoin();
            }
            break;
        }
        case IEEE80211_EVT_BEACON: {
            auto beacon = static_cast<ieee80211_beacon_event *>(data);
            if (!beacon)
                break;
            // Retain the actual associated beacon, including its advancing TSF.
            // WCL polls BEACON_INFO to distinguish fresh reception from a stale BSS.
            if (assocNotified && (joinPending || portAuthorized) &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID) &&
                beacon->frame && beacon->frame_length >= 36 &&
                beacon->frame_length <= 0x800 &&
                (beacon->frame[0] & 0xfc) == IEEE80211_FC0_SUBTYPE_BEACON) {
                uint32_t length = uint32_t(beacon->frame_length);
                bzero(wclBeaconInfo, sizeof(wclBeaconInfo));
                memcpy(wclBeaconInfo, &length, sizeof(length));
                memcpy(wclBeaconInfo + 4, beacon->frame, length);
                ++wclAssociatedBeacons;
                ++wclLqmBeacons;
                // WCL has no legacy LQMData instance at createLQMData().
                // Send the snapshot consumed by WCL instead of legacy 227/229.
                if (portAuthorized && (wclLqmBeacons % 8 == 0)) {
#if __IO80211_TARGET == __MAC_15_2
                    apple80211_rssi_data rssi = {};
                    if (getRSSI(&rssi) == kIOReturnSuccess) {
                        AirportWCL::SequoiaLqmUpdate update = {};
                        update.rssiValid = 1;
                        update.rssi = rssi.aggregate_rssi;
                        instance->postMessage(this, AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                    }
#else
                    AirportWCL::LqmBeaconUpdate update;
                    if (AirportWCL::makeBeaconUpdate(
                            wclLqmBeacons - wclLqmReportedBeacons, update)) {
                        instance->postMessage(this, AirportWCL::LqmUpdate,
                            &update, sizeof(update), true);
                        wclLqmReportedBeacons = wclLqmBeacons;
                    }
#endif
                    updateWCLLinkQuality();
                }
            }
            if (scanPending || joinPending || ic->ic_state == IEEE80211_S_SCAN ||
                (portAuthorized && IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID)))
                publishWCLBeacon(beacon->node, beacon->ies, beacon->length);
            if (joinPending && assocNotified && !firstBeaconNotified &&
                IEEE80211_ADDR_EQ(beacon->node->ni_bssid, joinBSSID) &&
                wclAssociatedBeacons == 1 && (!portAuthorized || ic->ic_state != IEEE80211_S_RUN))
                XYLog("[SP7] real beacon cached; wait for RUN/port state=%d port=%d\n",
                      ic->ic_state, portAuthorized);
            completeWCLJoinIfReady();
            break;
        }
        case IEEE80211_EVT_SCAN_DONE:
            mtk_sd_events++;
            if (scanPending) {
                if (scanSkipCompletion) {
                    scanSkipCompletion = false;
                    mtk_sd_skips++;
                } else {
                    scanCompleted = true;
                    mtk_sd_hits++;
                    scanSource->setTimeoutMS(0);
                }
            }
            break;
        case IEEE80211_EVT_STA_ASSOC_DONE:
#ifdef AIRPORT_WCL
            mtk_tl.a = airport_up_time();
            mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
            XYLog("[SP5] WCL assoc event status=%u state=%d pending=%d notified=%d\n",
                  ic->ic_assoc_status, ic->ic_state, joinPending, assocNotified);
            if (joinPending && !assocNotified) {
                /*
                 * 0.5.61：关联成功的第一件事是把 link up 交给 IO80211 核。
                 *
                 * 运行期证据（18:57:32 那一轮）：27 的 NET_MANAGER 收到
                 * AssocComplete 后，在【同一个调用栈】里同步执行
                 *   updateBss@2726 → Bssid address is null
                 *   leaveNetworkCommand@2558 … isDisconnectInVoluntary=<1>
                 * 而我们的 [ik] setLinkStateInternal link<1> 直到这次尝试
                 * 收尾才出现（log 里排在 leave 之后）。也就是说：核还没有
                 * link，WCL 就已经去取 current BSS 了。
                 * 所以先 setLinkState(Up)，再 post AssocComplete。
                 */
                /*
                 * 0.5.62：整段降级为 boot-arg 实验档（默认关闭）。
                 *
                 * 0.5.61 里这句是默认生效的，结果 27 直接进不去系统（该次
                 * 启动在统一日志里 0 条记录，说明死在 logd 起来之前）。
                 * 从 WCL 的事件线程里调 setLinkState 会走
                 *   AirportItlwm::setLinkStatus → getCommandGate()->runAction(...)
                 * 而事件线程本身就是这条 command gate 的持有者，runAction 等
                 * 自己 → 整个 IO80211 栈停摆，形态与实测完全吻合。
                 * 所以退回 0.5.59 的时序（先 post AssocComplete），把这条
                 * 提前上报留成 mtklinkup=1 才打开，单独验证它是否安全。
                 */
                if (!ic->ic_assoc_status && !mtk_wcl_up_reported) {
                    int wantUp = 0;
                    (void)PE_parse_boot_argn("mtklinkup", &wantUp, sizeof(wantUp));
                    mtk_wcl_up_reported = true;
                    if (wantUp > 0) {
                        bool upOk = setLinkState(kIO80211NetworkLinkUp, 0, false, 0, 0);
                        mtk_pp_u64("SP61CoreUp", (UInt64)(upOk ? 1 : 0), 32);
                        XYLog("[SP61] core link up before assoc-done ok=%d bssid=%02x:%02x:%02x:%02x:%02x:%02x\n",
                              upOk ? 1 : 0,
                              joinBSSID[0], joinBSSID[1], joinBSSID[2],
                              joinBSSID[3], joinBSSID[4], joinBSSID[5]);
                    } else {
                        XYLog("[SP62] early link up disabled (mtklinkup=0), assoc-done first\n");
                    }
                }
                /*
                 * 0.5.63：解除开放网络的 portAuthorized 死锁。
                 *
                 * 运行期证据（19:53:06 那一轮）：join=7 / joinFail=0，
                 * 硬件层关联已经成功，但 "[SP7] native link/beacon ready"
                 * 一条都没有。原因是 completeWCLJoinIfReady() 要求
                 * portAuthorized 与 wclBssValid 同时为真，而这两个标志只由
                 * handleWCLLink(true) 置位；handleWCLLink 只由
                 * setLinkStateGated 调用；setLinkStateGated 又只由
                 * setLinkStatus(kIONetworkLinkActive) 触发 —— 而后者在全工程
                 * 里 0 个调用点。整条链断在起点，两个标志永远是 false，
                 * 于是 FirstBeacon(212)/LinkStatus(216)/ConnectComplete(213)
                 * 从来没发出过。
                 *
                 * 开放网络（无 RSN/WEP）在 802.11 层关联成功就等于端口可用，
                 * 没有 802.1X 要等，所以这里直接授权并建立本地 BSS 记录。
                 * 注意只置标志、不调 setLinkState：0.5.61 那次从 WCL 事件
                 * 线程调 setLinkState 走 commandGate->runAction 造成自锁、
                 * 27 进不去系统，这里必须避开。
                 */
                if (!ic->ic_assoc_status && !firstBeaconNotified) {
                    /*
                     * 0.5.78：在投 216 之前把 0x1b1 通道挂好。
                     * 27 收到 LINK_UP 就在同一调用栈里 updateBss()，那一刻
                     * 通道必须已经接上，否则这一轮必然又是 "Bssid address
                     * is null"。平时 mtkHookWCLChannel 由 wclCommand 懒调，
                     * 这里补一次幂等调用，成本只有一次判断。
                     */
                    mtkHookWCLChannel();
                    portAuthorized = true;
                    bool seeded = seedWCLBssInfo();
                    int preFb = 1;
                    (void)PE_parse_boot_argn("mtkprefb", &preFb, sizeof(preFb));
                    int wantLs = 1;
                    (void)PE_parse_boot_argn("mtkls", &wantLs, sizeof(wantLs));
                    int orderNew = 1;   /* 0.5.76：212 先于 216；mtkfborder=0 退回旧序 */
                    (void)PE_parse_boot_argn("mtkfborder", &orderNew, sizeof(orderNew));
                    if (orderNew < 0)
                        orderNew = 0;
                    /*
                     * 0.6.15：这一段里的 212/216 默认**不再**从这里投。
                     *
                     * 运行期证据（0.6.14 埋点，一轮完整 join）：
                     *   SP6TL j=204045 s=204189 so=1 a=p=l=x=204294 px=0 st=3
                     *   日志：[SP76] 212 → [SP73] 216 → [SP71] curbss →
                     *         [SP63] assoc ok port=1 → [SP6] native leave src=2
                     *         （assoc=1 beacon=1 port=1，随后才是 SP59）
                     * px=0 说明 abort 不是我们 postMessage 里同步回来的，
                     * st=3 说明它到达时 net80211 还停在 ASSOC。
                     *
                     * 源码对上了这个窗口：`ieee80211_recv_assoc_resp()` 在
                     * **函数开头**就发 STA_ASSOC_DONE（ieee80211_input.c:2749），
                     * 而 `ieee80211_new_state(ic, IEEE80211_S_RUN, ...)` 在
                     * **函数末尾**（:2928），中间隔着 200 行速率/HT/HE 解析。
                     * 也就是说我们宣布 LINK_UP 的那一毫秒，协议层自己都还没
                     * 进 RUN；27 在这个窗口里拿到的链路状态是自相矛盾的，于是
                     * 直接 abort（cmd 2）。之后 joinPending=false，300ms 后的
                     * complete 只能记 cr=11，ConnectComplete 永远投不出去。
                     *
                     * 正确时机只有一个：RUN 建立之后。而 RUN 那一刻协议层自己
                     * 会走 ieee80211_proto.c:1672 的 setLinkStatus(Active) →
                     * setLinkStateGated(UP) → handleWCLLink(true) →
                     * completeWCLJoinIfReady()，那条路天然在 RUN 之后。
                     * 所以这里只准备状态（port/seed/curbss），212/216 交给
                     * complete 去投。mtkearlyls=1 可退回旧行为做对照。
                     */
                    int earlyIs = 0;
                    (void)PE_parse_boot_argn("mtkearlyls", &earlyIs, sizeof(earlyIs));
                    mtk_pp_u64("SP63Early", (UInt64)(earlyIs > 0 ? 1 : 0), 32);
                    /*
                     * 0.5.76：FirstBeacon(212) 必须排在 LinkStatus(216) 之前。
                     *
                     * 运行期证据（22:48:48.269 同一毫秒，统一日志）：
                     *   NET_MANAGER: LINK_DOWN + LINK_UP → WAITING_FOR_CONNECT_COMPLETE
                     *   [wcl] updateBss@2726: Bssid address is null
                     *   leaveNetworkCommand: <Update Bss fail> ... reason=10
                     *   NET_MANAGER: WAITING_FOR_CONNECT_COMPLETE + LEAVE_NETWORK → DEAUTH
                     * 也就是 27 收到 216 的当下就同步 updateBss()，而此时我们还没
                     * 投 212，它自己的 currentBSS 仍是空的，于是整条关联作废。
                     * 另外 SimpleMtkWlanMac 的 bsi=433:0/0/0/0/0 bfix=0 证明
                     * 27 从未向驱动取过 BSS —— 它只认自己那份由 212 建立的记录，
                     * 所以顺序是唯一能修的地方。
                     */
                    AirportWCL::FirstBeaconEvent fb = {};
                    if (earlyIs > 0 && preFb > 0 && orderNew) {
                        unsigned saveTag = mtk_post_tag;
                        memcpy(fb.peer.bssid, joinBSSID, sizeof(fb.peer.bssid));
                        firstBeaconNotified = true;
                        mtk_post_tag = 1;
                        instance->postMessage(this, AirportWCL::FirstBeacon,
                                              &fb, sizeof(fb), true);
                        mtk_post_tag = saveTag;
                        XYLog("[SP76] post FirstBeacon(212) bssid=%s (before 216)\n",
                              ether_sprintf(joinBSSID));
                    }
                    /*
                     * 0.5.73：补上 NET_MANAGER 的 LINK_UP。
                     *
                     * 0.5.63 手工置了 portAuthorized、投了 FirstBeacon(212) 和
                     * AssocComplete(211)，唯独漏了 LinkStatus(216)。
                     * Apple 的链路通知链本来是
                     *   setLinkStatus(kIONetworkLinkActive) → handleWCLLink(true)
                     *   → completeWCLJoinIfReady() → post LinkStatus(up=1)
                     * 而 handleWCLLink 全工程 0 调用点，216 从来没发出去过。
                     *
                     * 运行期证据（本次启动 3 分钟）：
                     *   FSM NET_MANAGER: in state: NET_MANAGER_STATE_LINK_DOWN
                     *     got event: NET_MANAGER_EVENT_CONNECT_COMPLETE → LINK_DOWN
                     *   9 次 CONNECT_COMPLETE、9 次 LEAVE_NETWORK，**LINK_UP 0 次**
                     * 于是 airportd 认不出链路，每 ~30 秒
                     *   Assoc: [DISASSOC] Will disassociate due to new association request
                     *   isAbortJoin=1 enhancedDisassocReason=8
                     * 把刚建好的关联掐掉重来 —— 这就是“转圈一阵就连不上”的根。
                     *
                     * 216 必须在 211 之前投：NET_MANAGER 先升到 LINK_UP，
                     * 随后的 CONNECT_COMPLETE 才是有效迁移。boot-arg mtkls=0 可关。
                     */
                    if (earlyIs > 0 && wantLs > 0) {
                        AirportWCL::LinkStatusEvent ls = {};
                        memcpy(ls.bssid, joinBSSID, sizeof(ls.bssid));
                        ls.up = 1;
                        ls.inSleep = 0;
                        ls.reason = 255;
                        wclLinkIndicated = true;
                        {
                            unsigned saveTag = mtk_post_tag;
                            mtk_post_tag = 2;
                            instance->postMessage(this, AirportWCL::LinkStatus,
                                                  &ls, sizeof(ls), true);
                            mtk_post_tag = saveTag;
                        }
                        mtk_pp_u64("SP73LinkSt", (UInt64)1, 32);
#ifdef AIRPORT_WCL
                        mtk_tl.l = airport_up_time();
                        mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
                        XYLog("[SP73] post LinkStatus(216) up=1 bssid=%s order=%d\n",
                              ether_sprintf(joinBSSID), orderNew);
                    } else {
                        XYLog("[SP73] early 216 skipped: earlyIs=%d wantLs=%d state=%d\n",
                              earlyIs, wantLs, ic->ic_state);
                    }
                    /*
                     * 27 的 NET_MANAGER 收到 AssocComplete 的同一个调用栈里
                     * 就 updateBss()，而它的 currentBSS 是由 FirstBeacon 建立
                     * 的（日志 getDisassocWaitTime: pCurrentBSS is null）。
                     * 所以 FirstBeacon 必须在 AssocComplete 之前投递，否则
                     * 又是一次 "Bssid address is null → isDisconnectInVoluntary=1"。
                     */
                    if (earlyIs > 0 && preFb > 0 && !orderNew) {
                        AirportWCL::FirstBeaconEvent fb2 = {};
                        memcpy(fb2.peer.bssid, joinBSSID, sizeof(fb2.peer.bssid));
                        firstBeaconNotified = true;
                        instance->postMessage(this, AirportWCL::FirstBeacon,
                                              &fb2, sizeof(fb2), true);
                    }
                    mtk_pp_u64("SP63Port", (UInt64)1, 32);
#ifdef AIRPORT_WCL
                    mtk_tl.p = airport_up_time();
                    mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
#endif
                    mtk_pp_u64("SP63Seed", (UInt64)(seeded ? 1 : 0), 32);
                    mtk_pp_u64("SP63PreBeacon",
                                (UInt64)((earlyIs > 0 && preFb > 0) ? 1 : 0), 32);
                    /*
                     * 0.5.71：把「当前 AP 地址」交给 27 的核。
                     *
                     * 运行期证据（本轮 ioreg 的全槽命中表 armed=783 n=133
                     * tot=82913）：27 从来没有问我们要过 BSS —— 槽 5/6/7/16/17
                     * （getWCL_BSS_INFO / EXTENDED / COPY / 0x1b1 / 0x1b2）
                     * 一次都没被调用，cmdMask 只有 0/1/12/13/15；而 433 槽只被打
                     * 过 1 次、参数 (0,1)，也是 Apple 的继承实现。也就是说
                     * 「override 某个槽把 BSS 递过去」这条路根本不存在。
                     *
                     * 反过来看 27 的判断处 getDisassocWaitTime(0x1e8c990)：
                     *     pc = [[[self+0x20]+8]+0x18][0];
                     *     if (!pc) return 10;      // 20 秒后判非自愿断开 reason=10
                     * 而全工程从来没有一处调用过 setCurrentApAddress ——
                     * setWCL_LINK_STATE_UPDATE 在 26/27 分支里只是原样转发给
                     * Apple 基类，自己并不写这个字段。核里的 currentBSS 自然
                     * 永远是 NULL，reason=10 就是这么来的。
                     *
                     * 这里补上唯一该补的一步：用 Apple 自己的 setter。
                     * 绝不能用 setLinkState —— 它走 AirportItlwm::setLinkStatus
                     * → commandGate->runAction，而本函数就跑在持有该 gate 的
                     * WCL 事件线程上（0.5.61 那次开不了机正是这个自锁）。
                     * setCurrentApAddress 是 void 型纯 setter，不排定时器、
                     * 不发事件，风险面最小。boot-arg mtkcurbss=0 可关闭。
                     */
                    int wantCb = 1;
                    (void)PE_parse_boot_argn("mtkcurbss", &wantCb, sizeof(wantCb));
                    if (wantCb > 0) {
                        static uint32_t cbN = 0;
                        ether_addr ea;
                        memset(&ea, 0, sizeof(ea));
                        memcpy(ea.octet, joinBSSID, 6);
                        setCurrentApAddress(&ea);
                        mtk_p_cbss_seen = ++cbN;
                        mtk_pp_u64("SP71Cbss", (UInt64)mtk_p_cbss_seen, 32);
                        XYLog("[SP71] setCurrentApAddress %s (#%u)\n",
                              ether_sprintf(joinBSSID), (unsigned)mtk_p_cbss_seen);
                    }
                    XYLog("[SP63] assoc ok: port=1 seeded=%d preFirstBeacon=%d bssid=%s\n",
                          seeded ? 1 : 0, preFb > 0 ? 1 : 0, ether_sprintf(joinBSSID));
                }
                AirportWCL::AssociationEvent event = {};
                event.status = ic->ic_assoc_status;
                memcpy(event.bssid, joinBSSID, 6);
                event.driverStatus = event.status ? kIOReturnError : kIOReturnSuccess;
                assocNotified = !event.status;
                {
                    unsigned saveTag = mtk_post_tag;
                    mtk_post_tag = 3;
                    instance->postMessage(this, AirportWCL::AssocComplete, &event, sizeof(event), true);
                    mtk_post_tag = saveTag;
                }
                if (event.status) {
                    finishWCLJoin(event.status, 0, kIOReturnError);
                } else if (instance) {
                    /*
                     * 0.5.72：把 link up 排到定时器线程。
                     *
                     * 运行期证据：SimpleMtkWlanTrace 里 474 槽（setWCL_LINK_STATE_UPDATE）
                     * 命中 0 次 —— 27 从不要求我们更新链路状态；而统一日志里
                     * NET_MANAGER 只有
                     *   LINK_DOWN + CONNECT_COMPLETE   （19 次）
                     *   LINK_DOWN + LEAVE_NETWORK      （20 次）
                     * 两种，从未进入 LINK_UP。于是 airportd 每 6~30 秒
                     * `leaveNetworkCommand ... isAbortJoin=1` 把 join 掐掉重来
                     * （ioreg 的 join 计数就是这么涨到 13 的）。
                     *
                     * 缺的一步就是 Apple 自己的 setLinkState(kIO80211NetworkLinkUp)：
                     * 它写 [[iface+0x128]+8]=2，并把 LINK_CHANGED 同步投给 WCL，
                     * NET_MANAGER 才会走 LINK_UP。
                     * 但此刻我们在 WCL 事件的命令闸门里，同步调它必然自锁
                     * （0.5.61 开不了机就是这么来的），所以交给 300ms 后的
                     * 定时器动作去调用（那边在工作循环线程、不在闸门内）。
                     * boot-arg mtklinkup2=0 可关闭。
                     */
                    int wantLu = 1;
                    (void)PE_parse_boot_argn("mtklinkup2", &wantLu, sizeof(wantLu));
                    if (wantLu > 0) {
                        instance->deferLinkUp(300);
                        mtk_pp_u64("SP72Arm", (UInt64)1, 32);
                    }
                    /*
                     * 0.6.13：0.6.12 在这里把 joinTimer 改成 1.2s，已撤销 ——
                     * 见 wclJoinTimeout 的注释（同 workloop 线程重设自身定时器
                     * = 自锁）。只留一个记账点，不碰任何定时器。
                     */
                    mtk_tl_pub(this, wclBssValid ? 1 : 0, wclAssociatedBeacons);
                }
            }
            break;
        case IEEE80211_EVT_STA_DEAUTH: {
            portAuthorized = false;
            updateWCLLinkQuality(true);
            AirportWCL::DeauthEvent event = {};
            event.reason = ic->ic_deauth_reason;
            if (ic->ic_bss)
                memcpy(event.bssid, ic->ic_bss->ni_bssid, 6);
            instance->postMessage(this, AirportWCL::Deauth, &event, sizeof(event), true);
            finishWCLJoin(1, event.reason, kIOReturnOffline);
            break;
        }
        default: break;
    }
}

IOReturn AirportItlwmSkywalkInterface::getWCL_VALID_CHANNEL_COUNT(unsigned long *count)
{
    mtk_ch_valid_calls++;
    if (!count)
        return kIOReturnBadArgument;
    *count = 0;
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX; ++i)
        if (isset(ic->ic_chan_active, i))
            ++*count;
    mtk_ch_valid_last = *count;
    /* 每次调用都留一行（不是一次性），挨过日志刷屏也能看见最后一次 */
    if ((mtk_ch_valid_calls & 15) == 1)
        XYLog("VCHAN: n=%lu active=%lu avail=%lu flags1=%x\n",
            *count, mtk_ch_active, mtk_ch_avail,
            (unsigned)ic->ic_channels[1].ic_flags);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *data)
{
    if (!data)
        return kIOReturnBadArgument;
    /*
     * 0.6.16：Apple 到底有没有通过 474 槽叫我们改链路状态。
     *
     * 0.6.15 的一轮里，`[SP59] link down (timer cancelled)` 出现在
     * `[SP58] bssget rc=0` 之后、`[SP6] native leave` 之前，而协议层的
     * `LINK_STATE_IS_DOWN` 更晚 —— 说明先那次 down 不是状态机来的。
     * 这里把 474 槽的调用和头 16 字节原样记下来，是 Apple 叫的还是我们
     * 自己叫的，一看就分得清。
     */
    {
        const auto b0 = reinterpret_cast<const uint8_t *>(data);
        ieee80211com *c77 = fHalService->get80211Controller();
        /*
         * 0.6.18：这里只写静态内存，不做任何 setProperty。
         * 0.6.17 在这条路径上直接写属性（含字符串版），开机早期和 IOKit
         * 初始化互相等锁，整机静默卡死。属性改由 5 秒发布器落地。
         */
        mtk_diag_note_474(b0, c77->ic_state, portAuthorized ? 1 : 0,
                          (int)linkState(), airport_up_time(),
                          (unsigned long long)(uintptr_t)__builtin_return_address(0));
        XYLog("[SP77] setWCL_LINK_STATE_UPDATE #%u b=%02x%02x%02x%02x%02x%02x%02x%02x"
              " %02x%02x%02x%02x%02x%02x%02x%02x state=%d port=%d lnk=%d\n",
              mtk_dg.n474, b0[0], b0[1], b0[2], b0[3], b0[4], b0[5], b0[6], b0[7],
              b0[8], b0[9], b0[10], b0[11], b0[12], b0[13], b0[14], b0[15],
              c77->ic_state, portAuthorized ? 1 : 0, (int)linkState());
    }
#if __IO80211_TARGET == __MAC_15_2
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    if (bytes[6]) {
        if (bytes[8])
            setCurrentApAddress(reinterpret_cast<ether_addr *>(data));
        if (bytes[7])
            setLinkState(kIO80211NetworkLinkUp, 0, false, 0);
    } else {
        uint32_t debounce = AirportWCL::read32(bytes + 12);
        setCurrentApAddress(nullptr);
        setLinkState(kIO80211NetworkLinkDown, 0, debounce != 0, debounce);
    }
    IOReturn status = kIOReturnSuccess;
#else
    /*
     * 0.6.27：拦掉"没有 BSSID 的 474"。
     *
     * 0.6.26 实测已经排除：记录里的 SSID/IE 都正确，27 仍然 BSSID=None、
     * SSID=None，airportd 说未关联，configd 于是不把 Wi-Fi 升为 primary，
     * en1 的默认路由一直带 ifscope —— 拔掉手机就没网。
     *
     * 而 `linkState()` 已经是 2（Up，SP72Ls=2），`setCurrentApAddress` 也
     * 调过（SP71Cbss=2）。真正把 core 的"当前 BSS"抹掉的是 474 这一次
     * 委托：`SP77N=2`，载荷前 16 字节是 `0000000000000000 000000000101aaaa`，
     * 前 6 字节（BSSID 位）全 0。原样交给 Apple 的基类实现时，它按"没有
     * BSSID = 链路无效"处理，顺手清掉 currentBSS，之后界面就再也拿不到
     * SSID。
     *
     * 这里在"我方链路确实活着（join 成功且处于 RUN）且载荷里没有 BSSID"
     * 时不再委托，而是把 BSSID 重新写回 core。注意只用 void 型纯 setter，
     * 绝不调 setLinkState —— 本函数运行在持有 commandGate 的路径上，
     * 0.5.61 那次开不了机就是自锁在这里。
     */
    IOReturn status;
    {
        const auto b27 = reinterpret_cast<const uint8_t *>(data);
        ieee80211com *c27 = fHalService->get80211Controller();
        bool bssZero27 = true;
        for (int i = 0; i < 6; i++)
            if (b27[i]) { bssZero27 = false; break; }
        if (bssZero27 && mtk_link_alive > 0 && c27 != nullptr &&
            c27->ic_state == IEEE80211_S_RUN) {
            /*
             * 0.6.31：不再"吞掉"，而是补好 BSSID 再交给 Apple。
             *
             * 0.6.27~0.6.30 的做法是整条吞掉，只把 BSSID 写回 core。实测
             * （0.6.30 一轮：`SP77N=1 SP77S=4 SP77P=1`、`SP94DelSsidLen`
             * 仍是最初的 65535，说明委托分支压根没跑）—— 吞掉之后 Apple
             * 自己的 currentBSS/SSID 记账一次都没执行，wdutil 依旧 None。
             *
             * 而载荷的第 6 字节就是"BSSID 有效"位：15.2 分支里
             * `if (bytes[6]) { if (bytes[8]) setCurrentApAddress(data);
             *  if (bytes[7]) setLinkState(Up); } else 清空`。
             * 实测载荷是 `00*6 00 01 01 ...`，正因为 bytes[6]=0，Apple 才
             * 判定"没有 BSSID"并清掉 currentBSS。
             *
             * 所以这里填上 joinBSSID、把 bytes[6..8] 置 1，再原样委托给
             * 基类：Apple 会走"有 BSSID 的上行"分支，自己去建 currentBSS。
             * 只拷前 16 字节到零缓冲，避免按未知结构大小越界读。
             */
            if (mtk_474_inject > 0) {
                uint8_t buf[128];
                memset(buf, 0, sizeof(buf));
                memcpy(buf, b27, 16);
                memcpy(buf, joinBSSID, 6);
                buf[6] = 1;
                buf[7] = 1;
                buf[8] = 1;
                mtk_474_inject_n++;
                status = IO80211InfraInterface::setWCL_LINK_STATE_UPDATE(
                    reinterpret_cast<apple80211_wcl_update_link_state *>(buf));
                XYLog("[SP95] 474 injected bssid=%02x%02x%02x%02x%02x%02x st=%d rc=%d n=%u\n",
                      joinBSSID[0], joinBSSID[1], joinBSSID[2], joinBSSID[3],
                      joinBSSID[4], joinBSSID[5], c27->ic_state, (int)status,
                      mtk_474_inject_n);
            } else {
                ether_addr ea27;
                memset(&ea27, 0, sizeof(ea27));
                memcpy(ea27.octet, joinBSSID, 6);
                setCurrentApAddress(&ea27);
                mtk_474_skip++;
                status = kIOReturnSuccess;
                XYLog("[SP82] 474 without bssid swallowed alive=%d state=%d n=%u\n",
                      mtk_link_alive, c27->ic_state, (unsigned)mtk_474_skip);
            }
        } else {
            mtk_474_del_ssidlen = (c27 != nullptr && c27->ic_bss != nullptr)
                                      ? (unsigned)c27->ic_bss->ni_esslen : 0xffffU;
            status = IO80211InfraInterface::setWCL_LINK_STATE_UPDATE(data);
        }
    }
#endif
    if (status == kIOReturnSuccess)
        updateWCLLinkQuality(true);
    return status;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_BSS_INFO(apple80211_beacon_msg *data)
{
	mtk_slot_note(531);
    mtk_bssinfo_hits[5]++;   /* 0.5.59：确认 27 到底有没有走这条 */
    if (!data)
        return kIOReturnBadArgument;
    /*
     * 0.6.6：不再 runAction，改为纯内存填充。
     *
     * 反汇编证据：0x1b1 handler（静态 0x1f6aad1）是
     *   call [vt+0xcf8] → safeMetaCast → jmp [[this]+0x1098]
     * 它跑在 WCL 的 receiveMessage 调用栈里，也就是 gate 已经被持有的线程上；
     * 这里再 runAction 取同一把 gate 就是自锁（0.6.5 因此卡在跑码阶段）。
     */
    if (fHalService == nullptr)
        return kIOReturnNotReady;
    return mtkWclBssInfoFill(data);
}

IOReturn AirportItlwmSkywalkInterface::getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *data)
{
	mtk_slot_note(538);
    if (!data)
        return kIOReturnBadArgument;
    IOReturn rv = mtkGateRun(wclCommand, reinterpret_cast<void *>(6), data);
    mtk_bssinfo_note(2, rv, data, 0x214);
    return rv;
}

IOReturn AirportItlwmSkywalkInterface::copyWCLExtendedBss(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    if (!data || !ic->ic_bss || ic->ic_state != IEEE80211_S_RUN)
        return kIOReturnNotReady;
    static_assert(sizeof(apple80211_rate_set_data) == 0xbc, "Extended BSS rates size");
    static_assert(sizeof(apple80211_mcs_index_set_data) == 0x10, "Extended BSS MCS size");
    auto bytes = static_cast<uint8_t *>(data);
#if __IO80211_TARGET == __MAC_15_2
    bzero(bytes, 0x1e0);
#else
    bzero(bytes, 0x214);
#endif
    IOReturn status = getRATE_SET(reinterpret_cast<apple80211_rate_set_data *>(bytes));
    if (status)
        return status;
    status = getMCS_INDEX_SET(reinterpret_cast<apple80211_mcs_index_set_data *>(bytes + 0xbc));
    if (status)
        return status;
    apple80211_vht_mcs_index_set_data vht = {};
    vht.version = APPLE80211_VERSION;
    vht.mcs_map = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_VHT)
        vht.mcs_map = ic->ic_bss->ni_vht_mcsinfo.tx_mcs_map;
    memcpy(bytes + 0xcc, &vht, sizeof(vht));
    // Native updateMCSSet uses version + a 16-bit HE MCS/NSS map (8 bytes).
    uint32_t heVersion = APPLE80211_VERSION;
    uint16_t heMap = 0xffff;
    if (ic->ic_bss->ni_flags & IEEE80211_NODE_HE) {
        bool wide = ic->ic_bss->ni_chw == IEEE80211_CHAN_WIDTH_160;
        heMap = htole16(ieee80211_he_mcs_intersection(
            le16toh(wide ? ic->ic_he_mcs_nss_supp.rx_mcs_160 : ic->ic_he_mcs_nss_supp.rx_mcs_80),
            le16toh(wide ? ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_160 : ic->ic_bss->ni_he_mcs_nss_supp.tx_mcs_80)));
    }
    memcpy(bytes + 0xd4, &heVersion, sizeof(heVersion));
    memcpy(bytes + 0xd8, &heMap, sizeof(heMap));
    if (ic->ic_flags & IEEE80211_F_RSNON)
#if __IO80211_TARGET == __MAC_15_2
        ieee80211_add_rsn(bytes + 0xdd, ic, ic->ic_bss);
#else
        ieee80211_add_rsn(bytes + 0x113, ic, ic->ic_bss);
#endif
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_UPDATE_FAST_LANE(apple80211_fastlane *data)
{
    if (!data)
        return kIOReturnBadArgument;
    const auto bytes = reinterpret_cast<const uint8_t *>(data);
    return (bytes[0] || bytes[1]) ? kIOReturnUnsupported : kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *data)
{
    if (!data)
        return kIOReturnBadArgument;
    // No low-latency or P2P session is implemented by this adapter.
    bzero(data, 4);
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_CHANNELS_INFO(apple80211ChannelInfo *data)
{
	mtk_slot_note(535);
    mtk_ch_wcl_calls++;
    if (!data)
        return kIOReturnBadArgument;
    auto info = reinterpret_cast<AirportWCL::ChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i < IEEE80211_CHAN_MAX && info->count < 400; ++i) {
        if (!isset(ic->ic_chan_active, i))
            continue;
        const ieee80211_channel *channel = &ic->ic_channels[i];
        auto &entry = info->channels[info->count++];
        entry.channel = i;
        entry.channelSpec = uint16_t(i | (IEEE80211_IS_CHAN_5GHZ(channel) ? 0xd000 : 0x1000));
        if (channel->ic_flags & IEEE80211_CHAN_DFS)
            entry.flags |= 2;
        if (channel->ic_flags & IEEE80211_CHAN_PASSIVE)
            entry.flags |= 4;
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, 3);
    mtk_ch_wcl_last = (unsigned long)info->count;
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportItlwmSkywalkInterface::getCHANNELS_INFO(apple80211_channels_info *data)
{
	mtk_slot_note(490);
    mtk_ch_info_calls++;
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(13), data);
}

/*
 * 0.4.94：27 的 IO80211InfraInterface::loadHwChannels() 在内核日志里报
 * `loadHwChannels failed with e00002c7`（= kIOReturnUnsupported），紧接着
 * WCL 的 WiFiCC 就是 `numChanSpecs=<0> channelBitmap<0x0><0x0>`，
 * 于是 airportd 拿到的支持信道数为 0、后台扫描只走 "daemon cache (no scan)"。
 * 27 之前本槽位是纯桩，这里改成复用 getCHANNELS_INFO 的信道表，
 * 并留一次性日志确认它到底有没有被调用。
 */
IOReturn AirportItlwmSkywalkInterface::getCOUNTRY_CHANNELS_INFO(apple80211_channels_info *data)
{
	mtk_slot_note(526);
    mtk_ch_ctry_calls++;
    if (!data)
        mtk_ch_ctry_null++;
    static bool logged = false;
    if (!logged) {
        logged = true;
        XYLog("CTRYCH: called data=%p n=%u\n", data,
            data ? (unsigned)data->num_chan_specs : 0xffffffffu);
    }
    return getCHANNELS_INFO(data);
}

IOReturn AirportItlwmSkywalkInterface::copyWCLChannels(void *data)
{
    mtk_ch_copy_calls++;
    auto info = static_cast<AirportWCL::NativeChannelInfo *>(data);
    bzero(info, sizeof(*info));
    ieee80211com *ic = fHalService->get80211Controller();
    for (unsigned i = 1; i <= IEEE80211_CHAN_MAX; ++i) {
        const ieee80211_channel *channel = &ic->ic_channels[i];
        if (!isset(ic->ic_chan_active, i) || !channel->ic_freq)
            continue;
        AirportWCL::appendChannel(*info, i, IEEE80211_IS_CHAN_5GHZ(channel),
            channel->ic_flags & IEEE80211_CHAN_DFS,
            channel->ic_flags & IEEE80211_CHAN_PASSIVE,
            IEEE80211_IS_CHAN_HT40(channel) || IEEE80211_IS_CHAN_VHT40(channel),
            IEEE80211_IS_CHAN_VHT80(channel));
    }
    apple80211_country_code_data country = {};
    if (instance->getCOUNTRY_CODE(static_cast<OSObject *>(this), &country) == kIOReturnSuccess)
        memcpy(info->country, country.cc, sizeof(country.cc));
    mtk_ch_copy_last = (unsigned long)info->count;
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn AirportItlwmSkywalkInterface::getWCL_TRAFFIC_COUNTERS(apple80211_wcl_traffic_counters *data)
{
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(14), data);
}

IOReturn AirportItlwmSkywalkInterface::copyWCLTrafficCounters(void *data)
{
    ieee80211com *ic = fHalService->get80211Controller();
    uint64_t timestamp;
    absolutetime_to_nanoseconds(mach_absolute_time(), &timestamp);
    const auto counters = AirportWCL::makeTrafficCounters(
        ic->ic_wcl_tx_packets, ic->ic_wcl_rx_packets, timestamp);
    memcpy(data, &counters, sizeof(counters));
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_SET_SCAN_HOME_AWAY_TIME(scanHomeAndAwayTime *data)
{
	mtk_slot_note(612);
    if (!data)
        return kIOReturnBadArgument;
    if (!_fCommandGate)
        return kIOReturnNotReady;
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(15), data);
}

/*
 * 0.5.31：接受 27 的后台扫描配置。
 *
 * 之前这两个覆写直接返回 kIOReturnUnsupported，等于对 27 说"你要我
 * 自己定期扫信道，我做不到"。27 因此在扫描这件事上完全放手，只留下
 * 空列表。现在至少把"接受"这一步补上，同时记账，看 27 后续是否会
 * 真正下发 setWCL_SCAN_REQ（case 0）。
 *
 * 不读配置内容：结构体只有前置声明，长度未知，内核里盲目 memcpy 有
 * 越页取数的风险，这一版只计数。
 */
IOReturn AirportItlwmSkywalkInterface::setWCL_CONFIG_BGSCAN(apple80211_bg_scan *cfg)
{
    mtk_wcl_bgcfg_hits++;
    if (cfg == NULL)
        return kIOReturnBadArgument;
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::setWCL_CONFIG_BG_PARAMS(apple80211_bg_params *cfg)
{
    mtk_wcl_bgpar_hits++;
    if (cfg == NULL)
        return kIOReturnBadArgument;
    return kIOReturnSuccess;
}
#endif

#ifdef AIRPORT_WCL
IOReturn AirportItlwmSkywalkInterface::getBEACON_INFO(apple80211_beacon_info_t *data)
{
	mtk_slot_note(515);
    if (!_fCommandGate || !data)
        return kIOReturnNotReady;
    return mtkGateRun(wclCommand, reinterpret_cast<void *>(7), data);
}
#endif

#ifdef AIRPORT_WCL
/*
 * ================= 0.4.68 AWDL 探针 =================
 * 目的：不碰射频，只观察 airportd 的 AWDL 启动序列。
 *  - boot-arg smtw_awdl=0 可整体关闭（回到 Unsupported 行为）
 *  - boot-arg smtw_awdl_cap=0x?? 改能力位掩码（默认 0x08，假设 capabilities[6] bit3 是 AWDL）
 * 诊断键：
 *  - SP40Awdl    探针模式（1=生效）
 *  - SP41VifCreate  setVIRTUAL_IF_CREATE 调用次数
 *  - SP42VifRole  最近一次 VIF 角色请求值
 *  - SP43CapB6    getCARD_CAPABILITIES 写出的 capabilities[6]
 *  - SP44AwdlCmd  AWDL 命令位图（bit0=RSDB_CAPS, bit1=FORCED_ROAM, bit2=ENABLE_ROAMING）
 * 判读：SP41 一直为 0 → 请求卡在 WCL IOUC 门（sendIOUCToWcl），与驱动虚函数无关。
 */
#include <pexpert/pexpert.h>

bool mwx_awdl_probe(uint32_t *capMask)
{
    static int      parsed = -1;    /* -1 = 未解析 boot-arg */
    static uint32_t cap = 0x08;

    if (parsed < 0) {
        int mode = 1;
        uint32_t c = 0x08;
        if (PE_parse_boot_argn("smtw_awdl", &mode, sizeof(mode)))
            mode = !!mode;
        else
            mode = 1;
        (void)PE_parse_boot_argn("smtw_awdl_cap", &c, sizeof(c));
        parsed = mode;
        cap = c;
        XYLog("[AWDL] probe mode=%d capMask=0x%x\n", parsed, cap);
    }
    if (capMask)
        *capMask = cap;
    return parsed != 0;
}

IOReturn AirportItlwmSkywalkInterface::
setVIRTUAL_IF_CREATE(apple80211_virt_if_create_data *data)
{
    if (!mwx_awdl_probe(nullptr) || data == nullptr)
        return kIOReturnUnsupported;

    sp41VifCreate++;
    sp42VifRole = data->role;
    setProperty("SP41VifCreate", (UInt64)sp41VifCreate, 32);
    setProperty("SP42VifRole", (UInt64)sp42VifRole, 32);
    XYLog("[AWDL] VIRTUAL_IF_CREATE #%u role=%u mac=%02x:%02x:%02x:%02x:%02x:%02x bsd=%.*s\n",
          sp41VifCreate, data->role,
          data->mac[0], data->mac[1], data->mac[2],
          data->mac[3], data->mac[4], data->mac[5],
          (int)sizeof(data->bsd_name), (const char *)data->bsd_name);
    /*
     * 0.4.87：bsd_name 是驱动必须回填的**输出**字段。
     *
     * 0.4.86 的现场数据说明了问题：
     *   SP53BsdIoctl = 0   （Apple 侧调用成功）
     *   SP54BsdName  = 空  （我们什么都没填）
     *   SP58BsdStage = 4   （自己去 attach 三种组合全失败）
     *   airportd 每 2 秒报 "Failed to match cached interface (role=awdl)"
     * 也就是说：Apple 拿到空名字 → 不创建任何 BSD 接口 → 角色表里没有 awdl
     * → airportd 永远匹配不上。之前一直以为是"驱动得自己建"，方向搞反了。
     *
     * 现在按头文件语义把名字填回去，让 Apple 自己创建并命名 awdl0。
     */
    setProperty("SP55BsdPre", (UInt64)(data->bsd_name[0] ? 1 : 0), 8);
    if (data->bsd_name[0] == 0) {
        const char *want = "awdl0";
        size_t n = strlen(want);
        if (n >= IFNAMSIZ)
            n = IFNAMSIZ - 1;
        memcpy(data->bsd_name, want, n);
        data->bsd_name[n] = 0;
    }
    setProperty("SP54BsdName", (const char *)data->bsd_name);

    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
getAWDL_RSDB_CAPS(apple80211_rsdb_capability *data)
{
    if (!mwx_awdl_probe(nullptr) || data == nullptr)
        return kIOReturnUnsupported;
    sp44AwdlCmds |= 1 << 0;
    setProperty("SP44AwdlCmds", (UInt64)sp44AwdlCmds, 32);
    XYLog("[AWDL] getAWDL_RSDB_CAPS（结构体布局未知，不回填，只接受）\n");
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setAWDL_FORCED_ROAM_CONFIG(apple80211_awdl_forced_roam_config *data)
{
    if (!mwx_awdl_probe(nullptr))
        return kIOReturnUnsupported;
    sp44AwdlCmds |= 1 << 1;
    setProperty("SP44AwdlCmds", (UInt64)sp44AwdlCmds, 32);
    XYLog("[AWDL] setAWDL_FORCED_ROAM_CONFIG（接受，忽略内容）\n");
    return kIOReturnSuccess;
}

IOReturn AirportItlwmSkywalkInterface::
setAWDL_ENABLE_ROAMING(void *data)
{
    if (!mwx_awdl_probe(nullptr))
        return kIOReturnUnsupported;
    sp44AwdlCmds |= 1 << 2;
    setProperty("SP44AwdlCmds", (UInt64)sp44AwdlCmds, 32);
    XYLog("[AWDL] setAWDL_ENABLE_ROAMING（接受，忽略内容）\n");
    return kIOReturnSuccess;
}
#endif /* AIRPORT_WCL */
