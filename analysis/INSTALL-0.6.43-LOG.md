# 0.6.43 装机记录（2026-12-09 20:33，本机 macOS 27.2 / 26B123）

## 一、动手前发现的实机状态（和交接文档不一致的地方）

| 项 | 交接文档的说法 | 本机实况 |
|---|---|---|
| 27 驱动怎么加载 | `EFI/OC/Kexts/AirportMtkWlan27.kext`，由 OpenCore 注入 | 目录**在**，但 `config.plist` 的 `Kernel:Add` 里**没有这个条**——从来没被注入过 |
| 当前驱动版本 | 0.6.42 能扫 AP | `kmutil showloaded` 里没有任何 Mtk Wi-Fi kext；本次启动没加载 |
| `AirportMtkWlan.kext`（0.4.93） | — | `Kernel:Add:3`，`Enabled=False`（今天 20:17 被关的，备份名 `bak-wifioff`），`Min/Max = 25.0.0/25.99.99`，只服务 macOS 26 |
| 旧安装脚本 | 换机器必须改 | **已确认危险**：`install_0642.sh` 写死 `Kernel:Add:47`，而本机 47 是 `NVRMFB.kext`。真跑一遍会把 NVRMFB 的 Enabled/Comment 覆盖掉 |

另外两个只有实机能发现的问题：

1. **`build_gate_full.sh` 产出的是不可用的 kext。**
   它只编 16 个 TU，`ieee80211_input` / `ieee80211_encap` / `ieee80211_ioctl` 等
   全是**未定义**（`U`），而能用的 0.6.42 里它们是 `T`。门禁脚本"链接 rc=0"只是因为
   kext 链接允许未解析符号，装上去会加载失败。
   对比：门禁版 114 个 `ieee80211_*` 定义、1002 个未定义；正确版 414 / 958。

2. **`build.json` 缺 `mtk_vttramp.cpp`。**
   用 `build.sh`（57 源）编出来会多出 6 个未定义符号
   （`_g_mtk_real` / `_g_mtk_hits` / `_g_mtk_args` / `_g_mtk_total` /
   `_g_mtk_distinct` / `_mtk_tr_table`），正是 vttramp 的全局量。
   把 `AirportMtkWlan/mtk_vttramp.cpp` 加回 `build.json`（→ 58 源）后，
   未定义符号表与 0.6.42 **逐条一致**（958 = 958，diff 为空）。

## 二、正确的构建方式

XTools 不在 `/Library/Developer/CommandLineTools`，而在 Tahoe 卷上，必须给 `DEVELOPER_DIR`：

```bash
cd src093
export PATH="$HOME/.local/bin:$PATH"
export DEVELOPER_DIR=$DEVELOPER_DIR
bash build.sh          # 58 sources -> build/Release/AirportMtkWlan.kext，自动 ad-hoc 签名
```

> 注：每次 `build.sh` 的产物 sha 都不一样，因为链接器每次给 `LC_UUID` 生成随机值
> （16 字节，位于 load commands 区）。实测两次构建：`__text`（0x4d0..0x86f12）
> 与 `__data`（0xa3cf0..0x2991b8）**逐字节相同**，差异只在 load commands +
> `__LINKEDIT` 的签名元数据。所以"sha 不同"不等于"代码不同"；
> 要比较构建是否一致，请比较 414/958 这两个符号计数。

本次产物：`build/Release/AirportMtkWlan.kext`
- `CFBundleVersion = 0.6.43`
- 二进制 3,196,608 字节
- sha256 `537e59c5991dcb1a600ea4e3f381a6fdb7718a98edc35555d4af2f92baef16b3`
- 定义符号 2951 个（0.6.42 是 2942，多出来的 9 个正好是新探针的静态量）
- 未定义符号 958 个，与 0.6.42 完全一致

