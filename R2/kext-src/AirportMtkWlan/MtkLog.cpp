//
//  MtkLog.cpp
//  AirportMtkWlan
//
//  In-memory driver log, as in SimpleMtkWlan.cpp: every XYLog/printf from
//  the MediaTek HAL, net80211 and the AirportItlwm layer goes through
//  smtw_log() (IOLog plus a copy), and the copy is published as the
//  "SimpleMtkWlanLog" property of the PCI device so it can be read with
//  ioreg (tools/mtklog.sh) when IOLog output is not visible.
//

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <net/kpi_interface.h>
#include <kern/clock.h>
#include <stdarg.h>

#define SMTW_LOG_SIZE 131072
static char gSmtwLog[SMTW_LOG_SIZE];

/* 0.5.49：lladdr 纠偏账本（定义在此，publisher 与 SimpleMtkWlanMac 共用）。 */
extern uint8_t mtk_mac_hw[6];

/* 0.5.55：MacAddressAgent 内部状态探针（实现在 AirportItlwmSkywalkInterface.cpp）。 */
extern "C" void mtk_agent_probe(unsigned long *out);
unsigned long mtk_mac_fix;
static unsigned long mtk_mac_fix_fail;
static unsigned long mtk_mac_fix_last_err;
static unsigned gSmtwLogPos;      /* 原子追加游标 */
static unsigned gSmtwLogHigh;     /* 已写入的最高水位（发布用） */
static unsigned gSmtwLogWraps;    /* 绕回次数 */
static IOSimpleLock *gSmtwLogLock;/* 0.5.03 起不再使用，保留符号 */

/*
 * 0.4.94：启动快照。
 *
 * gSmtwLog 是环形缓冲，"保留最新一半"意味着 attach / ifattach /
 * ieee80211_channel_init 这些启动期证据会被后面的 qf:enter 刷屏冲掉 ——
 * 实测 6 分钟就绕回一次，读到的日志开头是半行，早期诊断全丢。
 * 这里再留一份只写一次的缓冲：写满就停止写入，永不覆盖。
 * 启动期前 32 KB 因此可以在任意时刻取回。
 */
static char gSmtwBootLog[32768];
static unsigned gSmtwBootLogPos;
static unsigned gSmtwBootLogHigh;

/*
 * 0.4.98：接口侧通道探针。
 *
 * 教训：AirportItlwmSkywalkInterface 这个对象没有自己的 IORegistry 节点，
 * 在它上面 setProperty 全部读不到（0.4.97 的 SPL_W120 就是这么“消失”的），
 * 由此得出的“legacy 通道从未被调用”结论不可信。
 * 所以接口侧的观测点一律写全局变量，由 1 秒定时器统一发布到 PCI 设备上。
 */
extern "C" {
unsigned long mtk_p_stage;      /* init 走到了第几步 */
uintptr_t     mtk_p_glue;       /* this+0x120 */
uintptr_t     mtk_p_gd8;        /* *(glue+0xd8)  27 的 WCL 派发对象 */
uintptr_t     mtk_p_gd8vt;      /* *(gd8) 它的虚表 */
uintptr_t     mtk_p_gd8_after;  /* 0.5.20：setPOWER 那一刻 *(glue+0xd8) */
uintptr_t     mtk_p_glue4[4];   /* glue+0xc0..0xdf 原始 4 个 qword */
/*
 * 0.5.36：driver→27 事件入口取证。
 * IO80211Controller::postMessage(iface,msg,payload,len,flag) 编译出来是
 *     glue = *(this+0x120);  ctl = *(glue+0xb18);  fn = ((void**)ctl)[0x120/8];
 *     fn(ctl, iface, msg, payload, len, flag);
 * 26 和 27 的这段代码一模一样（27 只是多了个 ctl==NULL 就直接返回的判断）。
 * 把 ctl / ctl.vt / fn 三个地址打出来，减掉内核 slide 就能在 BootKernelExtensions.kc
 * 里反查到确切符号，从而知道 27 把我们的 0xC9 信标交给了谁、又在哪一步丢的。
 */
uintptr_t     mtk_p_wcl18;      /* *(glue+0xb18) 27 的 WCL 事件对象 */
uintptr_t     mtk_p_wcl18vt;    /* *(ctl) 它的虚表 */
uintptr_t     mtk_p_wclfn;      /* *(vt+0x120) 真正的分派函数 */
uintptr_t     mtk_p_wclfn2;     /* *(vt+0x128) Sync 版本作对照 */
uintptr_t     mtk_p_ifself;     /* 我们自己的 interface 对象（postMessage 的 iface 实参） */
unsigned long mtk_p_cbss_seen;  /* 0.5.71：调用 setCurrentApAddress 的次数 */
unsigned long mtk_p_ioctl;      /* apple80211_ioctl 调用次数 */
unsigned long mtk_p_ioctl_cmd;  /* 最后一次 cmd */
unsigned long mtk_p_skw1, mtk_p_skw1_cmd, mtk_p_skw1_req, mtk_p_skw1_ret;
unsigned long mtk_p_skw2, mtk_p_skw2_cmd, mtk_p_skw2_req, mtk_p_skw2_ret;
unsigned long mtk_p_ioc254;     /* 任何入口收到 254 的次数（按位记录来源） */
unsigned long mtk_p_ioc254_src; /* bit0=legacy  bit1=skw1  bit2=skw2 */
unsigned long mtk_p_vtend;      /* 虚表里第一个“不像代码指针”的槽号 */
unsigned long mtk_p_vtend_val;  /* 那个槽的原值 */
unsigned long mtk_p_vtraw[8];   /* 槽 500..507 原值 */

/*
 * 0.5.37：把 27 内部“驱动→WCL”这条链的每一环都量出来。
 *
 * 静态读出来的完整链路（27.2）：
 *   IO80211Controller::postMessage(ctrl, iface, msg, data, len, sync)
 *      ctl = *(ctrl+0x120)->[0xb18]          邮局 IO80211PostOffice，start 里建
 *      if (!ctl) return;                     ← 空就直接静默返回
 *      ctl->vt[0x120](ctl, iface, msg, data, len, sync)   = sendMail
 *   IO80211PostOffice::deliverMessage -> iface->vt[0x360](msg,data,len,sync)
 *      = IO80211InfraInterface::postMessage
 *   postMessage 只内联处理 0x91..0xC6 / 0xE0..0xE9 / 0x7E，其余走公共尾巴：
 *      if (!*(iface+0x120)->[0x28]) 跳过
 *      else if (inter->vt[0x298](msg,data,len)) ...   (拦截器)
 *      -> iface->vt[0x362] = IO80211SkywalkInterface::reportDataPathEvents
 *   reportDataPathEvents 走工作队列 -> reportDataPathEventsGated：
 *      if (inter = *(iface+0x120)->[0x28])
 *          if (!inter->vt[0x298](msg,data,len)) return;
 *      postMessageInternal -> *(iface+0x120)->[0xd8] = IO80211Glue
 *          -> IO80211Glue::routeEventToWcl(msg, data, len)
 *   routeEventToWcl：
 *      state = *(glue+0x18)
 *      if (!(state->[0x38] & 1)) return;      ← 未就绪直接丢
 *      addEventToPendingQueue(...)  (链在 state+0x20 处)
 *      signalWorkAvailable
 *
 * 所以只要量这 4 个数就能定位丢在哪一环：
 *   c38  = *(midIf+0x38)        非 0 说明 IO80211SkywalkInterface::start 跑过
 *   po   = *(midCtrl+0xb18)     邮局；=0 就是 postMessage 第一句就返回
 *   rdy  = state->[0x38]&1      glue 就绪位；=0 就是 routeEventToWcl 丢
 *   qlen = state+0x20 链表长度  很大 = 排队了但没人消费（工作队列没跑）
 */
uintptr_t     mtk_p_mid;        /* *(iface+0x120) */
uintptr_t     mtk_p_mid30;      /* *(mid+0x30) start 里存的 controller */
uintptr_t     mtk_p_mid38;      /* *(mid+0x38) start 里存的 ctrl->vt[0xc68]() */
uintptr_t     mtk_p_mid28;      /* *(mid+0x28) 事件拦截器 */
uintptr_t     mtk_p_mid28fn;    /* interceptor->vt[0x298] */
uintptr_t     mtk_p_po;         /* *(midCtrl+0xb18) 邮局 */
uintptr_t     mtk_p_postate;    /* *(glue+0x18) */
long          mtk_p_pordy;      /* state->[0x38] & 1  (-1 = 读不到) */
unsigned long mtk_p_poq;        /* 待投递队列长度 */
unsigned long mtk_p_poq_err;    /* 链表遍历异常次数 */

/*
 * 0.4.99：闸门探针。
 *
 * 27 的 loadHwChannels：
 *   routeIoctlToWcl(iface, magic, 254, iface->[0x128]+0x2978, 0x12d8)
 *     -> 未接管就返回哨兵 0xe082280f
 *   if (哨兵) 走回退 thunk：
 *        if ([vt+0xcf8](254)) return;        <-- 这里被挡住，参数就是命令号
 *        if (!getProperty(iface, "…")) return 0xe082280e;
 *        tailcall [vt+0xfb8](iface, buf);    <-- 槽 503，真正填信道表
 * 我们要知道到底卡在第几步，所以把 415 换成会放行 254 的钩子、
 * 把 503/504/505 换成安全桩（原来是野指针），每步都记账。
 */
unsigned long mtk_p_gate;        /* 闸门钩子调用次数 */
unsigned long mtk_p_gate254;     /* 其中 cmd==254 的次数 */
unsigned long mtk_p_gate_last;   /* 最后一次 cmd */
unsigned long mtk_p_gate_orig;   /* 254 时原函数的返回值 */
/*
 * 0.5.23：闸门位图。0.5.22 只记了 last，看到 gate=172 也说不清 27 到底
 * 有没有拿命令 27（SUPPORTED_CHANNELS）来过闸。这里把 cmd<64 的命中
 * 按位记下来：bit27 置位 = 我们的 isCommandProhibited 确实被这条请求
 * 调到过，那 sup=0 就只能是 cast 之后掉进了别处。
 */
unsigned long mtk_p_gate_bits;   /* bit n = 命令号 n 来过闸 */
/*
 * 0.5.33：闸门命令号直方图。
 *
 * 只知道"闸门被调了 510 次"没用，要知道 27 到底拿了哪些命令号来过闸 ——
 * 如果里面有扫描/关联对应的 legacy 命令，那 27 其实一直在走 ioctl 老路，
 * 只是被 isCommandProhibited 挡掉或者我们没实现；如果没有，就说明它只走
 * WCL 虚函数那条路。256 格够放 0..255 全部命令号。
 */
unsigned long mtk_gate_hits[256];
/*
 * 0.6.3：0x1b1 专用计数。
 *
 * 直方图只有 256 格（0..255），而 WCL 的 BSS_INFO 命令号是 0x1b1 = 433，
 * 恰好落在表外 —— 也就是说"Apple 到底有没有把 0x1b1 路由到我们这个对象"
 * 这件事，之前的账本根本记不到（只能靠 last 偶然停在 433）。
 * 这一格就是用来回答它的：g433>0 说明 415 闸门在 cmd=433 上被真的调到过，
 * 即 handler 拿到的 this 就是我们的对象；g433=0 则说明这条命令压根没到。
 */
unsigned long mtk_gate_433;
/* 0.6.4：433 这张账的细节。两个槽按"调用者返回地址不同"去重，用来区分
 * 0x1b1 handler（返回地址 0x1f6aaec）和 legacy ioctl 路径。 */
unsigned long mtk_gate_433_self[2];
unsigned long mtk_gate_433_vt[2];
unsigned long mtk_gate_433_ra[2];
int           mtk_gate_433_n;
unsigned long mtk_gate_433_mc;   /* 我们元类链上叫 IO80211InfraProtocol 的那个 */
unsigned long mtk_gate_433_gm;   /* &IO80211InfraProtocol::gMetaClass（Apple 的） */

/*
 * 0.5.28：Unsupported 覆写命中探针。bit n = 头文件第 n 行的那个覆写被调过；
 * last 是最近 12 次命中的行号（先进先出）。行号→函数名用 grep 回查。
 */
unsigned long mtk_sv_bits[16];
unsigned long mtk_sv_last[12];
unsigned long mtk_sv_n;
/* 0.5.29：全槽位追踪武器化的槽数（0=未启用） */
unsigned long mtk_p_vttrace;
unsigned long mtk_p_wcl_detach;  /* 0.5.23：摘掉 WCL 派发对象的次数 */
/* 0.5.24：虚表对位 / 元类链 / 活体 WCL 采样 */
uintptr_t     mtk_p_vt415;
uintptr_t     mtk_p_vt484;
uintptr_t     mtk_p_vt503;
char          mtk_p_mchain[192];
unsigned long mtk_p_wcl_live;    /* 复查时 *(glue+0xd8) 非空的次数 */
unsigned long mtk_p_wcl_bad;     /* 复查时 glue 不像内核指针的次数 */
uintptr_t     mtk_p_vt484fix;    /* 0.5.24：补进槽 484 的函数地址 */
uintptr_t     mtk_p_vt_hdr0;     /* 0.5.25：vptr[-2]（应为 0 或 offset_to_top） */
uintptr_t     mtk_p_vt_ti;       /* 0.5.25：vptr[-1]（应为 IO80211 的 type_info） */
unsigned long mtk_p_s503;        /* 槽 503 被调用次数 */
uintptr_t     mtk_p_s503buf;     /* 槽 503 收到的缓冲区指针（= iface->[0x128]+0x2978） */
unsigned long mtk_p_s503_head[8];/* 该缓冲区前 64 字节（看 27 是否会自己填） */
unsigned long mtk_p_prop_mask;   /* 候选属性名命中位图 */
unsigned long mtk_p_vtswap;      /* 1 = 已换成私有虚表 */
unsigned long mtk_p_vtlen;       /* 私有表里拷贝了多少个原槽位 */

/*
 * 0.5.05：解析 thunk 里那句 getProperty(iface, "<key>") 的 key。
 *
 * 反汇编 0xffffff8001f68c62（命令 254 的回退 thunk）：
 *   leaq 0x254253(%rip),%rsi   -> 静态地址 0xffffff80021bcee0
 *   movq %r14,%rdi             ; iface
 *   callq getProperty
 *   testq %rax,%rax / je 返回 0xe082280e
 * 254/255/256/257 四个 thunk 用的是同一个地址，所以这是**一个**属性开关。
 * 该页在磁盘 KC 里是零页，只能运行时读：靠 vm_kernel_slide 换算。
 */
unsigned long mtk_p_keyaddr;     /* 实际读取地址 */
unsigned long mtk_p_keyderef;    /* 0.5.11：key 槽 +8 的堆指针（疑似 OSSymbol 串） */
char          mtk_p_key[96];     /* cmd 254..257 共用的 key */
char          mtk_p_key_alt1[96];/* cmd 106 的 key */
char          mtk_p_key_alt2[96];/* key 槽前 32 字节十六进制 */
char          mtk_p_keystr[128]; /* 0.5.11：key 槽本体里扫出的可打印串 */
char          mtk_p_keydstr[128];/* 0.5.11：key 槽 +8 指针处扫出的可打印串 */
char          mtk_p_keysig[64];  /* 指纹自检结果 */
unsigned long mtk_p_keyset;      /* 1 = 已按该名字 setProperty */

/*
 * 0.5.34：两个高层配置入口的负载。
 *
 * 27 点连接之后，驱动这边 assoc/join 全是 0 —— 关联请求根本没下来。
 * 而 setSET_PROPERTY / setOS_FEATURE_FLAGS 这两格以前是"记个行号 + 返回
 * Unsupported"。它们正是 27 用来下发"能力/属性"的通用口子：如果 27 把
 * 连接参数塞在这里，我们回 Unsupported 就等于把连接掐死在门口。
 * 现在：抓前 0x40 字节 + 返回成功，用 SimpleMtkWlanEv 读回来。
 */
unsigned long mtk_setprop_n;
unsigned char mtk_setprop_raw[0x40];
unsigned long mtk_feat_n;
unsigned char mtk_feat_raw[0x40];
unsigned long mtk_p_gd8_live;    /* 发布时采样到的 *(midIf+0xd8) */
}

