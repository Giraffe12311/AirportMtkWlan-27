# AirportMtkWlan-27

适用于 **AMD RZ616 / MediaTek MT7922（PCI ID `14c3:0616`）** 的 **macOS 27（x86_64）Wi-Fi 驱动与菜单栏客户端项目**。

本项目采用 **双路线并行**，当前主力可用成果为 **B 路线（`R2/`）**——已经打通 **2.4 GHz / 5 GHz 双频扫描、开放网络关联、DHCP、macOS 系统默认 IPv4/DNS 接管、校园网 Captive Portal 检测、断线自动重连、空闲保活与菜单栏客户端（`SimpleMTK.app` / `MTK Wi-Fi.app`）**，可直接完成真实互联网访问；A 路线原生 `AirportMtkWlan.kext` 源码与前期排查记录保留在仓库中供后续推进。

---

## 一、B 路线架构（主力路线 · `R2/` · 当前版本 `0.2.20`）

由于 macOS 27 的私有 `IO80211Family` / WCL 内核接口变动极大，B 路线采用 **轻量内核 PCIe 桥接 + 用户态无线引擎 + 菜单栏客户端** 架构，规避内核态崩溃风险并快速迭代硬件协议栈：

```text
          macOS 菜单栏客户端
   SimpleMTK.app / MTK Wi-Fi.app
  (Wi-Fi 开关 · 双频扫描 · 认证检测 · 状态监控)
                   │
      macOS 管理员授权（单次限时会话）
                   │
         用户态无线引擎 rtwbdlload-r2
   (固件加载 · 14 句柄分段 DMA · 2.4/5 GHz 扫描
    802.11 认证/关联 · DHCP · ARP · IPv4 转发)
                   │
           RTW89BridgeMtk.kext
         (PCIe MMIO / DMA 桥接层)
                   │
        AMD RZ616 / MT7922 实体网卡
                   │
           macOS utun 网络接口
     (自动接管系统默认 IPv4 路由与 DNS)
```

---

## 二、B 路线当前功能与实机验收状态

| 功能模块 | 当前状态 | 实机说明（macOS 27 / x86_64 / MT7922） |
|---|---|---|
| PCIe 识别与固件加载 | ✅ 已完成 | 14 句柄分段 DMA（单块上限 128 KiB），退出零错误完整回收 |
| 2.4 GHz & 5 GHz 双频扫描 | ✅ 已完成 | 2.4 GHz（信道 1–13）+ 5 GHz（信道 36–48、149–165，20 MHz，排除 DFS） |
| 单信道快速驻留与早停 | ✅ 已完成 | 单信道驻留 400 ms，扫描等待约 **0.7 秒**，按 RCPI 选最优接入点 |
| 切信道 RX 接收环稳定性 | ✅ 已完成 | 安全逐槽排空 + 满环回绕防死锁 + 1 秒静默自愈（`MTK_RX_STALL`） |
| 802.11 开放网络认证与关联 | ✅ 已完成 | 支持管理帧有限重发与多 AP 失败自动切换 |
| DHCP 自动获取地址 | ✅ 已完成 | 默认广播标志（`0x8000`），典型耗时 **100–170 ms**，同关联超时恢复 |
| macOS 系统默认联网（IPv4 + DNS） | ✅ 已完成 | 5 GHz 实测 12/12 未绑定 HTTPS 下载成功（0.37–0.97s），负载网关 ping 30/30（0% 丢包） |
| 菜单栏客户端 | ✅ 已完成 | 适配 **SimpleMTK**（基于 `laobamac/SimpleMTKClient`）与 **MTK Wi-Fi**（基于 `HeliPort`） |
| 扫描与连接单次授权 | ✅ 已完成 | 扫描后 90 秒内选网无需二次授权，不保存管理员密码 |
| 校园网 Captive Portal 支持 | ✅ 已完成 | 自动探测重定向/拦截页、定期复查、失效菜单栏提醒、一键打开登录页 |
| 掉线自动重连 & 静默失联检测 | ✅ 已完成 | 识别 AP 断开帧或连续 3 次单播 ARP ACK 超时，自动切换可用 AP 重连（最多 3 次） |
| 空闲保活 & 持久时钟跳变免疫 | ✅ 已完成 | 45 秒空闲单播 ARP 刷新网关/AC；受限增量租约计时器免疫 Hackintosh 持久时钟前跳 |
| WPA2-Personal / WPA3 加密网络 | ⬜ 待开发 | 目前仅支持开放无线网络（含需要网页认证的校园/公共 Wi-Fi） |
| DHCP 自动续租 / 睡眠唤醒 | ⬜ 待开发 | 规划中 |
| 原生系统 Wi-Fi 菜单集成（A 路线） | ⚠️ 暂缓 | 见下方 A 路线说明 |

---

## 三、快速开始（B 路线）

### 1. 环境准备

- **系统与硬件**：macOS 27（x86_64）+ AMD RZ616 / MediaTek MT7922（`14c3:0616`），已通过 OpenCore 加载 `RTW89BridgeMtk.kext`。
- **开发工具链**：Apple Command Line Tools（`clang`、`swift-frontend`、`MacOSX.sdk`）。若工具链安装在其他卷，可通过环境变量 `MTK_TOOLS` 指定（默认支持 `/Volumes/Tahoe/Library/Developer/CommandLineTools`）。
- **固件文件（不包含在仓库内）**：请自行准备 MediaTek MT7922 固件并放入 `R2/firmware/`：
  - `R2/firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin`
  - `R2/firmware/mwx_mt7922_ram_code_1.bin`