`kextlibs` 会报 "958 symbols not found"，用 0.6.42 做对照也报同样数字——
那是它看不到 BootKernelExtensions.kc，不是缺陷。

## 三、改了哪些文件

EFI 分区：`/dev/disk1s4`（macOS 27 的 EFI，挂载点 `/tmp/efi1s4`）

`EFI/OC/Kexts/AirportMtkWlan27.kext/`：

| 文件 | 动作 |
|---|---|
| `Contents/MacOS/AirportMtkWlan` | 换成 0.6.43（sha 见上） |
| `Contents/Info.plist` | 换成 0.6.43（`CFBundleVersion=0.6.43`） |
| `Contents/_CodeSignature/CodeResources` | 同步更新 |
| 旧二进制 | 移到 `EFI/OC/Kexts/_AirportMtkWlan27-backups/AirportMtkWlan.bak-1209-203353`（0.6.42，sha `18b9fff6…`） |
| 旧的 9 个 `*.bak-20261119-*` | 一并移出 bundle —— 它们躺在 `Contents/MacOS/` 里会让 `codesign --deep` 直接失败 |

`EFI/OC/config.plist`：

- 备份：`config.plist.bak-add27-1209-203447`
- 只在**末尾追加**一条 `Kernel:Add:49`：

```
Arch           = x86_64
BundlePath     = AirportMtkWlan27.kext
Comment        = AirportMtkWlan 0.6.43 P0 glue probe
Enabled        = true
ExecutablePath = Contents/MacOS/AirportMtkWlan
MinKernel      = 27.0.0     # 本机 uname -r = 27.2.0，别按营销版本号推
MaxKernel      = ''         # 留空；跨大版本时用 MinKernel 卡
PlistPath      = Contents/Info.plist
```

前 49 条逐条比对**完全未变**（`PlistBuddy` 追加，不重排、不重写）。`plutil -lint` OK。

## 四、验证结果

- `plutil -lint Contents/Info.plist` → OK
- `codesign --verify --deep --strict` → 通过（adhoc）
- bundle 里只剩 3 个文件：`Info.plist` / `MacOS/AirportMtkWlan` / `_CodeSignature/CodeResources`
- 二进制含 `Rebuilt-0.6.43-glue`、`SimpleMtkWlanGlue`、`mtkglue` 三个字符串
- EFI 剩余 18 MiB

## 五、重启后怎么读（关键）

**先别急着点 Wi-Fi。** 等 30 秒让发布器跑几轮，然后：

```bash
ioreg -l -w0 | grep SimpleMtkWlanGlue
```

把 `mid` / `glue` / `gate` 三个数记下来，对照下表：

| 读数 | 含义 | 下一步 |
|---|---|---|
| `glue=0`（`mid>0`） | 27 没给这个 kext 挂 WCL 派发对象 | 停止改 `WCL.cpp` 填充；研究 27 何时为三方 kext 建 glue |
| `glue>0 gate=0` | 对象在但未就绪 | 事件丢在 `routeEventToWcl` 第一句；对齐就绪条件 |
| `gate>0 qm>0` | 事件进了 WCL 且队列在动 | 转缓存核心，按 `PHASE2-FINDINGS.md` §1 逐字段比对 |
| `gate>0 qm=0` | 进了 WCL 但队列不动 | 查 glue 的工作队列（`state+0x68`）是否在跑 |
| `bad` 持续涨 | 指针链不可信 | boot-args 加 `mtkglue=0` 关掉探针 |

交叉验证（更直接）：

```bash
log show --last 5m --predicate 'eventMessage CONTAINS "glue is not active"'
```

出现 `dropping msg<201>` 就是 ScanResult 死在 glue 门口。

## 六、回退（三种，从轻到重）

