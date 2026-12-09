# 27 移植：源码通读与下一步计划

日期：2026-12-09（基于 `AirportMtkWlan-27-handover-20261209.tar.gz`）

这份文档是接手 26→27 移植时的第一手通读笔记：**哪些结论是源码里已经实证过的、
哪些是注释里的推断、哪些在本机已经当场验证或纠正**，以及下一步该修什么。

---

## 0. 本机环境（已验证）

| 项 | 结果 |
|---|---|
| 系统 | macOS 27.2 (26B123)，Darwin 27.2.0，x86_64 |
| 本机 swift/CLT | `/Library/Developer/CommandLineTools` **不存在**（`xcode-select` 报错） |
| 可用工具链 | `/Volumes/Tahoe/Library/Developer/CommandLineTools`（Apple clang 21.0.0，SDKs 里有 `MacOSX.sdk`） |
| 内核集合 | `/System/Library/KernelCollections/BootKernelExtensions.kc`（可读，含 `com.apple.iokit.IO80211Family` 全部符号，18762 个） |
| 全量构建 | `bash build_gate_full.sh` ✅ 15 个 TU 全过，链接 rc=0，产物 2,874,616 字节 |

两个坑：

1. `build_gate_full.sh` 只 `mkdir -p "$OUT"`，**不建 `$OBJ`**，第一次跑全是
   `unable to open output file .../native/obj/*.o`。先 `mkdir -p src093/build/Release/native/obj`。
2. 脚本里的 CLT 搜索路径包含 `/Volumes/*/...`，正好命中 Tahoe 卷上的 CLT，所以能编。
   换机器时如果没有 CLT，构建和 `otool/nm` 都不可用。

---

## 1. 源码结构（真正需要改动的地方）

```
src093/AirportMtkWlan/
  AirportItlwmSkywalkInterface.{hpp,cpp}   接口层：虚表打补丁、SSID/BSSID 读数、WCL 生命周期
  AirportItlwmV2.{hpp,cpp}                 控制器：watchdog(1s) 里发布属性 + 调 WCL 保活
  WCL/WCL.cpp (5485 行)                    27 适配的核心：命令分发、扫描、关联、BSS 交付
  WCL/WCL.hpp                              线格式（BeaconMetadata / LqmUpdate / ScanDone=4B …）
  MtkLog.cpp (1812 行)                     ioreg 诊断面板（Scan Cache Count、cmdMask、Route…）
  mtk_vttramp.cpp                          800 个透传蹦床（mtkvtrace=1 时的全槽位追踪）
SimpleMtkWlan/hal_mwx/MtkMwx.cpp (12182 行)  MT7922 硬件层，26→27 基本不动
mtk80211/                                   net80211 与 compat 层，26→27 基本不动
```

分层结论：**26→27 的适配 90% 集中在 `WCL/` 和 `AirportItlwmSkywalkInterface.cpp`**，
硬件层（MtkMwx）和工作区已经稳定（“能扫到 AP、PCI 匹配、能收 WCL 命令”）。

---

## 2. 已经实证的链路（可以直接信）

### 2.1 驱动 → 27 的事件通道（`MtkLog.cpp:95-117` 的记录 + 我今天的反汇编复核）

```
postMessage(msg,data,len,sync)
  → [iface+0x120] = IO80211PostOffice 等中间对象 ctl（空则静默返回）
  → ctl vt[0x120] = sendMail
  → IO80211PostOffice::deliverMessage → iface vt[0x360] = IO80211InfraInterface::postMessage
  → reportDataPathEvents → 工作队列 → reportDataPathEventsGated
  → postMessageInternal → *(iface+0x120)->[0xd8] = IO80211Glue
  → IO80211Glue::routeEventToWcl(msg,data,len)      ← 静态 0xffffff8001e91ab6
       state = *(glue+0x18)
       if ((state->[0x38] & 1) == 0) return 0xe00002d8;   ← “glue 没就绪”，事件在这丢
       ...
```

