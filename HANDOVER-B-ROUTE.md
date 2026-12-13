# 交接文档：MT7922 / RZ616 在 macOS 27（A2X/Liberator）上的 Wi-Fi 驱动

> 最后更新：2026-12-11
> 仓库：https://github.com/Giraffe12311/AirportMtkWlan-27 （GPL-2.0）
> 目标硬件：MediaTek MT7922 / AMD RZ616（PCI `14c3:0616`）
> 目标系统：macOS 27.2（build `26B123`，x86_64，**A2X/Liberator 平台**）

---

## 0. 一句话结论

**用户态（桥 + arm64 程序）已经能完整驱动这块 MT7922：下载固件 → 启动固件 → 读出 MAC →
初始化 MAC 寄存器 → 扫描并解析出周围真实 Wi-Fi（SSID/BSSID/信道）。**
尚未实现：关联（auth/assoc）、WPA2、数据面、以及把能力交付给 macOS 网络栈的常驻守护。

---

## 1. 两条路线的现状

| 路线 | 做法 | 状态 |
|---|---|---|
| **A：原生 kext**（`AirportMtkWlan27.kext`） | 内核态直接操作 BAR/DMA | ⚠️ 能 attach、能扫描（41 通道 / 37 beacon / 29 节点），**但点击连接会整机卡死**（已定位到第二次 `setWCL_ASSOCIATE` 早期，已加面包屑 9081–9097 / 9023 / 9091–9093 待下次取证） |
| **B：桥 + 用户态**（当前启用） | A2X 的 `RTW89Bridge` 代理 BAR/DMA/MSI，用户态跑 mt76 逻辑 | ✅ **已打通到"扫描并解析出真实网络"**；未做关联/数据面 |

**当前 EFI 状态**：`[48] RTW89BridgeMtk.kext = Enabled`（桥），`[47] AirportMtkWlan27.kext = Disabled`（原生驱动）。

---

## 2. B 路线已验证的完整链路

```
RTW89Bridge 绑定 MT7922（二进制补丁 probe id）
  → 映射 BAR0（1 MiB，二进制补丁 BAR 寄存器）
  → 用户态 open / info / cfgRead / cfgWrite / dmaAlloc / 内存映射
  → WFSYS 复位、读芯片 ID（0x7922, rev 0x10）
  → WFDMA 环编程（TX_MCU ring17=256 / FWDL ring16=128 / RX 事件 ring0=0xd4500 /
                 RX 数据 0xd4520=256 / WA 0xd4540=512）
  → MCU driver-own + LPCTL fw_own→drv_own + NIC_POWER_CTRL
  → 完整固件下载（patch 137 KB + ram 771 KB，逐片 raw scatter，全 ACK）
  → FW_START_REQ → MT_CONN_ON_MISC = 0x3（N9 就绪）
  → GET_NIC_CAPAB（TLV 解析）→ MAC = 00:41:0e:9f:94:f5
  → EFUSE_BUFFER_MODE / SET_CHAN_DOMAIN(13+25 通道) / MAC 寄存器初始化(MDP_DCR/WTBL/band)
  → DEV_INFO_UPDATE / BSS_INFO_UPDATE / SET_EDCA_PARMS / SNIFFER
  → CHIP_CONFIG("KeepFullPwr 1")
  → START_HW_SCAN → 收到扫描事件 → 解析出真实 BSSID / SSID / 信道
```

### 2.1 关键"坑"（都是踩过才懂的，务必保留）

1. **用户态程序必须是 arm64**（`clang -arch arm64`）。本机 A2X 用 arm64 用户态翻译执行，
   原生 x86_64 二进制会直接挂住（连 hello world 都不返回）。kext 仍是 x86_64。
2. **桥需要两个二进制补丁**（`analysis/a2x-src/RTW89BridgeMtk.kext`）：
   - `probe()` 里硬编码 `0x892210ec` → `0x061614c3`；
   - `start()` 里映射寄存器 `0x18`(BAR2) → `0x10`(BAR0)。