1. **只关探针**：boot-args 加 `mtkglue=0`，不用改任何文件。
2. **回 0.6.42**（本次替换前的版本）：
   ```bash
   # 重新挂 EFI 后
   cp _AirportMtkWlan27-backups/AirportMtkWlan.bak-1209-203353 \
      AirportMtkWlan27.kext/Contents/MacOS/AirportMtkWlan
   cp _AirportMtkWlan27-backups/Info.plist.bak-1209-203353 \
      AirportMtkWlan27.kext/Contents/Info.plist
   codesign --force --deep --sign - AirportMtkWlan27.kext
   ```
3. **回 0.6.37（已验证可开机）**：把 `AirportMtkWlan27.kext.prev` 整个替换
   `AirportMtkWlan27.kext`，或直接把 `Kernel:Add:49` 的 `Enabled` 改 false。
4. **配置回退**：`cp config.plist.bak-add27-1209-203447 config.plist`。

> 注意：`Kernel:Add:3` 的 `AirportMtkWlan.kext`（0.4.93，macOS 26 用）在本次操作前
> 就是 `Enabled=False`，**我没有动它**。如果 macOS 26 那边也要 Wi-Fi，需要单独打开。

---

## 七、第一次重启（20:43）失败：Kernel 版本闸写错了

### 现象

`kmutil showloaded` 里没有 `com.nullmoth.AirportMtkWlan`；统一日志里
`AirportMtkWlan` / `nullmoth` 一条都没有 —— 不是"加载失败"，是**根本没被注入**。

### 根因

我把 `MinKernel/MaxKernel` 按"macOS 26 → Darwin 25、macOS 27 → Darwin 26"推成了
`26.0.0 / 26.99.99`。**这台机器的 `uname -r` 是 `27.2.0`**，于是
`27.2.0 > 26.99.99`，OpenCore 直接跳过该条目。

对照同机已经加载成功的条目：

| 条目 | MinKernel | MaxKernel | 结果 |
|---|---|---|---|
| `NVRM.kext` (37) | `27.0.0` | `''` | 已加载 |
| `NVAccel.kext` (45) | `27.0.0` | `''` | 已加载 |
| `NVRMFB.kext` (47) | `27.0.0` | `''` | 已加载 |
| `AirportMtkWlan27.kext` (49) | ~~`26.0.0`~~ → `27.0.0` | ~~`26.99.99`~~ → `''` | 待验证 |

### 修正

```bash
PlistBuddy -c "Set :Kernel:Add:49:MinKernel 27.0.0" \
           -c "Set :Kernel:Add:49:MaxKernel "        config.plist
```

备份：`config.plist.bak-darwin27-<时间戳>`。改完 `plutil -lint` OK，前 49 条仍未变。

### 教训（写进清单）

- **不要按 macOS 营销版本号推 `MinKernel`**，直接 `uname -r` 看实际 Darwin 版本。
- 新条目要照着"同机已加载成功"的条目抄字段，而不是照文档抄。
- 判断"有没有被注入"看两点：`kmutil showloaded` 有没有这个 bundle id；
  `log show` 里连一句都没有 = 没注入（而不是加载失败）。

### 另外发现（暂未处理）

OpenCore 日志开头有两行：

```
OCS: No schema for MaxKernel at 2 index, context <Add>!
OCS: No schema for MinKernel at 2 index, context <Add>!
```

这两行在本次修改前就存在（改配置前那台机器也能启动），且 NVRM 等条目同样带
`MinKernel/MaxKernel` 仍能加载，所以判断为**无害噪声**，暂不处理。
如果后续出现"某条目莫名不生效"，再回头看这里。

---

## 八、第二次重启（21:06）成功了，但探针第一跳判错

### 好消息

```
com.nullmoth.AirportMtkWlan (0.6.43)  <67 66 52 50 15 5 4 3 1>
```

kext 加载成功，OpenCore 注入路径和签名都没问题。`MinKernel=27.0.0` 是对的。

### 探针读数