extern "C" void
mtk_setprop_hit(const void *p)
{
    ++mtk_setprop_n;
    if (p != NULL)
        memcpy(mtk_setprop_raw, p, sizeof(mtk_setprop_raw));
    else
        memset(mtk_setprop_raw, 0, sizeof(mtk_setprop_raw));
}

extern "C" void
mtk_feat_hit(const void *p)
{
    ++mtk_feat_n;
    if (p != NULL)
        memcpy(mtk_feat_raw, p, sizeof(mtk_feat_raw));
    else
        memset(mtk_feat_raw, 0, sizeof(mtk_feat_raw));
}

/*
 * 0.4.94：信道链路计数器，作为属性发布。
 * 日志会被冲掉，属性不会 —— "这个虚函数到底有没有被 27 调到" 靠它判断。
 */
extern "C" {
unsigned long mtk_ch_sup_calls;
unsigned long mtk_ch_sup_null;
unsigned long mtk_ch_sup_num_last;
unsigned long mtk_ch_ctry_calls;
unsigned long mtk_ch_ctry_null;
unsigned long mtk_ch_info_calls;
unsigned long mtk_ch_valid_calls;
unsigned long mtk_ch_valid_last;
unsigned long mtk_ch_copy_calls;
unsigned long mtk_ch_copy_last;
unsigned long mtk_ch_wcl_calls;
unsigned long mtk_ch_wcl_last;
/*
 * 0.5.27：扫描链路计数器。
 * 27 的 SCAN 走哪条路（legacy 虚函数 setSCAN_REQ / WCL case 0 / 自己内部）
 * 一直是黑的。这三个数一摆出来就能定性：
 *   sset  =0 且 c0=0  → 两条路都没走，27 用的是它自己的 ScanManager
 *   sget  =0          → getSCAN_RESULT 一次没被调，结果为空与它无关
 *   sget  >0 且 sgend=0 → 被调了但一条都没发出去（fNextNodeToSend 卡在"结束"态）
 */
unsigned long mtk_p_scan_set_calls;
unsigned long mtk_p_scan_set_type;
unsigned long mtk_p_scan_get_calls;
unsigned long mtk_p_scan_get_rc;
unsigned long mtk_p_scan_get_sent;
unsigned long mtk_ch_avail;
unsigned long mtk_ch_active;

/*
 * 0.5.14：接口/控制器入口账本（发布为 SimpleMtkWlanRule）。
 *
 * 目的：0.5.13 之后 27 已经能取到 41 个信道（SimpleMtkWlanChan wcl=1
 * wcllast=41），但始终不发扫描。airportd 在内核日志里每两秒只问
 * SSID / BSSID / VIRTUAL_IF_ROLE，说明它还在"这块接口能不能用"的判定里。
 * 这里按入口记次数与最后一次的返回值，重启后一眼能看出：
 *   ssid / bssid 有没有被问（问了却回 6，就是"未关联"路径被当成了失败）
 *   vifrole 有没有被问（原来落空桩，回 unsupported）
 *   getpower / setpower 的返回与 power_state 到底是不是 0
 */
unsigned long mtk_p_rule_hits[16];
unsigned long mtk_p_rule_last[16];
unsigned long mtk_p_power_reqs;
unsigned long mtk_p_power_state;
unsigned long mtk_p_power_last;
}

/* 0.5.14 入口账本的下标。AirportItlwmV2.cpp 里也用到，必须一致。 */
enum {
    MTK_P_RULE_GETPOWER = 0,
    MTK_P_RULE_OPMODE   = 1,
    MTK_P_RULE_SSID     = 2,
    MTK_P_RULE_BSSID    = 3,
    MTK_P_RULE_VIFROLE  = 4
};

/*
 * 0.5.02：日志路径分段静音开关。
 *
 * 现象：整机硬冻结（鼠标不动、无 panic、无栈），开机 5~6 分钟后必中，
 *       与版本无关（0.4.97 / 0.4.98 / 0.5.01 全中）。mtknopub=1 也照卡。
 * 怀疑：smtw_log() 这条路径 —— 每个日志行都要 IOLog（走 msgbuf）+ 禁中断
 *       memcpy，而 HAL 的扫描/信标路径每秒调用几十次。a2x 转译层下
 *       IOLog 与 IOSimpleLockLockDisableInterrupt 的组合可能是死锁点。
 * 所以拆两个开关，一次重启定位：
 *   mtknolog=1  -> smtw_log 直接返回，IOLog 和缓冲全不做
 *   mtknoiol=1  -> 只跳过 IOLog，保留内存缓冲（日志仍可用 ioreg 取）
 */
static int  gSmtwNoLog;         /* mtknolog=1 */
static int  gSmtwIOLogOn;       /* mtkiol=1 才往内核控制台打，默认不打 */
static bool gSmtwKnobsInited;

static void smtw_log_read_knobs(void)
{
    gSmtwKnobsInited = true;
    int v = 0;
    if (PE_parse_boot_argn("mtknolog", &v, sizeof(v)) && v)
        gSmtwNoLog = 1;
    v = 0;
    if (PE_parse_boot_argn("mtkiol", &v, sizeof(v)) && v)
        gSmtwIOLogOn = 1;
    if (gSmtwNoLog)
        IOLog("SimpleMtkWlan: smtw_log silenced by mtknolog=1\n");
    else if (gSmtwIOLogOn)
        IOLog("SimpleMtkWlan: IOLog enabled by mtkiol=1 (lock-free buffer)\n");
}

void smtw_log_init(void)
{
    if (gSmtwLogLock == NULL)
        gSmtwLogLock = IOSimpleLockAlloc();
    gSmtwBootLogPos = 0;
    gSmtwBootLogHigh = 0;
    gSmtwBootLog[0] = '\0';
    if (!gSmtwKnobsInited)
        smtw_log_read_knobs();
}

/*
 * 0.5.03：无锁日志。
 *
 * 0.5.02 实测：mtknolog=1（整条日志路径关掉）→ 开机 9 分钟不卡；
 * 之前每次都是 5~6 分钟冻结，而 gSmtwLog 恰好 6 分钟绕回一次。
 * 所以嫌疑落在旧实现的写路径上：IOSimpleLockLockDisableInterrupt +
 * 64KB memmove + 每行一次 IOLog。
 *
 * 现在：不做关中断、不做 memmove、不加锁 —— 只用一条原子自增抢位置，
 * 每行最多 400 字节 memcpy；写满就整体回到 0 重来（丢掉上一轮）。
 * IOLog 默认关闭，需要看内核控制台时加 boot-arg mtkiol=1。
 */
extern "C" void smtw_log(const char *fmt, ...)
{
    if (!gSmtwKnobsInited)
        smtw_log_read_knobs();
    if (gSmtwNoLog)
        return;

    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    size_t slen = strlen(line);
    if (slen == 0)
        return;
    if (slen > 400)
        slen = 400;
    unsigned len = (unsigned)slen;

    if (gSmtwIOLogOn)
        IOLog("%s", line);

    /* 主缓冲：原子追加，满则整体重置 */
    unsigned pos = __sync_fetch_and_add((unsigned *)&gSmtwLogPos, len);
    if (pos + len >= SMTW_LOG_SIZE - 1) {
        __sync_lock_test_and_set((unsigned *)&gSmtwLogPos, 0);
        __sync_lock_test_and_set((unsigned *)&gSmtwLogHigh, 0);
        __sync_fetch_and_add((unsigned *)&gSmtwLogWraps, 1);
        pos = __sync_fetch_and_add((unsigned *)&gSmtwLogPos, len);
        if (pos + len >= SMTW_LOG_SIZE - 1   /* 并发抢位置抢飞了，本轮丢弃 */
            || pos < gSmtwLogHigh) {
            return;
        }
    }
    memcpy(gSmtwLog + pos, line, len);
    gSmtwLog[pos + len] = '\0';
    {
        unsigned end = pos + len;
        unsigned high = gSmtwLogHigh;
        while (end > high &&
               !__sync_bool_compare_and_swap((unsigned *)&gSmtwLogHigh, high, end))
            high = gSmtwLogHigh;
    }

    /* 启动快照：写满即止，永不覆盖 */
    {
        unsigned bpos = __sync_fetch_and_add((unsigned *)&gSmtwBootLogPos, len);
        if (bpos + len < sizeof(gSmtwBootLog) - 1) {
            memcpy(gSmtwBootLog + bpos, line, len);
            gSmtwBootLog[bpos + len] = '\0';
            unsigned bend = bpos + len;
            unsigned bhigh = gSmtwBootLogHigh;
            while (bend > bhigh &&
                   !__sync_bool_compare_and_swap((unsigned *)&gSmtwBootLogHigh, bhigh, bend))
                bhigh = gSmtwBootLogHigh;
        }
    }
}

/* 0.5.09：属性查询账本，实现在 AirportItlwmSkywalkInterface.cpp */
extern "C" int mtk_prop_dump(char *out, int cap);

/*
 * 0.6.43：读 27.2「驱动 → WCL」链的取值助手（P0 探针用）。
 *
 * 这段链在 0.6.42 里被读错过一次：当时把 *(iface+0x120) 直接当成 glue，
 * 于是 glue+0x18 取到的是 OSString 正文（"com.appl..." = 0x6c7070612e6d6f63），
 * 交接文档据此写「这条链已推翻」。其实错的只是取址，见下面的说明。
 *
 * 两道检查：
 *   mtk_kptr_ok  —— 内核态规范地址（高 16 位 0xffff）且 8 字节对齐；
 *   mtk_obj_ok   —— 再加一条：首字（vtable）也必须落在内核地址段。
 * 只有 vtable 检查也过的指针才允许解引用；普通 struct（如 state）只要求
 * 第一道，避免把非 OSObject 误判掉。
 */
