# AirportMtkWlan — MediaTek MT7922 的 macOS 27 移植版

交接说明。这份源码是把 26 系统上自己适配的 MT7922 驱动移植到 macOS 27（A2X / Liberator 平台）后的工作树。

- 包内标识：`GIT_COMMIT="Rebuilt-0.6.42-route"`（编译期字符串）
- Info.plist 版本：`CFBundleVersion 0.4.93`，安装脚本会改写为 0.6.40 / 0.6.41 / 0.6.42
- Bundle ID：`com.nullmoth.AirportMtkWlan`
- 目标系统：macOS 27.2 (26B123)，x86_64，kext
- 最后修改：2026-11-22 15:13（`AirportMtkWlan/WCL/WCL.cpp`）

## 血统

| 层 | 来源 | 许可 |
|---|---|---|
| MediaTek MT792x HAL | SimpleMtkWlan（laobamac、mavizao、KyatNguyen） | GPL-2.0 |
| 原生 Wi-Fi 层 | AirportItlwm（OpenIntelWireless）及其 Sequoia 移植（laobamac） | GPL-2.0 |
| WCL / IO80211 私有层 | 本项目重写（`AirportMtkWlan/WCL/`） | 随上游 |
| 内核 SDK | MacKernelSDK（acidanthera，已随包） | APSL-2.0 |

上游基线 commit 记在 `src093/AirportMtkWlan/UPSTREAM`。

## 相对 26 版本的移植改动

26 版（`handover-20261106/src-0.4.38-fix`，未打进本包）跑的是旧 `IO80211Family`。27 的 `IO80211Family` 改了接口，移植主要做了这几件事：

1. 编译目标切到 `-D__IO80211_TARGET=__MAC_26_0`、`-DIO80211FAMILY_V2`
2. 新增 `-DAIRPORT_WCL`，即 27 的 WCL（Wireless Coexistence Layer）命令通道，实现放在 `WCL/WCL.cpp`（245 KB）与 `WCL/WCL.hpp`
3. 命令槽表与命中统计：`WCL.cpp:2663` 槽位表、`WCL.cpp:690-695` 由 `mtk_wcl_cmd_hits[]` 聚合出 `cmdMask`
4. `MtkLog.cpp` 增加 27 专用读数（`SimpleMtkWlanBss2`、`SimpleMtkWlanGlue` 等），供 ioreg 观察
5. 类布局按 27 的 `IO80211InfraProtocol` 调整，去掉 27 已不存在的 `getSSID` 虚函数依赖

## 构建

依赖：Xcode Command Line Tools（提供 clang 与 `MacOSX.sdk`）。MacKernelSDK 已随包，不用另拉。

**2026-12-09 更正：原先推荐的 `build_gate_full.sh` 产出的是不可用的 kext。**
它只编 16 个 TU，`ieee80211_input` / `ieee80211_encap` / `ieee80211_ioctl` 等
全是未定义符号（114 定义 / 1002 未定义）；能用的 0.6.42 是 414 / 958。
kext 链接允许未解析符号，所以它的 `rc=0` 什么都证明不了。

正确入口：

```bash
cd src093
export PATH="$HOME/.local/bin:$PATH"                       # 需要 python3
export DEVELOPER_DIR=/Volumes/Tahoe/Library/Developer/CommandLineTools  # 本机 CLT 在 Tahoe 卷
bash build.sh
```

产物 `src093/build/Release/AirportMtkWlan.kext`，已自动 ad-hoc 签名。

自检（必须是 414 / 958，`ieee80211_input` 必须是 `T`）：

```bash
NM=/Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-nm
$NM build/Release/AirportMtkWlan.kext/Contents/MacOS/AirportMtkWlan | grep -c " [Tt] .*ieee80211_"
$NM build/Release/AirportMtkWlan.kext/Contents/MacOS/AirportMtkWlan | grep -c "^ *U "
```

两个坑：

- **`build.json` 必须包含 `AirportMtkWlan/mtk_vttramp.cpp`**（0.6.43 已补上，共 58 源）。
  缺它会有 6 个未定义符号（`_g_mtk_real` / `_g_mtk_hits` / `_g_mtk_args` /
  `_g_mtk_total` / `_g_mtk_distinct` / `_mtk_tr_table`）。
