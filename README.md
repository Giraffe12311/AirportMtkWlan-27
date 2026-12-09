# AirportMtkWlan-27

适用于 **AMD RZ616 / MediaTek MT7922（PCI ID `14c3:0616`、`14c3:7922` 等）** 的
**macOS 27 实验性 Wi-Fi 驱动移植**，x86_64 内核扩展（kext）。

> **⚠️ 这是实验代码，不是可日常使用的驱动。**
> 当前版本能让 kext 加载、能扫描、能把扫描结果送进 macOS 的 Wi-Fi 缓存，
> **但还没有成功关联过任何一个网络**，并且**点击 Wi-Fi 菜单里的网络有可能导致整机卡死**。
> 装之前请先读 [RISKS.md](RISKS.md)，并把可启动的 EFI 备份到别的磁盘。

---

## 这个项目在做什么

macOS 的 Wi-Fi 栈由两大部分组成：

1. **`IO80211Family`** —— Apple 的私有无线框架（扫描、关联、WCL 命令通道、Skywalk 数据面）
2. **硬件驱动** —— 真正跟网卡固件打交道的部分

MediaTek MT7922 没有 Apple 原生驱动。本项目的做法是：

- **硬件层**：直接用 [SimpleMtkWlan](https://github.com/laobamac/SimpleMtkWlan) 的
  MediaTek MT792x HAL（`SimpleMtkWlan/hal_mwx/MtkMwx.cpp`），负责固件下载、
  MCU 命令、TX/RX 环、DMA。
- **网络协议层**：用 OpenBSD 的 `net80211`（`mtk80211/`），负责节点管理、
  关联状态机、加密。
- **原生前端**：[AirportItlwm](https://github.com/OpenIntelWireless/itlwm) 的
  Airport 接口（`AirportMtkWlan/`），把上面两层接到 `IO80211Family` 上，
  让系统自带的 Wi-Fi 菜单能直接管理网络。
- **27 适配层**：`AirportMtkWlan/WCL/` —— macOS 26/27 把命令通道换成了
  **WCL（Wireless Coexistence Layer）**，这是一整套新的私有 ABI，
  包括命令槽表、`BeaconMetadata` 线格式、`ScanResult`/`ScanDone` 事件、
  虚表槽位。这个目录是本移植的核心工作量。

血统与许可证见 [src093/UPSTREAM.md](src093/UPSTREAM.md)、[src093/CREDITS.md](src093/CREDITS.md)、
[src093/THIRD_PARTY.md](src093/THIRD_PARTY.md)、[src093/MODIFICATIONS.md](src093/MODIFICATIONS.md)。

## 当前状态（2026-12-09，macOS 27.2 / 26B123 / x86_64）

**已经做到的：**

| 项 | 证据 |
|---|---|
| 全量编译 | 58 个源文件，414 个 `ieee80211_*` 定义 / 958 个未定义符号（与可用基线一致） |
| kext 加载 | `com.nullmoth.AirportMtkWlan (0.6.43)`，OpenCore 注入 + ad-hoc 签名 |
| PCI 匹配 | `14c3:0616`，`en1` 接口创建 |
| 扫描 | `beginWCLScan` 被调用（`c0` 持续增长），信标持续投递（`bcnIn=bcnPost`） |
| **扫描缓存** | **`wdutil info` → `Scan Cache Count: 23~25`**（不再是 0） |
| WCL 事件通道 | 四跳全通：`iface → mid → IO80211Glue → state`，就绪位 `gate=1` |

**还卡住的：**

| 项 | 现象 |
|---|---|
| 关联 | `beginWCLJoin` **一次都没被调用**（`cmdMask` 缺 bit 1，`join=0`） |
| 链路 | `SSID`/`BSSID` 为 `None`，`en1 status: inactive` |
| 稳定性 | **点击 Wi-Fi 菜单里的网络后，整机可能卡死**（硬重启） |

**已排除的死路**（详见 [HANDOVER.md](HANDOVER.md) 与 [analysis/](analysis/)）：
`postMessage(sync=false)`、`SimpleMtkWlanRoute` 探针、SSID 自检补丁、
dyld 共享缓存打补丁、从 WCL 线程调 `setLinkState`。

## 构建

需要 **Apple Command Line Tools**（提供 `clang` 与 `MacOSX.sdk`）和 **python3**。
MacKernelSDK 由 `build.sh` 按固定 commit 拉取，不随仓库分发。

```bash
cd src093

# 如果 CLT 不在默认位置（例如装在别的卷），显式指定：
export DEVELOPER_DIR=/Library/Developer/CommandLineTools
export PATH="$HOME/.local/bin:$PATH"       # 需要 python3

bash build.sh
```

产物：`src093/build/Release/AirportMtkWlan.kext`（已自动 ad-hoc 签名）。

自检（必须 **414 / 958**，且 `ieee80211_input` 是 `T` 而不是 `U`）：

```bash
NM="$DEVELOPER_DIR/usr/bin/llvm-nm"
BIN=build/Release/AirportMtkWlan.kext/Contents/MacOS/AirportMtkWlan
$NM "$BIN" | grep -c " [Tt] .*ieee80211_"   # 414
$NM "$BIN" | grep -c "^ *U "                # 958
$NM "$BIN" | grep ieee80211_input            # 应显示 T
```

> **不要用 `build_gate_full.sh` 的旧行为**（它只编 16 个 TU，产出不可加载）。
> 现在它只是 `build.sh` 的兼容壳。`build_gate.sh` 是增量版，同样不要用。

## 安装

`install_0643.sh` 是参数化的，默认 dry-run，**不碰 `config.plist`**：

```bash
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext          # 预览
bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext --apply  # 写入
```

然后在 OpenCore 的 `config.plist → Kernel:Add` 里加一条（**索引因机器而异，
脚本故意不代劳**）：

```
Arch           = x86_64
BundlePath     = AirportMtkWlan27.kext
Enabled        = true
ExecutablePath = Contents/MacOS/AirportMtkWlan
MinKernel      = 27.0.0      # 用 uname -r 看实际 Darwin 版本，别按营销版本号推
MaxKernel      = ''
PlistPath      = Contents/Info.plist
```

## 诊断

驱动会把自己的状态发布成 ioreg 属性（只读，不影响行为）：

```bash
ioreg -l -w0 | grep SimpleMtkWlanGlue    # WCL 事件通道四跳
ioreg -l -w0 | grep SimpleMtkWlanWcl     # 命令槽命中图 cmdMask
ioreg -l -w0 | grep SimpleMtkWlanScan    # 扫描缓存链
ioreg -l -w0 | grep SimpleMtkWlanBss2    # BSS 交付内容
wdutil info | grep "Scan Cache Count"
```

判定表见 [analysis/PHASE2-FINDINGS.md](analysis/PHASE2-FINDINGS.md) 与
[analysis/INSTALL-0.6.43-LOG.md](analysis/INSTALL-0.6.43-LOG.md)。

`analysis/` 里还有一套离线反汇编 27.2 内核集合的工具（`kc_dump.py`、`mk_seg.py`、
`dis27.py`），用来核对私有 ABI，不依赖运行期。

## 兼容性

| 项 | 范围 |
|---|---|
| 无线网卡 | AMD RZ616 / MediaTek MT7922（`14c3:0616`） |
| 系统 | macOS 27.x（26B123 上验证），**x86_64 only** |
| 架构 | 不支持 arm64 |
| 其它 MT792x | `14c3:7922` 等保留匹配项，未验证 |

## 仓库结构

```
.
├── HANDOVER.md                    交接说明（含已证伪的死路清单）
├── RISKS.md                       风险说明（装之前必读）
├── build_gate_full.sh             兼容壳 → 调 src093/build.sh
├── install_064*.sh                历史安装脚本（路径/密码已参数化）
├── analysis/                      27.2 私有 ABI 逆向笔记 + 离线工具
└── src093/
    ├── build.sh                   正确构建入口
    ├── AirportMtkWlan/
    │   ├── WCL/                   27 的 WCL 命令层（本移植核心）
    │   ├── AirportItlwmV2.cpp     控制器
    │   ├── AirportItlwmSkywalkInterface.cpp  接口层 / 虚表
    │   ├── MtkLog.cpp             ioreg 诊断面板
    │   └── mtk_vttramp.cpp        虚表追踪蹦床（诊断用）
    ├── SimpleMtkWlan/hal_mwx/     MediaTek MT792x HAL
    ├── mtk80211/                  net80211 与 compat 层
    └── include/                   固件（编成字节数组）与 HAL 服务
```

## English

An **experimental macOS 27 kernel extension for the MediaTek MT7922 / AMD RZ616**
Wi-Fi chipset, built on the MediaTek MT792x HAL from SimpleMtkWlan, OpenBSD
net80211, and the AirportItlwm native front end.

**Status:** the kext loads and scans, and beacons now reach the CoreWiFi scan
cache (`Scan Cache Count` 23–25). Association is **not** working yet
(`beginWCLJoin` is never called), and **clicking a network in the Wi-Fi menu may
freeze the machine**. Treat this as research code: read [RISKS.md](RISKS.md)
first, keep a bootable EFI backup, and expect to recover by hand.

Build with `cd src093 && bash build.sh`. The resulting kext must define
414 `ieee80211_*` symbols and 958 undefined ones — anything else means the
build is wrong and will not load.

## 许可证

驱动代码遵循 **GPL-2.0**（见 [LICENSE](LICENSE)）。MediaTek 固件与其它第三方
组件保留各自条款，见 [src093/THIRD_PARTY.md](src093/THIRD_PARTY.md) 与 [src093/LICENSES/](src093/LICENSES/)。

本项目**不代表**上游作者（mnnobre、laobamac、OpenIntelWireless、OpenBSD 等）
的官方发行，也未获其审查或背书。