3. **rwb 客户端 ABI**（详见 `analysis/RTWB-CLIENT-ABI.md`）：
   - selector 0..7 + 0x100/0x101；`scalarOutputCount` 必须**先填期望值**；
   - DMA 映射类型 = `0x1000 + idx`；`dmaAlloc` 会瞬时返回 `0xE00002E1`，需重试；
   - 物理地址必须 < 4 GiB。
4. **固件下载**：
   - 数据片走 **ring16(FWDL) + raw（不带 TXD）**，4032 字节/片，**严格 1 片/批**；
   - `CIDX` 必须按环大小取模（`&127`）；
   - patch 是 **AES 加密**，mode = `0x80000009`；ram region 的 mode 由 `feature_set` 推导。
5. **命令帧格式**：
   - **CE 命令 → `mcu_txd`(64B)**；**UNI 命令 → `uni_txd`(48B)**；
     用错会被固件**静默忽略**（这是扫描一直不工作的真正原因）；
   - `mcu_txd`：`pq_id=0x8000@34`、`cid@36`、`pkt_type=0xa0@37`、`set_query@38`、`seq@39`、`ext_cid@41`、`ext_cid_ack@43`；
   - `uni_txd`：`len@32`、`cid@34(u16)`、`pkt_type=0xa0@37`、`frag@38`、`seq@39`、`s2d@42`、`option@43`；
   - `txd[0]=len|TYPE_CMD|Q_IDX(0x20)`、`txd[1]=LONG_FORMAT|HDR_FORMAT_CMD`。
6. **响应环**：
   - 启动阶段事件走 **ring0(0xd4500)**；
   - 启动后 MCU 业务响应走 **WA 环 0xd4540**；
   - 能力帧签名 `18 02 00 38`（536B），事件帧 `24 00 00 38`（36B）；
   - WA 环的 CPU 映射相对物理地址有 **0x40000 偏移**；
   - `mcu_rxd` 头 = 36B；能力帧偏移 36 为 `n_elements`，其后 TLV（`type=7` 是 MAC）。
7. **扫描事件帧**（418B）：前 56B 是 RXD/事件头，其后是标准 802.11 beacon/probe-response。
8. **寄存器映射必须用 HAL 的细粒度 fixed_map（43 条）**：自造大窗口会遮蔽
   `WF_TMAC` 等条目，导致寄存器读写落到错误地址（读回 0）。

---

## 3. 代码与工具位置

| 路径 | 说明 |
|---|---|
| `analysis/RTWB-CLIENT-ABI.md` | **核心文档**：桥 ABI、寄存器映射、固件下载、命令格式、扫描解析、全部踩坑记录（按时间追加） |
| `analysis/a2x-src/rtwbdlload.c` | **最终用户态工具**：固件下载 → 启动 → 读 MAC → 前置命令 → 扫描 → 事件落盘 |
| `analysis/a2x-src/RTW89BridgeMtk.kext` | 已打补丁的桥（probe id + BAR0 映射） |
| `analysis/a2x-src/fw/` | 项目固件（`mwx_mt7922_patch_mcu_1_1_hdr.bin` / `mwx_mt7922_ram_code_1.bin`）与上游官方固件（`up_patch.bin` / `up_ram.bin`，已 gitignore） |
| `analysis/a2x-src/rtwbtest.c` 等 | 各阶段验证工具（client ABI、电源/芯片ID、DMA、环探测、固件下载变体） |
| `analysis/hal-log-*.txt` | 原生 HAL 的 trace 日志（TXDUMP / RXEV / 完整 attach），含扫描前命令序列 |
| `src093/` | 原生驱动源码（0.6.43 + 面包屑 + TXDUMP/RXEV 探针） |
| `analysis/freeze_poller.sh` | 卡死取证轮询器（`/Library/LaunchDaemons/com.mtk.freeze-poller.plist`） |

### 3.1 编译与运行（用户态工具）

```bash
TC=/Volumes/Tahoe/Library/Developer/CommandLineTools
SDK=$TC/SDKs/MacOSX26.5.sdk
export DEVELOPER_DIR=$TC
$TC/usr/bin/clang -arch arm64 -isysroot "$SDK" -mmacosx-version-min=26.0 -O1 \
  -o /tmp/rtwbdlload analysis/a2x-src/rtwbdlload.c -framework IOKit -framework CoreFoundation
sudo /tmp/rtwbdlload analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin \
                    analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin
```