### 2. 运行离线回归测试

所有 C 单元测试、DMA 分段与满环回绕模拟、DHCP 故障注入、时钟跳变免疫、空闲保活、脚本检查均可离线执行（不访问网卡）：

```bash
cd R2
bash check.sh
bash tests/rate-control.sh
bash tests/online-ping.sh
bash tests/probe-report.sh
```

### 3. 构建客户端应用

```bash
cd R2

# 构建 SimpleMTK.app（推荐，基于 laobamac/SimpleMTKClient 现代 macOS 风格 UI）
bash build-simplemtk.sh

# 或构建 MTK Wi-Fi.app（基于 OpenIntelWireless/HeliPort）
bash build-menu.sh
```

构建脚本会自动完成 x86_64 编译、ad-hoc 签名、深度严格签名校验与 `--self-test`，产物位于：

- `R2/out/SimpleMTK.app`
- `R2/out/MTK Wi-Fi.app`

### 4. 日常使用

1. 打开 `R2/out/SimpleMTK.app`，右上角菜单栏出现 Wi-Fi 图标。
2. 点击顶部 **Wi-Fi 开关** 或 **扫描附近网络**，按系统提示完成一次管理员授权。
3. 在 5 GHz / 2.4 GHz 列表中选择开放网络，连接成功后自动接管系统默认 IPv4 与 DNS。
4. 如需仅测试无线链路而不切换系统默认网络，可在连接前勾选 **仅测试接口**。
5. 如需启用校园网 Captive Portal 入口，可通过环境变量 `MTK_PORTAL_SSID` 与 `MTK_PORTAL_URL` 配置。

### 5. 命令行调试模式

```bash
cd R2
# 限定接口测试（不改变系统默认路由）
sudo MTK_BAND=5 MTK_CHANNEL=36 bash run.sh scoped "YourOpenSSID"

# 系统默认网络联网测试
sudo bash run.sh online "YourOpenSSID"

# 安全停止后台服务
sudo bash run.sh stop
```

---

## 四、仓库目录结构

| 目录 / 文件 | 说明 |
|---|---|
| `R2/src/` | B 路线核心引擎：`rtwbdlload.c`（固件/DMA/扫描/TX/RX）、`lease.h`（DHCP 状态机）、`link.h`（ARP/IPv4/时钟跳变免疫/空闲保活）、`online.h`（utun 转发与路由接管）、`adaptive_rate.h`、`link_watch.h`、`mtk_review.h` |
| `R2/SimpleMTKClient/` | 适配后的 `SimpleMTK` 菜单栏客户端（`R2Bridge/main.swift` 对接 R2 引擎） |
| `R2/HeliPort-master/` | 适配后的 `MTK Wi-Fi` 菜单栏客户端（基于 HeliPort） |
| `R2/menu/` | macOS 授权脚本（`authorize.applescript`）、会话与自动重连管理（`session.sh`）、菜单说明 |
| `R2/tests/` | 全套离线回归测试、故障注入测试与实机负载验收脚本（`online-load.sh`、`scoped-load.sh` 等） |
| `R2/任务清单.md` | B 路线（0.2.0 → 0.2.20）与 A 路线详细开发与验收日志 |
| `R2/kext-src/` & `src093/` | A 路线原生 `AirportMtkWlan.kext` 源码与生命周期测试 |
| `repair-R1/`、`analysis/`、`diagnostics/` | 前期 R1 实验记录、macOS 27 WCL 虚表对比分析与排查工具 |

---

## 五、A 路线（原生 `AirportMtkWlan.kext`）简述

A 路线目标是将 MT7922 接入 macOS 原生 `IO80211Family` / 系统自带 Wi-Fi 菜单。前期已定位并修复虚表错位（137/137 槽对齐）与 `IOCommandGate` 死锁，并在 `R2/kext-src/` 中补齐了诊断门控与生命周期测试（`0.6.44`），但实机启动阶段仍存在阻塞待排查。当前优先通过 B 路线保证日常可用，后续再视需要推进 A 路线。相关风险说明见 [RISKS.md](RISKS.md)。

---

## 六、致谢与许可证

本项目代码遵循仓库内的相应开源许可证（见 [LICENSE](LICENSE) 及各子目录 `LICENSE` / `CREDITS.md`），致谢以下上游项目：

- [laobamac/SimpleMTKClient](https://github.com/laobamac/SimpleMTKClient) — SimpleMTK 菜单栏客户端 UI
- [laobamac/SimpleMtkWlan](https://github.com/laobamac/SimpleMtkWlan) — MediaTek MT792x HAL 参考
- [OpenIntelWireless/HeliPort](https://github.com/OpenIntelWireless/HeliPort) — HeliPort 菜单栏客户端框架
- [mnnobre/AirportMtkWlan](https://github.com/mnnobre/AirportMtkWlan) & [OpenIntelWireless/itlwm](https://github.com/OpenIntelWireless/itlwm) — A 路线原生驱动基础
- OpenBSD `net80211` & Linux `mt76` — 802.11 协议与 MT7922 硬件寄存器/MCU 参考
