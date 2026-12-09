# 阶段 2：27.2 IO80211Family 反汇编结论

日期：2026-12-09 · 目标：macOS 27.2 (26B123) · 源：`BootKernelExtensions.kc`

> 全部结论来自**离线反汇编**（`analysis/kc_dump.py` + `analysis/mk_seg.py` + `analysis/dis27.py`），
> 静态地址可复现，不依赖运行期。
> 运行时地址 = 静态地址 + KASLR slide。

---

## 0. 关键地址（27.2，IO80211Family 静态基址 `0xffffff8001e80000`）

| 函数 | 静态地址 |
|---|---|
| `WCLNetManager::updateBss(bool,bool,bool,int,reason&)` | `0xffffff8001e898be` |
| `WCLScanManager::initWCLScanManager` | `0xffffff8001e97682` |
| `WCLScanManager::scanDoneEventHandler` | `0xffffff8001e97b8c` |
| `WCLScanManager::scanRequestHandler` | `0xffffff8001e97e22` |
| `WCLScanManager::sendRequest` | `0xffffff8001e98fe6` |
| `WCLScanManager::isScanAllowedByOtherActivity` | `0xffffff8001e994e0` |
| ↳ `sendMsgInWcl` **返回非 0 = 被拒**，拒绝码见 §3 | `0xffffff8001e855e0` |
| `WCLScanRequest::createWCLScanRequest` | `0xffffff80020029ee` |
| `WCLScanRequest::getScanRequestForDriver` | `0xffffff8002002e02` |
| `WCLScanRequest::getScanResultsFromStore` | `0xffffff8002002fd2` |
| `IO80211ScanRequest::getScanRequestForDriver` | `0xffffff8001fef4bc` |
| `IO80211ScanSanitizer :: sanitizeScanData` | `0xffffff8001fdda3e` |
| `WCLMngFrameRouter::scanResultEventHandler` | `0xffffff8001fa70f8` |
| `WCLMngFrameRouter::updateScanCacheStore` | `0xffffff8001fa7192` |
| `WCLScanCacheStore::updateOrAddBeacon` | `0xffffff800205662c` |
| `WCLScanCacheStore::updateOrAddBeaconInternal` | `0xffffff80020566ea` |
| `IO80211ScanCacheStore::updateOrAddBeacon`（核心） | `0xffffff8001fd1be8` |
| `IO80211ScanCacheStore::updateScanCache` | `0xffffff8001fd1d78` |
| `IO80211ScanCacheStore::addToScanCache` | `0xffffff8001fd1f58` |
| `IO80211ScanCacheStore::reapOldBeacons(unsigned)` | `0xffffff8001fd330c` |
| `WCLBSSBeacon::fromBeaconData` | `0xffffff8001e84a40` |
| `IO80211BSSBeacon::setBeaconDataFromMsg(BeaconMetaData&,u8*)` | `0xffffff8001fd77cc` |
| `IO80211Glue::routeEventToWcl` | `0xffffff8001e91ab6` |
| `IO80211SkywalkInterface::postMessageInternal` | `0xffffff8001ffd0ce` |
| `IO80211PostOffice::sendMail` | `0xffffff8002046a4e` |
| `IO80211InfraInterface::postMessage`（真正的实现） | `0xffffff8001f669e3` |

---

## 1. **ScanResult 的线格式：`BeaconMetaData` = 0x44 字节 + IE**

`0xffffff8001fa70f8`（`scanResultEventHandler`）：

```asm
; 消息长度必须落在 [0x845, 0x1044] —— 即 0x44 头 + 1..0x1000 字节 IE
movq    $-0x845, %rax
addq    0x8(%rbx), %rax          ; len - 0x845
cmpq    $-0x802, %rax            ; (len-0x845) 与 0xF7FE 无符号比较
jbe    -> 丢弃（len < 0x845）
leaq    0x44(%rsi), %rdx         ; IE 指针 = 消息 + 0x44
jmp     updateScanCacheStore
```