```
SimpleMtkWlanGlue = v=2 on=1 n=92 mid=0 glue=0 gate=0 qm=0 bad=92
                    cur if=0xffffffa4af54c000 mid=0xffffff9648f34400
                        glue=0x0 st=0x0 gate=0 qh=0x0 qt=0x0
```

`n=92`（发布器实际是 1 Hz，由 watchdog 驱动）全是 `bad`，`mid=0` 但
`cur mid` 里有值 —— 说明 `mid` **读出来了**，却被我的 `mtk_obj_ok` 判死。

### 原因：`*(iface+0x120)` 不是 OSObject

`mid = 0xffffff9648f34400` 是规范地址、8 字节对齐，但**首字不是 vtable**。
它是个普通结构体：Apple 只按字段用它（`mid+0xd8` = WCL glue，
`mid+0xb18` = postOffice），从不 retain/release 它。

对比之下 `glue` 是真 OSObject —— `postMessageInternal` 里有
`call *0x20(%rax)` / `call *0x28(%rax)`（retain/release）。

所以 vtable 检查只该用在 `glue` 上，`mid` 只要求规范地址 + 对齐。

### v=3 探针（已装，待重启验证）

- `mid` 只做规范地址+对齐；`glue` 保留 vtable 检查
- 新增 `stage`：1=if 挂 / 2=mid 挂 / 3=glue 挂 / 4=state 挂，**下次一眼看出断在哪**
- 新增 `po=*(mid+0xb18)`（postOffice）交叉验证 mid 确实是那个对象
- 新增 `gvt=*(glue)` 把 glue 的 vtable 打出来

新格式：

```
v=3 on=1 n=… mid=… glue=… gate=… qm=… bad=… stage=0
    cur if=0x… mid=0x… po=0x… glue=0x… gvt=0x… st=0x…
    g=0/1 qh=0x… qt=0x…
```

---

## 九、第三次重启（21:11）：链路全通，Scan Cache 不再是 0

```
SimpleMtkWlanGlue = v=3 on=1 n=84 mid=77 glue=75 gate=75 qm=1 bad=9 stage=0
                    if=0xffffff8b5c72c800 mid=0xffffff9029361d00 po=0x0
                    glue=0xffffff99c2bd3b80 gvt=0xffffff8012582b18
                    st=0xffffff8b5c513700 g=1 qh=0xffffff8b5c513720 qt=0xffffff8b5c513720
```

- `stage=0`：四跳全通
- `g=1`（75/75 个样本）：**`routeEventToWcl` 的就绪位是开的**
- `po=0`：`*(mid+0xb18)`（postOffice）为 0。**这条待查** ——
  `IO80211Controller::postMessage` 第一步就是读它，若真的为 0，
  它会在发事件前直接 return 0（看起来像成功）。

### 20 秒增量采样

| 计数 | T0 | T+20s | 含义 |
|---|---|---|---|
| `c0` | 11 | 13 | 27 在持续请求扫描 |
| `bcnIn` / `bcnPost` | 145 | 171 | 信标在持续投递 |
| `done` | 10 | 13 | ScanDone 正常收尾 |
| `nodes` | 30 | 31 | net80211 节点在涨 |
| `join` / `assoc` | 0 / 0 | 0 / 0 | **27 从未请求关联** |

### 用户态确认

```
wdutil info → Scan Cache Count : 23 → 24
```

**这是移植以来第一次非 0。** 交接文档里"Scan Cache Count 恒为 0"的结论
在这台机器上不成立 —— 它此前从没真正加载过这个驱动（见第七节）。

因此 `cmdMask=0xb001` 也不能再当"故障"看：bit0 有值（c0=13）说明 27 在扫，
缺 bit1 只说明**还没点网络**。

### 当前唯一缺口

`join=0`、`assoc=0`、`wdutil` 里 SSID/BSSID 仍为 None、`en1 status: inactive`。
下一步就是让 27 发一次 join：点一下 Wi-Fi 菜单里的网络。

---