static inline bool mtk_kptr_ok(const void *p)
{
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    return v >= 0xffffff8000000000ULL && v < 0xffffffff00000000ULL
        && (v & 7u) == 0;
}

static inline bool mtk_obj_ok(const void *p)
{
    if (!mtk_kptr_ok(p))
        return false;
    return mtk_kptr_ok(*reinterpret_cast<const void *const *>(p));
}

static inline uintptr_t mtk_kq(uintptr_t base, unsigned off)
{
    return *reinterpret_cast<const uintptr_t *>(
        reinterpret_cast<const uint8_t *>(base) + off);
}

/*
 * 0.5.01：把发布拆成"大块"和"小块"。
 *
 * 事故：0.5.00 以前 Publisher 每秒调一次 smtw_log_publish()，每次
 *   IOMalloc(128KB) + 禁中断 memcpy(128KB) + OSString(128KB)
 *   + IOMalloc(32KB) + 再来一遍 + setProperty() 覆盖同名属性
 * 相当于每秒在 IORegistry 里搬 320 KB，还全程关中断。
 * 表现：开机 2~6 分钟内必卡死（13:13/13:20/13:23/13:25/13:31 五次启动全中），
 *       把 kext 的 Enabled 关掉后同机连跑 15 分钟以上毫无异常。
 *
 * 现在：小块（计数器，<1KB）每 5 秒发；大块（日志正文/启动快照）
 * 只在启动后第 20 秒发一次、以及 stop() 时发最后一次。
 * 另加 boot-arg mtknopub=1 可把整个发布器关掉。
 */