随后 `0xffffff8001fa7192` → `0xffffff800205662c`（WCL 侧）→
`0xffffff80020566ea` → `0xffffff8001fd1be8`（核心）。核心函数无任何长度校验，
直接以 `meta + 0x44` 作为 IE 指针。

**结论**：驱动侧 `WCL.hpp` 的 `BeaconMetadata`（0x44 字节，`ieLength@0x00`，
`ssidLength@0x26`，`bssid@0x29`，`rssi@0x30`，`interval@0x38`，`capability@0x3a`，
`flags@0x40`）**与 27.2 完全一致**。这也是 HANDOVER 里 `bcnIn=bcnPost=129` 却
`Scan Cache=0` 不矛盾的原因：**长度格式没问题，事件在更上游就丢了**。

---

## 2. **ScanDone 的线格式：必须是 4 字节**

`0xffffff8001e97b8c`：

```asm
cmpq    $0x4, 0x8(%r14)          ; len == 4 才继续
jne     -> 打 "scan done message is not of expected length" 并返回 0xE00002BC
```

之后调用 `0xffffff8001e839ea(scanMgr, 3, meta)` → `reapOldRequest()`。

**结论**：`WCL.hpp:444` 的 `typedef uint32_t ScanDonePayload;` 正确，0.5.46 的实测
依然成立。

---

## 3. ★ 新发现：我们的 `postMessage` 返回值恒为 0，但**事件其实没交付**

调用链（27.2 实物）：

```
IO80211Controller::postMessage(iface, msg, data, len, sync)    0x1f99d76
  → PostOffice::sendMail(iface, msg, data, len, sync)          0x2046a4e
      rv = ++sendSelf/*+0x38*/; alloc packet; 入队; signal;
      → **返回 0**
  → 邮局工作队列 → deliverMessage                           0x2046bb4
      → iface->vt[0x168] = InfraInterface::postMessage        0x1f669e3
          if (isCommandProhibited(4)) return;   ← 我们回 false，放行
          if (!safeMetaCast(iface, IO80211InfraProtocol)) return 0xE082280E
          jmp self->vt[0x1de] (0xef0)          = postMessage(apple80211_postMessage_dps*)
              → postMessageInternal           0x1ffd0ce
                  if (!glue/*iface+0x120→+0xd8*/ || sync==false) fallback; return 0
                  glue->retain(); rv = IO80211Glue::routeEventToWcl(...)   0x1e91ab6
                      state = *(glue+0x18)
                      if (!(state->[0x38] & 1)) { log "routeEventToWcl: WCL not ready"; return 0xE00002D8 }
                  glue->release(); return rv
```

要点：

1. **`PostOffice::sendMail` 永远返回 0**，所以 `instance->postMessage(...)` 恒为 0，
   `mtk_wcl_post()` 记的 `ok=fail=0` 里 `fail` 永远是 0 —— **postMessage 的返回值
   完全不能证明事件交付成功**。
2. 真正的返回值在 `postMessageInternal`，而它的结果**只作为 gated 函数的返回值，
   不会回到调用者**。
3. `sync=false` 时直接走 `0x1ffd5d6` 回落（不碰 WCL），返回值恒 0 ——
   这就是 0.6.41 实验 A（`true→false`）"没变化"的原因：**它本来就不该有差别**。

**推论**：`bcnIn=129 && bcnPost=129` 只能说明"129 次调用都进了邮局"，
不能说明 129 次都穿过了 `routeEventToWcl`。`Scan Cache=0` 完全可以和它并存。

---

## 4. 扫描请求进入驱动的三道门（均为 27 内部逻辑，驱动无法绕过）

`WCLScanManager::sendRequest`（`0x1e98fe6`）→
`isScanAllowedByOtherActivity`（`0x1e994e0`）→
`getScanRequestForDriver` → `IO80211ScanSanitizer::sanitizeScanData`（`0x1fdda3e`）