## 十、点网络后整机卡死（21:20:50 第 5 次重启）

### 现象

点 Wi-Fi 菜单里的网络后**过一会**整机卡死，硬重启。重启后驱动仍加载，
`join=0`、`cmdMask=0xb001` —— **`beginWCLJoin` 一次都没被调用过**，
所以卡死不在我们的关联代码里。

### 先排除的两个"假警报"

1. **mds/NTFS 洪水**：交接文档说卡死是 mds 刷日志。实测当前 `mds` CPU 0.0%，
   `dmesg` 里没有 `tx_flush` / `CI exception` 风暴。**本次不是这个原因**。
2. **vtable 484 补丁**：把运行期的 `SimpleMtkWlanVtMap`（460..620 的落点）
   按 `mtk_vt_stub` 反解回符号，确认：

   | 槽 | 我们的落点 |
   |---|---|
   | 478 | `getCHANNEL` |
   | 479 | `getPOWERSAVE` |
   | 480 | `getTXPOWER` |
   | 481 | `getRATE` |
   | 482 | `getOP_MODE` |
   | 483 | `getRSSI` |
   | **484** | **`getSUPPORTED_CHANNELS`** ← 补丁生效 |
   | 485 | `getGUARD_INTERVAL` |
   | 490 | `getCHANNELS_INFO` |

   而 27 确实在调 `getOP_MODE`（`opmode=159`）和 `getSUPPORTED_CHANNELS`
   （信道表正常），说明 477 起的 +1 位移**至少在这几格是对的**。
   → `mtkvt484=1` 是**载荷**，不能删。

### 头号嫌疑：`mtkvtrace=1`

`SimpleMtkWlanTrace` 显示 `armed=783 n=131 tot=29232` —— 整张 783 槽虚表
被换成了手写汇编蹦床，每次虚调用都要先 `call mtk_vt_trace_c` 再
`jmp *g_mtk_real[slot]`。这是纯诊断模式（0.5.29 加的实验武器），
却一直挂在 boot-args 里。

点网络时 27 会密集调用一批此前没走到的虚槽（关联候选、链路状态、BSS 查询），
任何一个槽的蹦床有问题就是野跳 → 整机卡死。这比"过一会"更符合
"点到某个特定槽才死"的形态。

### 本次改动（已写入 EFI）

boot-args 里删掉 `mtkvtrace=1`，保留 `mtkvt484=1`：

```
… a2xcpus=32 mtkvt484=1 tsc=reliable a2xbootarm=1
```

备份：`config.plist.bak-mtkclean-*`。

### ⚠️ 操作事故记录（差点写错盘）

这次重启后 **磁盘编号整体互换**：macOS 的 EFI 从 `disk1s4` 变成了 `disk0s4`，
而 `disk1s4` 变成了 **Windows Recovery（995 MB）**。我按旧编号 `dd` 备份时
读的是 Recovery 分区（读了 949 MB，已删除）。

**规则：每次重启后先 `diskutil info <dev>` 确认卷标/文件系统，再动手。**
这次是靠 `du`/`dd` 的字节数才发现不对，纯属运气。

### 下一步

1. 重启（trace 已关），再点一次网络。
2. 若还卡：把 `Kernel:Add:49` 的 `Enabled` 改 false，确认机器稳定，
   然后在**没有驱动**的基线上继续离线分析（不占用户时间）。

---

## 十一、去掉 mtkvtrace 后仍然卡死 → 转向"闸门重入"死锁

### 事实

- 第三次重启后机器稳定 36 分钟（`n=2559` 采样、`stage=0 g=1`），但**点网络后再次整机卡死**。
- 说明 `mtkvtrace=1` 的 783 个蹦床**不是**卡死主因（已移除，问题依旧）。
- 卡死时 `beginWCLJoin` 仍未调用（`join=0`），所以不是关联代码本身。

### 代码里找到的确定性死锁（0.6.44 修复）