static void smtw_log_publish_impl(IOService *target, bool big)
{
    if (target == NULL || gSmtwLogLock == NULL)
        return;
    /* 关机/终止过程中设备可能已经 inactive，不要再碰它的属性表 */
    if (target->isInactive())
        return;

    if (big) {
    /* 0.5.03：不再关中断取快照。读水位后按水位拷贝，允许尾部被并发截断。 */
    unsigned lhigh = gSmtwLogHigh;
    if (lhigh > SMTW_LOG_SIZE - 1)
        lhigh = SMTW_LOG_SIZE - 1;
    char *copy = (char *)IOMalloc(lhigh + 1);
    if (copy == NULL)
        return;
    memcpy(copy, gSmtwLog, lhigh);
    copy[lhigh] = '\0';
    OSString *str = OSString::withCString(copy);
    IOFree(copy, lhigh + 1);
    if (str) {
        target->setProperty("SimpleMtkWlanLog", str);
        str->release();
    }

    /* 启动快照（写满即止的那份），用于取回 attach / ifattach 期证据 */
    {
        unsigned bhigh = gSmtwBootLogHigh;
        if (bhigh > sizeof(gSmtwBootLog) - 1)
            bhigh = sizeof(gSmtwBootLog) - 1;
        char *boot = (char *)IOMalloc(bhigh + 1);
        if (boot != NULL) {
            memcpy(boot, gSmtwBootLog, bhigh);
            boot[bhigh] = '\0';
            OSString *bstr = OSString::withCString(boot);
            IOFree(boot, bhigh + 1);
            if (bstr) {
                target->setProperty("SimpleMtkWlanBoot", bstr);
                bstr->release();
            }
        }
    }
    }   /* end if (big) */

    /*
     * 0.4.98：接口侧探针（接口对象不在 IORegistry 里，只能借 PCI 设备发布）。
     * stage: 0=init 没进 1=InfraInterface 2=硬件 MAC 3=Skywalk 4=initWCL 5=探针完
     * gd8:   27 的 WCL 派发对象；非 0 才会把 ioctl 抢先接走（routeIoctlToWcl）
     * ioctl  : 27 若还在走 legacy controller 通道，这里会有计数
     * skw1/2 : 27 若走 Skywalk 请求通道，这里会有计数与最后 cmd
     */
    {
        char pbuf[512];
        snprintf(pbuf, sizeof(pbuf),
            "stage=%lu glue=0x%lx gd8=0x%lx gd8vt=0x%lx gd8a=0x%lx "
            "glue_c0=0x%lx c8=0x%lx d0=0x%lx d8=0x%lx "
            "ioctl=%lu ioctlcmd=%lu "
            "skw1=%lu skw1cmd=%lu skw1req=%lu skw1ret=0x%lx "
            "skw2=%lu skw2cmd=%lu skw2req=%lu skw2ret=0x%lx "
            "c254=%lu c254src=%lu wcloff=%lu vtend=%lu vtendval=0x%lx "
            "vt500=0x%lx vt501=0x%lx vt502=0x%lx vt503=0x%lx "
            "vt504=0x%lx vt505=0x%lx vt506=0x%lx vt507=0x%lx",
            mtk_p_stage, (unsigned long)mtk_p_glue, (unsigned long)mtk_p_gd8,
            (unsigned long)mtk_p_gd8vt, (unsigned long)mtk_p_gd8_after,
            (unsigned long)mtk_p_glue4[0], (unsigned long)mtk_p_glue4[1],
            (unsigned long)mtk_p_glue4[2], (unsigned long)mtk_p_glue4[3],
            mtk_p_ioctl, mtk_p_ioctl_cmd,
            mtk_p_skw1, mtk_p_skw1_cmd, mtk_p_skw1_req, mtk_p_skw1_ret,
            mtk_p_skw2, mtk_p_skw2_cmd, mtk_p_skw2_req, mtk_p_skw2_ret,
            mtk_p_ioc254, mtk_p_ioc254_src, mtk_p_wcl_detach,
            mtk_p_vtend, (unsigned long)mtk_p_vtend_val,
            (unsigned long)mtk_p_vtraw[0], (unsigned long)mtk_p_vtraw[1],
            (unsigned long)mtk_p_vtraw[2], (unsigned long)mtk_p_vtraw[3],
            (unsigned long)mtk_p_vtraw[4], (unsigned long)mtk_p_vtraw[5],
            (unsigned long)mtk_p_vtraw[6], (unsigned long)mtk_p_vtraw[7]);
        OSString *pstr = OSString::withCString(pbuf);
        if (pstr) {
            target->setProperty("SimpleMtkWlanProbe", pstr);
            pstr->release();
        }
    }

    /*
     * 0.5.24：虚表对位 + 元类链 + 活体 WCL 采样。
     * 判定方法（配合 49-取证 的 kext 加载地址与 nm 偏移）：
     *   vt484 == kbase + getSUPPORTED_CHANNELS 偏移  -> 槽位对，问题在 cast；
     *   vt484 != 那个值                             -> 26/27 虚表错位，要换槽。
     * chain 里没有 IO80211InfraProtocol 就是 cast 失败。
     */
    {
        char vbuf[512];
        snprintf(vbuf, sizeof(vbuf),
            "vt415=0x%lx vt484=0x%lx vt503=0x%lx fix484=0x%lx "
            "hdr0=0x%lx ti=0x%lx "
            "wcllive=%lu wclbad=%lu chain=%s",
            (unsigned long)mtk_p_vt415, (unsigned long)mtk_p_vt484,
            (unsigned long)mtk_p_vt503, (unsigned long)mtk_p_vt484fix,
            (unsigned long)mtk_p_vt_hdr0, (unsigned long)mtk_p_vt_ti,
            mtk_p_wcl_live, mtk_p_wcl_bad, mtk_p_mchain);
        OSString *vstr = OSString::withCString(vbuf);
        if (vstr) {
            target->setProperty("SimpleMtkWlanVt", vstr);
            vstr->release();
        }
    }

    /*
     * 0.6.43：活体读 27.2 上真正的「驱动 → WCL」链路（P0 探针）。
     *
     * 0.6.42 的 SimpleMtkWlanRoute 把 iface+0x120 直接当成 glue，于是
     * glue+0x18 读到的是 OSString 正文（"com.appl..."），q20/q30 自然全是
     * 垃圾。交接文档因此写「这条链已推翻」—— 推错的只是取址，链本身成立。
     *
     * 27.2 实物（postMessageInternal@0xffffff8001ffd0ce）：
     *
     *     movq 0x120(%rdi), %rax      ; mid  = *(iface+0x120)
     *     movq 0xd8(%rax),  %r12      ; glue = *(mid+0xd8)   = IO80211Glue
     *     testq %r12,%r12
     *     sete  %al ; orb %r8b,%al ; jne 回落分支
     *                                 ; glue==0 或 sync==false → 不进 WCL
     *     callq routeEventToWcl       ; 0xffffff8001e91ab6
     *
     * routeEventToWcl（0xffffff8001e91ab6）：
     *
     *     rax = *(glue+0x18)          ; state
     *     movb 0x38(%rax), %cl
     *     testb $0x1, %cl ; je → return 0xE00002D8   ; 未就绪，第一句就丢
     *     ...
     *     state+0x20 / +0x28 是待处理事件链表的头 / 尾
     *
     * 判读（本探针唯一要回答的问题）：
     *   glue=0          → 27 没挂 WCL 派发对象，ScanResult 全部走回落分支，
     *                     Scan Cache 必然 0，改 WCL.cpp 的填充完全无效；
     *   glue!=0 gate=0  → 对象在但未就绪，事件丢在 routeEventToWcl 第一句，
     *                     统一日志对应 "routeEventToWcl: glue is not active,
     *                     dropping msg<201>"；
     *   gate=1          → 事件真的进了 WCL，问题在缓存核心（见
     *                     analysis/PHASE2-FINDINGS.md §1）。
     *
     * 安全约定：mid/glue 必须是 vtable 也像内核地址的对象才解引用；state
     * 只要求规范地址 + 对齐，另外要求它 +0x30 的锁指针同样合法（Apple 在
     * routeEventToWcl 里紧接着就锁它，不合法说明这一跳已经不可信，直接放弃）。
     * 全程单次对齐读，不遍历链表、不写任何内存。
     *
     * boot-arg mtkglue=0 可整体关掉本探针（默认开）。
     */
    {
        static int glueOn = -1;
        if (glueOn < 0) {
            int v = 1;
            glueOn = (PE_parse_boot_argn("mtkglue", &v, sizeof(v)) && v == 0) ? 0 : 1;
        }

        static unsigned long nSamples, nMid, nGlue, nGate, nBad;
        static unsigned long qMoves, lastHead, lastTail;
        unsigned long gateNow = 0, qHead = 0, qTail = 0;
        uintptr_t ifself = mtk_p_ifself;
        uintptr_t mid = 0, glue = 0, state = 0, post = 0, glueVt = 0;
        int stage = 0;

        if (glueOn) {
            ++nSamples;
            /* 0.6.43：mid 是**普通结构体**，首字不是 vtable —— 第一次实机就
             * 卡在这里（mid=0xffffff9648f34400 完全合法，却被 vtable 检查判死，
             * n=92 全是 bad）。所以 mid 只做规范地址+对齐，vtable 检查留给
             * glue（Apple 在 postMessageInternal 里对它 retain/release，是
             * 确定的 OSObject）。 */
            if (!mtk_kptr_ok(reinterpret_cast<const void *>(ifself))) {
                ++nBad; stage = 1;
            } else {
                mid = mtk_kq(ifself, 0x120);
                if (!mtk_kptr_ok(reinterpret_cast<const void *>(mid))) {
                    ++nBad; stage = 2;
                } else {
                    ++nMid;
                    /* mid+0xb18 是 postOffice（IO80211Controller::postMessage 的取法），
                     * 用它交叉验证 mid 确实是那个对象。 */
                    post = mtk_kq(mid, 0xb18);
                    glue = mtk_kq(mid, 0xd8);
                    if (mtk_kptr_ok(reinterpret_cast<const void *>(glue)))
                        glueVt = mtk_kq(glue, 0);
                    if (!mtk_kptr_ok(reinterpret_cast<const void *>(glue))) {
                        ++nBad; stage = 3;
                    } else {
                        ++nGlue;
                        state = mtk_kq(glue, 0x18);
                        if (!mtk_kptr_ok(reinterpret_cast<const void *>(state)) ||
                            !mtk_kptr_ok(reinterpret_cast<const void *>(
                                mtk_kq(state, 0x30)))) {
                            ++nBad; stage = 4; state = 0;
                        } else {
                            gateNow = mtk_kq(state, 0x38) & 1UL;
                            qHead = mtk_kq(state, 0x20);
                            qTail = mtk_kq(state, 0x28);
                            if (gateNow)
                                ++nGate;
                            if (qHead != lastHead || qTail != lastTail) {
                                lastHead = qHead;
                                lastTail = qTail;
                                ++qMoves;
                            }
                        }
                    }
                }
            }
        }

        char rbuf[420];
        snprintf(rbuf, sizeof(rbuf),
            "v=3 on=%d n=%lu mid=%lu glue=%lu gate=%lu qm=%lu bad=%lu stage=%d "
            "cur if=0x%lx mid=0x%lx po=0x%lx glue=0x%lx gvt=0x%lx st=0x%lx "
            "g=%lu qh=0x%lx qt=0x%lx",
            glueOn, nSamples, nMid, nGlue, nGate, qMoves, nBad, stage,
            (unsigned long)ifself, (unsigned long)mid, (unsigned long)post,
            (unsigned long)glue, (unsigned long)glueVt, (unsigned long)state,
            gateNow, (unsigned long)qHead, (unsigned long)qTail);
        OSString *rstr = OSString::withCString(rbuf);
        if (rstr) {
            target->setProperty("SimpleMtkWlanGlue", rstr);
            rstr->release();
        }

        /* 旧属性名留一个指路桩：凡是还读 Route 的脚本立刻能看到它已搬家。 */
        OSString *old = OSString::withCString(
            "v=2 moved to SimpleMtkWlanGlue (0.6.42 read the wrong object)");
        if (old) {
            target->setProperty("SimpleMtkWlanRoute", old);
            old->release();
        }
    }

    /*
     * 0.4.99：闸门探针。gate=0 且 s503=0 说明 27 连 loadHwChannels 都没走；
     * gate>0 且 s503=0 说明卡在 getProperty；s503>0 说明回退路径已经打通，
     * 接下来只要在槽 503 里按 27 的格式填信道表。
     */
    {
        static char gbuf[1600];
        int gp = 0;
        gp += snprintf(gbuf + gp, sizeof(gbuf) - gp,
            "gate=%lu gate254=%lu last=%lu orig=0x%lx bits=0x%lx "
            "s503=%lu buf=0x%lx vtswap=%lu vtlen=%lu propmask=0x%lx g433=%lu "
            "r0=0x%lx r1=0x%lx s0=0x%lx v0=0x%lx mc=0x%lx gm=0x%lx",
            mtk_p_gate, mtk_p_gate254, mtk_p_gate_last,
            (unsigned long)mtk_p_gate_orig, mtk_p_gate_bits,
            mtk_p_s503, (unsigned long)mtk_p_s503buf,
            mtk_p_vtswap, mtk_p_vtlen, mtk_p_prop_mask, mtk_gate_433,
            mtk_gate_433_ra[0], mtk_gate_433_ra[1],
            mtk_gate_433_self[0], mtk_gate_433_vt[0],
            mtk_gate_433_mc, mtk_gate_433_gm);
        /* 0.5.33：命令号直方图，只列命中过的 */
        gp += snprintf(gbuf + gp, sizeof(gbuf) - gp, " g=");
        for (int i = 0; i < 256 && gp < (int)sizeof(gbuf) - 24; ++i)
            if (mtk_gate_hits[i])
                gp += snprintf(gbuf + gp, sizeof(gbuf) - gp, "%d:%lu,",
                               i, mtk_gate_hits[i]);
        OSString *gstr = OSString::withCString(gbuf);
        if (gstr) {
            target->setProperty("SimpleMtkWlanGate", gstr);
            gstr->release();
        }
    }

    /* 0.5.36：driver→27 事件入口取证，见全局变量处的注释。 */
    {
        static char wbuf[512];
        int wp = 0;
        if (mtk_p_glue > 0xffffff0000000000UL) {
            uintptr_t ctl = *(volatile uintptr_t *)(mtk_p_glue + 0xb18);
            mtk_p_wcl18 = ctl;
            if (ctl > 0xffffff0000000000UL) {
                uintptr_t vt = *(volatile uintptr_t *)ctl;
                mtk_p_wcl18vt = vt;
                if (vt > 0xffffff0000000000UL) {
                    mtk_p_wclfn  = *(volatile uintptr_t *)(vt + 0x120);
                    mtk_p_wclfn2 = *(volatile uintptr_t *)(vt + 0x128);
                }
            }
        }
        wp += snprintf(wbuf + wp, sizeof(wbuf) - wp,
                       "glue=0x%lx self=0x%lx g18=0x%lx vt=0x%lx fn=0x%lx fn2=0x%lx",
                       (unsigned long)mtk_p_glue, (unsigned long)mtk_p_ifself,
                       (unsigned long)mtk_p_wcl18, (unsigned long)mtk_p_wcl18vt,
                       (unsigned long)mtk_p_wclfn, (unsigned long)mtk_p_wclfn2);
        OSString *wstr = OSString::withCString(wbuf);
        if (wstr) {
            target->setProperty("SimpleMtkWlanWcl2", wstr);
            wstr->release();
        }
    }

    /* 0.5.64：直读 27 的 WCL 命令分发表，确认 cmd 433(0x1b1) 到底有没有登记。
     *
     * 反汇编依据（io80211.bin 基址 0xffffff8001e80000 与 kextstat 里的
     * IO80211Family 装载地址完全相同 → slide=0，文件地址即运行地址）：
     *
     *   updateBss@0x1e898be
     *     malloc(0x844) → 0x1e87a32(self,0x1b1,1,0,0,buf,0x844)
     *       0x1e87a9a: rax = [wcl+0x18]   ← 通道对象
     *                  rdi = [rax+8]      ← 分派器
     *                  esi = [rax]        ← 通道号 (0..11)
     *       0x1e855e0 → 0x1e85568 取 word[ [rdi+0x10] + 8 + cmd*2 ] 当“通道掩码”
     *       掩码为 0 → 0x1e8555a 直接 return 0（成功），buf 一个字节都不写
     *     → memcmp(buf+0x29, 六个 0, 6)==0 → 0x1e89aff → "Bssid address is null"
     *
     * 所以只要把这张表的 433 项读出来，就能一次定性：是“27 不认这条命令”，
     * 还是“认了但处理函数没做事”。纯只读，不写任何 27 的数据。
     */
    {
        static char dbuf[384];
        uintptr_t chan = 0, disp = 0, tblA = 0, tblB = 0;
        unsigned m432 = 0xFFFF, m433 = 0xFFFF, m434 = 0xFFFF, m0 = 0xFFFF;
        unsigned long hlt = 0;
        if (mtk_p_glue > 0xffffff0000000000UL) {
            chan = *(volatile uintptr_t *)(mtk_p_glue + 0xb18);
            if (chan > 0xffffff0000000000UL && chan < 0xffffffc000000000UL) {
                disp = *(volatile uintptr_t *)(chan + 8);
                tblB = *(volatile uintptr_t *)(chan + 0x10);   /* 若 chan 本身就是分派器 */
                if (disp > 0xffffff0000000000UL && disp < 0xffffffc000000000UL)
                    tblA = *(volatile uintptr_t *)(disp + 0x10);
            }
            uintptr_t t = (tblA > 0xffffff0000000000UL && tblA < 0xffffffc000000000UL)
                          ? tblA : tblB;
            if (t > 0xffffff0000000000UL && t < 0xffffffc000000000UL) {
                m0   = *(volatile uint16_t *)(t + 8 + 0 * 2);
                m432 = *(volatile uint16_t *)(t + 8 + 432 * 2);
                m433 = *(volatile uint16_t *)(t + 8 + 433 * 2);
                m434 = *(volatile uint16_t *)(t + 8 + 434 * 2);
                /* 处理表：分派器 +0xbe8 起每项 0x18，[+8] 是函数指针 */
                hlt  = *(volatile unsigned long *)(t + 0xbf0);
            }
        }
        int dp = snprintf(dbuf, sizeof(dbuf),
                          "chan=0x%lx disp=0x%lx tblA=0x%lx tblB=0x%lx "
                          "m0=%u m432=%u m433=%u m434=%u h0=0x%lx",
                          (unsigned long)chan, (unsigned long)disp,
                          (unsigned long)tblA, (unsigned long)tblB,
                          m0, m432, m433, m434, hlt);
        if (dp > 0) {
            OSString *dstr = OSString::withCString(dbuf);
            if (dstr) {
                target->setProperty("SimpleMtkWlanDisp", dstr);
                dstr->release();
            }
        }
    }

    /* 0.5.65：按 27 的真实对象布局读「命令通道 → 客户端对象 → 槽 37」。
     *
     * 0.5.64 读 glue+0xb18 得到全 0，说明那个偏移根本不是通道对象 —— 反汇编
     * updateBss(0x1e898be) / LINK_UP(0x1e8c2dc) 给出的布局是：
     *
     *   wcl  = *(iface+0x120)            ← 我们记的 mtk_p_glue
     *   chan = *(wcl+0x18)               {u32 chanId; u32 pad; ptr disp}
     *   itf  = *(wcl+0x20)               ← 应等于 iface 自己
     *   X    = *(disp+0x10)
     *   cli  = *(X)                      ← 客户端对象
     *   rax  = *(cli)                    ← 客户端 vptr
     *   call [rax+0x128]                 ← 槽 37，这才是 0x1b1 的真正入口
     *                                      (0x1e88272: mov rax,[rdi]; call [rax+0x128])
     *
     * 所以本轮只看两件事：
     *   itf == iface → 0x120 确实是 WCL 对象，偏移没记错；
     *   f37 == m37   → 27 调的就是我方 vtable 槽 37（能直接改代码修），
     *                  不等就说明 27 用的是它自己的包装对象（得换思路）。
     * 纯只读。
     */
    {
        static char cbuf[384];
        uintptr_t chan = 0, disp = 0, X = 0, cli = 0, cvptr = 0, fn37 = 0;
        uintptr_t itf = 0, mvptr = 0, m37 = 0;
        unsigned chanId = 0xFFFFFFFFu, fl = 9;
        bool glueOk = (mtk_p_glue > 0xffffff0000000000UL &&
                       mtk_p_glue < 0xffffffc000000000UL);
        if (glueOk) {
            chan = *(volatile uintptr_t *)(mtk_p_glue + 0x18);
            itf  = *(volatile uintptr_t *)(mtk_p_glue + 0x20);
            if (chan > 0xffffff0000000000UL && chan < 0xffffffc000000000UL) {
                chanId = *(volatile unsigned *)(chan);
                disp = *(volatile uintptr_t *)(chan + 8);
                if (disp > 0xffffff0000000000UL && disp < 0xffffffc000000000UL) {
                    X = *(volatile uintptr_t *)(disp + 0x10);
                    if (X > 0xffffff0000000000UL && X < 0xffffffc000000000UL) {
                        /* 0x1e85600：这一位为 1 时 27 不去调槽 37，直接回 0xe00002bc */
                        fl = *(volatile unsigned char *)(X + 0xd08) & 1;
                        cli = *(volatile uintptr_t *)X;
                        if (cli > 0xffffff0000000000UL && cli < 0xffffffc000000000UL) {
                            cvptr = *(volatile uintptr_t *)cli;
                            if (cvptr > 0xffffff0000000000UL && cvptr < 0xffffffc000000000UL)
                                fn37 = *(volatile uintptr_t *)(cvptr + 0x128);
                        }
                    }
                }
            }
        }
        if (mtk_p_ifself > 0xffffff0000000000UL && mtk_p_ifself < 0xffffffc000000000UL) {
            mvptr = *(volatile uintptr_t *)mtk_p_ifself;
            if (mvptr > 0xffffff0000000000UL && mvptr < 0xffffffc000000000UL)
                m37 = *(volatile uintptr_t *)(mvptr + 0x128);
        }
        int cp = snprintf(cbuf, sizeof(cbuf),
                          "g=0x%lx chan=0x%lx id=%u fl=%u disp=0x%lx X=0x%lx cli=0x%lx "
                          "cv=0x%lx f37=0x%lx itf=0x%lx myvt=0x%lx m37=0x%lx",
                          (unsigned long)mtk_p_glue, (unsigned long)chan, chanId, fl,
                          (unsigned long)disp, (unsigned long)X, (unsigned long)cli,
                          (unsigned long)cvptr, (unsigned long)fn37,
                          (unsigned long)itf, (unsigned long)mvptr, (unsigned long)m37);
        if (cp > 0) {
            OSString *cstr = OSString::withCString(cbuf);
            if (cstr) {
                target->setProperty("SimpleMtkWlanWclChan", cstr);
                cstr->release();
            }
        }
    }

    /* 0.5.68：+0x120 不是 WCL（实测 g+0x20 == 0）。而且 0.5.67 的"指回自己"判据也
     * 落空：注册表里 IO80211InfraInterface 有 7 个实例、IO80211SkywalkInterface 只有 1 个，
     * 说明 [wcl+0x20] 很可能指向 InfraInterface，不是我们的 iface。
     *
     * 所以不再赌关系，改赌**通道签名**：WCL 的 +0x18 一定是个堆对象 q，且
     *   *(u32)q 是 0..15 的通道号，*(q+8) 是分派器堆指针。
     * 把 iface 里所有像堆指针的 ivar 列出来，逐个验这个签名，命中的就是 WCL。
     * 纯只读，最多两级解引用，且都先过地址范围校验。
     */
    {
        static char fbuf[1600];
        static char ibuf[1024];
        uintptr_t ifc = mtk_p_ifself;
        bool ifcOk = (ifc > 0xffffff0000000000UL && ifc < 0xffffffc000000000UL);
        uintptr_t wcl = 0, chan = 0, disp = 0, X = 0, cli = 0, cvptr = 0, fn37 = 0, m37 = 0;
        uintptr_t hitoff = 0;
        unsigned chanId = 0xFFFFFFFFu, fl = 9, n = 0;
        int fp = 0;

        if (ifcOk) {
            fp += snprintf(fbuf + fp, sizeof(fbuf) - fp, "ifc=0x%lx",
                           (unsigned long)ifc);
            /* 0.5.69：0.5.67/0.5.68 都只扫了 0x80 以上 —— 0x8..0x78 从来没看过，
             * 而 sizeof(IO80211InfraInterface) 只有 0x130，WCL 完全可能挂在低偏移。
             * 这次从 0x8 起全扫，并且每个候选都把首 qword（vtable）也打出来：
             * 真对象（WCL 也是 OSObject）的 vptr 一定落在内核代码段。 */
            for (unsigned off = 0x8; off <= 0x1f8 && n < 8; off += 8) {
                uintptr_t p = *(volatile uintptr_t *)(ifc + off);
                if (p <= 0xffffff8000000000UL || p >= 0xffffffc000000000UL)
                    continue;
                if (p & 7)
                    continue;
                uintptr_t v = *(volatile uintptr_t *)(p);
                uintptr_t w = *(volatile uintptr_t *)(p + 0x20);
                uintptr_t q = *(volatile uintptr_t *)(p + 0x18);
                uintptr_t d = 0;
                unsigned qid = 0xFFFFFFFFu;
                if (q > 0xffffff8000000000UL && q < 0xffffffc000000000UL) {
                    qid = *(volatile unsigned *)q;
                    d = *(volatile uintptr_t *)(q + 8);
                }
                fp += snprintf(fbuf + fp, sizeof(fbuf) - fp,
                               " | %lx:p%lx v%lx w%lx q%lx i%x d%lx",
                               (unsigned long)off, (unsigned long)p,
                               (unsigned long)v, (unsigned long)w,
                               (unsigned long)q, qid, (unsigned long)d);
                ++n;
                if (!wcl && qid <= 15 && d > 0xffffff8000000000UL &&
                    d < 0xffffffc000000000UL) {
                    wcl = p;
                    hitoff = off;
                }
            }
        }

        if (wcl) {
            chan = *(volatile uintptr_t *)(wcl + 0x18);
            if (chan > 0xffffff0000000000UL && chan < 0xffffffc000000000UL) {
                chanId = *(volatile unsigned *)(chan);
                disp = *(volatile uintptr_t *)(chan + 8);
                if (disp > 0xffffff0000000000UL && disp < 0xffffffc000000000UL) {
                    X = *(volatile uintptr_t *)(disp + 0x10);
                    if (X > 0xffffff0000000000UL && X < 0xffffffc000000000UL) {
                        fl = *(volatile unsigned char *)(X + 0xd08) & 1;
                        cli = *(volatile uintptr_t *)X;
                        if (cli > 0xffffff0000000000UL && cli < 0xffffffc000000000UL) {
                            cvptr = *(volatile uintptr_t *)cli;
                            if (cvptr > 0xffffff0000000000UL && cvptr < 0xffffffc000000000UL)
                                fn37 = *(volatile uintptr_t *)(cvptr + 0x128);
                        }
                    }
                }
            }
        }
        if (ifcOk) {
            uintptr_t mv = *(volatile uintptr_t *)ifc;
            if (mv > 0xffffff0000000000UL && mv < 0xffffffc000000000UL)
                m37 = *(volatile uintptr_t *)(mv + 0x128);
        }
        /* 0.5.69：槽 37 在我方 .bin 里是 0（KXLD 跨 kext 未定），说明它是继承来的
         * Apple 实现，不是我们的代码。把它的头 12 字节抓回来，和 io80211.bin 对一下
         * 就知道 27 如果真把 0x1b1 派给我们的接口，会落到哪个函数上。 */
        if (m37 > 0xffffff8000000000UL && m37 < 0xffffffc000000000UL) {
            static char rbuf[192];
            int rp = snprintf(rbuf, sizeof(rbuf), "f37=%lx vt=%lx b=",
                              (unsigned long)m37,
                              (unsigned long)(ifcOk ? *(volatile uintptr_t *)ifc : 0));
            for (int i = 0; i < 12 && rp > 0 && rp < (int)sizeof(rbuf) - 4; ++i)
                rp += snprintf(rbuf + rp, sizeof(rbuf) - rp, "%02x",
                               (unsigned)*(volatile unsigned char *)(m37 + i));
            if (rp > 0) {
                OSString *rstr = OSString::withCString(rbuf);
                if (rstr) {
                    target->setProperty("SimpleMtkWlanF37", rstr);
                    rstr->release();
                }
            }
        }
        /* 0.5.69：27 里 pCurrentBSS 的取法是固定三跳
         *     self → [self+0x20] → +8 → +0x18 → [0]
         * 出处 getDisassocWaitTime @0x1e8c990：拿到 0 就打
         * "getDisassocWaitTime: pCurrentBSS is null" 并返回 10。
         * 若 self 就是 iface，则 currentBSS 挂在 iface+0x20 那条链上，这里把每一跳都读出来
         * （每跳都过地址范围 + 4 字节对齐校验，只读）。
         */
        if (ifcOk) {
            uintptr_t s20 = *(volatile uintptr_t *)(ifc + 0x20);
            uintptr_t i8 = *(volatile uintptr_t *)(ifc + 8);
            uintptr_t i208 = *(volatile uintptr_t *)(ifc + 0x208);
            uintptr_t c1 = 0, c2 = 0, pc = 0;
            if (s20 > 0xffffff8000000000UL && s20 < 0xffffffc000000000UL && !(s20 & 3)) {
                c1 = *(volatile uintptr_t *)(s20 + 8);
                if (c1 > 0xffffff8000000000UL && c1 < 0xffffffc000000000UL && !(c1 & 3)) {
                    c2 = *(volatile uintptr_t *)(c1 + 0x18);
                    if (c2 > 0xffffff8000000000UL && c2 < 0xffffffc000000000UL && !(c2 & 3))
                        pc = *(volatile uintptr_t *)(c2);
                }
            }
            static char bbuf[320];
            /* 0.5.69：Apple 自己的 routeIoctlToWcl @0x1ffe712 写得很清楚——
             *   wcl = [iface+0x120];
             *   h   = [wcl+0xd8];      // 真正的 ioctl 处理器
             *   if (!h) return 0xE082280F;   // "WCL 未处理，回退 legacy"
             *   [h->vt+0x20]() 加锁 → 0x1e91c04(h,...) → [h->vt+0x28]() 解锁
             * 所以 h 是不是 0，直接决定 27 把不把命令交给我们。 */
            uintptr_t w = 0, h = 0, hv = 0, lk = 0, ul = 0;
            if (ifcOk)
                w = *(volatile uintptr_t *)(ifc + 0x120);
            if (w > 0xffffff8000000000UL && w < 0xffffffc000000000UL && !(w & 3)) {
                h = *(volatile uintptr_t *)(w + 0xd8);
                if (h > 0xffffff8000000000UL && h < 0xffffffc000000000UL && !(h & 3)) {
                    hv = *(volatile uintptr_t *)h;
                    if (hv > 0xffffff8000000000UL && hv < 0xffffffc000000000UL) {
                        lk = *(volatile uintptr_t *)(hv + 0x20);
                        ul = *(volatile uintptr_t *)(hv + 0x28);
                    }
                }
            }
            int bp = snprintf(bbuf, sizeof(bbuf),
                              "i8=%lx i20=%lx i208=%lx c1=%lx c2=%lx pcBSS=%lx "
                              "| wcl=%lx h=%lx hv=%lx lk=%lx ul=%lx",
                              (unsigned long)i8, (unsigned long)s20,
                              (unsigned long)i208, (unsigned long)c1,
                              (unsigned long)c2, (unsigned long)pc,
                              (unsigned long)w, (unsigned long)h,
                              (unsigned long)hv, (unsigned long)lk,
                              (unsigned long)ul);
            if (bp > 0) {
                OSString *bstr = OSString::withCString(bbuf);
                if (bstr) {
                    target->setProperty("SimpleMtkWlanCbss", bstr);
                    bstr->release();
                }
            }
        }

        /* 0.5.70：Cbss 已证 h=[wcl+0xd8] 是真的（lock/unlock 都落在代码段），
         * 说明 27 确实在往这条链上派发 —— "WCL 没挂上" 这条假设也可以划掉了。
         * 那么 pCurrentBSS 只能挂在 WCL 自己的 +0x20 那棵子树上：
         *   self → [self+0x20] → +8 → +0x18 → [0]
         * 这一块把 self 取成 wcl 走一遍，并把 wcl 本体 0x0..0xf8 抄出来做兜底。
         */
        {
            static char sbuf[320];
            static char wbuf[1024];
            uintptr_t w = 0, a = 0, a70 = 0, a208 = 0, a8 = 0, b = 0, pc = 0;
            bool wOk = false;
            if (ifcOk) {
                w = *(volatile uintptr_t *)(ifc + 0x120);
                wOk = (w > 0xffffff8000000000UL && w < 0xffffffc000000000UL && !(w & 7));
            }
            if (wOk) {
                a = *(volatile uintptr_t *)(w + 0x20);
                if (a > 0xffffff8000000000UL && a < 0xffffffc000000000UL && !(a & 7)) {
                    a70 = *(volatile uintptr_t *)(a + 0x70);
                    a208 = *(volatile uintptr_t *)(a + 0x208);
                    a8 = *(volatile uintptr_t *)(a + 8);
                    if (a8 > 0xffffff8000000000UL && a8 < 0xffffffc000000000UL && !(a8 & 7)) {
                        b = *(volatile uintptr_t *)(a8 + 0x18);
                        if (b > 0xffffff8000000000UL && b < 0xffffffc000000000UL && !(b & 7))
                            pc = *(volatile uintptr_t *)(b);
                    }
                }
            }
            int sp = snprintf(sbuf, sizeof(sbuf),
                              "wcl=%lx a=%lx a8=%lx b=%lx pcBSS=%lx a70=%lx a208=%lx",
                              (unsigned long)w, (unsigned long)a, (unsigned long)a8,
                              (unsigned long)b, (unsigned long)pc,
                              (unsigned long)a70, (unsigned long)a208);
            if (sp > 0) {
                OSString *sstr = OSString::withCString(sbuf);
                if (sstr) {
                    target->setProperty("SimpleMtkWlanWclWalk", sstr);
                    sstr->release();
                }
            }
            if (wOk) {
                int wp = 0;
                for (unsigned off = 0x0; off <= 0xf8 && wp < (int)sizeof(wbuf) - 24; off += 8)
                    wp += snprintf(wbuf + wp, sizeof(wbuf) - wp, "%lx:%lx ",
                                   (unsigned long)off,
                                   (unsigned long)*(volatile uintptr_t *)(w + off));
                if (wp > 0) {
                    OSString *wstr = OSString::withCString(wbuf);
                    if (wstr) {
                        target->setProperty("SimpleMtkWlanWclIvar", wstr);
                        wstr->release();
                    }
                }
            }
        }
        if (fp > 0 && fp < (int)sizeof(fbuf))
            fp += snprintf(fbuf + fp, sizeof(fbuf) - fp,
                           " | RES n=%u off=%lx wcl=%lx chan=%lx id=%u disp=%lx "
                           "X=%lx fl=%u cli=%lx cv=%lx f37=%lx m37=%lx",
                           n, (unsigned long)hitoff, (unsigned long)wcl,
                           (unsigned long)chan, chanId, (unsigned long)disp,
                           (unsigned long)X, fl, (unsigned long)cli,
                           (unsigned long)cvptr, (unsigned long)fn37,
                           (unsigned long)m37);
        if (fp > 0) {
            OSString *fstr = OSString::withCString(fbuf);
            if (fstr) {
                target->setProperty("SimpleMtkWlanWclFind", fstr);
                fstr->release();
            }
        }

        /* 备份用：把 this+0x100..0x1f8 的原始 qword 全抄出来，签名也不中时人工看布局 */
        if (ifcOk) {
            int ip = 0;
            for (unsigned off = 0x100; off <= 0x1f8 && ip < (int)sizeof(ibuf) - 24; off += 8)
                ip += snprintf(ibuf + ip, sizeof(ibuf) - ip, "%lx:%lx ",
                               (unsigned long)off,
                               (unsigned long)*(volatile uintptr_t *)(ifc + off));
            if (ip > 0) {
                OSString *istr = OSString::withCString(ibuf);
                if (istr) {
                    target->setProperty("SimpleMtkWlanIvar", istr);
                    istr->release();
                }
            }
        }
        /* 备份用：把 this+0x8..0xf8 的原始 qword 也抄出来（这一段之前从没看过） */
        if (ifcOk) {
            static char lbuf[1024];
            int lp = 0;
            for (unsigned off = 0x8; off <= 0xf8 && lp < (int)sizeof(lbuf) - 24; off += 8)
                lp += snprintf(lbuf + lp, sizeof(lbuf) - lp, "%lx:%lx ",
                               (unsigned long)off,
                               (unsigned long)*(volatile uintptr_t *)(ifc + off));
            if (lp > 0) {
                OSString *lstr = OSString::withCString(lbuf);
                if (lstr) {
                    target->setProperty("SimpleMtkWlanIvarLo", lstr);
                    lstr->release();
                }
            }
        }
    }

    /* 0.5.37：逐环量 27 内部投递链，见全局变量处注释。 */
    {
        static char pbuf[512];
        int pp = 0;
#define MTK_KADDR(p) ((p) > 0xffffff0000000000UL && (p) < 0xffffffc000000000UL && ((p) & 7) == 0)
        uintptr_t ifc = mtk_p_ifself;
        uintptr_t mid = 0, mid30 = 0, mid38 = 0, mid28 = 0, mid28fn = 0;
        uintptr_t ctrl = 0, midCtrl = 0, po = 0;
        uintptr_t glueE = 0, state = 0;
        long rdy = -1;
        unsigned long qlen = 0, qerr = 0;

        if (MTK_KADDR(ifc))
            mid = *(volatile uintptr_t *)(ifc + 0x120);
        if (MTK_KADDR(mid)) {
            mid30 = *(volatile uintptr_t *)(mid + 0x30);
            mid38 = *(volatile uintptr_t *)(mid + 0x38);
            mid28 = *(volatile uintptr_t *)(mid + 0x28);
            if (MTK_KADDR(mid28)) {
                uintptr_t ivt = *(volatile uintptr_t *)mid28;
                if (MTK_KADDR(ivt))
                    mid28fn = *(volatile uintptr_t *)(ivt + 0x298);
            }
            glueE = *(volatile uintptr_t *)(mid + 0xd8);
        }
        ctrl = mid30;
        if (MTK_KADDR(ctrl)) {
            midCtrl = *(volatile uintptr_t *)(ctrl + 0x120);
            if (MTK_KADDR(midCtrl))
                po = *(volatile uintptr_t *)(midCtrl + 0xb18);
        }
        if (MTK_KADDR(glueE)) {
            state = *(volatile uintptr_t *)(glueE + 0x18);
            if (MTK_KADDR(state)) {
                rdy = (long)(*(volatile unsigned char *)(state + 0x38) & 1);
                uintptr_t head = state + 0x20;
                uintptr_t p = *(volatile uintptr_t *)head;
                while (p != head && qlen < 300000) {
                    if (!MTK_KADDR(p) || (p & 7) != 0) { ++qerr; break; }
                    p = *(volatile uintptr_t *)p;
                    ++qlen;
                }
            }
        }
        mtk_p_mid = mid; mtk_p_mid30 = mid30; mtk_p_mid38 = mid38;
        mtk_p_mid28 = mid28; mtk_p_mid28fn = mid28fn;
        mtk_p_po = po; mtk_p_postate = state;
        mtk_p_pordy = rdy; mtk_p_poq = qlen; mtk_p_poq_err = qerr;

        pp += snprintf(pbuf + pp, sizeof(pbuf) - pp,
                       "mid=0x%lx m30=0x%lx m38=0x%lx m28=0x%lx m28fn=0x%lx "
                       "ctrl=0x%lx mctl=0x%lx po=0x%lx glue=0x%lx st=0x%lx "
                       "rdy=%ld q=%lu qe=%lu",
                       (unsigned long)mid, (unsigned long)mid30,
                       (unsigned long)mid38, (unsigned long)mid28,
                       (unsigned long)mid28fn, (unsigned long)ctrl,
                       (unsigned long)midCtrl, (unsigned long)po,
                       (unsigned long)glueE, (unsigned long)state,
                       rdy, qlen, qerr);
        OSString *pstr = OSString::withCString(pbuf);
        if (pstr) {
            target->setProperty("SimpleMtkWlanChain", pstr);
            pstr->release();
        }
#undef MTK_KADDR
    }

    /* 0.5.41：从 WCLGlue 自己的上下文结构取控制器，再读扫描缓存条数与频段集合。
     * 取链（27 内核集合，全部由写入侧反汇编确定）：
     *   st    = *(io_glue+0x18)   IO80211Glue::initWithOptions：glue->[0x18]=IOMallocType()
     *                             (0x1e90c33 处：rcx = *(io_glue+0x18); *(rcx+0x18)=WCLGlue)
     *   wg    = *(st+0x18)        = WCLGlue
     *   p     = *(wg+0x18)        WCLGlue::initWithOptions 0x1e87fb3：this->[0x18]=IOMallocType()
     *   ctl   = *(p+0x00)         WCLGlue::initWcl：*(p+0x00) = WCLController
     *   board = *(p+0x08)         WCLGlue::initWithOptions 0x1e87fd4：*(p+0x08) = WCLBulletinBoard
     *   mgr   = *(ctl+0x10)       WCLController::initWithOptions：rcx = *(this+0x10)，manager 写在 rcx 上
     *   store = *(mgr+0x18)       createWCLScanCacheStore
     *   dev   = *(mgr+0x70)       WCLDeviceConfiguration，即 updateOrAddBeaconInternal 的 pp
     *   holder= *(store+0x10)  queue=*(holder+0)  inner=*(queue+0x10)  cnt=*(inner+0x08)
     *   bcs   = *(dev+0x10) + 0xd10   validateAndAdd 的 bandChannelSet
     */
    {
#define MTK_KADDR(p) ((p) > 0xffffff0000000000UL && (p) < 0xffffffc000000000UL && ((p) & 7) == 0)
        static char sbuf[1024];
        int sp = 0;
        uintptr_t st = mtk_p_postate;
        uintptr_t wg = 0, ctx = 0, ctl = 0, board = 0, mgr = 0, store = 0, dev = 0;
        uintptr_t holder = 0, queue = 0, inner = 0, bcs = 0;
        uintptr_t stop = 9, pstop = 9;
        long cnt = -1, cap = -1, v1 = -1, v2 = -1;

        if (MTK_KADDR(st)) {
            stop = 1;
            wg = *(volatile uintptr_t *)(st + 0x18);
            if (MTK_KADDR(wg)) {
                stop = 2;
                ctx = *(volatile uintptr_t *)(wg + 0x18);
                if (MTK_KADDR(ctx)) {
                    stop = 3;
                    ctl = *(volatile uintptr_t *)(ctx + 0x00);
                    board = *(volatile uintptr_t *)(ctx + 0x08);
                    if (MTK_KADDR(ctl)) {
                        stop = 4;
                        mgr = *(volatile uintptr_t *)(ctl + 0x10);
                        if (MTK_KADDR(mgr)) {
                            stop = 5;
                            store = *(volatile uintptr_t *)(mgr + 0x18);
                            if (MTK_KADDR(store)) {
                                stop = 6;
                                holder = *(volatile uintptr_t *)(store + 0x10);
                                if (MTK_KADDR(holder)) {
                                    stop = 7;
                                    queue = *(volatile uintptr_t *)holder;
                                    if (MTK_KADDR(queue)) {
                                        stop = 8;
                                        inner = *(volatile uintptr_t *)(queue + 0x10);
                                        if (MTK_KADDR(inner)) {
                                            stop = 0;
                                            cnt = (long)*(volatile uintptr_t *)(inner + 0x08);
                                            cap = (long)*(volatile uintptr_t *)(inner + 0x10);
                                        }
                                    }
                                }
                            }
                            /* validateAndAdd 用的频段集合：两者全 0 就是“任何信道都不允许” */
                            pstop = 1;
                            dev = *(volatile uintptr_t *)(mgr + 0x70);
                            if (MTK_KADDR(dev)) {
                                pstop = 2;
                                uintptr_t b = *(volatile uintptr_t *)(dev + 0x10);
                                if (MTK_KADDR(b)) {
                                    pstop = 0;
                                    bcs = b + 0xd10;
                                    v1 = (long)*(volatile uint32_t *)(bcs + 0xe0);
                                    v2 = (long)*(volatile uint32_t *)(bcs + 0xe4);
                                }
                            }
                        }
                    }
                }
            }
        }
        sp += snprintf(sbuf + sp, sizeof(sbuf) - sp,
            "st=0x%lx wg=0x%lx ctx=0x%lx ctl=0x%lx board=0x%lx mgr=0x%lx store=0x%lx dev=0x%lx "
            "holder=0x%lx queue=0x%lx inner=0x%lx cnt=%ld cap=%ld bcs=0x%lx v1=%ld v2=%ld "
            "stop=%lu pstop=%lu pq=",
            (unsigned long)st, (unsigned long)wg, (unsigned long)ctx,
            (unsigned long)ctl, (unsigned long)board, (unsigned long)mgr,
            (unsigned long)store, (unsigned long)dev, (unsigned long)holder,
            (unsigned long)queue, (unsigned long)inner, cnt, cap,
            (unsigned long)bcs, v1, v2, (unsigned long)stop, (unsigned long)pstop);
        if (MTK_KADDR(ctx)) {
            for (unsigned i = 0; i < 8 && sp < (int)sizeof(sbuf) - 32; ++i)
                sp += snprintf(sbuf + sp, sizeof(sbuf) - sp, "%lx,",
                               (unsigned long)*(volatile uintptr_t *)(ctx + (uintptr_t)i * 8));
        }
        if (MTK_KADDR(mgr) && sp < (int)sizeof(sbuf) - 8)
            sp += snprintf(sbuf + sp, sizeof(sbuf) - sp, " mq=");
        if (MTK_KADDR(mgr)) {
            for (unsigned i = 0; i < 16 && sp < (int)sizeof(sbuf) - 24; ++i)
                sp += snprintf(sbuf + sp, sizeof(sbuf) - sp, "%lx,",
                               (unsigned long)*(volatile uintptr_t *)(mgr + (uintptr_t)i * 8));
        }
        OSString *sstr = OSString::withCString(sbuf);
        if (sstr) {
            target->setProperty("SimpleMtkWlanScan", sstr);
            sstr->release();
        }
#undef MTK_KADDR
    }

    /* 0.5.34：高层配置入口负载 + WCL 对象活体采样。 */
    {
        static char ebuf[512];
        int ep = 0;
        /* midIf 是内核堆指针；只在这个范围内才敢解引用 */
        if (mtk_p_glue > 0xffffff0000000000UL) {
            volatile uintptr_t *slot =
                (volatile uintptr_t *)(mtk_p_glue + 0xd8);
            mtk_p_gd8_live = (unsigned long)*slot;
        }
        ep += snprintf(ebuf + ep, sizeof(ebuf) - ep, "prop=%lu feat=%lu gd8=0x%lx raw=",
                       mtk_setprop_n, mtk_feat_n, mtk_p_gd8_live);
        for (unsigned i = 0; i < sizeof(mtk_setprop_raw) && ep < (int)sizeof(ebuf) - 8; ++i)
            ep += snprintf(ebuf + ep, sizeof(ebuf) - ep, "%02x", mtk_setprop_raw[i]);
        ep += snprintf(ebuf + ep, sizeof(ebuf) - ep, " featraw=");
        for (unsigned i = 0; i < sizeof(mtk_feat_raw) && ep < (int)sizeof(ebuf) - 8; ++i)
            ep += snprintf(ebuf + ep, sizeof(ebuf) - ep, "%02x", mtk_feat_raw[i]);
        OSString *estr = OSString::withCString(ebuf);
        if (estr) {
            target->setProperty("SimpleMtkWlanEv", estr);
            estr->release();
        }
    }

    /* 0.5.06：key 探针结果。sig=0 说明 0x1f68c62 处指纹不符，整段没读。 */
    {
        char kbuf[640];
        snprintf(kbuf, sizeof(kbuf),
            "%s addr=0x%lx deref=0x%lx set=%lu s=[%s] s2=[%s] k254=[%s] k106=[%s] kx=[%s]",
            mtk_p_keysig, mtk_p_keyaddr, mtk_p_keyderef, mtk_p_keyset,
            mtk_p_keystr, mtk_p_keydstr,
            mtk_p_key, mtk_p_key_alt1, mtk_p_key_alt2);
        OSString *kstr = OSString::withCString(kbuf);
        if (kstr) {
            target->setProperty("SimpleMtkWlanKey", kstr);
            kstr->release();
        }
    }

    /*
     * 0.5.09：属性查询拦截的账本。
     * 27 问过但取不到的 key，以及各自被问了多少次 —— 在这里就能看到
     * "到底缺哪个属性"，不用再去猜静态地址里那 8 个字节是什么。
     */
    {
        static char mbuf[1200];
        if (mtk_prop_dump(mbuf, sizeof(mbuf)) > 0) {
            OSString *mstr = OSString::withCString(mbuf);
            if (mstr) {
                target->setProperty("SimpleMtkWlanPropMiss", mstr);
                mstr->release();
            }
        }
    }

    /*
     * 0.4.94：信道链路计数器。日志会被刷屏冲掉，属性不会。
     * sup/ctry/info/valid/copy 各是 27 可能调到的信道入口，
     * 全 0 就说明 27 一个都没碰（问题在 vtable 或加载期），
     * 有值则按 num/avail/active 判断内容对不对。
     */
    {
        char cbuf[320];
        snprintf(cbuf, sizeof(cbuf),
            "sup=%lu null=%lu supnum=%lu ctry=%lu ctrynull=%lu info=%lu "
            "valid=%lu validlast=%lu copy=%lu copylast=%lu wcl=%lu wcllast=%lu avail=%lu active=%lu "
            "sset=%lu sstype=%lu sget=%lu sgrc=%lu sgsent=%lu",
            mtk_ch_sup_calls, mtk_ch_sup_null, mtk_ch_sup_num_last,
            mtk_ch_ctry_calls, mtk_ch_ctry_null, mtk_ch_info_calls,
            mtk_ch_valid_calls, mtk_ch_valid_last,
            mtk_ch_copy_calls, mtk_ch_copy_last,
            mtk_ch_wcl_calls, mtk_ch_wcl_last,
            mtk_ch_avail, mtk_ch_active,
            mtk_p_scan_set_calls, mtk_p_scan_set_type,
            mtk_p_scan_get_calls, mtk_p_scan_get_rc, mtk_p_scan_get_sent);
        OSString *cstr = OSString::withCString(cbuf);
        if (cstr) {
            target->setProperty("SimpleMtkWlanChan", cstr);
            cstr->release();
        }
    }

    /* 0.5.14：接口/控制器入口账本。见文件上方 MTK_P_RULE_* 说明。 */
    {
        char rbuf[288];
        snprintf(rbuf, sizeof(rbuf),
            "getpow=%lu/%lu setpow=%lu st=%lu last=%lu "
            "opmode=%lu/%lu ssid=%lu/%lu bssid=%lu/%lu vifrole=%lu/%lu",
            mtk_p_rule_hits[MTK_P_RULE_GETPOWER],
            mtk_p_rule_last[MTK_P_RULE_GETPOWER],
            mtk_p_power_reqs, mtk_p_power_state, mtk_p_power_last,
            mtk_p_rule_hits[MTK_P_RULE_OPMODE], mtk_p_rule_last[MTK_P_RULE_OPMODE],
            mtk_p_rule_hits[MTK_P_RULE_SSID], mtk_p_rule_last[MTK_P_RULE_SSID],
            mtk_p_rule_hits[MTK_P_RULE_BSSID], mtk_p_rule_last[MTK_P_RULE_BSSID],
            mtk_p_rule_hits[MTK_P_RULE_VIFROLE], mtk_p_rule_last[MTK_P_RULE_VIFROLE]);
        OSString *rstr = OSString::withCString(rbuf);
        if (rstr) {
            target->setProperty("SimpleMtkWlanRule", rstr);
            rstr->release();
        }
    }

    /* 0.5.28：Unsupported 覆写命中探针（行号位图 + 最近 12 次）。 */
    {
        char sbuf[720];
        int p = 0;
        p += snprintf(sbuf + p, sizeof(sbuf) - p, "n=%lu bits=", mtk_sv_n);
        for (int i = 0; i < 16 && p < (int)sizeof(sbuf) - 24; ++i)
            p += snprintf(sbuf + p, sizeof(sbuf) - p, "%s%lx",
                          i ? "," : "", mtk_sv_bits[i]);
        p += snprintf(sbuf + p, sizeof(sbuf) - p, " last=");
        for (int i = 0; i < 12 && p < (int)sizeof(sbuf) - 12; ++i)
            p += snprintf(sbuf + p, sizeof(sbuf) - p, "%s%lu",
                          i ? "," : "", mtk_sv_last[i]);
        OSString *sstr = OSString::withCString(sbuf);
        if (sstr) {
            target->setProperty("SimpleMtkWlanSv", sstr);
            sstr->release();
        }
    }

    /* 0.5.48：接口层 MAC 账本 —— 确认 27 的私有地址到底问过几次、要的什么。 */
    {
        extern unsigned long mtk_mac_if_set;
        extern unsigned long mtk_mac_if_refused;
        extern unsigned long mtk_mac_if_get;
        extern uint8_t       mtk_mac_if_last[6];
        extern uint8_t       mtk_mac_hw[6];
        /* 0.5.54：MacAddressAgent 提交账本 */
        extern unsigned long mtk_agent_seed;
        extern unsigned long mtk_agent_rc;
        extern unsigned long mtk_agent_heal;
        /* 0.5.55：agent 内部状态只读探针 */
        unsigned long agp[8] = {0};
        mtk_agent_probe(agp);
        unsigned long agmac = agp[6];

        /* 0.5.58：当前 BSS 取值账本（tag: 0=getBSSID 2=extBSS 3=BSS_INFO 4=BEACON_INFO） */
        extern unsigned long mtk_bssinfo_hits[6];
        extern unsigned long mtk_bssinfo_fix;

        char mbuf[380];
        snprintf(mbuf, sizeof(mbuf),
            "set=%lu ref=%lu get=%lu fix=%lu ffail=%lu ferr=%lu"
            " agent=%lu arc=0x%lx agh=%lu"
            " agp=%lu agf=0x%lx agn=%lu ag=%02lx:%02lx:%02lx:%02lx:%02lx:%02lx"
            " bsi=433:%lu/%lu/%lu/%lu bfix=%lu bsi5=%lu"
            " last=%02x:%02x:%02x:%02x:%02x:%02x"
            " hw=%02x:%02x:%02x:%02x:%02x:%02x",
            mtk_mac_if_set, mtk_mac_if_refused, mtk_mac_if_get,
            mtk_mac_fix, mtk_mac_fix_fail, mtk_mac_fix_last_err,
            mtk_agent_seed, mtk_agent_rc,
            mtk_agent_heal,
            agp[1], agp[4], agp[5],
            (agmac >> 40) & 0xff, (agmac >> 32) & 0xff, (agmac >> 24) & 0xff,
            (agmac >> 16) & 0xff, (agmac >> 8) & 0xff, agmac & 0xff,
            mtk_bssinfo_hits[0], mtk_bssinfo_hits[2],
            mtk_bssinfo_hits[3], mtk_bssinfo_hits[4], mtk_bssinfo_fix,
            mtk_bssinfo_hits[5],
            mtk_mac_if_last[0], mtk_mac_if_last[1], mtk_mac_if_last[2],
            mtk_mac_if_last[3], mtk_mac_if_last[4], mtk_mac_if_last[5],
            mtk_mac_hw[0], mtk_mac_hw[1], mtk_mac_hw[2],
            mtk_mac_hw[3], mtk_mac_hw[4], mtk_mac_hw[5]);
        OSString *mstr = OSString::withCString(mbuf);
        if (mstr) {
            target->setProperty("SimpleMtkWlanMac", mstr);
            mstr->release();
        }
    }

    /*
     * 0.6.39：BSS 交付内容只读面板（诊断版）。
     *
     * 这一版**不改变任何行为**，只把已经存在的内部快照发布成属性：
     *   v/iel/sl/fl = 最后一次交给 0x1b1 的 BeaconMetadata 的
     *                 有效标志 / ieLength / ssidLength / flags
     *   s           = ssid 前若干字节（可打印字符）
     *   ie0/ie1     = IE 区前 16 字节
     *   rc0..rc5    = 各 tag 最后一次的 IOReturn（tag 定义见 mtk_bssinfo_note）
     *   seed        = SSID 来源 / 长度 / IE 长度 / 前 8 字节
     *
     * 判读：
     *   sl=0 或 ie0=0        → 我们交出去的是"空信标"，问题在驱动侧填充
     *   sl>0 且 ie0!=0 且 rc3=0 → 交付内容没问题，问题在 27 的配对逻辑
     */
    {
        extern unsigned mtk_bss_dump_valid, mtk_bss_dump_ielen,
            mtk_bss_dump_ssidlen, mtk_bss_dump_flags;
        extern unsigned long mtk_ssid_repair_count;
        extern unsigned long long mtk_bss_dump_ssid8, mtk_bss_dump_ie0,
            mtk_bss_dump_ie1;
        extern unsigned long mtk_bssinfo_rc[6];
        extern unsigned mtk_seed_ssid_src, mtk_seed_ssid_len, mtk_seed_ie_len;
        extern unsigned long long mtk_seed_ssid8;

        char sbuf[560];
        int q = 0;
        q += snprintf(sbuf + q, sizeof(sbuf) - q,
                      "v=%u iel=%u sl=%u fl=0x%x s=\"",
                      mtk_bss_dump_valid, mtk_bss_dump_ielen,
                      mtk_bss_dump_ssidlen, mtk_bss_dump_flags);
        for (unsigned i = 0; i < 16 && q < (int)sizeof(sbuf) - 8; i++) {
            unsigned char c =
                (unsigned char)((mtk_bss_dump_ssid8 >> (56 - i * 8)) & 0xff);
            if (c == 0)
                break;
            sbuf[q++] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
        }
        sbuf[q] = 0;
        q += snprintf(sbuf + q, sizeof(sbuf) - q,
                      "\" ie0=%016llx ie1=%016llx"
                      " rc=%lx/%lx/%lx/%lx/%lx/%lx"
                      " seed=%u/%u/%u/%016llx rp=%lu",
                      mtk_bss_dump_ie0, mtk_bss_dump_ie1,
                      mtk_bssinfo_rc[0], mtk_bssinfo_rc[1], mtk_bssinfo_rc[2],
                      mtk_bssinfo_rc[3], mtk_bssinfo_rc[4], mtk_bssinfo_rc[5],
                      mtk_seed_ssid_src, mtk_seed_ssid_len, mtk_seed_ie_len,
                      mtk_seed_ssid8, mtk_ssid_repair_count);
        OSString *sstr = OSString::withCString(sbuf);
        if (sstr) {
            target->setProperty("SimpleMtkWlanBss2", sstr);
            sstr->release();
        }
    }

    /*
     * 0.5.29：虚表全槽位追踪。
     *
     * SimpleMtkWlanTrace  -> "armed=783 n=<去重槽数> tot=<总调用> s=槽:次数,..."
     * SimpleMtkWlanTraceA -> 低频槽（次数<=50）的首次调用参数，用来认指针
     *                        （比如某个槽的 a1 是 0xffffff9... 的内核堆指针，
     *                          多半就是扫描请求结构体）
     */
    {
        extern unsigned int  g_mtk_hits[800];
        extern unsigned long g_mtk_args[800][4];
        extern unsigned long g_mtk_total;
        extern unsigned int  g_mtk_distinct;

        char tbuf[3000];
        int p = 0;
        p += snprintf(tbuf + p, sizeof(tbuf) - p,
                      "armed=%lu n=%u tot=%lu s=",
                      mtk_p_vttrace, g_mtk_distinct, g_mtk_total);
        for (int i = 0; i < 800 && p < (int)sizeof(tbuf) - 24; ++i) {
            if (g_mtk_hits[i])
                p += snprintf(tbuf + p, sizeof(tbuf) - p,
                              "%d:%u,", i, g_mtk_hits[i]);
        }
        OSString *tstr = OSString::withCString(tbuf);
        if (tstr) {
            target->setProperty("SimpleMtkWlanTrace", tstr);
            tstr->release();
        }

        char abuf[3000];
        p = 0;
        for (int i = 0; i < 800 && p < (int)sizeof(abuf) - 80; ++i) {
            if (g_mtk_hits[i] == 0 || g_mtk_hits[i] > 50)
                continue;
            p += snprintf(abuf + p, sizeof(abuf) - p, "%d=%lx,%lx,%lx;",
                          i,
                          (unsigned long)(uintptr_t)g_mtk_args[i][0],
                          (unsigned long)(uintptr_t)g_mtk_args[i][1],
                          (unsigned long)(uintptr_t)g_mtk_args[i][2]);
        }
        if (p == 0)
            p = snprintf(abuf, sizeof(abuf), "-");
        OSString *astr = OSString::withCString(abuf);
        if (astr) {
            target->setProperty("SimpleMtkWlanTraceA", astr);
            astr->release();
        }

        /*
         * 0.5.61：460..620 这一段的首次调用参数，单独一个属性。
         *
         * TraceA 只收次数<=50 的槽，而 27:478 这类高频槽（1172 次）恰恰
         * 是最需要看参数的一格；而且 TraceA 的 3000 字节在槽 558 就被截断，
         * 后面的槽根本打不出来。这里只打这一段、只打命中过的槽、只留
         * a1/a2（a0 恒为 this，没有信息量）。
         */
        char bbuf[3000];
        p = 0;
        for (int i = 460; i <= 620 && p < (int)sizeof(bbuf) - 32; ++i) {
            if (g_mtk_hits[i] == 0)
                continue;
            p += snprintf(bbuf + p, sizeof(bbuf) - p, "%d:%u=%lx,%lx;",
                          i, g_mtk_hits[i],
                          (unsigned long)(uintptr_t)g_mtk_args[i][1],
                          (unsigned long)(uintptr_t)g_mtk_args[i][2]);
        }
        if (p == 0)
            p = snprintf(bbuf, sizeof(bbuf), "-");
        OSString *bstr = OSString::withCString(bbuf);
        if (bstr) {
            target->setProperty("SimpleMtkWlanTraceB", bstr);
            bstr->release();
        }

        /*
         * 0.5.61：27 槽 460..620 的落点表（相对 mtk_vt_stub 的有符号偏移）。
         * 这是"27 的第 N 格 = 我们的哪个函数"的运行期硬证据，不再靠推断。
         */
        {
            extern unsigned long g_mtk_vtmap[161];
            char vbuf[3000];
            p = 0;
            for (int i = 460; i <= 620 && p < (int)sizeof(vbuf) - 20; ++i)
                p += snprintf(vbuf + p, sizeof(vbuf) - p, "%d:%ld,",
                              i, (long)g_mtk_vtmap[i - 460]);
            OSString *vstr = OSString::withCString(vbuf);
            if (vstr) {
                target->setProperty("SimpleMtkWlanVtMap", vstr);
                vstr->release();
            }
        }
    }
}