### 门 1：审批（`isScanAllowedByOtherActivity`）

向 5 个 manager 各发一条 `sendMsgInWcl`，**任一返回非 0 即拒绝本次扫描**，
并打 `[wcl] WCLScanManager scan is blocked by other system activity %d`：

| 被问的 manager | 请求头 | 拒绝码 |
|---|---|---|
| WCLNetManager（netManagerInfo） | `0x000F0003`, len 7 | `0x10` |
| WCLRoamManager | `0x00070003`, len 0x18 | `0xE0820442` |
| WCLJoinManager（join status） | `0x00090003`, len 8 | `0xE0820442` |
| WCLNearbyDeviceDiscoveryManager | `0x001C0003`, len 8 | `0xE0822401` |
| WCLGASManager | `0x000A0003`, len 8 | — |

另有 **12 秒冷却**：`0x1e997e9` 用 magic 除法算 `(now - last) >= 12`，
不满足就拒绝（`movb $0, 0x1(%rcx)` 分支）。

还有 IP 解析中的拒绝：`WCLScanManager: IP Resolution in progress, refusing scan attempt`。

### 门 2：op mode（`getOP_MODE`）

`0x1e9907c` 起：`deviceConfig[+0] != 0` → 认为"已关联"，于是读 `0xca7` 的 bit2 等
能力位；`0x1e992d2` 打 `WCLScanManager unable to get op mode from driver`。
驱动若把 `getOP_MODE` 回错，扫描就死在门 2。

### 门 3：`IO80211ScanSanitizer::sanitizeScanData`（对**每个信道**逐个校验）

```asm
0x1fddda5e: movl 0x44(%rsi), %r15d        ; 信道数
            leaq 0x48(%rsi), %r14         ; apple80211_channel 数组（每项 12 字节）
0x1fdddaa6: call isChannelSupportedInCurrentCountry   ; 0x1fdde58
            ; 该函数读 channel.flags(0x8) 的 bit3/bit4/bit13（5G / 2G / 6G）
            ; 6G 再查 bandChannelSet+0xd0 的 e0/e4/e8
            ; 不认识 → 打 "IO80211ScanSanitizer scan request data invalid" 并返回 0
```

信号在 `0x1fdddaef` 里提前出现（`0xe0822401` 只在 **6E** 被过滤时打印），
**不是 6E 问题**；真正让整条请求作废的是上面的 `"scan request data invalid"`。

**这说明 `WCL.hpp::decodeScan` 里的信道过滤（5G/2G 标志位判定、`flags & 0x2000`）
不是可选项**——如果 27 下发的信道表里有它自己认不出的项，请求在 sanitizer 阶段就没了，
`beginWCLScan` 根本收不到（`cmdMask` 缺 0 也就能解释了）。

---

## 5. 缓存淘汰：`reapOldBeacons(unsigned seconds)`

`0x1fd330c`：

```asm
cmpl  $0x1, %esi
adcl  $0x0, %esi          ; 参数 <=1 时按 1
leal  (%rsi,%rsi), %eax
shll  $0x5, %esi          ; esi *= 32
subl  %eax, %esi          ; esi = 30 * max(seconds,1)
```

即**缓存条目的最大寿命 = 30 秒 × 参数**。0.6.25~0.6.27 的"拿到了地址、外网通、但
wdutil 仍 None"完全可能只是"查的时候已经被 reap 掉了"。

---

## 6. 对驱动侧的具体修改建议（按优先级）

### P0 — 给「事件到底有没有进 WCL」加一条确定性证据（只读，不改行为）

**状态：已实现并编译通过（0.6.43）。**

旧探针 `SimpleMtkWlanRoute` 读的 `*(iface+0x120)` 是错的对象。正确读法（与 §3 反汇编逐行对应）：

