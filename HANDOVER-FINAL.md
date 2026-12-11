# 最终交接文档：MT7922 / RZ616 在 macOS 27（A2X/Liberator）的 Wi-Fi 驱动

> 更新：2026-12-11 | 仓库 `AirportMtkWlan-27`（GPL-2.0）
> 硬件：MediaTek MT7922 / AMD RZ616（PCI `14c3:0616`）
> 系统：macOS 27.2（`26B123`，x86_64，**A2X/Liberator**，`a2xbootarm=1`）

---

## 0. 一页结论

| 路线 | 做法 | 状态 |
|---|---|---|
| **A：原生 kext** | 内核态直接驱动 | ⚠️ 能 attach + 扫描（41ch/37beacon/29节点），但**点连接整机卡死**；加日志都能导致**启动失败**。根因已查明（在 WCL 栈内同步跑 net80211 状态机）。风险过高，暂停。 |
| **B：桥 + 用户态**（当前） | A2X 的 `RTW89Bridge` 代理 BAR/DMA，用户态跑 mt76 逻辑 | ✅ 固件下载→启动→读MAC→扫描(真实SSID)→RX收帧→TX描述符提交；⚠️ **TX 帧不上空口**，卡在此处 |

**当前 EFI：桥模式**（`RTW89BridgeMtk=true`，`AirportMtkWlan27=false`），系统稳定。

---

## 1. B 路线已验证的完整链路（可复现）

```
RTW89Bridge 绑定 MT7922（二进制补丁 probe id → 0x061614c3）
  → BAR0 映射 1 MiB（二进制补丁 BAR 寄存器 0x18→0x10）
  → 用户态：open/info/cfgRead/cfgWrite/dmaAlloc/内存映射
  → WFSYS 复位、芯片 ID 0x7922
  → WFDMA 环编程（TX_MCU ring17 / FWDL ring16 / RX event / RX data / WA）
  → MCU driver-own + LPCTL fw_own→drv_own + NIC_POWER_CTRL
  → 完整固件下载（patch 137KB + ram 1.02MB，raw scatter，全 ACK）
  → FW_START_REQ → MT_CONN_ON_MISC=0x3（N9）
  → GET_NIC_CAPAB(TLV) → MAC = 00:41:0e:9f:94:f5
  → EFUSE / SET_CHAN_DOMAIN(13+25ch) / MAC 寄存器初始化(MDP_DCR/WTBL/band/RFCR)
  → DEV_INFO/BSS_INFO/EDCA/SNIFFER → CHIP_CONFIG(KeepFullPwr)
  → START_HW_SCAN → 收到扫描事件 → 解析出真实 BSSID/SSID/信道
  → TX 环 + 64B TXWI → 发送 probe/auth（描述符被消费，但帧未上空气）
```

---

## 2. 关键踩坑（务必保留，都是血泪）

1. **用户态程序必须 arm64**（`clang -arch arm64`）；x86_64 用户态在本机直接挂死。kext 仍是 x86_64。
2. **桥两个二进制补丁**：`probe()` 的 `0x892210ec→0x061614c3`；`start()` 的 BAR `0x18→0x10`。
3. **rtwb ABI**（`RTWB-CLIENT-ABI.md`）：选择子 **只有 0–7 + 0x100/0x101**（已反汇编确认，无 TX 扩展）；
   `scalarOutputCount` 先填期望值；DMA 映射类型 `0x1000+idx`；`dmaAlloc` 需重试；物理地址 <4GiB。
4. **固件下载**：FWDL 数据走 ring16 **raw 无 TXD**、1 片/批、CIDX 取模；patch 是 AES（mode `0x80000009`）。
5. **CE 命令用 `mcu_txd`(64B)、UNI 命令用 `uni_txd`(48B)** —— 用错被固件**静默忽略**（曾因此扫描一直不工作）。
6. **响应环**：启动期 ring0(0xd4500)，业务期 WA(0xd4540)；WA 环 **CPU 偏移为 0**（早期误设 0x40000 纯属巧合）；
   扫描帧 802.11 起点固定 **56**；数据帧 RXD 长度动态（`hdr_gap=num_rxd*4+2*pad`）。
7. **寄存器映射必须用 HAL 细粒度 fixed_map（43 条）**，自造大窗口会遮蔽 `WF_TMAC` 等条目。
8. **RX 过滤 `MT_WF_RFCR` 必须清零**（0x820f5000/0x820e5000），否则 RX 数据环一帧都收不到。
9. **TX 判据**：每发一帧固件应回 **TXS 状态报告**；无 TXS ⇒ 未真正发送。
   广播 probe request 无任何 probe response ⇒ 最底层发射也失败。