/* 供外部显式调用：连大块一起发（stop() 时用一次） */
void smtw_log_publish(IOService *target)
{
    smtw_log_publish_impl(target, true);
}

/*
 * Live publishing: 定时器跑在驱动 workloop 上，与接口是否启用无关
 *（AirportItlwm 的 watchdog 只在启用后才跑）。
 *
 * 0.5.01：周期从 1 秒放宽到 5 秒；大块只在启动后第 20 秒发一次。
 */
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <pexpert/pexpert.h>

static IOTimerEventSource *gSmtwPubTimer;
static IOService *gSmtwPubTarget;
static IOWorkLoop *gSmtwPubWorkLoop;
static unsigned gSmtwPubTicks;
static bool gSmtwPubBigDone;

/*
 * 0.6.18：改回 5 秒。
 * 0.6.17 把它调成 2 秒后开不了机 —— 就算不是它直接导致，boot 阶段
 * 每次 tick 都往注册表塞 8KB 字符串，风险不成比例。诊断换别的手段。
 */
#define SMTW_PUB_INTERVAL_MS   5000
#define SMTW_PUB_BIG_AT_TICK   4       /* 4 × 5s = 启动后 20 秒发一次大块 */

/*
 * 0.5.49：把 BSD 接口的 lladdr 钉回硬件地址。
 *
 * 0.5.48 覆盖了接口层的 setHardwareAddress，但重启后账本 set=0 ref=0 get=0，
 * 说明 27 根本不走那个入口 —— 它在接口 ready 之后直接改 ifnet 的 lladdr，
 * 每次开机都不一样（xx:xx:xx:xx:xx:xx → xx:xx:xx:xx:xx:xx）。
 * 用户态 ifconfig en1 lladdr 也改不动（SIOCAIFADDR: Network is down）。
 *
 * 所以直接动 ifnet：比对当前 lladdr 和硬件地址，不一致就写回去。
 * 每 5 秒兜底一次，另外每次扫描完成也会调一次（见 WCL::finishWCLScan）。
 */