`updateWCLLinkQualityGated()` 第一句就要求：

```c
if (!queue || !queue->inGate()) return kIOReturnNotPermitted;
```

也就是说它**只能在闸门里跑**。可是 `updateWCLLinkQuality()` 的实现是：

```c
_fCommandGate->runAction(updateWCLLinkQualityGated, this, ...);
```

而它的调用者里有一批**本来就在闸门里**：

| 调用点 | 进入闸门的路径 |
|---|---|
| `stopWCLGated()`（自己就在 gated 体里） | `stopWCL()` → `runAction(stopWCLGated)` |
| `leaveWCLNetwork()` | `wclCommand` case 2/3 → `abortWCLJoin`/`setWCL_LEAVE_NETWORK` |
| `abortWCLJoin()` | 同上 |
| `setWCL_LINK_STATE_UPDATE()` 末尾 | 27 在 WCL 线程上调虚槽，通常持闸 |
| `handleWCLEvent()` 的 DEAUTH / BEACON 分支 | 取决于 27 的调用线程 |

在闸门里再 `runAction` 同一把 `IOCommandGate` = **等自己**。IOCommandGate
不可重入，结果是整机静默冻住：没有 panic、没有日志、只能硬断电 —— 与实测现象一致。

### 修复

`updateWCLLinkQuality()` 与 `stopWCL()` 都加了 `inGate()` 判断：已经在闸门里
就直接调用 gated 体，否则维持原来的异步派发。

```c
auto q = instance ? instance->getWorkQueue() : nullptr;
if (q && q->inGate()) { (void)updateWCLLinkQualityGated(nullptr, this, force, ...); return; }
_fCommandGate->runAction(updateWCLLinkQualityGated, this, force);
```

构建：414 / 958，3,196,608 字节，sha `90f2d3cb…`（**尚未装机**）。

### 当前机器状态（安全）

`Kernel:Add:49` 已置 `Enabled=false`（备份 `config.plist.bak-disable27-*`），
下次启动**不会**加载驱动，机器可正常使用。要验证本修复需改回 `true`。

### 待验证

这个修复能解释"点网络 → 卡死"，但**没有运行期证据**。验证方法：
重新启用驱动，点一次网络；若不再卡死，且 `SimpleMtkWlanGlue` 仍 `stage=0`，
则基本可确认。若仍卡死，下一步应怀疑 477 起的虚表 +1 位移（`mtkvt484=1` 的
lvl==1 分支），改为 `mtkvt484=2`（整表拷贝但不位移）做对照。

---

## 十二、第一段验证（0.6.47 + mtkprobe=0）：加载期安全 ✅

### 结果

```
系统        macOS 27.2 (26B123)，正常进桌面
kext        com.nullmoth.AirportMtkWlan27 (0.6.43)  ← 已加载，新 bundle id
en1         不存在（预期：probe 被闸门跳过）
SimpleMtkWlan* 属性  0 个（预期：控制器没启动）
```

**决定性证据** —— `IOKitDiagnostics` 的类实例计数：

```
"IOPCIEDeviceWrapper"=0   "AirportItlwm"=0   "AirportItlwmSkywalkInterface"=0
"MtkMwx"=0                "MtkHalService"=0
```

我们的类**一个实例都没有**，但 kext 本身在 `kmutil showloaded` 里。
这正是 `mtkprobe=0` 该有的效果：`probe()` 直接返回 NULL，一个字节都没碰硬件。

### 结论

1. **删掉 `OSBundleRequired=Network-Root` 有效** —— 加载失败/不匹配不再拖死 boot。
2. **bundle id 改名有效** —— 与 `/Library/Extensions` 里 0.4.93 不再同 ID。
3. **0.6.46 那次进不去系统，发生在 probe/start 阶段，不是加载期。**
   加载期这条路径现在被证明是干净的。

### 关于 SP47 日志