我今天用 KC 里的符号表把 `routeEventToWcl` 静态地址钉死了：**0xffffff8001e91ab6**，
属于 `__TEXT` 段；`IO80211Family` 在 27.2 的静态基址是 **0xffffff8001e80000**
（26 是 `0x...0c00000` 那一档，所以源码注释里的地址全部要按 27.2 重核一遍）。

### 2.2 关键函数静态地址（27.2 / 26B123，KC 符号表）

| 符号 | 静态地址 |
|---|---|
| `WCLNetManager::updateBss(bool,bool,bool,int,reason&)` | `0xffffff8001e898be` |
| `WCLScanManager::scanDoneEventHandler` | `0xffffff8001e97b8c` |
| `WCLScanManager::scanRequestHandler` | `0xffffff8001e97e22` |
| `WCLScanManager::sendRequest` | `0xffffff8001e98fe6` |
| `WCLScanCacheStore::updateOrAddBeacon(BeaconMetaData&,u8*)` | `0xffffff800205662c` |
| `WCLBSSBeacon::fromBeaconData` | `0xffffff8001e84a40` |
| `IO80211BSSBeacon::setSSID` | `0xffffff8001fda3f0` |
| `IO80211Glue::routeEventToWcl` | `0xffffff8001e91ab6` |
| `IO80211Glue::receiveMessageInternal` | `0xffffff8001e91b8c` |
| `IO80211InfraInterface::setCurrentApAddress` | `0xffffff800206f3e6` |
| `apple80211setSSID(iface, apple80211_ssid_data*)` | `0xffffff8001f6bca2` |
| `IO80211InfraProtocol::gMetaClass` | `0xffffff80021bcee0` |
| vtable `IO80211InfraProtocol / InfraInterface / SkywalkInterface` | `0x2192e20 / 0x21a9018 / 0x2198750` |

槽位间距（给虚表补丁用）：
`InfraProtocol 槽 0..118` → `InfraInterface 槽 119..766` → `SkywalkInterface 槽 767..1261`。
**0x1098/8 = 531 → getWCL_BSS_INFO；0xcf8/8 = 415 → isCommandProhibited**，
与源码注释一致（0.6.5 已实测过）。

### 2.3 工具（本次新增，放在 `analysis/`）

```bash
OBJ=/Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-objdump
python3 analysis/kc_dump.py --entry com.apple.iokit.IO80211Family \
        --text-out /tmp/io_text.bin --syms-json /tmp/io_syms.json
python3 analysis/mk_seg.py /tmp/io_text.bin /tmp/io.elf 0xffffff8001e80000
$OBJ -d --start-address=0xffffff8001e898be --stop-address=0xffffff8001e89a00 /tmp/io.elf
```

（本机没有 capstone/keystone；手工拼的 Mach-O 被 LLVM 21 拒收，所以 `mk_seg.py` 生成最小 ELF。）

---

## 3. 已知死路（HANDOVER.md 的记录 + 我这次读源码的复核）

| 实验 | 结论 | 源码位置 |
|---|---|---|
| `postMessage(..., true→false)` | 无效，bcnIn=bcnPost=129、缓存仍 0 | `WCL.cpp:3457-3466` |
| ~~`SimpleMtkWlanRoute`~~ | **0.6.43 已纠正**：错的是取址不是链。正确链 `mid=*(iface+0x120)` → `glue=*(mid+0xd8)` → `state=*(glue+0x18)`；新属性 `SimpleMtkWlanGlue` | `MtkLog.cpp` 0.6.43 段 |
| SSID 自检补丁 `mtkSsidBodyValid/mtkRepairBeaconSsid` | 无害，非解药 | `WCL.cpp:2204-2273` |
| dyld 共享缓存打补丁 | 高风险，禁止 | — |
| 从 WCL 事件线程里调 `setLinkState` | 自锁、开不了机 | `WCL.cpp:4694-4720,4949-4958` |
| `mtkPatchUpdateBss`（CR0.WP 写内核代码段） | 默认 gated off（`mtkub=1` 才开） | `WCL.cpp:2378-2566` |
| 私有虚表位移（`mtkvtbase=608`，531 强制 1:1） | 0.6.x 的默认路径，**现在没有校验它是否还对得上 27.2** | `AirportItlwmSkywalkInterface.cpp:1270-1320` |