extern uint8_t mtk_mac_hw[6];

/*
 * 0.5.95：开机 45 秒内不做任何"主动施加影响"的动作。
 *
 * mtk_mac_enforce 走的是 ifnet_find_by_name / ifnet_set_lladdr，这两个都会拿
 * ifnet 全局锁，而且是可以睡眠的调用。它由 IOTimerEventSource 每 1 秒在
 * **驱动自己的 workloop** 上触发；开机时 configd/wifid 正在配置接口，
 * 一旦它们持有 ifnet 锁并在等我们的 workloop（例如等 runAction 返回），
 * 就是我们等工作loop、它等锁的互相等待 —— 整机卡死，屏幕上没有 panic。
 *
 * 这是本项目里唯一一处"在 workloop 定时器上做可阻塞调用"的代码，必须隔离。
 */
static inline bool mtk_log_settled(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns >= (45ULL * 1000ULL * 1000ULL * 1000ULL);
}

void mtk_mac_enforce(void)
{
    if (!mtk_log_settled())
        return;

    bool zero = true;
    for (int i = 0; i < 6; ++i) {
        if (mtk_mac_hw[i]) { zero = false; break; }
    }
    if (zero)
        return;                     /* init 还没拿到硬件地址 */

    ifnet_t ifp = NULL;
    if (ifnet_find_by_name("en1", &ifp) != 0 || ifp == NULL)
        return;

    uint8_t cur[6] = {0};
    if (ifnet_lladdr_copy_bytes(ifp, cur, 6) == 0 &&
        memcmp(cur, mtk_mac_hw, 6) != 0) {
        errno_t e = ifnet_set_lladdr(ifp, mtk_mac_hw, 6);
        if (e == 0) {
            mtk_mac_fix++;
        } else {
            mtk_mac_fix_fail++;
            mtk_mac_fix_last_err = (unsigned long)e;
        }
    }
    ifnet_release(ifp);
}