---

## 3. 工具与文件

| 路径 | 说明 |
|---|---|
| `analysis/RTWB-CLIENT-ABI.md` | **主文档**：全部逆向结论与逐轮实验记录（按时间追加） |
| `analysis/a2x-src/rtwbdlload.c` | **主工具**：固件下载→启动→读MAC→扫描→TX/关联尝试（arm64） |
| `analysis/a2x-src/RTW89BridgeMtk.kext` | 已打补丁的桥 |
| `analysis/a2x-src/fw/` | 项目固件（patch/ram） |
| `src093/SimpleMtkWlan/hal_mwx/MtkMwx.cpp` | 原生 HAL 源码（**MT7922 同芯片，最佳静态参考**） |
| `analysis/hal-log-*.txt` | 原生驱动 trace（TXDUMP/RXEV/完整 attach） |
| `analysis/freeze_poller.sh` + LaunchDaemon | 卡死取证轮询器 |

### 编译运行
```bash
TC=/Volumes/Tahoe/Library/Developer/CommandLineTools
SDK=$TC/SDKs/MacOSX26.5.sdk
$TC/usr/bin/clang -arch arm64 -isysroot "$SDK" -mmacosx-version-min=26.0 -O1 \
  -o /tmp/rtwbdlload analysis/a2x-src/rtwbdlload.c -framework IOKit -framework CoreFoundation
sudo /tmp/rtwbdlload analysis/a2x-src/fw/mwx_mt7922_patch_mcu_1_1_hdr.bin \
                    analysis/a2x-src/fw/mwx_mt7922_ram_code_1.bin "" "" "iQOO Neo7"
# 最后一个参数 = 目标 SSID（可选）
```

---

## 4. 当前卡点：TX 不上空口（证据链）

| 怀疑 | 证据 | 结论 |
|---|---|---|
| AP 不回 | 广播 probe 也无 probe response | ❌ |
| RX 解析错 | WA 环能正确解出真实 SSID | ❌ |
| TXWI 字段 | 与 mt76 `mt76_connac2_mac_write_txwi` **逐字段一致**；wcid 0/1/19 × rate 2 种 = 6 组全试 | ❌ |
| TX DMA 未使能 | `GLO_CFG=0x5030b875`，`TX_DMA_EN=1` | ❌ |
| wcid/WTBL 无效 | 补 `STA_REC_WTBL + WTBL_HDR_TRANS`（命令 rc=0） | ❌ |
| 桥缺 TX 通道 | 反汇编 `externalMethod`：只有 0–7 + 0x100/0x101 | ❌ |
| **结论** | 用户态写入 TX DMA 缓冲的内容设备侧不可见，或固件最后一步丢弃 | ⚠️ |

---

## 5. 后续路线（按可行性）

### 5.1 首选：空口抓包验证（30 分钟，需第二台设备）
```bash
# Linux 笔记本（多数内置网卡支持 monitor）
sudo airmon-ng start wlan0
sudo tcpdump -i wlan0mon -e -y IEEE802_11 -c 100
# 过滤源 MAC 00:41:0e:9f:94:f5（我们发送时）
```
- 看得到 → 发射正常，问题在 RX 解析/时机；
- 看不到 → 确认 TX 不可用，转 5.2 或 5.3。

### 5.2 逐字节移植 HAL TX 路径（大工程，无硬件时唯一选项）
按 `src093/.../MtkMwx.cpp` 的 `mwx_queue_alloc` + `mwx_txwi_enqueue` + `mwx_dma_txwi_enqueue`
完整移植：txwi 池、descriptor 生命周期、`mq_prod/mq_cons`、`bus_dmamap_sync` 时序。
注意：已比对的字段都一致，收益不确定。

### 5.3 回到 A 路线：异步化 setWCL_ASSOCIATE（架构正确但风险高）
- 根因：我们的 `setWCL_ASSOCIATE` 在 WCL 栈内**同步**跑 `ic_newstate/reset_scan/next_scan`；
  Realtek 官方是**只入队给守护、立即返回**（反汇编证据）。
- 改法：入队 → 立即返回 → 在自有 workloop 异步 join → 用 `postMessage/postMessageOutOfOrder` 上报。
- 风险：内核态，一旦写错可能导致启动失败（本机已发生过 6 次）。

---

## 6. 回退与安全