- 每次构建的 sha 都不同（链接器 `LC_UUID` 随机），**不要用 sha 判断一致性**，
  用 414/958 两个计数。

`build_gate_full.sh` 现在只是个兼容壳：调 `build.sh`，再把二进制复制到老路径
`build/Release/gate/AirportMtkWlan.bin`。`build_gate.sh` 是增量版，仍然不要用。

## 安装与回退

`install_0640.sh` / `0641.sh` / `0642.sh` 是历史安装脚本，包含：

- 从 `mtk-esp-kext-archive/<版本>-<时间戳>/` 归档 ESP 上的旧二进制
- 硬校验 ESP 上的 `.prev` 必须是 0.6.37（已验证可开机），否则中止
- `plutil -lint` 校验 Info.plist
- 用 `PlistBuddy` 改写 `CFBundleVersion`

**这些脚本绑定了原机器的路径和 ESP 编号，换机器必须改。** 回退方式：进 26 系统执行 ESP 上的 `restore_kext_prev.sh`（`.prev` = 0.6.37）。

### 0.6.43 起改用参数化安装脚本

`install_0643.sh` 不接受任何写死路径，只按参数操作，默认 dry-run：

```bash
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext            # 预览
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext --apply    # 写入
```

它会先自检构建产物里有没有 `Rebuilt-0.6.43-glue` / `SimpleMtkWlanGlue` / `mtkglue`
三个字符串，再备份、替换、改版本号、`plutil -lint`、比对 sha。
**它不碰 `config.plist`** —— OpenCore 的 `Kernel:Add` 索引因机器而异，猜错会改到别的 kext。

## 当前状态（截至 2026-11-22，未再推进）

能做到的：

- kext 能加载，PCI 匹配 `14c3:0616`（MT7922），`IOPCIMatch = 0x060814c3 0x796114c3 0x792214c3 0x061614c3`
- 能扫到 AP（`bcnIn` 有计数，129 / 39 等）
- 能收到 27 下发的 WCL 命令，`cmdMask` 有值

卡住的：

- `Scan Cache Count = 0`，Apple 侧扫描缓存始终为空
- `ssid=0/0`、`bssid=0/0`，SSID 交付不到上层
- `cmdMask = 0xb001`（27 不再下发槽 1 `beginWCLJoin` / 槽 2 `abortWCLJoin`）

**点 Wi-Fi 后整机卡死**已定性为 **Spotlight（mds）崩溃循环刷日志导致磁盘 IO 堵死**，不是驱动本身。证据：`mds` 常态 60~100 条/秒、爆发 7519 条/秒 `CI exception: crashing`，点 Wi-Fi 的额外 IO 使总量超 3 万条/秒，logd 阻塞后全机同步写日志的进程排队冻住；停掉 mds 后 CI 洪水归零。四个 NTFS 卷元数据全坏（`inode=1 used=100%`）是诱因。

## 2026-12-09 追加：0.6.43（只加诊断，不改行为）

离线反汇编 27.2 的 `IO80211Family`（`analysis/`）后确认了两件事，并据此加了探针：

1. **`postMessage()` 的返回值恒为 0**：`IO80211PostOffice::sendMail` 只把消息入队就返回，
   所以历史记录里的 `bcnPost` 计数**不能**证明事件进了 WCL。
2. **旧 `SimpleMtkWlanRoute` 错在取址**：`*(iface+0x120)` 是中间对象，
   glue 在 `*(mid+0xd8)`。正确链：`mid → glue → state=*(glue+0x18)`，
   就绪位是 `state->[0x38] & 1`。

新增属性 **`SimpleMtkWlanGlue`**（5 秒一次，纯只读）：

```
v=2 on=1 n=<采样数> mid=<…> glue=<…> gate=<…> qm=<…> bad=<…>
    cur if=0x… mid=0x… glue=0x… st=0x… gate=0/1 qh=0x… qt=0x…
```