---

## 4. 卡住的现状（HANDOVER.md 2026-11-22）

- 能扫到 AP：`bcnIn` 有计数（129 / 39）
- 能收 WCL 命令：`cmdMask = 0xb001`（历史成功态 0xb007），缺槽 1 `beginWCLJoin`、槽 2 `abortWCLJoin`
- `Scan Cache Count = 0`（Apple 侧扫描缓存空）
- `ssid=0/0`、`bssid=0/0`（SSID 交付不到上层）
- “点 Wi-Fi 卡死”= mds 崩溃循环刷日志堵住磁盘 IO，**不是驱动**

我的判读（源码复核后）：

1. `bcnIn=129 && bcnPost=129` 只能证明**调用过 `postMessage` 且返回 0**，
   不能证明事件穿过了 `routeEventToWcl`。`mtk_wcl_post()` 只看返回值，
   返回值来自 `PostOffice::deliverMessage → InfraInterface::postMessage`，
   而事件在更下游的 `reportDataPathEventsGated`（工作队列）才真正进 glue。
   所以 **Scan Cache=0 与 bcnPost=129 并不矛盾**，这也解释了 HANDOVER 里
   “实验 A（sync=false）无效”的结果。
2. `cmdMask=0xb001` = 槽 0（SCAN_REQ）、12（lifecycle）、13（copy channels）；
   缺 1/2 = 27 从未把关联请求送到 `beginWCLJoin`。所以“关联”这条路的
   第一要务仍是**先让扫描缓存非空、网络列表出现、27 才会发 join**。
3. 0.6.27~0.6.31 曾经有“关联后拿到地址、外网通”的成功态（`WCL.cpp:99-101` 注释），
   后来被 474 注入 / BSSID 修复 / `mtk_keep_abort` 等一堆补丁掩盖。这些补丁都在
   默认开启路径上，**互相之间有覆盖关系，是当前最大的一致性风险**。

---

## 5. 下一步计划

按“先取证、再动刀、每步可回退”的顺序，一次只验证一条假设。

### 阶段 0：把基线冻结（不做任何行为改动）

- [x] 全量构建通过（0.6.42 基线）
- [ ] 在 27 上跑一轮，抓三样东西：`ioreg -l -w0 -p IOService -n ...` 的
      `SimpleMtkWlanWcl / SimpleMtkWlanScan / SimpleMtkWlanBss2 / SimpleMtkWlanTrace / SimpleMtkWlanVtMap`、
      `wdutil info`、`log show --last 5m --predicate 'subsystem contains "wifi"'`
- [ ] 确认 27.2 上 `__TEXT` 基址 + slide 与我们反汇编用的静态地址对得上
      （用 `SimpleMtkWlanGate` 里打印的 `0xcf8/0x1098` 槽值反推）

### 阶段 1：给“事件是否真的进了 glue”加一条确定性证据（只读，风险最低）

> **2026-12-09 更新：本阶段已落地（0.6.43），见 `PHASE2-FINDINGS.md` §6/§8。**
> 结论先行：旧 `SimpleMtkWlanRoute` 的错在取址——`*(iface+0x120)` 是中间对象
> （mid），glue 在 `*(mid+0xd8)`。新属性 `SimpleMtkWlanGlue` 按
> `mid → glue → state+0x38&1` 取值，并统计 `mid/glue/gate` 各自成功多少次。

`MtkLog.cpp` 现有的 `SimpleMtkWlanRoute` 已经被证伪（读的是 `glue+0xd8`）。
真正的判据在 `routeEventToWcl` 里：**`state = *(glue+0x18)`，`state->[0x38]&1`**。
具体做法：