- **EFI 备份**：每次改动前都有 `config.plist.bak-*`。
- 切桥模式：`[47] AirportMtkWlan27=false`、`[48] RTW89BridgeMtk=true`（当前）。
- 切原生：`[47]=true`、`[48]=false`（**注意可能卡死/启动失败**）。
- 写 EFI 前必须 `diskutil list` 确认设备号（每次重启会变）。
- `/System` 全程未改动（AppleSunrise 实验已全部撤销）。
- 原生驱动调试 boot-arg：`mtk_gate=N`（40–49 各阶段安全退出）。

---

## 7. 成果清单（B 路线）

- ✅ 桥 ABI 完整逆向（含二进制补丁方法）
- ✅ 用户态完整固件下载器（1.16MB，全 ACK）
- ✅ 固件启动（N9）+ 业务通道（MCU 命令/响应/TLV）
- ✅ 读出 MAC（与 HAL 一致）
- ✅ MAC 寄存器初始化 / 通道域 / EFUSE / RX 过滤
- ✅ 扫描并解析**真实 Wi-Fi 网络**（SSID/BSSID/信道）
- ✅ RX 三环收帧（事件/WA/数据）
- ✅ TX 环 + TXWI 完整实现（描述符被硬件消费）
- ⚠️ TX 上空气未成功（已定位到桥/固件边界）

---

## 附录 A：2026-12-11 当日深度进展（B 路线桥+用户态）

### A.1 已确认可达的能力（B 路线）
- 桥绑定 MT7922 / BAR0 1MiB / DMA / 各 WFDMA 环
- 完整固件下载（1.16MB 全 ACK）→ 启动 N9=0x3 → 读 MAC `00:41:0e:9f:94:f5`
- MAC 寄存器初始化 / 通道域 / EFUSE / RX 过滤(RFCR)
- **扫描并解析真实 SSID/BSSID/信道**（多次成功，含用户热点 iQOO Neo7）
- **RX 数据环确认可正常收帧**（`DMA_DONE` 校验后修正了此前误判）
- TX 通路（TXWI + TX prefetch + TXS 状态报告）、`MAC_INIT_CTRL`/`txpower`/`EDCA`/`BSS`/`RLM`/`STA_REC` 全 rc=0

### A.2 唯一未攻克：TX 帧恒 `ACK_TIMEOUT`
- 所有 TX（广播 probe / 单播 auth）TXS 恒 `ACKERR=1`（`MT_TXS0_ACK_TIMEOUT`）
- 已排除的可控变量：TXWI 字段（与 mt76 逐字段一致）、TX_DMA_EN、TX prefetch、
  wcid/rate 组合、WTBL(hdr_trans)、D-cache 一致性(`__builtin___clear_cache`)、
  目标 AP 在场性、txpower 命令（均被固件接受）
- 结论：剩余在固件/PHY 内部（发射功率校准 / band-phy enable 时序 / bridge TX DMA 语义），
  无空口抓包条件下只能盲试。

### A.3 关键踩坑补充
1. **RX 数据环读槽必须校验 `ctrl & (1<<31)`（DMA_DONE）**，否则会读到未填充的陈旧槽
   （`ctrl=0x48000000, len=2048`），导致误判"收不到帧"。
2. `CHANNEL_SWITCH(0x8ed)` 返回 rc=0 但需配合 `SET_RX_PATH(0x4eed)`；扫描后建议先
   `CANCEL_HW_SCAN(0x4001b)`。
3. 测试目标用**稳定 AP**（不要用手机热点，随时开关/换信道）。
4. `SET_RATE_TX_POWER(0x4005d)` HAL 是 fire-and-forget（不等 ACK），
   构造须 `ver=0/len=0/n_chan=8/alpha2="00"`。

### A.4 A 路线（原生 kext）现状
- 外部修复包（独立 IOWorkLoop / 异步 thread_call join / 异步 DRIVER_READY via task_add）
  已合入并可编译（仅新增内核导出符号 `IOWorkLoop::workLoop`，其他 kext 已在用，可注入）；
- **但开机仍挂起**（比不加补丁的定位更靠后），本机暂不可用 → EFI 已回退桥模式。

### A.5 引导故障根因（已修）
EFI `Kexts/AppleSunrise.kext` 被删除但 `config.plist` 仍引用 → OpenCore 悬空引用导致引导不稳。
已从 `Kernel.Add` 移除该条目；现 EFI 配置一致、无缺失 kext、桥模式、系统稳定。