> 每次运行前**建议重启**（设备进入 download/扫描态后 WFSYS 复位清不掉，重复运行会互相污染）。

---

## 4. 接下来要做什么（按优先级）

1. **TX 通路**（当前完全没有）：TX 环 `0xd4300` + `struct mt76_txwi`（`txwi[8]` + `msdu_id[4]` + `txp ptr[2]`，
   `MT_TXD_SIZE=32`）；管理帧需 `MT_HDR_FORMAT_802_11 / FIX_RATE / HTC_VLD / BA_DISABLE / TXD6 速率`。
2. **关联**：构造并发送 802.11 auth / assoc req，解析 response；
   MCU 侧 `set_associated_bss`（BSS_INFO_UPDATE 带 BSSID/信道）+ `set_associated_peer`（STA_REC_UPDATE）。
3. **WPA2**：主机侧 4-way handshake（EAPOL）+ 密钥安装。
4. **数据面**：数据帧收发 / 聚合 / 重传。
5. **守护化 + 系统集成**：常驻进程并对接 macOS 网络栈（才能在系统里出现 Wi-Fi）。

> 参照物：原生 HAL 源码 `src093/SimpleMtkWlan/hal_mwx/MtkMwx.cpp`（`mt7921_mcu_hw_scan`、
> `mt7921_mcu_uni_add_dev`、`mwx_mac_init` 等）与上游 Linux mt76。

---

## 5. 已尝试但未走通的方向（避免重复劳动）

| 方向 | 结论 |
|---|---|
| **Apple 原生 `AppleSunriseWLAN.dext`** | 系统 27.2 自带版本**只有 arm64e**，x86_64 A2X 跑不了；26.7.2 的 x86_64 版本需替换 `/System`（要 Recovery），且 A2X 的 DriverKit 栈未验证。已全部撤销，`/System` 未改动 |
| **原生 kext 完整 attach** | 扫描正常，但**点击连接整机卡死**（最后现场：`gc=9070 last=609 join=2 assoc=2`，即第二次 `setWCL_ASSOCIATE` 早期；已加面包屑待取证） |
| **GitHub 社区 MT7922 驱动** | `MT7922AirLink`（闭源，26+）、`Arxusion/AirportMtkWlan`（15/26）、`YYavicWiFi`（仅 15.8.1/26.7.2）等均未声明支持 27；本平台（A2X）兼容性未知 |
| **换网卡** | 本平台官方支持的是 **Realtek RTL8922AE**（liberator shipped 27 path）；Intel AX210/BE200 + `Eric-AirportItlwm`（声称 14–27）；Broadcom + GeekAudio `SimpleBCM`（声称 27） |

---

## 6. 回退与安全

- **EFI 备份**：每次改动前都有 `config.plist.bak-*`（在 OC EFI 分区）。
- **回到桥模式**：`[47] AirportMtkWlan27.kext=false`、`[48] RTW89BridgeMtk.kext=true`。
- **回到原生驱动**：`[47]=true`、`[48]=false`（注意：点击连接可能卡死）。
- **桥/用户态工具不改系统卷**，`/System` 全程未改动。
- 写 EFI 前**务必 `diskutil list` 确认 EFI 设备号**（每次重启会变）。
- 原生驱动调试时可用 boot-arg `mtk_gate=N`（在指定阶段安全退出），已实现 40–49。

---

## 7. 复现"扫描成功"的最小步骤

1. 确认 EFI 是桥模式，重启；
2. 编译并运行 `rtwbdlload`（见 3.1）；
3. 期望输出包含：
   - `N9_RDY=1 reg=0x00000003`
   - `*** MAC = 00:41:0e:9f:94:f5 ***`
   - `== START_HW_SCAN ... ==` 后 `EV4HEX ...` 多行（扫描事件）
4. 用脚本解析 `EV4HEX`：定位 `80 00`/`50 00` → addr3=BSSID → 遍历 IE 取 SSID(0x00)/信道(0x03)。