```c
uintptr_t mid   = *(uintptr_t *)((char *)iface + 0x120);   /* 中间对象 */
uintptr_t glue  = mid ? *(uintptr_t *)(mid + 0xd8) : 0;     /* IO80211Glue */
uintptr_t state = glue ? *(uintptr_t *)(glue + 0x18) : 0;
/* state->[0x38] & 1 == 0  → routeEventToWcl 第一句就丢，事件根本没进 WCL */
```

实现落在 `MtkLog.cpp` 的小块发布器里（由 watchdog 驱动，实际 1 Hz），
新增属性 **`SimpleMtkWlanGlue`**（v=3，实机跑过两轮）：

```
v=3 on=1 n=<采样数> mid=<mid 成功的样本数> glue=<glue 成功的样本数>
    gate=<gate==1 的样本数> qm=<队列头/尾变化次数> bad=<链断的样本数>
    stage=<1..4：断在第几跳，0=全通>
    cur if=0x… mid=0x… po=0x… glue=0x… gvt=0x… st=0x… g=0/1 qh=0x… qt=0x…
```

**实测纠错（2026-12-09）**：`*(iface+0x120)` 是**普通结构体，不是 OSObject**
（首字不是 vtable）。第一版对 `mid` 也要求 vtable，实机 92 个样本全被判死。
现在 vtable 检查只用于 `glue`（Apple 对它 retain/release，确定是 OSObject），
`mid` 只要求规范地址+对齐。

判据：

- `mid=0` ⇒ 连 `iface+0x120` 都不像对象，链在第一步就断；
- `mid>0 && glue=0` ⇒ 27 没挂 WCL 派发对象，ScanResult 全部走回落分支，
  `Scan Cache=0` 与驱动侧填充无关，改 `WCL.cpp` 没用；
- `glue>0 && gate=0` ⇒ 对象在但未就绪，事件丢在 `routeEventToWcl` 第一句；
- `gate>0` ⇒ 事件进过 WCL，问题在 §1 的缓存核心（按 §1 偏移逐字段比对）。

安全约定（写进代码注释）：`mid`/`glue` 必须 vtable 也像内核地址才解引用；
`state` 要求规范地址 + 对齐，且它 `+0x30` 的锁指针也合法（Apple 在
`routeEventToWcl` 里紧接着就锁它）。全程单次对齐读，不遍历链表。
`mtkglue=0` 可整体关掉探针。旧属性 `SimpleMtkWlanRoute` 保留为指路桩。

### P1 — `decodeScan` 的信道过滤（**已复核，优先级下调**）

`WCL.cpp::AirportWCL::decodeScan`（`WCL.hpp:451-479`）现在只处理 2.4/5G 两段
（`flags & 0x8` / `flags & 0x10`），遇到 `flags & 0x2000` 直接跳过。

复核结论：**这个过滤和 27.2 的判定是一致的**。`isChannelSupportedInCurrentCountry`
（`0x1fdde58`）读的正是同一个 `apple80211_channel.flags`（结构内偏移 +8）：

| flags 位 | 含义 | 对应 blocked_bands 位 |
|---|---|---|
| `0x0008` (bit3) | 5 GHz | bit0 |
| `0x0010` (bit4) | 2.4 GHz | bit1 |
| `0x2000` (bit13) | 6 GHz | bit2 |

所以 P1 原本设想的"驱动过滤太严导致请求作废"**不成立**：sanitizer 在我们的
`setWCL_SCAN_REQ` **之前**执行，被它拒掉的请求根本到不了驱动。`cmdMask` 缺
bit 0 只能说明 **Apple 侧压根没调用**，问题在 §4 的门 1（审批）或门 2（op mode），
不在 `decodeScan`。

仍然值得做的小改进（不影响行为）：

- `decodeScan` 丢弃信道时记个数（现在只有 `mtk_wcl_last_chmin/chmax` 的范围），
  否则"请求里明明有 6GHz、结果里没有"这类现象永远看不出来；
- `mtk_wcl_scan_decode_fail` 已经存在，但只在整体解码失败时 +1，
  可以再细分到"count 越界 / ssidLength 越界 / type 越界 / 长度不够"四类。