1. 在 `postMessage` 的同一条链上，用 `iface+0x120` → `glue`，
   读 `*(glue+0x18)`，再读 `state+0x38` 的最低位 —— 这是**只看不写**，
   与 `MtkLog` 里现有的只读探针同一性质。
2. 同时记录 `*(glue+0x10)`（表结构）与 `*(glue+0xd8)`（`IO80211Glue` 对象）
   在**不同时刻**的值，用“同一属性、5 秒发布”的方式观察是否从 0 变为非 0。
   0.6.42 的 `Route` 之所以是垃圾，是因为 `iface+0x120` 被当成了对象去解引用，
   而实际 `*(iface+0x120)` 本身才是 glue（0.5.97 的注释已写清）。
3. 判读：
   - `state->[0x38]&1 == 0` → 事件确实全部丢在 `routeEventToWcl` 第一句，
     那么“Scan Cache=0”就与驱动侧填充无关，改驱动没用，必须改成
     **让 glue 就绪之后才发布**（或改用 DriverAvailable 的重播时机）。
   - 该位为 1 而缓存仍 0 → 事件穿过了，问题在 `WCLScanCacheStore::updateOrAddBeacon`
     （`0xffffff800205662c`）对 `BeaconMetaData` 字段的校验，那里才是要逐字节对齐的地方。

### 阶段 2：用离线反汇编对齐线格式（不重启也能推进）

已有 `analysis/` 两个脚本，可以直接拆：

- `WCLScanCacheStore::updateOrAddBeacon`（`0xffffff800205662c`）：
  `BeaconMetaData` 的前 0x44 字节里哪些字段被读、`ssid/ssidLength/flags`
  是否按 `WCL.hpp` 的假设落位。
- `WCLBSSBeacon::fromBeaconData`（`0xffffff8001e84a40`）：
  `flags` bit1/bit2 的判定（`WCL.hpp:52-64` 注释说的 `testb $0x6`）是否还在 27.2 成立。
- `WCLScanManager::scanDoneEventHandler`（`0xffffff8001e97b8c`）：
  确认 `ScanDone` 仍是 4 字节（`WCL.hpp:431-445`，0.5.46 已实测）。

这一步产出的是“线格式对不对”的硬结论，比再打十个 boot-arg 有用。

### 阶段 3：修默认路径的 patch 冲突（关联侧）

`AirportItlwmSkywalkInterface.cpp` 的私有虚表位移（`shiftAt`、`base27=608`、531 强制 1:1）
是为“26 的头 vs 27 的表”补的。**现在头文件是 `macOS26/`，位移是否还需要、是否还错**，
没有任何记录。建议：

- 先用 `SimpleMtkWlanVtMap`（460..620 的真实落点）对上木表；
- 若 531 已经 1:1，则删掉位移分支，让表直接 1:1 拷贝；
- 这一步只改“表怎么装”，不改任何业务逻辑，出问题可以直接用 `mtkvtbase=0` 回退。

### 阶段 4：只在阶段 1/2 有结论后才碰关联

关联侧现有补丁：`mtk_keep_abort`(默认 1)、474 注入 BSSID(`mtk_474_inject`)、
`mtk_n_bssid_fix`(默认 1)、212/216/213 的投递顺序、`deferLinkUp(300)`。
这些在 `WCL.cpp:4500-4980` 里互相交叉。**不要在扫描缓存还是 0 的情况下去调它们**：
27 不发 join（`cmdMask` 缺槽 1/2），这些代码根本走不到。

---

## 6. 风险与红线（继续沿用 HANDOVER.md）

- 绝不在 WCL 事件线程里 `runAction` 拿同一把 commandGate；绝不在热路径 `setProperty`。
- 内核代码段补丁（`mtkPatchUpdateBss`）保持默认 gated off。
- 不动 dyld 共享缓存。
- 每次只开一个 boot-arg，且默认关；坏了一次开机去掉参数即可回退。
- 本机没有 EFI 挂载记录，安装脚本（`install_064*.sh`）里的路径与 ESP 编号**不可直接复用**。