判定表与回退方式见 `analysis/PHASE2-FINDINGS.md` §8。一句话：`glue=0` 就别再改
`WCL.cpp` 的填充（事件根本没进 WCL）；`gate>0` 才轮到查缓存核心。

`mtkglue=0` 可整体关掉本探针。

## 已知死路（别重复走）

这几条都试过并已证伪，接手的同学直接跳过：

1. **`postMessage(..., true→false)`（0.6.41）**：想绕开工作队列同步，实测 `bcnIn=129 bcnPost=129`、缓存仍 0，已回退。0.6.43 反汇编查明原因：`postMessageInternal` 里 `sync==false` 会**直接走回落分支**、根本不碰 WCL，所以这个实验测不出任何东西（见 `analysis/PHASE2-FINDINGS.md` §3）。
2. **`SimpleMtkWlanRoute`（0.6.42）**：读数全是垃圾（`g18=0x6c7070612e6d6f63` 是 ASCII `"com.appl"`）。**0.6.43 已定性：错的是取址，不是链**——当时把 `*(iface+0x120)` 当成了 glue，正确链是 `mid=*(iface+0x120)` → `glue=*(mid+0xd8)` → `state=*(glue+0x18)`。旧属性已改成指路桩，正确读数看 `SimpleMtkWlanGlue`。
3. **SSID 自检补丁（0.6.40，`mtkSsidBodyValid` / `mtkRepairBeaconSsid`）**：无害，但不是解药。
4. **给 dyld 共享缓存打补丁**：高风险，曾导致跑码卡死，不要再碰。

## 有用的判读常识

- `Rule: ssid=0/0 bssid=0/0`、`Chan: wcl=0 valid=0`、`Vif: vifp=0x0`、`wdutil: SSID:None` 在**成功态**（00:45，0.6.36）里也是这样，**不是故障指标**
- `cmdMask` 是"收到过哪些命令槽"的命中图，`0xb001` vs 历史成功态的 `0xb007` 是唯一真实差异
- `postMessage` 只内联处理 `0x91..0xC6` / `0xE0..0xE9` / `0x7E`，`ScanResult=201=0xC9` 落在外面走慢路径
- **`postMessage()` 的返回值恒为 0**（`IO80211PostOffice::sendMail` 只入队、不返回交付结果），所以 `bcnPost` 计数**不能**证明事件进了 WCL。真正的判据是 `SimpleMtkWlanGlue` 的 `glue=` / `gate=`
- 事件被 glue 丢弃时统一日志有现成文案：`routeEventToWcl: glue is not active, dropping msg<%u>`
- 绝不要 `killall -9 configd`，用 `-HUP`
- `scutil --nwi` 在本机不可信

## 目录

```
src093/
  AirportMtkWlan/
    WCL/WCL.cpp          27 的 WCL 命令层（本项目核心改动，245 KB）
    WCL/WCL.hpp
    MtkLog.cpp           27 专用读数与日志（83 KB）
    AirportItlwmV2.cpp   主驱动
    AirportItlwmSkywalkInterface.cpp
    AirportItlwmEthernetInterface.cpp
    IOPCIEDeviceWrapper.cpp
    mtk_vttramp.cpp
    build.json
  SimpleMtkWlan/hal_mwx/  MediaTek HAL
  mtk80211/               net80211 与 compat 层
  include/                固件（FwBinary.cpp）与 HAL 服务
  MacKernelSDK/           内核 SDK
  SimpleMtkWlan.xcodeproj 原始 Xcode 工程（build_gate_full.sh 不走它）
  tests/ docs/ tools/
build_gate_full.sh        全量构建（用这个）
build_gate.sh             增量构建（有 ODR 风险，别用）
install_064*.sh           历史安装脚本（路径需按新机器改）
```

## 未包含

- 26 系统的原始适配版（`handover-20261106/src-0.4.38-fix`），如需要另行提供
- 构建中间产物（`build/`、`build27/`，共 58 MB，可重新生成）
- 固件二进制：`include/FwBinary.cpp` 已把固件编成字节数组，随源码在包内