### P2 — 「WCL not ready」丢弃要计数

`routeEventToWcl` 的 `0xE00002D8` 分支会打印：

```
[wcl] %s@%d:routeEventToWcl: glue is not active, dropping msg<%u>
```

也就是**统一的日志里可以直接 grep 到"哪条消息、被丢在第几句"**：
`log show --last 5m --predicate 'eventMessage CONTAINS "glue is not active"'`。
`%u` 就是消息号（201 = ScanResult），这比 ioreg 计数更直接。**这是我们目前唯一能证明"事件死在 glue 那里"的运行期证据**，
应写进 HANDOVER 的判读清单。

---

## 7. 复现方式

```bash
cd AirportMtkWlan-handover/analysis
P=python3
$P kc_dump.py --entry com.apple.iokit.IO80211Family \
        --text-out /tmp/io_text.bin --syms-json /tmp/io_syms.json
$P mk_seg.py /tmp/io_text.bin /tmp/io.elf 0xffffff8001e80000
$P dis27.py -a 0xffffff8001fa70f8 --len 0x8c      # ScanResult 长度闸
$P dis27.py -a 0xffffff8001e994e0 --len 0x120     # 扫描审批
$P dis27.py -a 0xffffff8001fddda3e --len 0x120    # sanitizer
```

（`dis27.py` 默认反汇编到"下一个符号"，内部函数请显式给 `--len`。）

---

## 8. 装机验证 runbook（0.6.43）

改动只有一个属性（外加一个 boot-arg），不改任何行为路径：

| 位置 | 改动 |
|---|---|
| `MtkLog.cpp` | 新增 `mtk_kptr_ok` / `mtk_obj_ok` / `mtk_kq` 三个只读助手 |
| `MtkLog.cpp` | 5 秒发布器里新增 `SimpleMtkWlanGlue`；`SimpleMtkWlanRoute` 降级为指路桩 |
| `MtkLog.cpp` | 新 boot-arg `mtkglue=0`（默认开） |

构建与产物：

```bash
mkdir -p src093/build/Release/native/obj        # 脚本不会自己建
bash build_gate_full.sh                          # 15 TU，rc=0
# 产物：src093/build/Release/gate/AirportMtkWlan.bin（2,875,360 字节）
```

安装用参数化的 `install_0643.sh`（默认 dry-run，不碰 config.plist）：

```bash
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext          # 预览
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext --apply  # 写入
```

装到 27 之后**等 30 秒**再读，因为发布器每 5 秒一次、要给 `glue` 留出挂载时间：

```bash
ioreg -l -w0 -p IOService -n pci8086,xxxx | grep -E 'SimpleMtkWlan(Glue|Wcl|Scan)'
# 或者沿用 tools/mtklog.sh

log show --last 5m --predicate 'eventMessage CONTAINS "glue is not active"'
```

判定表：

| `SimpleMtkWlanGlue` | 含义 | 下一步 |
|---|---|---|
| `glue=0`（`mid>0`） | 27 没挂 WCL 派发对象，ScanResult 全走回落 | 停止改 `WCL.cpp`；研究 27 何时/是否会为三方 kext 建 glue |
| `glue>0 gate=0` | 对象在但未就绪，事件丢在第一句 | 对齐 `routeEventToWcl` 的就绪条件，或等就绪后再投 |
| `gate>0 qm>0` | 事件进了 WCL 且队列在动 | 转 §1：按缓存核心的字段偏移逐项比对 |
| `gate>0 qm=0` | 事件进了 WCL 但队列没动 | 看 glue 的工作队列是否在跑（`state+0x68` 的 work source） |
| `bad` 持续增长 | 指针链本身不可信 | 关掉探针（`mtkglue=0`）并回报，不要再往下读 |

回退：去掉 `SimpleMtkWlanGlue` 只影响诊断；若怀疑探针本身有问题，boot-args 加
`mtkglue=0` 即可，无需重装 kext。