`log show --predicate 'eventMessage CONTAINS "SP47"'` 和 `dmesg` 都查不到那两行。
原因是 XYLog 走 IOLog，开机阶段的输出在统一日志里不一定留存。
**但类实例计数已经足够定性**，不必依赖那两行。

### 下一段（第二段）的风险说明

第二段要放开 probe（`mtkprobe=1`），这是 0.6.46 挂掉的那一段。
0.6.43/0.6.44/0.6.45 都用同一套 probe 代码正常开机过，0.6.46 的 diff 只有 76 行
（槽位记账 + 200ms 快速发布），代码层面看不出会导致开不了机，
所以更可能是**既有的死锁在开机早期被随机触发**。

如果第二段又进不去：把 `mtkvt484` 改成 `0`（完全不做虚表替换）再试，
就能把"虚表替换"这个变量排除掉。

---

## 十三、0.6.53：NVRAM 面包屑（跨硬重启取证）

### 为什么需要

1. kext 里的 `SimpleMtkWlanSlots` 等计数器是静态变量，**硬重启归零**，
   冻死那一刻的值读不到（此前几次"重启后读 last=" 全部无效）。
2. `shutdown_stall_*.shutdownStall` 是 Apple 私有 spindump 格式，
   **macOS 27 已不提供 `spindump(1)`**；试过 base64 → zlib/gzip/bz2/lzma/
   libcompression(LZ4/ZLIB/LZMA/LZFSE/LZ4_RAW/LZBITMAP) 全部失败，解不开。
3. `log show` 在本机（A2X 转译层）会 SIGSEGV/SIGABRT，谓词解析也崩。

### 做法

用平台专家导出的 `PEWriteNVRAMProperty()`，把"最后进入的代码点"写进
NVRAM 变量 `mtkWclBc`。**弱引用（weak_import）**：符号缺失也不影响加载。

节流：普通槽位同码 1 秒内不重复写；关键码（≥9000 或 595..620）立即写。

### 代码点含义

| 代码 | 含义 |
|---|---|
| 9101..9105 | probe：进入 → super::probe → 即将 `mwx_match`（开始碰硬件）→ 返回 |
| 9110..9112 | start：进入 → super::start 返回 → 完成 |
| 9001..9006 | finishWCLScan：进入 → 即将 publish_ssids → 返回 → 即将 ScanDone → 即将 resumeWCLJoin → 结束 |
| 9010 | wclCommand case4 即将 finishWCLScan |
| 9020/9021/9022 | mtkGateRun：判断 inGate → 即将 runAction → 返回 |
| 490/531/535/603/608/609/612 | 27 的虚表槽（见 RTW89-COMPARISON.md） |

### 怎么读

```bash
bash analysis/nvram-bc.sh            # 读并翻译
bash analysis/nvram-bc.sh --clear    # 清除
```

### 预期

- 正常开机后应能看到 `c=9112 ...`（start 完成）或被后续槽位覆盖。
- 冻死后硬重启，`c=` 的值就是**最后执行的代码点**：
  - 停在 `9110~9111` → 卡在 `start`（开机失败类问题）
  - 停在 `9104` → 卡在 `mwx_match`（碰硬件第一枪）
  - 停在 `9021` → 卡在取 `commandGate`
  - 停在 `9002` → 卡在 `publish_ssids`
  - 停在 `9004` → 卡在 `postMessage(ScanDone)`
  - 停在 `603` → 卡在 `setWCL_SCAN_ABORT` 入口

## 十四、0.6.53 注入失败 → 0.6.54 改回零新增符号

### 现场

重启后驱动没加载。OpenCore 日志给出直接原因：

```
opencore-2026-12-10-133212.txt:85
OC: Prelinked injection AirportMtkWlan27.kext (...) - Invalid Parameter
```