/*
 * 0.5.50：单独的 1 秒 lladdr 纠偏定时器。
 * 27 在扫描收尾后会立刻把地址改回随机，5 秒兜底太慢；
 * 这个 timer 只做 ifnet_find + memcmp，开销可以忽略。
 */
static IOTimerEventSource *gMtkMacTimer;

static void mtk_mac_timer_action(OSObject *, IOTimerEventSource *sender)
{
    if (gSmtwPubTarget && gSmtwPubTarget->isInactive())
        return;
    if (mtk_log_settled())
        mtk_mac_enforce();
    sender->setTimeoutMS(1000);
}

/*
 * 0.6.1：常驻日志尾巴。
 *
 * 这一轮实测发现：27 的内核 dmesg 被 NVRM 刷得只剩 ~20 秒窗口
 * （msgbuf=4MB 也一样），而驱动的大块日志只在启动后第 65 秒发一次。
 * 等用户点"连接"时两个渠道都过期了 —— 等于全程没有眼睛。
 *
 * 这里每个 tick（5 秒）把环形缓冲最后 8KB 以属性 SPLogTail 发出去：
 * 只有 8KB memcpy + 一个 OSString，比 128KB 全量便宜得多，也不碰锁。
 */
extern "C" void mtk_diag_publish(void *svc);