对比：0.6.52 的符号集（958 未定义）能正常注入；0.6.53 变成 960，
多出来的正是 `_PEWriteNVRAMProperty`（weak_import）等。**结论：
OpenCore 的预链接不接受这个新符号，整份 kext 被拒。**

教训：**这个 kext 不能新增任何外部未定义符号**，否则 OC 直接不注入。
（`nm -u` 的数量必须和可用基线完全一致。）

### 0.6.54 的做法：零新增符号

代码点只写 RAM（`mtk_step_code`），随 `SimpleMtkWlanSlots` 的 `gc=` 字段
一起发布，再由用户态落盘轮询器每 2~3 秒写盘。冻死重启后读
`analysis/freeze-trace.log` 最后一行即可。

- 未定义符号：**958**（与 0.6.52 完全对齐，`comm -3` 无差异）
- 新增发布字段：`gc=<代码点> gs=<序号>`
- 代码点表见上一节

### 另一处坑（已修）

0.6.53 的替换脚本误删了 `mtk_slot_note()` 的定义，导致它变成未定义符号
（`__Z13mtk_slot_notej`）——同样会让 OC 拒绝。0.6.54 已恢复定义，
并把 `mtk_nv_mark` 改成 `extern "C"` 与调用方声明一致。

---

## 十五、0.6.55：A2X 中断路径 A/B（mtknomsi）

### 现象

0.6.54 下点网络约 40 秒后整机硬冻结（鼠标不动、无 panic）。

### 与 A2X 的关系（已查）

平台 boot-args：`a2xcpus=32 a2xbootarm=1`（A2X/Liberator，ARM 用户态转 x86）。

内核里的 A2X 组件（IOKitDiagnostics 实例计数）：

- `NetArm2x86IOAPIC` = 2
- `A2XCPUInterruptController` = 1
- `A2XACPIPlatformExpert` = 1
- `A2XBootCPU` = 1、`A2XACPIEventController` = 1

我们设备的中断状态（ioreg）：

```
IOPCIMSIMode = Yes
IOPCIMSIMessageControl = 394
IOInterruptControllers = ("IOPCIMessagedInterruptController")
IOInterruptSpecifiers = (<06...>)
```

→ **设备确实走 MSI（向量 0x06）**，经过 Apple 的 IOAPIC 模拟层。

`/var/log/system.log` 里有 **31491 行 a2x-stop**（最近 4000 行里 3547 行），
但这些都是**用户态进程**被转译层中止（`a2x-stop: program ... / frame ...`，
例如 UIKitSystem 导入 `_FUServerInitialize` 失败）。**它们是用户态崩溃，
本身不会造成"内核冻结 + 鼠标不动"**，所以不能直接当成冻结原因，只能说明
A2X 层在这台机器上很活跃、不安静。

### 结论与测试

"无 panic + 鼠标死" = 内核级挂起（自旋/关中断）。最可疑的两条与 A2X 相关路径：

1. **MSI 向量转发**：A2X 的 IOAPIC/中断控制器在转译 MSI 时出错 → 中断风暴或丢中断
2. **DMA/IOMMU**：`A2XVTdMapper` = 0、`AppleVTD` = 0，即 IOMMU 未启用映射；
   驱动一旦真正开始 TX/RX DMA，就可能踩内存

先测 1（便宜、可逆）：`mtknomsi=1` 让 probe 跳过 MSI/MSI-X，退回传统 INTx。

- Wi-Fi 仍能用 + 不再冻 → **MSI/A2X 中断路径确认是元凶**
- Wi-Fi 完全不工作 → 该测试无效（说明没有中断就没有活动），转去查 DMA/IOMMU

### 附带修掉的取证 bug

`freeze_poller.sh` 原来每次启动 `: > "$OUT"` **清空**日志，
导致"冻死→硬重启"后上一轮最后现场被抹掉（本次冻结的 gc 就这样丢了）。
已改为：启动时把旧文件轮转成 `freeze-trace-<时间>.log`，然后**追加**写。