extern "C" void smtw_publish_tail(IOService *t)
{
    if (t == NULL || t->isInactive())
        return;
    unsigned high = gSmtwLogHigh;
    if (high < 64)
        return;
    if (high > SMTW_LOG_SIZE - 1)
        high = SMTW_LOG_SIZE - 1;

    const unsigned kTail = 8192;
    unsigned start = (high > kTail) ? (high - kTail) : 0;
    unsigned len = high - start;
    if (len == 0 || len > kTail)
        return;

    char *tmp = (char *)IOMalloc(len + 1);
    if (tmp == NULL)
        return;
    memcpy(tmp, gSmtwLog + start, len);
    tmp[len] = '\0';
    OSString *s = OSString::withCString(tmp);
    if (s != NULL) {
        t->setProperty("SPLogTail", s);
        s->release();
    }
    IOFree(tmp, len + 1);
    /*
     * 0.6.18：驱动的诊断计数也在这个已经跑了多个版本都稳的发布点落地。
     * 热路径（setLinkStatus / 474 槽 / abort）里一个 setProperty 都不做。
     */
    mtk_diag_publish(t);
}

static void smtw_log_pub_action(OSObject *, IOTimerEventSource *sender)
{
    IOService *t = gSmtwPubTarget;
    if (t && t->isInactive())
        return;                     /* 正在终止，别再排下一次 */

    /*
     * 0.5.95：开机 45 秒内不发布。发布要做的事是"拷 128KB + 新建 OSString +
     * 往父设备 setProperty"，后者要拿 IORegistryEntry 的锁；开机阶段正好是
     * 各路驱动在注册表里互相等待的时候，从 workloop 定时器里插进去风险不成比例。
     * 只补一次心跳，别的什么都不做。
     */
    if (!mtk_log_settled()) {
        sender->setTimeoutMS(1000);
        return;
    }

    /* 0.5.49：每个 tick 先把 lladdr 纠回硬件地址，再发布账本。 */
    mtk_mac_enforce();
    /*
     * 0.6.19：发布器心跳。连读两次差 ~1/5 秒就说明它活着；
     * 差值不动就是它已经停了（0.6.18 那轮读到的 SP77/SP78/SP79 就是停住的快照）。
     */
    {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        t->setProperty("SPPubN", (UInt64)gSmtwPubTicks, 32);
        t->setProperty("SPPubT", (UInt64)(ns / 1000000ULL), 64);
    }
    smtw_publish_tail(t);               /* 0.6.1：5 秒一刷的日志尾巴 */
    if (!gSmtwPubBigDone && gSmtwPubTicks >= SMTW_PUB_BIG_AT_TICK) {
        gSmtwPubBigDone = true;
        smtw_log_publish_impl(t, true);     /* 大块：日志正文 + 启动快照 + 小块 */
    } else {
        smtw_log_publish_impl(t, false);    /* 小块：只有计数器 */
    }
    gSmtwPubTicks++;
    sender->setTimeoutMS(SMTW_PUB_INTERVAL_MS);
}

void smtw_log_start_publisher(OSObject *owner, IOWorkLoop *wl, IOService *target)
{
    (void)wl;
    if (gSmtwPubTimer || owner == NULL || target == NULL)
        return;

    /*
     * 逃生开关：mtknopub=1 完全关掉发布器。
     * 万一仍然卡死，用它把"发布 IORegistry 属性"这条线彻底排除。
     */
    int noPub = 0;
    if (PE_parse_boot_argn("mtknopub", &noPub, sizeof(noPub)) && noPub) {
        IOLog("SimpleMtkWlan: publisher disabled by mtknopub=1\n");
        return;
    }

    /*
     * 关键修复：绝不能复用驱动的 _fWorkloop！
     * 否则 gSmtwPubTimer / gMtkMacTimer 会在持有 _fWorkloop 闸门锁的情况下
     * 调用 setProperty()（抢 IORegistry 锁）和 mtk_mac_enforce()（抢 ifnet 锁），
     * 与 airportd / wifid / configd 形成经典 ABBA 死锁。
     * 这里创建完全独立的私有 IOWorkLoop。
     */
    IOWorkLoop *pubWl = IOWorkLoop::workLoop();
    if (pubWl == NULL)
        return;

    gSmtwPubTimer = IOTimerEventSource::timerEventSource(owner, smtw_log_pub_action);
    if (gSmtwPubTimer == NULL) {
        pubWl->release();
        return;
    }
    if (pubWl->addEventSource(gSmtwPubTimer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(gSmtwPubTimer);
        pubWl->release();
        return;
    }
    target->retain();
    gSmtwPubTarget = target;
    gSmtwPubWorkLoop = pubWl;
    gSmtwPubTicks = 0;
    gSmtwPubBigDone = false;
    gSmtwPubTimer->setTimeoutMS(SMTW_PUB_INTERVAL_MS);

    /* 0.5.50：1 秒 lladdr 纠偏定时器（运行在独立 pubWl 上，不占 _fWorkloop）。 */
    if (gMtkMacTimer == NULL) {
        gMtkMacTimer = IOTimerEventSource::timerEventSource(owner, mtk_mac_timer_action);
        if (gMtkMacTimer != NULL &&
            pubWl->addEventSource(gMtkMacTimer) == kIOReturnSuccess) {
            gMtkMacTimer->setTimeoutMS(1000);
        } else {
            OSSafeReleaseNULL(gMtkMacTimer);
        }
    }
}

void smtw_log_stop_publisher(void)
{
    /* 0.5.50：先收掉 1 秒纠偏定时器。 */
    if (gMtkMacTimer != NULL) {
        gMtkMacTimer->cancelTimeout();
        if (gSmtwPubWorkLoop != NULL)
            gSmtwPubWorkLoop->removeEventSource(gMtkMacTimer);
        OSSafeReleaseNULL(gMtkMacTimer);
    }

    if (gSmtwPubTimer == NULL)
        return;
    gSmtwPubTimer->cancelTimeout();
    if (gSmtwPubWorkLoop != NULL)
        gSmtwPubWorkLoop->removeEventSource(gSmtwPubTimer);
    OSSafeReleaseNULL(gSmtwPubTimer);
    if (gSmtwPubTarget && !gSmtwPubTarget->isInactive())
        smtw_log_publish_impl(gSmtwPubTarget, true);   /* 最后一次全量 */
    OSSafeReleaseNULL(gSmtwPubTarget);
    OSSafeReleaseNULL(gSmtwPubWorkLoop);
}
