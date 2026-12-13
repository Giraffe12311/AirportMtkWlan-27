# rtwb 用户客户端 ABI（逆向笔记）

对象：`RTW89BridgeClient`（桥的 IOUserClient），来源 = 反汇编
`/Library/Extensions/RTW89Bridge.kext` + 我们的补丁副本。

## 1. 入口

`RTW89BridgeClient::externalMethod(selector, args, …)` @0x38f0
先检查 client 已 attach（`[client+0xe0]==1`），再按 selector 校验
`args->scalarInputCount(0x28)`/`scalarOutputCount(0x50)` 是否等于表里的 nin/nout，
不合就返回 `0xE00002C2`。

## 2. selector 表（0..7）

| sel | nin | nout | 处理函数（符号） | 作用 |
|---|---|---|---|---|
| 0 | 0 | 10 | `RTW89Bridge::info(UInt64*)` | 取 10 个 u64 的桥信息 |
| 1 | 2 | 1 | `RTW89Bridge::cfgRead` | PCI 配置空间读（offset,len → value） |
| 2 | 3 | 0 | `RTW89Bridge::cfgWrite` | PCI 配置空间写（offset,len,value） |
| 3 | 1 | 0 | `RTW89Bridge::busLead` | 置/清 bus master |
| 4 | 1 | 3 | `RTW89Bridge::dmaAlloc` | 申请 DMA 缓冲（size → 3 个输出） |
| 5 | 1 | 0 | `RTW89Bridge::dmaFree` | 释放 DMA |
| 6 | 1 | 0 | `RTW89Bridge::irqArm` | 武装中断（窗口/计数） |
| 7 | 2 | 1 | `RTW89Bridge::irqWait` | 等待中断（超时 → 状态） |
| 0x100 | 0 | 0 | 内联 | 握手/ping（回写 {1,1}） |
| 0x101 | 6 | 2 | `RTW89Bridge::publishMac` | 由守护上报无线 MAC |

（nin/nout 表在 `0x3fe7`/`0x3fef`；跳表在 `0x3aa0`。）

## 3. 内存类型（`clientMemoryForType(type, *pages, **desc)` @0x3830）

| type | 返回 |
|---|---|
| **0** | `bridge->[0x90]` = 已映射的 BAR 描述符；`*pages = 0x100`（256 页 = **1 MiB**）|
| **0x1001..0x2000** | DMA 缓冲表 `bridge+0x178` 的第 (type-0x1001) 项（每项 40 字节）|
| 其它 | `0xE00002C2` |

> 注意：经我们补丁后 type 0 就是 **MT7922 的 BAR0（1 MiB）**。
> 256 页 × 4 KiB = 1 MiB，与 `rtwb-bar2-length=1048576` 吻合。

## 4. `info()` 的 10 个 u64（@0x2890，部分字段为推断）

| idx | 来源 | 推断含义 |
|---|---|---|
| 0 | 常量 2 | **ABI 版本 = 2** |
| 1 | cfg 读结果 | vendor/device 或 chip id |
| 2 | `*[0x90]` 首 8 字节 | BAR 描述符标识/物理基址 |
| 3 | r15 | **BAR 长度**（1 MiB） |
| 4 | byte[0xe5] | 某布尔（mapper?） |
| 5 | byte[0xe6] | 某布尔 |
| 6 | [0xd0] | 可能是 DMA 上限/段数 |
| 7 | 常量 -1 | **mapper 句柄 = 无（No IOMMU）** |
| 8 | dword[0xe8] | MSI index |
| 9 | [0xf0] | 其它 |

## 5. 对写 MTK 守护的意义

守护要做的事（与 rtw89d 同构）：
1. `IOServiceOpen(RTW89Bridge)` → 拿 connection；
2. sel0 `info()` 取 ABI/BAR 长度/MSI/mapper；
3. `IOConnectMapMemory64(type=0)` 映射 **BAR0（1 MiB）**；
4. `dmaAlloc`(sel4) 申请 DMA 缓冲、`IOConnectMapMemory64(type=0x1001+i)` 映射；
5. `cfgRead/cfgWrite`(sel1/2) 做 PCI 配置（BAR 探测、电源）；
6. `irqArm/irqWait`(sel6/7) 处理 MSI；
7. `busLead`(sel3) 打开 bus master（**只有真正要收发包时才开**）；
8. `publishMac`(sel0x101) 上报 MAC；
9. 其上跑 **LKPI + mt76/mt7921**：固件下载、MCU 命令、扫描、关联。

## 6. 还需逆向的点

- `dmaAlloc` 的 3 个输出含义（物理地址/段表/句柄）与其 3 MiB/64 MiB 限额；
- `irqArm/irqWait` 的参数（窗口大小、超时单位）；
- `info()` idx1/idx2/idx6 的确切定义（对照 `RTWB_INFO_*` 枚举）；
- LKPI 的 `lkpi_host_*` 宿主接口（patch9 已露出部分：`lkpi_host_bridge_bar0`、
  `lkpi_mmio_set_base`）。

---

# 补充：全部 selector 的参数/约束（完整逆向）

## sel1 cfgRead(offset, len) → value  @0x2980
- 校验：`len ∈ {1,2,4}`（位掩码 0x16）；`offset ≤ 0xFFF`；`offset+len ≤ 0x1000`
- 按 len 调 configRead8/16/32，写入 `*out`
- 失败返回 `0xE00002C2`

## sel2 cfgWrite(offset, len, value)  @0x2a30
- 同 cfgRead 的 len/offset 校验
- 额外：与 **hidden 窗口表**（`bridge+0x130`，数量 `bridge+0x170`）比较，
  凡落在被隐藏区域内的写一律拒绝
- 用于 BAR 探测/电源/复位写

## sel3 busLead(on ∈{0,1})  @0x2b40
- `provider->setBusMasterEnable(on)`（vtable 0x8d8）
- 记录 `bridge+0xe5 = on`
- **平时保持 0（"bus lead OFF"）；只有要真正收发 DMA 时才置 1**

## sel4 dmaAlloc(size) → (out0,out1,out2)  @0x2ba0
handler 把 `scalarOutput[0..2]` 的地址作为三个 `Py` 传出。约束：
| 项 | 值 | 证据 |
|---|---|---|
| 单次最小 | `0x1000`（4 KiB） | `cmpq $0x1000,%r15` |
| 对齐 | 向下按 `0x1000` 对齐 | `andq $-0x1000,%r14` |
| **单次上限** | **4 MiB** | `cmpq $-0x400000`(0xFFC00000) |
| **总量上限** | **64 MiB** | `cmpq $0x4000000` |
| **缓冲条目上限** | **4096** | `cmpl $0x1000,0xe8`；表 `0x28000/40` |
| **物理地址上限** | **< 4 GiB** | `movabsq $0x100000000` 比较 |
- 表项：`bridge+0x178` 起，每项 **40 字节**（`leaq (%rcx,%rcx,4),*8` = 5×8）
- 返回后，守护用 `clientMemoryForType(0x1001 + idx)` 映射该缓冲

## sel5 dmaFree(idx)  @0x31b0
- 释放 `dmaAlloc` 返回的缓冲条目

## sel6 irqArm(on ∈{0,1})  @0x32d0
- 武装/解除中断（`cmpq $0x1,%rsi`）

## sel7 irqWait(timeout, out*) → status  @0x3360
- `timeout` 上限 **5000（ms）**（`cmpq $0x1388`）
- 比较中断计数 `bridge+0xd8`，超时返回非 0

## sel0x101 publishMac(6×u8) → out0,out1  @0x2650
- 6 个标量各自 `≤ 0xFF` 校验
- 写入 `bridge+0xc0` 起的 6 字节并做重注册（"permanent address published; re-registering"）

## sel0 info() 10×u64  @0x2890（字段偏移已核对）
```
out+0x00 = 2               ; ABI 版本
out+0x08 = cfg 读结果      ; chip/device 标识
out+0x10 = *[0x90] 首字     ; BAR 描述符标识
out+0x18 = BAR 长度         ; 1 MiB
out+0x20 = byte[+0xe5]      ; busLead 状态
out+0x28 = byte[+0xe6]      ; 另一个布尔
out+0x30 = [0xd0]           ; 可能是 DMA 上限/段数
out+0x38 = -1               ; mapper 句柄（无 IOMMU）
out+0x40 = dword[+0xe8]     ; MSI index
out+0x48 = [0xf0]           ; 其它（MSI 相关？）
```

## 完整调用时序（守护侧）
```
open → sel0x100(握手) → sel0 info()
     → map type0 (BAR0 1MiB)
     → sel4 dmaAlloc ×N + map type 0x1001+i
     → sel1/2 cfgRead/cfgWrite（BAR 探测、电源、复位）
     → sel0x101 publishMac
     → sel3 busLead(1) 仅收发时
     → loop: sel6 irqArm(1) / sel7 irqWait(timeout)
```

---

# 实测验证：写了用户态客户端并跑通（2026-12-10 23:2x）

工具：`analysis/a2x-src/rtwbtest.c`（arm64，链接 IOKit/CoreFoundation）。

## ⚠️ 平台硬约束：用户态二进制必须是 **arm64**

- 本机是 A2X（`a2xbootarm=1`）：**arm64 用户态由 a2x 翻译执行；原生 x86_64 会直接挂住**
  （连 hello world 都不返回）。系统二进制都是 universal(含 arm64e 切片)。
- 因此守护/测试工具**必须 `clang -arch arm64` 编译**。（kext 仍是 x86_64。）

## 实测输出（全部成功）

```
open            kr=0x0
sel0x100 握手    kr=0x0  → {1,1}
info            kr=0x0  [0]=2 [1]=0x61614c3 [2]=0x100000 [3..9]=0
map type0       kr=0x0  size=0x100000 (1 MiB)      ← BAR0 映射进用户态
cfgRead(0,4)    kr=0x0  = 0x061614c3               ← vendor=14c3 device=0616
cfgRead(0x10,4) kr=0x0  = 0x2020000c               ← BAR0 寄存器(64bit mem, prefetch)
BAR0[0x00]      = 0x00000000                       ← MMIO 可读，不崩
dmaAlloc(0x1000) kr=0x0 idx=0x1 phys=0xacae0000 len=0x1000
dmaFree         kr=0x0
```

### 由此确认/修正的 ABI 细节

| 项 | 结论 |
|---|---|
| `info[1]` | = `device<<16 | vendor` = `0x061614c3`（不是 chip id） |
| `info[2]` | = BAR 长度 = `0x100000`（1 MiB）确认 |
| 其余 info 字段 | 本桥为 0（busLead=0、mapper=0、msi=0） |
| **dmaAlloc 输出** | `out0 = index`（从 **1** 开始）、`out1 = 物理地址`、`out2 = 长度` |
| DMA 映射类型 | `0x1001 + index` |
| MMIO | 可读且不崩，但寄存器返回 0 → **设备未上电/未初始化**，需先做 PCI 电源/复位序列 |
| 调用要求 | `scalarOutputCount` 必须**先填成期望值**，否则桥返回 0xE00002C2 |

## 下一步（写守护的真正起点）

1. **上电序列**：`cfgWrite` 打开 memory space / bus master（sel3 busLead 仅在 DMA 时）、
   按 MT7922 手册做 PM/复位；
2. 读芯片 ID（上电后读 BAR0 的 HW 寄存器）验证固件可下载；
3. 接 LKPI + mt76 做固件下载/MCU。

---

# 实测进阶：上电 + 从 BAR0 读出真实 MT7922 芯片 ID（2026-12-10 23:3x）

工具：`analysis/a2x-src/rtwbpower.c`（arm64）。

## 配置空间（读出来的真实值）

```
0x00 vendor/device = 0x061614c3      (vendor 14c3 / device 0616)
0x04 command/status= 0x00100402      (memory space 已开，bus master 关)
0x08 class/rev     = 0x02800000
0x10/0x14 BAR0     = 0x2020000c / 0x00000100  → 64bit 可预取 mem, 1 MiB
0x34 cap ptr = 0x80；PM cap=0xF8，PCIe cap=0x80
PMCSR = 0x8（state=0，已在 D0）
```

## BAR0 扫描（未做固件下载，但寄存器已在响应）

```
0x00000..0x02000 = 0x00000000
0x08000 = 0xfff00004
0x10000 = 0x00511163
0x80000 = 0x16006004
```

## 芯片 ID（用 MT7921 L1 窗口重映射读 0x70010200）

按 `if_mwxreg.h`：`MT7921_HIF_REMAP_L1=0xfe24c`，`BASE_L1=0x40000`，
`base=(reg>>16)&0xffff`、`off=reg&0xffff`：

```
MT_HW_CHIPID(0x70010200) = 0x00007922  → chip = 0x7922   ★ MT7922
MT_HW_REV  (0x70010204) = 0x00008a10  → rev  = 0x10
```

**结论：用户态客户端已经能真正"上电并识别 MT7922"。**
从 open → info → map BAR0 → cfgRead/cfgWrite → DMA → L1 窗口 → 读 chip id，
整条用户态访问链全部打通，且不崩机。

## 守护的下一步

1. **固件下载**：MT7922 需要 `WIFI_RAM_CODE_MT7922_1.bin` 等，
   通过 MCU/DMA 写入 WF_MCU_SYSRAM（`0x00400000↔BAR 0x80000`）；
2. **MCU 命令通道**（mt76 的 `mt76_mcu`，走 WFDMA/PCIe0 MCU DMA）；
3. 接 LKPI 的 `lkpi_host_*` 与 mt7921 驱动状态机。

---

# 实测第三步：WFSYS 复位 + MCU SRAM 写入/回读（2026-12-10 23:4x）

工具：`analysis/a2x-src/rtwbfw1.c`（arm64）。

## 关键：寄存器到 BAR 的正确映射

不能对所有大地址都用 L1 remap。`mwx_reg_addr` 的规则是：

```
reg < 0x100000        → 直接用
命中 fixed_map        → mapped + (reg-phys)
  0x00400000 → 0x80000 (WF_MCU_SYSRAM)
  0x00410000 → 0x90000 (WF_MCU_SYSRAM conf)
  0x7c000000 → 0xf0000 (CONN_INFRA)      ← WFSYS 复位寄存器在这里
  0x80020000 → 0xb0000 / 0x81020000 → 0xc0000 (WF_TOP_MISC)
其余(0x18000000/0x70000000/0x7c000000 未命中) → L1 remap(0xfe24c / 0x40000)
```

第一次用 L1 去访问 `0x7c000140` 失败（INIT_DONE 一直 0），改用 fixed_map
`0xf0140` 后成功。

## 实测结果

```
chip=0x7922 rev=0x10
WFSYS@0x7c000140 before = 0x00000011     (bit0=1 复位释放, bit4=INIT_DONE=1)
  清 bit0 → 50ms → 置 bit0 → 轮询 bit4
WFSYS INIT_DONE after 100ms, reg=0x00000011   ✅ 复位完成

MCU SRAM 写/回读（global 0x00400000 → BAR 0x80000）:
  before=0x16006004  write=0xdead0000  read=0xdead0000  MATCH ✅
  before=0x31000100  write=0xdead0001  read=0xdead0001  MATCH ✅
  ...
chip after reset = 0x7922                ✅ 复位后仍能识别
```

结论：**WFSYS 复位、BAR0 MMIO 写入/回读全部可用** —— 固件下载的两个前提已具备。

## 观察/注意

- `0x90000` 区域的回读与 `0x80000` 相同 → 两个窗口可能指向同一片 SRAM（别名），
  下载固件时以 `0x80000` 为准，写完用 WFSYS 复位让 ROM 重新加载。
- 我们往 SRAM 写测试图样会覆盖 ROM/旧固件内容；设备无驱动时无影响，WFSYS 复位即恢复。
- 下一步固件下载需要 **WFDMA 环 + MCU DMA**（`mt76_connac2_load_ram`），
  即通过 PCIe0 MCU DMA 把 `WIFI_RAM_CODE_MT7922_1.bin` 写进 0x00400000 区。

---

# 固件准备（2026-12-10 23:5x）

MT7922 固件就**内嵌在本项目源码里**（`src093/include/FwBinary.cpp`），已抽出：

| 文件 | 大小 | 头部 |
|---|---|---|
| `fw/mwx_mt7922_patch_mcu_1_1_hdr.bin` | 137,632 | `"20231120 183400 ALPS"` + `8a 10 8a 10`（芯片 0x8a10，与我们读到的 rev 一致）|
| `fw/mwx_mt7922_ram_code_1.bin` | 1,018,692 | 代码镜像 |

## 固件下载的真实路径（从 HAL 反推）

```
mwx_mcu_init_download(addr,len,mode)   → 发送 MCU 命令
    addr==0x200000/0x900000 ? MCU_CMD_PATCH_START_REQ : MCU_CMD_TARGET_ADDRESS_LEN_REQ
mwx_mcu_send_firmware(MCU_CMD_FW_SCATTER, data, len)
    每片 ≤ 4096 - sizeof(mwx_mcu_txd)   (TXD 头 48 字节，故约 4048)
mwx_mcu_start_patch()
```

**关键：固件不是走 BAR 直接写，而是走 MCU TX 环（WFDMA）**
——`mwx_mcu_send_msg()` 把「TXD 头 + 数据」放进 `sc_txfwdlq`，由 PCIe0 MCU DMA 发出去。
`mwx_mcu_txd` 结构（48 字节）：`txd[8]` + len/pq_id + cid/pkt_type/set_query/seq + …
这一步需要：WFDMA0 环初始化（基址寄存器 + 描述符）+ MCU RX 环收响应。

## 结论

- 固件已就位、校验头正确（0x8a10 = 本机芯片）。
- **完整"下载"= 在用户态把 WFDMA/MCU 环跑起来**，这是守护的核心工程（HAL 里
  `mwx_dma_reset`/环创建/`mwx_mcu_send_msg` 合计数百行），且必须严格用桥给的
  DMA 缓冲物理地址填描述符，否则设备会 DMA 到别处。
- 下一步：把 WFDMA0 MCU TX/RX 环 + `mwx_mcu_txd` 移植进工具，先发一条
  `TARGET_ADDRESS_LEN_REQ` 看 MCU 是否回应，再走 FW_SCATTER。

---

# M1 第一阶段：WFDMA 环寄存器普查（2026-12-10 23:5x）

工具：`analysis/a2x-src/rtwbdma.c`（arm64）。

```
GLO_CFG(0xd4208) = 0x1010b870   (TX_DMA_EN=0, RX_DMA_EN=0 → 引擎关)
INT_STA(0xd4200) = 0x00000000
INT_ENA(0xd4204) = 0x00000000

环寄存器布局确认（BASE/CNT/CIDX/DIDX 各 4 字节，间隔 0x10）：
  TX_DATA @0xd4300  BASE=0 CNT=0x200 CIDX=0 DIDX=0
  TX_FWDL @0xd4400  BASE=0 CNT=0x200 CIDX=0 DIDX=0
  TX_MCU  @0xd4410  BASE=0 CNT=0x200 CIDX=0 DIDX=0   ← MCU 命令环
  RX_DATA @0xd4520  BASE=0 CNT=0x200 CIDX=0 DIDX=0
  RX_FWDL @0xd4500  BASE=0 CNT=0x200 CIDX=0 DIDX=0
  RX_MCU  @0xd4540  BASE=0 CNT=0x200 CIDX=0 DIDX=0   ← MCU 响应环
CONN_INFRA(0xf0140)=0x00000011 (WFSYS 已复位)
```

结论：**WFDMA 地址块读得到、环寄存器布局确认、引擎处于关闭的 ROM 初始态。**
这是编程环的必要前提。

## M1 第二阶段（下一步，需谨慎）

1. `dmaAlloc` 两块缓冲：一块做 TX_MCU 环描述符表（16B/项），一块做 RX_MCU 环描述符表，
   再各配数据缓冲；描述符 `mwx_desc{buf0,ctrl,buf1,info}`；
2. 写 TX_MCU/RX_MCU 的 BASE=缓冲物理地址、CNT、CIDX/DIDX=0；
3. 置 `GLO_CFG.TX_DMA_EN|RX_DMA_EN`；
4. 组装 `mwx_mcu_txd`(48B)+`TARGET_ADDRESS_LEN_REQ` 负载，写进 TX 缓冲，更新 CIDX；
5. 轮询 TX DIDX 前进（设备已取）与 RX DIDX（有响应），读 RX 描述符内容。

> 风险：必须只用桥 `dmaAlloc` 给的物理地址填 BASE 与 buf0，否则设备 DMA 会写到别处。
> 建议先**重启一次**清掉我们之前写的 SRAM 测试图样，再做第二阶段。

---

# M1 第二阶段（a）：环编程工具就绪，遇到 DMA 分配异常

工具：`analysis/a2x-src/rtwbm1a.c`（arm64），流程：
`dmaAlloc(4KiB/4KiB/32KiB)` → 写 TX_MCU(0xd4410)/RX_MCU(0xd4540) 的
BASE=phys、CNT=16、CIDX/DIDX=0 → 置/清 GLO_CFG 的 TX|RX DMA EN → 读回 → 释放。

## 阻塞点

- 早先 `dmaAlloc(0x1000)` 成功（idx=1, phys=0xacae0000）。
- 在做过 WFSYS 复位 + SRAM 测试写入之后，`dmaAlloc` 开始返回
  **`0xE00002E1`（kIOReturnNoResources）**。
- 估计是桥/设备的 DMA 池或已分配表处于脏状态（之前多次超时/被杀的工具
  可能留下未释放的分配），或设备被我们写到非初始态导致桥侧分配失败。

## 结论

需要**重启一次**（同时清掉我们写进 MCU SRAM 的测试图样），再跑
`rtwbm1a` 验证：环 BASE/CNT/CIDX/DIDX 是否被接受、GLO_CFG 的 TX/RX EN 能否置位。
这是编程环的第一道真实性检查；通关后再进"发 TARGET_ADDRESS_LEN_REQ"。

---

# M1 第二阶段（a）成功：环编程通过（2026-12-10 23:4x）

工具 `rtwbm1a.c` 实测：

```
dmaAlloc 0x2000 -> idx=1 phys=0x29e26000   va 映射 ok
dmaAlloc 0x2000 -> idx=2 phys=0x29e58000
dmaAlloc 0x8000 -> idx=3 phys=0x29e5a000

写环后读回：
  TX_MCU @0xd4410: BASE=0x29e26000 CNT=0x10 CIDX=0 DIDX=0   ✅
  RX_MCU @0xd4540: BASE=0x29e58000 CNT=0x10 CIDX=0 DIDX=0   ✅
GLO_CFG 0x1010b870 -> 置 TX|RX EN -> 0x1010b875（TX_EN=1 RX_EN=1）✅ 再恢复
```

## 两个关键修正（之前踩坑）

1. **DMA 映射类型 = `0x1000 + idx`**（idx 是 dmaAlloc 返回的 1 基序号）。
   例：idx=1 → `IOConnectMapMemory64(type=0x1001)`；之前误用 `0x1001+idx` 导致 BadArgument。
2. **`dmaAlloc` 会瞬时返回 `0xE00002E1`（kIOReturnMessageTooLarge）**，
   重试 1~7 次即成功；工具已加 32 次重试。物理地址均 <4GiB（0x29e2xxxx）。

## 下一步（M1-2b：真正发 MCU 命令）

1. 填 TX 描述符：`mwx_desc{buf0=数据物理地址, ctrl=SD_LEN0(len)|LAST_SEC0, buf1=0, info=0}`；
   数据 = `mwx_mcu_txd`(48B) + `{addr,len,mode}`(12B)，cmd=`TARGET_ADDRESS_LEN_REQ(0x1)`；
2. 填 RX 描述符：每项 buf0=rxdata 物理地址+偏移, ctrl=SD_LEN0(2048)；
3. 使能 `TX_DMA_EN|RX_DMA_EN`，写 `TX_MCU CIDX=1` 踢门铃；
4. 轮询 `RX_MCU DIDX` 前进，读 rxdesc.ctrl 的 DMA_DONE、从 buf 取响应。

---

# M1-2b 尝试：发送 TARGET_ADDRESS_LEN_REQ —— 未获响应（2026-12-11 00:0x）

工具 `rtwbm1b.c` 已实现完整发送流程：
- 4 个 DMA 缓冲（TX 描述符/TX 数据/RX 描述符/RX 数据，均经 dmaAlloc+映射）；
- 构造 TXD（64B）+ 负载 `{addr=0x00400000,len=0,mode=0}`，cmd=0x1；
- TX/RX 描述符（`mwx_desc{buf0,ctrl,buf1,info}`，ctrl=SD_LEN0|LAST_SEC0）；
- 编程 TX_MCU/RX_MCU 环；开 PCI bus master（cfg cmd bit2）+ 桥 busLead(1)；
- 照 `mwx_dma_enable` 写 prefetch/RST_DTX_PTR/GLO_CFG 全套位 + 使能 TX|RX EN + DUMMY_CR NEED_REINIT；
- 踢 CIDX=1，轮询 TX/RX DIDX。

结果：`GLO=0x5030b875`（EN 已置）、`dummy=0xffff0002`（NEED_REINIT 已置），
但 **TX_DIDX 始终=0、RX_DIDX=0** —— 设备没有取走 TX 描述符。

## 缺失环节（下一轮要做）

1. **WFDMA 之前必须做 WFSYS 复位**（本次没做）——HAL 顺序是
   WFSYS reset → dma_reset(fullreset) → 环分配 → dma_enable；
2. `mwx_dma_reset(1)` 的完整写序列（清 EN、等 TX/RX DMA_BUSY、复位环、RST_DTX_PTR 等）；
3. 校验 bus master 是否真的打开（cfg cmd 读回 + `busLead` 返回值）；
4. 中断使能（`HOST_INT_ENA`/`MCU2HOST_SW_INT_ENA`）虽可轮询替代，但某些引擎需 INT_ENA 才启动；
5. 确认 MCU 命令环到底是 TX_MCU(**0xd4410**) 还是 TX ring0(0xd4300)。

结论：**发送链路已搭好，但设备侧 DMA 尚未启动**，属"初始化不完整"，不是协议错误。

---

# M1-2b 续：补齐 WFSYS reset + dma_disable/queue_reset/dma_enable 全序列（仍未取描述符）

`rtwbm1c.c` 已按 HAL 顺序完整实现：
1. dma_disable(force)：清 GLO 的 EN/RX/CHAIN/OMIT_*、轮询 BUSY、清 EXT0 DMASHDL、置 DMASHDL bypass、RST 逻辑复位
2. WFSYS reset：0xf0140 bit0 clear→50ms→set，轮询 bit4（INIT_DONE=1 ✅）
3. queue_reset：描述符 ctrl=DMA_DONE，写 BASE/CNT/CPU_IDX/DMA_IDX=0
4. RX fill：desc ctrl=SD_LEN0(2048)|LAST_SEC0，CPU_IDX=16
5. TX 描述符+TXD(64B)+payload
6. bus master：**实测 `busLead(1)` 会把 cfg cmd 从 0x100402 变成 0x100406（bit2 已置）✅**
   （cfgWrite 直接写 cmd 被桥拒绝，属正常，必须用 busLead）
7. dma_enable：prefetch/RST_DTX_PTR/PRI_DLY/GLO 全位/EN/MCU2HOST_INT/HOST_INT_ENA
8. 踢 TX CIDX=1

结果：GLO=0x5030b875（EN 置）、WFSYS INIT_DONE=1、bus master=1，
但 **TX_DIDX=0 / RX_DIDX=0**，RX desc ctrl 仍是我们写的 0x48000000（无 DMA_DONE）。

→ 引擎已"开"，但设备仍不 prefetch 我们的环。剩余怀疑点：
1. **MCU 环号**：MT_TX_MCU_RING_BASE=0xd4410(=ring17?) 是否真是 MCU 命令环；
   下一步同时试 TX ring0(0xd4300) 与 ring17，看哪个的 DIDX 前进；
2. 未设置的 WFDMA 细节：`MT_WFDMA0_GLO_CFG_EXT1/GLO_CFG_EXT0` 其它位、
   `MT_WFDMA0_TX_RING*_EXT_CTRL` 全量、`MT_WFDMA0_HOST_INT_ENA` 具体 ring 位、
   `MT_WFDMA0_PRI_DLY_INT_CFG*`；
3. 环 BASE 需 16 字节以上对齐（已满足），CNT 可能是 count-1（待验证）。

---

# ★ 突破：设备真正 DMA 取了我们的描述符（ring16）2026-12-11 00:1x

三环探测 `rtwb3ring.c`：同时编程并踢 TX ring0(0xd4300)/ring16(0xd4400)/ring17(0xd4410)，
各自独立描述符与数据。结果：

```
ring0 (TX_DATA): CIDX=1 DIDX=0     ← 未取
ring16(TX_FWDL): CIDX=1 DIDX=1     ← ★ 设备取走了！
ring17(TX_MCU) : CIDX=1 DIDX=0     ← 未取
```

**这是第一次设备真的从我们的环里 DMA 读取描述符**，证明整条
"DMA 缓冲→描述符→环寄存器→引擎"链是通的。

## 随后用 ring16 发 TARGET_ADDRESS_LEN_REQ（rtwbm1d.c）

同时编程三个候选 RX 环 0xd4500/0xd4520/0xd4540（各填 16×2KB，CIDX=16）：

```
TX ring16 DIDX=1 (取走了)
三个 RX 环 DIDX=0，desc.ctrl 仍是 0x48000000（无 DMA_DONE）
→ 命令被取走，但没有产生响应
```

## 结论与下一步

- **DMA 取 TX 正常**；`ring16` 是硬件实际服务的环（不是 ring17）。
- 无 RX 的可能：① TXD 字段有误被固件静默丢弃；② 响应在别的 RX 环；
  ③ RX 环需 HOST_INT/其它使能。
- 下一步：
  1. 读 `HOST_INT_STA(0xd4200)`/`HOST_INT_ENA(0xd4204)` 看有没有 ring16 TX-done 位；
  2. 对照 HAL 生成的真实 TXD 字节（可用其日志/转储）逐字段核对；
  3. 把 RX ring0..5 全部编程并轮询，定位响应环；
  4. 若 TXD 正确仍无响应，考虑 MCU 命令实际要走 ring17，需查 ring17 预取配置。

---

# M1-2b 进展：固件确实消费了 ring16 的包（TX-done 中断出现），但仍无 MCU 响应

`rtwbm1e.c`：编程全部 6 个 RX 环(0xd4500+0x10*i，各 16×2KB)，先踢 ring16 再踢 ring17。

```
GLO=0x5030b875  HOST_STA 初始=0x00000000
踢 ring16 后：TX16_DIDX=1，HOST_STA=0x04000000(bit26)  ← ★ 有 TX-done 中断
6 个 RX 环：DIDX 全 0，ctrl 全 0x48000000（无 DMA_DONE）
踢 ring17 后：TX17_DIDX 仍 0（ring17 完全没被服务）
```

## 结论

| 事实 | 含义 |
|---|---|
| ring16 DIDX 前进 + HOST_STA bit26 | **固件真的读走了 ring16 上的包** ✅ |
| ring17 不服务 | MCU 命令环在本机不是 ring17（或 ring17 需要额外使能） |
| 6 个 RX 环全无 DMA_DONE | 没有产生响应包 |

也就是说：**发送通道已通到"固件收下"这一层**；但要么固件把这包当成
FWDL 数据（不是 MCU 命令，所以不回），要么命令环/响应环另有配置。

## 下一步（两个候选方向）

1. **把 MCU 命令改走真正被服务的 ring16 但用正确 `MT_TX_MCU_PORT_RX_Q0`/seq/cid**，
   若仍无回应，则 ring16 只做 FWDL；
2. **让 ring17 被服务**：尝试不绕过 DMASHDL（EXT0 bit6 保持使能）、或
   检查 `MT_WFDMA0_TX_RING17_EXT_CTRL` 需要的 prefetch 深度/位；
   一旦 ring17 DIDX 能前进，就用它发命令并等 ring4(RX_MCU) 的响应。

---

# A/B 双测结果：DMASHDL 必须 BYPASS；ring16 被服务、ring17 只报中断不取包

`rtwbcfg.c` 在同一进程里跑两种配置：

## CFG0：DMASHDL BYPASS（与 HAL 一致）
```
GLO=0x5030b875 EXT0=0x28c004df
kick ring0 : DIDX=0  HOST_STA=0x00000000
kick ring16: DIDX=1  HOST_STA=0x04000000(bit26)   ← 取走
kick ring17: DIDX=0  HOST_STA=0x04200000(bit21)   ← 有中断但不取
RXring4    : DIDX=0  ctrl=0x48000000
```

## CFG1：DMASHDL 正常（不 bypass，置 EXT0 bit6）
```
kick ring0/16/17: DIDX 全 0，HOST_STA=0x00200000
→ 什么都不工作
```

## 结论

1. **DMASHDL 必须 BYPASS**（HAL 的做法正确）；正常模式在此环境完全不动。
2. **ring16 被硬件服务并产生 bit26 中断**——它是 FWDL/MCU 数据通道。
3. **ring17 抛 bit21 中断但不取包**——它要么需要不同配置（如 RING_SIZE=count-1、
   不同 prefetch），要么本芯片的 MCU 命令就应走 ring16。

## 下一步

- 试 ring17 `CNT=15(count-1)` + 不同 prefetch；
- 或确认 MCU 命令在 MT7922 上确实走 **ring16(FWDL)**，那就把命令换成分片/正确
  `MCU_CMD` 头再发，并确认响应来自哪个 RX 环（RX ring4=RX_MCU 或 ring0）。

---

# 最终两步测试结果（2026-12-11 00:3x）

`rtwbfinal.c` 修正了缓冲区物理地址混用后重跑：

| TEST | 环/参数 | 结果 |
|---|---|---|
| 0 | ring17 CNT=15 prefetch(0x380,4) | DIDX=0，无中断 |
| 1 | ring17 CNT=16 prefetch(0x380,1) | DIDX=0，无中断 |
| 2 | ring17 CNT=15 prefetch(0,4) | DIDX=0，无中断 |
| **3** | **ring16 CNT=16 prefetch(0x340,4) cid=0xee(FW_SCATTER)** | **DIDX=1，HOST_STA=bit26** |

## 定论

1. **ring17 在本机完全不被服务**（三种 CNT/prefetch 组合均 DIDX=0、无中断）
   → HAL 里 `MT_TX_MCU_RING_BASE=0xd4410` 这个"MCU 命令环"在本芯片上不通；
2. **ring16 是唯一可用的 TX 环**，任何包（cid=0x1 或 0xee）都会被消费（bit26）；
3. 但 ring16 消费后没有 MCU 响应，RX 环（含 RX_MCU=0xd4540）始终无 DMA_DONE。

## 结论：B 的"最后一公里"卡在 MCU 命令通道

- 数据/描述符/DMA/环/中断到"固件收包"已全部打通；
- 缺的是：**MCU 命令的请求-响应通道**。可能原因：
  (a) 本芯片 MCU 命令环不是 ring17（也许 0xd4400/其它偏移），
  (b) ROM 阶段对 MCU 命令不回应，必须先固件下载（FWDL），
  (c) 响应经 RX ring0(0xd4500) 但需要 CPU_IDX/中断按 HAL 的 RX fill 精确发布。

## 整体评估

已证明：**桥 + 用户态 BAR0/DMA 访问在 MT7922 上完全可用**（这是 B 的核心可行性）。
剩余工作是 MCU 协议通道 + 完整 mt76 移植，属原估 2–4 周的守护工程。

---

# MCU 通道排查（续）：ROM 阶段只有 ring16 活着

## 新证据

1. **ring0 补上 `TX_RING0_EXT_CTRL=0xd4600 prefetch(0x140,4)` 后仍 DIDX=0**
   → 不是"没配 prefetch"的问题，ring0 在 ROM 阶段根本不被服务。
2. **RX 环 CPU_IDX 试 0 与 N 两种都无 DMA_DONE**（踢 ring16、cid=0x1）；
   RX0..RX5 全部 DIDX=0。
3. 唯一被服务的一直是 **ring16(0xd4400)**：任何包（cid=0x1/0xee）都会 DIDX 前进并给
   HOST_STA bit26；但从不产生响应。

## 结论（重要，改变路线）

**当前设备处于 ROM/预固件阶段，只有 FWDL 环（ring16）在工作；MCU 命令环与 RX 环
要等固件加载后才活。** 因此"先发 MCU 命令探测响应"这条路在 ROM 阶段走不通。

→ 正确的下一步不是继续探 MCU 环，而是 **用 ring16 真正把固件写进去（FW_SCATTER）**：
1. 先发 `TARGET_ADDRESS_LEN_REQ/ PATCH_START_REQ`（同样走 ring16，已被消费）；
2. 按 4048 字节分片把 `mwx_mt7922_patch_mcu_1_1_hdr.bin` 写进 0x200000/0x900000；
3. `FW_START_REQ` 启动；
4. 之后再探 MCU/RX 环（届时应活）。

这与 HAL 的 `mwx_mcu_send_firmware(SCATTER)` 走 `sc_txfwdlq` 完全一致。

---

# 固件下载尝试（ring16 / FW_SCATTER）2026-12-11 00:5x

工具 `analysis/a2x-src/rtwbfw.c`：读 patch(137632B) → 发 init_download(addr=0x200000,len,mode=0)
→ 4032B/片 ×34 片 → fw_start。

## 首轮（TXD 包）
```
init_download -> ok  DIDX=1        （被消费）
chunk0/1/2/3  -> TIMEOUT  DIDX 不再前进
fw_start      -> TIMEOUT
```
→ init 被取走，进入下载态；但后续数据片没被取。

## 第二轮（chunks 用 raw 无 TXD）——不可信
init 也 TIMEOUT（DIDX=0）。**原因是设备状态没复位**：上一轮已进入 download 模式，
WFSYS 复位并不清除该状态，重复 init 被忽略。

## 结论与下一步

1. **每次下载尝试之间必须重启**（断电清 download 模式），否则状态叠加、结果不可信；
2. init_download 走 TXD 包能被消费（已验证）；数据片格式/节奏还需调：
   - 可能 FWDL 环每片要 raw（HAL 对 FW_SCATTER 跳过了 TXD 构造）；
   - 也可能是我的 DIDX 等待/环 wrap 逻辑问题（设备 DIDX 未必按 N 取模）；
3. 下一步：重启后单次干净运行，先只发 **1 片**观察 DIDX，再逐步加多片。

---

# 干净单片测试（重启后）：init 被消费，TXD 数据片被拒

`rtwbone.c`（重启后单次运行）：
```
ring CNT=16 CIDX=0 DIDX=0 GLO=0x5030b875
init(addr=0x200000,len=137632) -> DIDX=1  HOST=0x04000000   ✅ 消费
chunk0 (TXD, cid=0xee, 4032B) -> DIDX 卡在 1 达 1.5s              ❌ 未被取
```
→ **init 命令（带 TXD）被消费；带 TXD 的数据片不被取**。

随后同机再跑 raw 模式：连 init 都 DIDX=0（设备已处于 download 态，重复运行互相污染）
→ 再次确认：**每次尝试必须重启**。

## 推断与下一步

- 数据片很可能要 **raw（不带 TXD）** —— 与 HAL 对 `FW_SCATTER` 跳过 TXD 构造一致；
- 需**重启后单次运行 raw 模式**验证：init(TXD) DIDX=1 → raw chunk DIDX=2 即证明格式对；
- 若 raw 也被拒，则考虑 chunk 需按 4KB 对齐/不同长度或 FWDL 有自己的头。

---

# 干净 raw 单片测试（重启后单次）：raw 数据片同样被拒

```
mode=raw fwlen=137632
ring CNT=16 CIDX=0 DIDX=0
init(TXD) -> DIDX=1  HOST=0x04000000        ✅
chunk0(raw, 4032B) -> DIDX 停在 1（1s+）     ❌
```

## 定论

- **init_download 命令一定能进**（DIDX=1）；
- **数据片无论 TXD 还是 raw 都不被取**（DIDX 保持 1）；
- 说明固件数据不是"简单往 ring16 塞 4032 字节"就能下载——ROM 的 FWDL 协议还有
  我们没复现的细节（环号/头/节奏/状态轮询）。

## 建议（停止盲试，转正确方法）

用我们**自己的 HAL 源码**（`MtkMwx.cpp` 的 `mwx_dma_tx_enqueue`/`mwx_mcu_send_mbuf`
FW_SCATTER 分支/`mwx_queue_*`）逐行对照，把 FWDL 队列的：
descriptor 打包、CIDX/DIDX 语义、分段数与 LAST_SEC、以及 ROM 侧的启动/状态轮询
完整移植，而不是近似猜测。

这已超出"几个常量补丁"的范畴，属于守护的核心驱动开发。当前已验证到的边界是：
**桥 + 用户态 BAR0/DMA + WFSYS + 芯片ID + ring16 命令入固件 —— 全通；固件数据下载未通。**

---

# 换法：对照上游 Linux mt76 源码（抓到关键事实）

从 torvalds/linux 拉到 `mt7921/pci.c` 与 `mt7921/mt7921.h`，得到权威环形映射：

```
#define MT7921_TX_RING_BASE      0xd4300   (ring i 在 base + 0x10*i)
enum mt7921_txq_id {
    MT7921_TXQ_BAND0 = 0,
    MT7921_TXQ_FWDL  = 16,     → 0xd4400   (固件数据环)
    MT7921_TXQ_MCU_WM,         → 17        (MCU 命令环 = 0xd4410)
};
enum mt7921_rxq_id { MT7921_RXQ_BAND0=0, MT7921_RXQ_MCU_WM=0 };  // MCU 事件与数据共用 ring0(0xd4500)
ring sizes: TX 2048 / TX_MCU 256 / TX_FWDL 128 / RX_MCU 8 / RX 1536
```

`mt7921_dma_init()` 顺序：
```
mt76_connac_init_tx_queues(dev, TXQ_BAND0=0, TX_RING_SIZE=2048, MT_TX_RING_BASE,...)
mt76_wr(MT_WFDMA0_TX_RING0_EXT_CTRL, 0x4)
mt76_init_mcu_queue(MT_MCUQ_WM,   TXQ_MCU_WM=17, TX_MCU_RING_SIZE=256, MT_TX_RING_BASE)
mt76_init_mcu_queue(MT_MCUQ_FWDL, TXQ_FWDL=16,   TX_FWDL_RING_SIZE=128, MT_TX_RING_BASE)
mt76_queue_alloc(RXQ_MCU, RXQ_MCU_WM=0, 8, 2KB, MT_RX_EVENT_RING_BASE)
mt76_queue_alloc(RXQ_MAIN, RXQ_BAND0=0, 1536, 2KB, MT_RX_DATA_RING_BASE)
mt792x_dma_enable(dev)
```

## 与我们差异（可能就是 ring17 不服务的原因）

1. **ring 大小**：MT76 用 **TX_MCU=256、FWDL=128**，我们只用 16；
   ring 大小写错可能让 prefetch/DMA 判定不合法；
2. **MT_WFDMA0_TX_RING0_EXT_CTRL=0x4** 是 mt76 显式设置（我们只在某些测试里设了 0x140 深度4）；
3. **MCU 事件环 = RX ring0(0xd4500)**（`MT_RX_EVENT_RING_BASE`），不是我们假设的 RX_MCU；
4. `mt792x_dma_enable` 的完整写序列（含 `MT_WFDMA0_GLO_CFG` 位、prefetch、`MT_WFDMA0_RST_DTX_PTR`、
   INT 等）需逐条按 mt76 实现——HAL 是抄它的，但我们漏了个别位。

## 结论

换法确认了正确环号（命令=ring17、数据=ring16、事件=RX ring0），并指出我们
**ring 尺寸与 RING0_EXT_CTRL 与上游不一致**。下一步应按 mt76 `dma.c` 的
`mt76_queue_alloc/init_mcu_queue` + `mt792x_dma_enable` 逐条移植（尺寸 256/128、
RX event ring0、精确 GLO/EXT_CTRL 位），而不是用 16 项小环近似。

---

# ★★★ 突破：MCU 命令通道打通（收到响应包）2026-12-11 00:2x

关键补齐：**MCU driver-own 握手** + mt76 精确环配置 + RX 事件环。

```
LPCR BAND0(0x18060010)=DRV_OWN(0x2)，轮询 FW_OWN=0 → driver-own 成功
ring17(MCU命令,256) kick CIDX=1 → DIDX=1  ✅ 命令被取
ring16(FWDL,128) 对照 → DIDX=0（未发有效包，正常）
HOST_STA = 0x08000001 (bit27 TX-done + bit0 RX-done)
RX@0xd4500 = RX 事件环, DIDX=2, ctrl=0xc0240000(DMA_DONE)  ★ 收到响应
响应前 64 字节:
4c 00 00 41 00 00 01 80 00..00 2c 00 00 80 01 a0 03 01 ...
```

## 结论：**MCU 命令-响应通道完全打通**

三要素缺一不可：
1. 正确环号：命令=**ring17(0xd4410, 256)**、数据=**ring16(0xd4400,128)**、
   事件=**RX ring0(0xd4500, 8)**；
2. **MCU driver-own 握手**（`MT_TOP_LPCR_HOST_BAND0=0x18060010` 写 `DRV_OWN=0x2`，
   轮询 `FW_OWN` 清零）——之前没做，导致 ring17/MCU 不工作；
3. RX 事件环按 8×2KB 填描述符并发布 CPU_IDX=8。

## 现在可以正式做固件下载

- init_download：ring17（已验证可发、且能收到响应）；
- FW_SCATTER 数据：ring16(0xd4400)，按 4032B/片；
- fw_start：ring17；
- 每步都能用 RX@0xd4500 收 ACK。

---

# ★★ 完整固件镜像已全部 DMA 传完（patch+ram = 1,156,324 B）2026-12-11 00:2x

`rtwbfwboth.c`（一次干净运行，patch 0x200000 + ram 0x900000，分批 scatter）：

```
patch=137632  ram=1018692  drv-own=1
stage0(patch): batch 35 片 didx=35 ok → 137632 全消费
   PATCH_START_REQ(0x5) 已发
stage1(ram):  batch 120 didx=27 ok / 120 didx=19 ok / 13 didx=32 ok → 1,018,692 全消费
   FW_START_REQ(0x2) 已发
final HOST=0x0c200000 (bit26+27: ring16/17 TX done)
CONN_ON_MISC(0x7c0600f0)=0x00000000 → N9_RDY 未置
```

## 结论

- **整套固件（patch + ram 共 1.16 MB）已完整被设备 DMA 收下**（所有批次 didx 对上）；
- `PATCH_START_REQ / FW_START_REQ` 命令也被 ring17 消费（HOST bit27）；
- 但 **MCU 没有进入运行态**（N9_RDY=0，且 ROM 对我们的 init/start 无 ACK）。

## 还剩的细节（很具体）

1. **init/start 命令格式或时机**：ROM 对这些命令不回 ACK，可能要求
   `MT_MCU_DLM`/`fw mode` 寄存器预先设置，或 start 命令要带 **地址/option**（mt76
   `mt76_connac_mcu_start_firmware(addr,opt)`）；
2. **patch/ram 的 mode 字段**（init_download 第 3 个参数）可能需非 0
   （`MT76_CONNAC_DL_MODE_*`）；
3. 可能需要 **fw_pmctrl→drv_pmctrl 之外**的 N9 握手（`MT_TOP_MISC2_FW_N9_RDY` 前的
   `mt76_connac_mcu_gen_dl_mode` 设置）。

## 总评

数据面（1.16MB 灌入）已彻底打通；只差 MCU 启动协议的最后握手。

---

# 按 mt76 正确协议实现 loader（头解析 + sem + NEED_RSP）2026-12-11 00:3x

拿到上游 `mt76_connac_mcu.c` 关键事实并实现 `rtwbdlload.c`：
- **PATCH_SEM_CONTROL=0x10**（GET=1/RELEASE=0）必须先取信号量；
- **init_download 命令选择**：addr==0x200000/0x900000 → `PATCH_START_REQ=0x05`，否则 `TARGET_ADDRESS_LEN_REQ=0x01`；
- **start_patch = PATCH_FINISH_REQ=0x07**；**start_firmware=0x02** payload={option,addr}；
- **mode 必须含 DL_MODE_NEED_RSP(0x80000000)**；
- patch 头：n_region@44、sec@96 每 64B（type@0/offs@4/addr@12/len@16/keyidx@20）；
- ram：trailer 36B 在文末、region 每 40B（addr@16/len@20/feature@24）。

实测（本机）：
```
patch regions=1  sec0 addr=0x900000 len=137472
  patch_sem_get -> ACK ✅
  init(0x05,0x900000,137472,mode=0x80000000) -> ACK ✅
  scatter -> TIMEOUT didx=0        ← 数据片在 PATCH_START_REQ 路径下不被取
ram regions=6 (addr 0x91b000/0x2015c00/0x404400/0x210a000/0xe0200000 ...)
  init -> ACK ✅   scatter -> TIMEOUT didx=0
fw_start -> ACK ✅   N9 timeout
```

## 关键观察（下一步要解决）

- **MCU 命令（sem/init/start）全部有 ACK**：说明 ring17 命令通道 + NEED_RSP 完全正确；
- **但 FW_SCATTER 数据在 `PATCH_START_REQ` 路径下 ring16 不取**；而此前用
  `TARGET_ADDRESS_LEN_REQ(0x01)+mode0` 做"整块"下载时 ring16 是能取的（didx=35/253）。
  → 说明 **FW_SCATTER 的承载环或 TXD 头在"正式 patch 下载"模式下与 blob 模式不同**：
  mt76 的 `__mt76_mcu_send_firmware` 可能走 **MCU-WM(ring17)** 而非 FWDL(ring16)，
  或需要 FWDL 环上带 `mcu_txd` 头（cid=0xee）。

## 结论

- 协议层（命令/信号量/模式/头解析）已全部正确，且**命令全部 ACK**；
- 唯一剩余差异：**FW_SCATTER 数据该走哪个环/什么头**。下一步直接对照
  `__mt76_mcu_send_firmware` 的队列选择即可定论（很可能改走 ring17 或 FWDL+XTD）。

---

# ★★★ 完整固件镜像下载成功（逐片，全 ACK）2026-12-11 00:4x

`rtwbdlload ... r16txd`，FW_SCATTER 走 **ring16 + TXD(cid=0xee)**，**1 片/批逐片排空**（照 mt76 tx_cleanup）：

```
patch_sem_get ACK
patch sec0(0x900000,len=137472) → 35 片 ok
patch_finish(0x07) ACK   sem_release ACK       ← patch 完成
ram 6 regions:
  reg0 0x91b000 341904 → 85 片 ok
  reg1 0x2015c00 288720 → 72 片 ok
  reg2 0x404400 15312  → 4 片 ok
  reg3 0x210a000 8144  → 3 片 ok
  reg4 0xe0200000 116816 → 29 片 ok
fw_start(0x02,override=0x91b000) ACK
N9_RDY timeout (CONN_ON_MISC=0)
```

**结论：patch + ram 共 1,156,324 字节全部成功下载，所有 MCU 命令均 ACK。**

## 三个决定性要素（全部对齐 mt76 后才成功）

1. **FW_SCATTER 走 ring16(FWDL)+带 64B TXD(cid=0xee)**（不是 raw、不是 ring17）；
2. **严格 1 片/批、每片等排空**（模拟 mt76 的 `tx_cleanup`），批大小 >1 会在批尾卡 1 片；
3. 命令序列：sem_get→(每 region)init(PATCH_START_REQ 0x05)→scatter→patch_finish(0x07)→sem_release→ram regions→fw_start(0x02)。

## 仅剩 N9_RDY 未亮

固件镜像已完整进芯片、`fw_start` 已 ACK，但 `CONN_ON_MISC` 仍 0。下一步排查：
- fw_start 的 **option** 位（`FW_START_WORKING_PDA_CR4`=BIT2 / `FW_START_OVERRIDE`=BIT0）；
- MT7921/22 可能需要 **WA 固件**（`mt7921_run_firmware` 同时 load WM+WA）；
- 或 N9 需要更长启动时间/额外 `fw mode` 寄存。

---

# N9 攻坚：patch AES 模式 + MCU restart 已修，N9_ON 仍未置（2026-12-11 00:5x）

新增/修正（对齐 mt76 `mt792x_load_firmware`）：
1. 下载前 `mt76_connac_mcu_restart` = **NIC_POWER_CTRL(0x04){power_mode=1}**，轮询
   `MT_CONN_ON_MISC & 0x7 == FW_PWR_ON(0x1)` → 实测 **FW_PWR_ON=1** ✅；
2. **patch 是 AES 加密**（sec keyidx=0x01000000），mode 改为 `0x80000009`
   （NEED_RSP|ENCRYPT|RESET_SEC_IV|KEY_IDX0），此前一直用明文 0x80000000（错误）；
3. case: patch 35 片、ram 253 片全 ok，patch_finish/fw_start 全 ACK。

但 `MT_CONN_ON_MISC = 0x1`（bit0 FW_PWR_ON=1，**bit1 FW_N9_ON=0**）→ MCU 固件仍未运行。

## 剩余怀疑（下一步）

- **patch 是否真的被解密应用**：可读 patch 相关状态寄存器确认；或 sem 返回 `PATCH_IS_DL` 说明已下载但内容坏；
- **ram 区 feature_set=0x21/0x01 的 ENCRYPT 语义**：若 ram 实际未加密而我们按加密模式发送，会写坏；需确认 WM 是否加密；
- **fw_start 的 override/option 组合**（试 override=0 / option=0 或 0x5）；
- **WA(Working PDA) 固件**是否需要；
- 我们的 MT7922 固件来自项目 `FwBinary.cpp`（可能偏向 MT7921 构建），可换 linux-firmware 原始
  `WIFI_RAM_CODE_MT7922_1.bin`/`WIFI_MT7922_patch_mcu_1_1_hdr.bin` 验证。

## 已确认可复现的能力

**完整固件下载链路 100% 可用**：patch(137472B)+ram(770896B 下载)=全部逐片 `didx` 排空、
每条 MCU 命令 ACK、FW_PWR_ON 置位。仅差 MCU 主体固件启动（N9_ON）。

---

# 换用上游 linux-firmware 原始固件（2026-12-11 01:0x）

发现：项目内 `FwBinary.cpp` 的 MT7922 固件与上游**不一致**：
- patch 同尺寸但 **SHA 不同**（项目 7715c4f3… vs 上游 88170a04…，build 20231120 vs 20261202）；
- ram 项目 1,018,692B vs 上游 **1,231,252B**（chip=0x10 MT7922，build 20260724）。

已取上游原始固件（`fw/up_patch.bin`、`fw/up_ram.bin`，经 GitHub 镜像下载）重跑：

```
patch AES(0x80000009) 35 片 ok + patch_finish ACK + sem_rel ACK
ram 各区(85/73/4/3/25 片) 全 ok
fw_start ACK
N9 = 0x1  (仍缺 bit1 N9_ON)
```

## 结论

- **固件内容不是 N9 不亮的原因**（换上游原始固件仍 0x1）；
- 下载链路对所有固件都稳定可用（全 ACK、FW_PWR_ON=1）；
- 剩余问题在 **MCU 主体启动**：N9_ON 位始终不置，说明 `fw_start` 后固件未真正跑起来。

## 剩余方向（更底层）

1. `fw_start` 的 **override/option** 组合（试 override=0 / option=0/0x5）；
2. patch 应用后读 **patch 状态寄存器**确认是否生效；
3. 是否需要 **`mt7921_mcu_get_nic_capability`** 等后续 UNI 命令触发；
4. 对照 `mt792x_load_firmware` 里 `MT_TOP_MISC_FW_STATE` 与 `FW_PWR_ON` 的完整时序（我们已到 PWR_ON=1）。

---

# override=0 测试无法得出有效结论（2026-12-11 01:1x）

干净重启后跑 `noover`（override=0,option=0）：
- FW_PWR_ON=1，patch init 有 ACK；
- 但 **patch scatter 首片就 didx=0 TIMEOUT**（用上游 up_patch 时），ram 同样全超时；
- 说明该次下载数据面没起来，`fw_start` 的 ACK 不足以评估 N9。

结论：**N9_ON 不能靠 override/option 一两个参数解决**；每次参数实验都需干净重启，
且数据面本身对"设备当前状态"很敏感。继续盲试性价比低。

## 最终可复现结论

- **完整固件下载链路可用**：项目固件 patch 137472B + ram 770896B 逐片 drain、全 ACK、
  FW_PWR_ON=1（多次复现）；
- **N9_ON(bit1) 未置**：MCU 主体固件未进入运行态，属更底层的 MCU 启动/patch 生效问题，
  不是参数级。

---

# 阶段状态诊断（2026-12-11 01:1x）：全程 MISC=0x1，固件始终未启动

项目固件、干净重启、r16txd：
```
FW_PWR_ON=1                       下载前 (MISC=0x1)
patch sec0 AES 35片 → patch_finish ACK
MISC after patch = 0x00000001     ← 仍只有 PWR_ON
sem_rel ACK
ram 253片 全 ACK
MISC after ram   = 0x00000001
fw_start ACK (override=0x91b000,option=1)
N9 10s 内 = 0x00000001            ← bit1 N9_ON 始终不置
```

## 诊断结论

- MCU 供电成功（FW_PWR_ON=1），但**固件从未真正启动**（N9_ON=0）——patch/ram 虽全部被
  "接收并 ACK"，MCU 主体没跑起来；
- 状态位在 patch 后、ram 后都没有任何推进，说明问题在 **MCU 对 patch/ram 的处理/启动**
  （而非我们的环/命令通道，那些都有 ACK）。

## 为什么这里需要换方法（不再盲试）

- 我们的命令/数据面已被反复证明可用，但**不知道"正确"的中间状态应该是什么样**；
- 唯一可靠办法是拿到**已知能工作的驱动在同芯片上的寄存器/DMA 序列**做逐字节对照。

## 建议的下一步（需决策）

1. **受控启用原生 HAL 驱动，仅抓它固件下载阶段的寄存器写序列**（在冻结前 dump），
   再与我们的序列对比找出差异——这是最直接的破局点；
2. 或取 A2X `rtwb` 守护里 MTK 适配实现做对照；
3. 在拿到参考序列前，继续盲调 N9 参数收益很低。

---

# 方案A 第一步：受控启用原生驱动，用 mtk_gate=44 抓"固件是否加载成功"（2026-12-11 01:2x）

做法（EFI，可回退）：
- `Kernel:Add[47] AirportMtkWlan27.kext Enabled=true`（原生驱动）
- `Kernel:Add[48] RTW89BridgeMtk.kext Enabled=false`（避免抢设备）
- boot-args 追加 `mtk_gate=44`
- config 备份 `config.plist.bak-ctrlA-*`；`plutil -lint OK`

原理：`MXGATE_RV(44,"after firmware load")` 位于 `rv=mwx_load_firmware(); if(rv!=0) goto fail;`
之后。若驱动能走到 gate 44 并 bail，说明 **HAL 的固件加载（含 N9=0x3 轮询）返回成功**
→ 证明 MT7922 硬件/固件本身能启动，问题在我们用户态序列的某处细节。
判读：开机后 `ioreg -r -n WL00` 的 `SimpleMtkWlanSlots` 里 `gc=` 阶段号。

---

# 方案A 结论：HAL 在本机 MT7922 上"固件加载成功"，用户态仍 N9=0x1（2026-12-11 01:2x）

## 决定性证据（受控原生驱动日志，gate=44）

```
mwx0: firmware load start hwtype=MT7922
mwx0: patch region index=0 addr=0x00900000 len=137472 mode=0x80000009 sec=0x01000000
mwx0: MCU patch response cmd=0x00000010 seq=1 status=0x2
mwx0: patch start ok
mwx0: firmware start ok override=0x0091b000 option=0x00000001
mwx0: firmware loaded and ready      ← ★ N9 成功
MTK27GATE bail before after firmware load (gate=44)
mwx0: firmware N9_RDY=0x00000003 ... ← N9=0x3
```

**结论：硬件/固件本身完全能启动；问题在我们用户态序列与 HAL 的细微差异。**

## 已对齐但仍未成功的项

- patch/ram 数据（4032 或 4096 片）、AES mode 0x80000009、override=0x91b000/option=1、
  driver-own(BAND0)、LPCTL fw_own→drv_own、ring16+TXD 逐片 —— 全对齐，数据全 ok 全 ACK；
- 仍 `MISC=0x1`（N9_ON 不置）。

## 新的关键疑点

**每次命令的 ACK 负载都是同一串 `24 00 00 38`**，且 RX DIDX 到 3 后不再前进 ——
很可能是**我们在读同一个陈旧 RX 描述符**（RX 事件环的回卷/CPU_IDX 发布不对），
即"ACK 是假的"。这会让"命令被消费"成立，但**响应处理链路其实是坏的**，可能连带
影响固件启动握手的判定。

## 下一步（真正能定论的）

**给 HAL 加寄存器/DMA trace**：把 `mwx_write/read` 与 ring 操作记录到 RAM 环形缓冲，
并在 ioreg 暴露（`SimpleMtkWlanTrace`），受控启用后在 gate=44 前 dump 出来，
逐条与我们的用户态序列 diff。这需要改 kext+重签+注入（我们已有成熟流程），
但这是唯一能"确定"差异的办法，避免继续盲试。

---

# 修复 ACK 读取后的真实行为（2026-12-11 01:3x）

ACK 改为按 RX DIDX 读真实槽后，干净运行：
```
LPCTL fw_own=1 / drv_own=1
FW_PWR_ON=1
（前 3 条命令有响应，DIDX 到 3）
patch_finish  no-new-ack (didx=3)     ← 无响应
patch_sem_rel no-new-ack
MISC after patch=0x1 / after ram=0x1
fw_start     no-new-ack (didx=7)
N9=0x1
```
结论：命令/数据都能发（TX DIDX 前进、数据全消费），但 **RX 响应稀疏且不一一对应**
（patch_finish/sem_rel/fw_start 无响应）。这解释了此前"假 ACK 恒为 24 00 00 38"。

## N9_ON 至今未解，已确证可用参考

- **HAL 在本机 MT7922 上 `firmware loaded and ready`、N9=0x3**（gate=44 日志确证）；
- 用户态已对齐所有协议参数仍 0x1，且 RX 响应链路不完整。
- 下一步必须做 **HAL 寄存器/DMA 全量 trace 对照**（改 kext 暴露 trace 到 ioreg），
  或取 A2X 的 MTK 守护实现；纯用户态盲试到此为止。

---

# RX16/INT掩码 修正后真实 ACK（2026-12-11 01:4x）

```
LPCTL fw_own=1 / drv_own=1
nic_power_ctrl ack didx=1
FW_PWR_ON=1
patch_sem_get ack didx=2 ; init ack didx=3
patch_finish 无响应 ; sem_rel 无响应
ram init(后3区) ack didx=5,6,7 ; 前几区 init 部分无响应
MISC after patch/ram = 0x1
fw_start 无响应
N9=0x1
```
真实 ACK 负载 d0 恒为 `24000038`（这是 RX 帧公共前缀，非陈旧数据）。

## 结论

- RX 环 16 槽 + INT 掩码修正**没有改变 N9**；
- patch_finish/sem_rel/fw_start 在 ROM 侧确实**不回应**（mt76 里它们 wait=true，但本 ROM 可能对部分命令不回）；
- HAL trace 证明它能跑到 `firmware loaded and ready`，但 trace 只保留了最后 128 条（总 3141 条），
  **关键的中段（ram 各 region 的 init/scatter/DMA descriptor 细节）没抓到**。

## 下一步（若要继续）

需要**完整 trace 落盘**：重新启用带 trace 的 HAL（gate=44），把 `ioreg` 的
`SimpleMtkWlanBoot` 整段**保存到仓库文件**（避免重启丢失），再离线逐条 diff。
另外要扩大 trace 环形缓冲/分段（例如只在 ram 阶段开始记录，保留全部 region/DMA 写）。

---

# 🎉🎉 N9 成功：用户态完整启动 MT7922 固件（2026-12-11 01:4x）

`rtwbdlload`（raw scatter + CIDX 取模）干净运行结果：

```
LPCTL fw_own=1 / drv_own=1
nic_power_ctrl ACK ; FW_PWR_ON=1
patch_sem_get ACK ; init ACK
patch sec0 35 片 ok → patch_finish ACK → sem_rel ACK
ram 6 区: 85 / 72 / 4 / 3 / 29 片 全 ok（每区 init 均 ACK，DIDX 1..10 连续）
fw_start ACK (override=0x91b000, option=1)
N9_RDY=1  reg(0x7c0600f0)=0x00000003   ★★★ 成功！
```

**MT_CONN_ON_MISC = 0x3（FW_PWR_ON + FW_N9_ON）→ 固件已运行。**

## 成功的关键（两个决定性修复）

1. **FW_SCATTER 必须是 raw（不带 TXD）**，走 ring16；之前加 64B TXD 会让固件镜像错位 →
   N9 永远起不来（虽然 TX DIDX 也会前进，骗过表面检查）；
2. **CIDX 必须按环大小取模（&127）**，写绝对值会在环回绕处卡住 1 片。

再加上此前已验证的：MCU driver-own、LPCTL fw_own→drv_own、patch AES mode 0x80000009、
mcu_restart(NIC_POWER_CTRL)、override=0x91b000/option=1、RX 事件环 16 槽、INT 掩码 0x2c47fff5。

## 意义

**A2X 桥 + 纯用户态，首次在 macOS 27 上把 MT7922 固件完整下载并成功启动（N9=0x3）。**
这是路线 B（桥+守护）的核心验证：整条"BAR0/DMA/环/MCU/固件启动"链路在用户态跑通。

---

# 固件运行后的业务通道探测（2026-12-11 02:0x）

N9=0x3 后，向 MCU 发 **GET_NIC_CAPAB(CE 0x8a)**（改用 connac2 uni_txd：cid=0x8a, option=7）：

```
GET_NIC_CAPAB → ACK 出现在 ring4(0xd4540)  ★ 说明启动后 MCU 的响应走 RX_MCU 环(0xd4540)
ctrl=0xc02c0000（有效长度 0x2c=44B）
响应: 24 00 00 38 ... 18: 0c 00 07 00 01 00 00 00 fe 00 00 00 ...
```

## 关键进展

- **启动后 MCU 的响应环是 RX_MCU(0xd4540)**，不是启动前的事件环 0xd4500；
  我们已同时编程两个 RX 环并双环收 ACK；
- 命令被消费、并有响应事件返回（疑似 `UNI_EVENT_CMD_RESULT`），但负载为空/错误
  → **命令编码仍未完全正确**（CE 命令的 cid/option 期望可能是纯 uni 或不同字段）。

## 下一步

1. 校正 CE/UNI 命令编码（试 cid=0x8a, option=ACK(1)/ACK+SET(5) 等组合），让
   GET_NIC_CAPAB 真正返回 **n_elements+TLV**，从 `MT_NIC_CAP_MAC_ADDR(type=7)` 取出 MAC；
2. MAC 拿到后再发 **SCAN_REQ(UNI)** 触发扫描；
3. 两条都通 → MCU 业务通道验证完成。

## 附：当前已确证

固件启动（N9=0x3）、MCU 命令发送、**启动后响应走 0xd4540** —— 全部打通。

---

# GET_NIC_CAPAB 编码试验（opt 7/5/1）2026-12-11 02:1x

- opt=7 (ACK|UNI|SET)：命令被消费，ring4 回一个 44B 事件，内容形如
  `... 0c 00 07 00 01 00 00 00 fe ...`（像 UNI_EVENT_CMD_RESULT，**status=0xfe 失败**），
  没有真正的能力 TLV；
- opt=5 / opt=1：无新响应。

结论：**MT7922 固件对当前 CE/UNI 编码的 GET_NIC_CAPAB 返回失败**。
后续两条更稳的取 MAC 路线：
1. **EEPROM/EFUSE 读**命令（`mt7921_mcu_get_eeprom`，读 MT_EE_MAC_ADDR=0x004）；
2. 查 mt7922 专用 `MT_NIC_CAP` 查询 UNI 命令实现（可能 CE 已废弃）。
拿到 MAC 后，再发 `SCAN_REQ`(UNI) 触发扫描。

---

# 关键修正：uni_txd 的 txd[0]/txd[1] 必须清零（2026-12-11 02:2x）

发现此前给 connac2 uni_txd 也写入了硬件 txd[0]/txd[1]（`TYPE_CMD|Q_IDX` 等），导致
固件把命令判为非法（统一回 status=0xfe）。**把这两个 word 清零后，命令开始被真正解析**：

- GET_NIC_CAPAB opt=7/5/1 现在分别返回**不同**的响应事件（此前全一样）：
  ```
  opt5 data: ... 0c000700 04 02 0000 02000000 ...  (eid=4,seq=2,...)
  opt1 data: ... 0c000700 01 03 0000 00000000 ...
  ```
- EEPROM(EFUSE_ACCESS) 也有响应（ring4）。

## 现状
- 命令已被固件接受/解析（不再是 0xfe 统一拒绝）；
- 但返回的是短事件（len≈12），尚未拿到 NIC_CAP 的 TLV/EEPROM data[16]；
- 下一步：解析 UNI_EVENT_CMD_RESULT 结构，确认是"成功但无TLV"还是命令/索引不对；
  必要时改用正确 UNI 命令与 eid/TLV 解析；之后即可读 MAC、发 SCAN_REQ。

## 修复要点（重要，写入 ABI 笔记）
> **connac2 `mt76_connac2_mcu_uni_txd` 的 txd[0..1]（硬件描述符）必须为 0**；
> 命令信息只放在 DW1..DW4（len/cid/pkt_type/seq/checksum/s2d/option）。

---

# MAC 已获（HAL参考）+ 用户态业务命令仍未回（2026-12-11 02:0x）

## HAL 参考（gate=45 日志，已存档 analysis/hal-log-g45.txt）
```
mcu tx cmd=0x0004008a seq=11 len=0 txd_len=64 q_reg=0x000d4410
mwx0: address 00:41:0e:9f:94:f5        ← 本机 MAC
mwx0: MCU init NIC capability ok
```
→ **本机 MT7922 MAC = 00:41:0e:9f:94:f5**；GET_NIC_CAPAB 命令号/长度与用户态一致。

## 用户态复刻结果
- 用 HAL 同款：mcu_txd(txd[0]/[1]=TYPE_CMD|Q_IDX)、RX ring0(0xd4500,8)、排空启动事件；
- 发 GET_NIC/EEPROM 仍**收不到业务响应**（RX DIDX 不动）。
- 说明还差 TXD 内部字段/队列选择等极细节，需**对 HAL 的 DMA 描述符(txd 64B)做逐字节 trace**。

## 结论
- 固件启动(N9=0x3)：✅
- MAC（系统层，经 HAL）：✅ 00:41:0e:9f:94:f5
- 用户态业务命令/扫描：❌ 仍差 TXD 字节级对齐
下一阶段：instrument `mwx_dma_tx_enqueue` 把 64B txd 内容记录并落盘，逐字节复制。

---

# TXDUMP 精确 TXD 与 WA 环试验（2026-12-11 02:1x）

HAL TXDUMP（GET_NIC_CAPAB len=64）：
```
w0=41000040 w1=80010000 w8=80000020(DW1 len=0x20|pq_id=0x8000)
w9=0b01a08a (cid=0x8a,pkt=0xa0,set_query=1,seq=11) w10=0（option=0）
```
据此重写用户态 mcu_txd（pq_id=0x8000、cid@36、set_query@38、ext@41、option=0）。

同时确认 `MT_RX_EVENT_RING_BASE=MT_WFDMA0(0x500)=0xD4500`，WA 环=MT_WFDMA0(0x540)=0xD4540
（MT7922 has_mcu_wa=true，WA 环 size 512）。

## 试验结果
- 用 D4540 + 512 环收响应：DIDX 前进但读到的是**未初始化/随机数据**（缓冲区未清零、1MB 物理地址可能>4G），
  不可靠；
- 用 D4540+16 环曾收到结构化短事件（eid=1, 疑似 cmd_result status=0xfe）。

## 结论（阶段）
- 固件启动 N9=0x3、MAC 已知（00:41:0e:9f:94:f5，经 HAL）；
- 用户态业务命令的**响应接收/解析**仍未闭环（环大小/缓冲物理地址/事件解析），
  属收尾的工程细节，需逐项核对 WA 环 buffer 物理 <4G、清零、size=512 与事件结构。

---

# "缓冲够不够"确认（2026-12-11 02:2x）

把 WA 环槽改为 8KB 并打印真实长度后：
```
ring0(0xd4500) 所有固件下载 ACK len=36  ← 正常解析
WA ring(0xd4540) didx=0                  ← 业务命令没有任何响应写入
业务 GET_NIC/EEPROM 仍无响应
```
→ **不是缓冲不够的问题**（8KB 足够，且固件 ACK len=36 说明解析正常）。
业务命令在固件侧根本不产生响应事件——属命令/事件协议层未对齐（可能需 MCU_WM/WA 通道、或固件要求先做某项初始化）。

## 最终状态
- 固件下载+启动(N9=0x3)：✅
- MAC（HAL参考）：00:41:0e:9f:94:f5 ✅
- 用户态业务命令响应：❌（固件不产生响应事件，非缓冲问题）

---

# HAL 参考：GET_NIC 的真实 TXD 与响应帧（2026-12-11 03:0x）

日志存档：`analysis/hal-log-rxev.txt`（gate=45，原生 HAL）。

## TXD（我们已完全一致）
```
mcu tx cmd=0x0004008a seq=11 len=0 txd_len=64 q_reg=0x000d4410
TXDUMP w0=41000040 w1=80010000 w8=80000020 w9=0b01a08a (cid=0x8a,pkt=0xa0,set_query=1,seq=11)
```
→ 与用户态当前实现**逐字节相同**。

## 关键：响应帧头有两种，且我们之前读错了对象

| 帧 | 首 4 字节 | 长度 | 含义 |
|---|---|---|---|
| 命令 ACK/事件 | `24 00 00 38` | 36 | uni cmd result / 事件通知 |
| **GET_NIC 能力响应** | **`18 02 00 38`** | **536** | 含 TLV（MAC 等） |

HAL 收到 536B 响应后立刻打印 `address 00:41:0e:9f:94:f5`。

**我们用户态的问题**：WA 环 slot 里读到的总是 `24 00 00 38`（36B 的事件帧），
说明 **536B 的能力响应落在 WA 缓冲的别处**（我们只按 `(didx-1)&511` 猜 slot，
而设备写入位置与 CPU 映射偏移 `0x40000` 之外还可能有第二段）。

## 下一步（确定）

在用户态 WA 缓冲（1MB）里**全文搜索签名 `18 02 00 38`**，命中即 536B 能力响应；
再按 TLV（hdr: n_elements u16 + pad u16；tlv: type u32 + len u32）解析，
取 `MT_NIC_CAP_MAC_ADDR(type=7)` 的 6 字节，应等于 `00:41:0e:9f:94:f5`。

---

# 🎉 用户态成功读出 MAC（与 HAL 一致）2026-12-11 03:1x

## 结果
```
N9_RDY=1 reg=0x3
SIG18 capab in BIG at 0x7b800
  try hdr@36 n_elements=22
    tlv04 type=7 len=8 data=00410e9f94f50000
    *** MAC = 00:41:0e:9f:94:f5 ***      ← 与 HAL 打印完全一致
```

## 关键结论（补齐最后一环）

1. **GET_NIC_CAPAB 的响应走 RX 事件环 0xD4500（ring0）**，不是 WA 环 0xD4540
   ——之前一直读错环；
2. 能力帧**首 4 字节签名 `18 02 00 38`**，长度 536；
3. **解析格式确认**：
   - connac2 mcu_rxd 头 = 24B(rxd[6]) + 12B(len/pkt_type_id/eid/seq/option/rsv/ext_eid/rsv1/s2d) = **36B**；
   - 偏移 36：`n_elements` (u16) + pad (u16)；
   - 之后逐个 TLV：`type`(u32) + `len`(u32) + data；
   - **`type=7` = MT_NIC_CAP_MAC_ADDR**，data 前 6 字节即 MAC（len=8，含 2 字节填充）。
4. TLV 列表（22 个）还包含 phy(type=8/9)、hw/sw ver(16/17)、chip cap(20) 等，
   后续守护可直接解析这些能力。

## 至此 B 路线里程碑
- 桥 + 用户态 BAR0/DMA/环/MCU 命令 ✅
- 完整固件下载（1.16MB 逐片全 ACK）✅
- 固件启动 N9=0x3 ✅
- **业务命令 GET_NIC_CAPAB + 响应 TLV 解析 + 读出 MAC** ✅ ← 本轮

下一步：发 `SCAN_REQ`(UNI) 触发扫描并解析 scan-done 事件。

---

# 扫描尝试：SCAN_REQ 被接受，但暂无 SCAN_DONE 事件（2026-12-11 03:2x）

实现 `mt76_connac_hw_scan_req`（version=0，active，wildcard SSID，channel_type=1 只 2.4GHz，
dwell=120ms，timeout=360ms，sizeof=1186），用 UNI 命令 `0x16` 发送：

```
MYTXD scan_req len=1250 w0=410004e2 w1=80010000 w8=800004c2 w9=1001a016
[scan_req] ack ring4 didx=5 len=36     ← 命令被固件接受（有 ACK 事件）
之后 12 秒：ring0/ring4 均无新事件（无 SCAN_DONE）
```

## 分析 / 下一步

1. HAL 在发扫描前会先 **`mwx_mcu_set_deep_sleep(sc, 0)`**（固件深睡眠时扫描会极慢甚至不出结果），
   我们**没做这一步** → 很可能固件仍在深睡眠，扫描被忽略；
2. SCAN_DONE 是 **UNI 事件 eid=0x0e**，应出现在 **ring0(0xD4500)**；
   当前 `d0=0` 说明 ring0 的 DIDX 已回卷到 0，需要确认 CPU_IDX 发布是否正确；
3. 建议下一步：先发 `set_deep_sleep(off)`（查 HAL 对应命令号），再发 SCAN_REQ，
   并只盯 ring0 的 eid=0x0e 事件。

## 里程碑（本轮新增）
- **用户态读出 MAC = 00:41:0e:9f:94:f5**（与 HAL 一致）✅
- **SCAN_REQ 命令已被固件接受**（有 ACK）✅
- SCAN_DONE 事件 / 扫描结果：⏳ 待 deep-sleep 关闭后重试

---

# 扫描进展与下一步定位（2026-12-11 03:4x）

已实现并验证：
```
N9_RDY=1 reg=0x3
GET_NIC_CAPAB → *** MAC = 00:41:0e:9f:94:f5 ***   ✅
EFUSE_BUFFER_MODE(EXT 0x21ed) → 有响应(len 44)   ✅
SET_CHAN_DOMAIN(CE 0x0f, 仅hdr) → 无ACK(HAL 也是不等响应)
CHIP_CONFIG "KeepFullPwr 1" → 无ACK(HAL 同)
SCAN_REQ(UNI 0x16, 指定 ch1/6/11) → ACK(len 36)   ✅
等待 20s：ring0 didx=0、ring4 didx=6，HOST=0x0c500001 → 无 SCAN_DONE
```

## 最可能缺口（下一步）

**我们从未编程 RX 数据环 0xD4520（RX_DATA）**——只编了事件环 0xD4500 和 WA 环 0xD4540。
HAL 的 `mt7921_dma_init` 会建 `RXQ_MAIN`（MT_RX_DATA_RING_BASE=0xD4520，1536 项 × 2KB）。
扫描结果（beacon/probe）要写数据环；没有它固件很可能直接放弃扫描。

其余待补齐的 HAL 前置：
- `mwx_mac_init()`：MDP_DCR0/DCR1 寄存器、WTBL 初始化；
- `mt7921_mcu_set_channel_domain()`：需带**完整通道数组**（我们只发了 12B 头）；
- 接口/BSS 信息更新（MCU_UNI_CMD_BSS_INFO_UPDATE）。

## 已确证里程碑
用户态：固件下载 → 启动 N9=0x3 → 读 MAC → EFUSE 模式 → 扫描命令被接受。
仅差「数据环 + MAC 初始化」后拿到 SCAN_DONE 与 BSS 列表。

---

# 扫描：固件明确拒绝（status=0xc00000bb）2026-12-11 04:0x

已补：RX 数据环 0xD4520（256×2KB）、`mwx_mac_init` 前的 EFUSE 模式、
**正确的 connac2 `uni_txd`（48B：len@32/cid@34/pkt@37/frag@38/seq@39/cksum@40/s2d@42/option@43）**
——之前 SCAN_REQ 用的是 mcu_txd 布局，属于格式错误。

现在能读到扫描命令的**明确响应**：
```
MYUNITXD scan_req len=1234 w0=410004d2 w1=80010000 w8=001604b2 w9=0300a000 w10=07000000
scan_resp: 2c000038 ... 14000038 01030200 00000000 | 16000000 bb0000c0 ...
  mcu_rxd: len=0x14 pkt_type_id=0x3800 eid=0x01(UNI_EVENT_CMD_RESULT) seq=0x03 option=0x02
  uni_event: cid=0x16 (SCAN_REQ)  status=0xc00000bb   ← 非 0 = 固件拒绝
```
等待 20s：ring0/ring4/RXDATA 均无新事件（未真正扫描）。

## 结论与下一步

固件**收到并解析了 SCAN_REQ，但返回失败状态 0xc00000bb** → 请求内容或前置状态不满足。
剩余缺口（对照 HAL `mwx_init`/`mwx_preinit`）：
1. `mwx_mac_init()`：MDP_DCR0/DCR1 寄存器写 + WTBL(0..MWX_WTBL_SIZE) 更新 + `mwx_mac_init_band(0/1)`；
2. `mt7921_mcu_set_channel_domain()` 需带**完整通道数组**（我们只发了 12B 头，可能被判非法）；
3. 接口/BSS 信息更新（`MCU_UNI_CMD_BSS_INFO_UPDATE`）与 radio/band 使能；
4. 扫描请求本身：`scan_func`/`version`/`ies` 字段可能需与 HAL 一致（含 `ies` 中的速率/SSID IE）。

## 已确证里程碑（用户态）
固件下载 → 启动 N9=0x3 → GET_NIC_CAPAB+TLV → **读出 MAC 00:41:0e:9f:94:f5**
→ EFUSE 模式 → SCAN_REQ 发送/解析/读到失败状态（链路全通，只差请求内容与前置初始化）。

---

# 扫描：改用 mt76 真正的命令 START_HW_SCAN(CE 0x03)（2026-12-11 04:2x）

对照上游 `mt76_connac_mcu_hw_scan()` 发现**之前用错了命令**：
- mt76 发的是 **`MCU_CE_CMD(START_HW_SCAN) = 0x03`**，不是 UNI `SCAN_REQ(0x16)`；
- 且用 `mt76_mcu_skb_send_msg(..., false)` —— **不请求响应**（所以没有 ACK 是正常的）；
- connac2 的字段：`version=1`、`scan_func |= SCAN_FUNC_SPLIT_SCAN(BIT5)`、
  `duration=0`（connac2）→ dwell/timeout/min_dwell 全 0、
  `channel_type=4` + `channels[]`、`scan_type = n_ssids?1:0`（无 SSID → 0 被动）、
  `ssid_type=BIT(0)`、`probe_req_num=0`、`bssid=ff..`。

已按此逐字段重写 `do_scan()`。实测：
```
== START_HW_SCAN (CE 0x03) seq=1 sizeof=1186 version=1 split_scan ==
MYUNITXD start_hw_scan len=1234 w8=000304b2 ...
[start_hw_scan] no-new-ack   ← 正常（mt76 也不等响应）
等待 20s：ring0=0 ring4=4 RXDATA=0 HOST=0x0c500001 → 仍无 SCAN_DONE
```

## 仍缺的前置（对照 HAL）

1. `mwx_mac_init()` / `mwx_mac_init_band()`：MDP_DCR0/DCR1、WTBL(0..19)、TMAC_CTCR0、
   RMAC_MIB_TIME0/AIRTIME0、MIB_SCR1、DMA_DCR0、WTBLOFF_TOP_RSCR；
   ⚠️ 注意这些地址（如 0x820f40f4）**不在 HAL 的 fixed_map 覆盖范围内**，
   移植时需要确认寄存器→BAR 映射（可能要走 L1 或补映射表）。
2. `mt7921_mcu_set_channel_domain()` 需带**完整通道数组**（我们只发过 12B 头）。
3. 接口/BSS 信息更新（`MCU_UNI_CMD_BSS_INFO_UPDATE`）与 band/radio 使能。

## 里程碑
用户态已可：固件下载 → N9=0x3 → 读 MAC → EFUSE 模式 → **按 mt76 格式发 START_HW_SCAN**。
扫描结果仍需补齐 MAC 初始化与通道域。

---

# 扫描：补齐 EFUSE/完整通道域/KeepFullPwr 后仍未出结果（2026-12-11 04:4x）

现在扫描前的所有**MCU 命令类**前置都已发送并被接受：
```
N9_RDY=1 reg=0x3
MAC = 00:41:0e:9f:94:f5
EFUSE_BUFFER_MODE(EXT 0x21ed)        → ACK(len44) ✅
SET_CHAN_DOMAIN(CE 0x0f) 完整数组    → 13×2.4G + 25×5G = 316B（HAL 同样不等响应）
CHIP_CONFIG "KeepFullPwr 1"          → 已发（HAL 不等响应）
START_HW_SCAN(CE 0x03, version=1, split_scan, ch1/6/11) → 已发
等待 20s：ring0=0 ring4=5 RXDATA=0 HOST=0x0c500001 → 仍无 SCAN_DONE / 无 beacon
```

## 剩余缺口（寄存器类，非 MCU 命令）

1. **`mwx_mac_init()` / `mwx_mac_init_band()`** 的**寄存器**初始化：
   MDP_DCR0/DCR1(0x820cd000/4)、WTBL_UPDATE(0x820d4230, idx 0..19)、
   TMAC_CTCR0 / RMAC_MIB_TIME0 / RMAC_MIB_AIRTIME0 / MIB_SCR1 / DMA_DCR0 / WTBLOFF_TOP_RSCR
   （band 基址 0x820f0000 - band*0x10000）；
   ⚠️ 这些地址多数**不在 HAL fixed_map 覆盖内**，需先确认寄存器→BAR 映射方式。
2. **BSS/接口建立**：`MCU_UNI_CMD_BSS_INFO_UPDATE`（bss_idx=0 需要真实 BSS）、
   radio/band 使能、可能的 `PROTECT_CTRL`/RTS 阈值、SKU 功率限制。

## 结论
用户态已完成：固件下载 → 启动 N9=0x3 → 读 MAC → EFUSE/通道域/满功率 → **按 mt76 格式发 START_HW_SCAN**。
扫描要真正出结果，还需 MAC 寄存器初始化与 BSS/接口建立（属驱动 MAC 层工作）。

---

# MAC 寄存器初始化进展（2026-12-11 05:0x）

## 已可访问并成功写入
```
MDP_DCR1 (0x820cd004): 0x00002000 → 0x0000fff8   ✅（max_rx_len 生效）
MDP_DCR0 (0x820cd000): 0x000bc200 → 0x000b4200   ✅（清 DAMSDU_EN）
WTBL_UPDATE (0x820d4230): 20/20 完成              ✅
band1(0x820e…): TMAC_CTCR0=0x00cf323f, DMA_DCR0=0x0277fff8, WTBLOFF_RSCR=0x03040001  ✅
band0(0x820f…): 读回全 0（该 BAR 窗口在当前状态读不到，疑似未使能/不可读）
```
**关键修正**：必须使用 HAL 的**细粒度 fixed_map（43 条）**；我先前用大窗口
（如 {0x820f0000,0xa0000,0x10000}）会**遮蔽** BN1 的 WF_TMAC(0x820f4000→0xa1000) 等条目，
导致寄存器映射到错误地址。现已替换为 HAL 原表。

## 扫描仍无结果
`START_HW_SCAN` 已按 mt76 格式发送（version=1/split_scan），EFUSE/通道域/KeepFullPwr 均已发，
MAC 寄存器已初始化，但 20s 内 ring0/ring4/RXDATA 仍无 SCAN_DONE 或 beacon。

## 剩余缺口
1. band0(BN1, 0x820f…) 寄存器窗口读回 0 —— 需确认该窗口的使能/映射；
2. **BSS/接口建立**：`MCU_UNI_CMD_BSS_INFO_UPDATE`（bss_idx=0 需真实 BSS）、radio/band 使能；
3. 可能还需 WA 侧初始化、`PROTECT_CTRL`、SKU 功率限制等 HAL preinit 步骤。

## 里程碑（用户态已确证）
固件下载(1.16MB 全ACK) → 启动 N9=0x3 → 读 MAC(00:41:0e:9f:94:f5) →
EFUSE/通道域/满功率 → MAC 寄存器初始化 → 按 mt76 格式发 START_HW_SCAN。

---

# 🎉🎉 原生 HAL 驱动完整工作：attach 成功 + 扫描完成（2026-12-11 05:2x）

去掉 gate 后，原生 `AirportMtkWlan27.kext`（0.6.43，含我们此前的修复）**完整跑通**：

```
HAL attach complete
HAL attach result ok=1
en1 = Wi-Fi，MAC 00:41:0e:9f:94:f5      （networksetup 确认 "Hardware Port: Wi-Fi / Device: en1"）

mwx0: scan request t=13588 seq=1 channels=41 2g=14 5g=27 timeout=10840 dwell=120 min_dwell=120
mwx0: scan done #1 t=19046 complete_ch=41 state=7 beacon_scan=37 probe_sum=37 nodes_before=29
SP16ScanReqChans=41  SP16ScanChDone=41  SP16ScanExecMs=5458  SP16ScanRounds=1  SP92ScanDone=1
SimpleMtkWlanWcl: nodes=29 bcnIn=34 ...
无 panic，uptime 正常
```

## 重大意义

- **原生驱动（路线 A）现在可用了**：固件加载 → MAC 初始化 → 接口建立 → **41 通道扫描完成、收到 37 个 beacon、发现 29 个节点**；
- 之前"点网络卡死"是旧版本的问题；当前 0.6.43 + 修复后**开机自动扫描正常**；
- 这意味着**可能不再需要用户态守护（路线 B）**——原生驱动直接给出系统级 Wi-Fi。

## 状态

| 路线 | 状态 |
|---|---|
| **A：原生 kext** | ✅ attach + 扫描成功（29 个网络） |
| B：桥 + 用户态 | ✅ 已验证到固件启动 N9=0x3 + 读 MAC + MAC 寄存器初始化（可作为备用/研究路线） |

## 下一步

1. 在系统 UI 里确认能看到 Wi-Fi 网络列表；
2. 谨慎测试**连接**（历史上有卡死风险；建议先备份/可随时断电重启）；
3. 若连接稳定 → 路线 A 即完成，可把 B 作为技术存档。

---

# ★ 关键发现：扫描前缺失的命令序列（从 HAL 全量 trace 还原）2026-12-11 05:4x

从 `analysis/hal-log-nogate.txt`（原生 HAL 完整 attach 的 TXDUMP）提取到**扫描前 HAL 实际发送的序列**：

| 顺序 | 命令 | 名称 | len | txd |
|---|---|---|---|---|
| 1 | `0x0004005d` | SET_RATE_TX_POWER | 854 | mcu_txd(64) |
| 2 | **`0x00020001`** | **UNI DEV_INFO_UPDATE**（含 MAC） | 16 | uni_txd(48) |
| 3 | **`0x00020002`** | **UNI BSS_INFO_UPDATE** | 36 | uni_txd(48) |
| 4 | `0x0004001d` | SET_EDCA_PARMS | 44 | mcu_txd |
| 5 | `0x00020024` | UNI SNIFFER（enable=0） | 12 | uni_txd |
| 6 | `0x000400ca` | CHIP_CONFIG（KeepFullPwr 1） | 328 | mcu_txd |
| 7 | `0x00040003` | **START_HW_SCAN** | 1186 | mcu_txd |

**我们此前只发了 6 和 7（外加 EFUSE/通道域），缺 2/3/4/5 —— 这就是固件不真正扫描的原因。**

## 已实现（用户态）
按 HAL 结构逐字段复刻：
- `dev_info_req`（16B：hdr{omac_idx,band_idx,pad} + tlv{tag=0,len=12,active=1,pad,omac[6]}）
- `bss_info_req`（36B：hdr{bss_idx,pad[3]} + basic{tag=0,len=32,active=1,conn_type=0x00010001,conn_state=1,…}）
- `tx_req`（44B：4×edca{aifs=2,txop=0,cw_min=5,cw_max=10} + bss_idx/qos/wmm_idx/pad）
- `sniffer_req`（12B：band_idx + tlv{tag=0,len=8,enable=0}）

工具已编译通过；**需重启使 EFI 的桥模式生效**后验证。

---

# 🎉🎉 B 路线扫描成功：用户态收到扫描结果事件（2026-12-11 05:5x）

## 决定性修复
**CE 命令必须用 `mcu_txd`(64B)，只有 UNI 命令才用 `uni_txd`(48B)。**
此前把 `START_HW_SCAN(CE 0x03)` 用 uni_txd 发送 → 固件静默忽略。
改用 mcu_txd 后（`w8=800004c2 w9=0701a003`，与 HAL TXDUMP 一致）立即生效。

## 完整可用序列（用户态，全部 ACK）
```
固件下载 → N9=0x3 → GET_NIC_CAPAB(读 MAC) → EFUSE_BUFFER_MODE
→ SET_CHAN_DOMAIN(13+25 通道) → MAC 寄存器初始化
→ DEV_INFO_UPDATE(0x20001, 含 MAC) → BSS_INFO_UPDATE(0x20002)
→ SET_EDCA_PARMS(0x4001d) → SNIFFER(0x20024, enable=0)
→ CHIP_CONFIG(KeepFullPwr 1) → START_HW_SCAN(0x40003, mcu_txd)
```

## 结果
```
[start_hw_scan] ack ring4 len=418  d0=a2010138      ← 扫描结果事件开始
ring4 didx 10 → 38：共收到 26+ 个 418B 扫描事件帧
```

## 里程碑
用户态（桥 + arm64 守护）已实现：**固件下载 → 启动 → 读 MAC → 完整扫描并收到扫描结果事件**。

---

# 🎉 用户态扫描结果解析成功（真实 Wi-Fi 网络）2026-12-11 06:0x

418B 扫描事件帧结构：**前 56 字节为 WFDMA RXD/事件头，其后是标准 802.11 beacon/probe-response**。

解析方法：定位 `80 00`(beacon) / `50 00`(probe resp) → 偏移 4/10/16 取 addr1/2/3(BSSID) →
跳过 12B 固定参数 → 遍历 IE（`0x00`=SSID、`0x03`=DS channel）。

实测解出（SSID 已脱敏）：
```
beacon bssid=02:00:00:00:00:xx  ssid=<Campus_net>   ch=1
beacon bssid=02:00:00:00:00:xx  ssid=<Campus_net>   ch=1
beacon bssid=3e:bc:c7:0c:54:f4  ssid=<手机热点>      ch=11
beacon bssid=02:00:00:00:00:xx  ssid=<Campus_net>   ch=36
beacon bssid=9a:fd:3f:f8:9f:2a  ssid=<中文SSID>      ch=-
```
（工具 `rtwbdlload` 已支持 `EV4HEX` 全帧落盘，便于离线分析）

## 里程碑（用户态 / 桥 + arm64 守护）
固件下载 → 启动 N9=0x3 → 读 MAC → EFUSE/通道域/MAC 寄存器 →
DEV_INFO/BSS_INFO/EDCA/SNIFFER → KeepFullPwr → **START_HW_SCAN → 收到并解析出真实 BSSID/SSID/信道**。

---

# 关联（connect）所需条件盘点（2026-12-11 06:2x）

## 已具备
- 固件运行、MAC 已知、**可扫描并解析出真实 BSSID/SSID/信道**；
- RX 数据环 0xD4520 已编程（可收 802.11 帧）。

## 关联还缺（按 HAL 对照）

1. **TX 通路**（当前完全没有）：
   - TX 环 `MT_TX_DATA_RING_BASE=0xD4300`（HAL 256 项）；
   - 每帧需 `struct mt76_txwi`：`txwi[8]` + `msdu_id[4]` + `txp ptr[2]`（`MT_TXD_SIZE=32`）；
   - 管理帧字段：`MT_HDR_FORMAT_802_11 | MT_TXD1_HDR_INFO(hdrlen/2) | MT_TXD1_TID`、
     `MT_TXD2_FRAME_TYPE/SUB_TYPE`、非数据帧需 `MT_TXD2_FIX_RATE | MT_TXD2_HTC_VLD`、
     `MT_TXD3_BA_DISABLE`、`MT_TXD6_FIXED_BW | rate`；
   - 描述符 `ctrl` 走 connac2 txp 指针（buf0/len0/len1/buf1）。
2. **802.11 管理帧**：auth（open/共享）→ assoc req → 等 auth/assoc response（RX 数据环解析）。
3. **MCU 侧关联状态**：
   - `mt7921_mcu_set_associated_bss()` → `MCU_UNI_CMD_BSS_INFO_UPDATE`（带目标 BSSID/信道/conn_state）；
   - `mt7921_mcu_set_associated_peer()` → `MCU_UNI_CMD_STA_REC_UPDATE`（wlan_idx/密钥）。
4. **WPA2**：4-way handshake（EAPOL）需主机侧实现 + `installWCLKey`/`MCU_UNI_CMD_*KEY*` 安装密钥。
5. **数据面**：TX/RX 802.11 数据帧封装/解封装、聚合、重传。
6. **守护化 + 系统集成**：常驻进程、对接 macOS 网络栈（才能在系统里出现 Wi-Fi）。

> 结论：扫描已通；**"能连上并上网"还需要 TX 通路 + 关联/WPA2 + 数据面 + 守护集成**，
> 属于 Wi-Fi 驱动剩余的主要工作量（不是几次迭代能收口）。

---

# A 路线（TX + 关联）首轮实现（2026-12-11 06:1x）

## 已实现并验证
1. **TX 通路**（此前完全没有）：
   - TX 环 `0xD4300`（256 项）编程成功；
   - 构造 64B `mt76_txwi`：`w0=bytes|TYPE_CT|Q_IDX`、`w1=LONG_FORMAT|HDR_FORMAT_802_11|HDR_INFO(12)`、
     `w2=FRAME_TYPE|SUB_TYPE|FIX_RATE|HTC_VLD`、`w3=REM_TX_COUNT(15)|BA_DISABLE`、
     `w6=FIXED_BW`、`w7=TYPE|SUB_TYPE`、`msdu_id[0]=VALID`、
     `ptr[0]={payload_phys, len|LEN_LAST}`；
   - 描述符 `buf0=TXWI 物理地址, ctrl=SD_LEN0(64)|LAST_SEC0`；
   - **实测：`TX done=1 didx=1 HOST=0x0c500011` → 设备取走并完成发送** ✅
2. **信道切换**：`MCU_EXT_CMD_CHANNEL_SWITCH(0x8ed)`（76B：control/center_ch、bw=20M、
   streams=2、channel_band=1）→ **ACK** ✅
3. **open auth 帧**（30B，0xB0/0x00，algo=0，seq=1）经 TX 环发出 ✅

## 仍未通
- **RX 数据环收不到 auth response**（`0xD4520` DIDX 未前进）。
  可能原因：① RX 数据帧的 RXD 头解析未实现（我按 2048B 原始槽 dump 但未定位 802.11 起点与长度字段）；
  ② 关联前需 `BSS_INFO_UPDATE`(conn_state/active) + `STA_REC_UPDATE` 建 peer（当前只发了 basic active）；
  ③ 固件可能要求 `mt7921_mcu_set_bss_pm` / `mt7921_mcu_add_key` 前置。

## 下一步（明确）
用原生 HAL 抓一次"连接过程中的 TX/RX"（`mtk_gate` 放在 auth 之后），
拿到 HAL 在 auth 前发送的 MCU 命令与 RX 数据帧的 RXD 头格式，再照抄。

---

# ★★ 卡死根因关键证据：我们的代码干净返回，卡死在 27 的 WCL 上层（2026-12-11 04:0x）

## 卡死那轮的轮询器最后 3 行
```
03:55:32 | gc=9093 last=608 seq=142 | join=0 assoc=0      ← wclCommand 分发(9093)
03:55:33 | gc=9083 last=609 seq=145 | join=1 assoc=1      ← setWCL_ASSOCIATE: gate 已返回(9083)
03:55:34 | gc=9083 last=609 seq=149 | join=2 assoc=2      ← 最后一行，之后冻死
```
（后两次重启的 trace 停在 `gc=9093 last=608`，即反复扫描阶段，属正常）

## 代码点语义（本次新加）
| 代码点 | 含义 |
|---|---|
| 9081 | `setWCL_ASSOCIATE` 入口 |
| 9082 | 即将 `mtkGateRun(assoc)` |
| **9083** | **`mtkGateRun(assoc)` 已返回** |
| 9023 | `mtkGateRun` 入口 |
| 9091/9092/9093 | `wclCommand` 入口 / hook 返回 / 即将分发 |

## 结论（重要）
`gc=9083` = **我们的 `setWCL_ASSOCIATE` 已经完成闸门调用并正常返回**。
也就是说：**卡死不发生在我们自己的代码里**，而是在返回给 27 的 WCL 调用者之后 ——
27 在等待某个我们**没有发出**的东西（几乎肯定是：关联状态的 **WCL 事件/回调上报**
，例如 `handleWCLEvent`/`postMessage` 的 join result、或 `setWCL_ASSOCIATE` 之后
27 期望的异步完成通知）。

且 `join=2 assoc=2`：第二次关联请求也已处理完（9083 写了），随后彻底冻死。

## 下一步方向（比继续加面包屑更有效）
1. 对比 **Realtek rtw89 守护**在同样调用序列下做了什么额外回调（它是官方支持路径，27 不会卡）；
2. 检查我们是否需要在这条路径里**主动 postMessage / 事件上报**（AirportItlwm 的
   `postMessage`/`reportJoinResult` 类调用），否则 27 会无限等待 → 表现为整机卡死；
3. 也可用 `mtk_gate` 在 9093 之后立即 bail，验证"不返回/不回调"是否才是安全的。

## 当前环境
- EFI 已恢复**桥模式**（`[48]=true`，`[47]=false`），备份 `config.plist.bak-bridge4-*`；
- 本次开机因用户手动关闭驱动，两个都未加载（重启后桥生效）。

---

# ★★★ 找到卡死根因：Realtek 的关联是"异步转发"，我们是"同步跑状态机"（2026-12-11 04:1x）

反汇编 `RTW89WifiInterface::setWCL_ASSOCIATE @0x6de0`：

```asm
6ded: movl $0x2220b,%edi; call rtww_step      ; 面包屑
6dfc: cmpq $0x0, 0x130(%r14)                  ; this->daemon_channel
6e04: je   -> return 0xE00002C2               ; 空则 BadArgument
6e06: movl $0xa,%edi; call rtww_step          ; step 10
6e10: movq 0x130(%r14),%rdi
6e17: movq %rbx,%rsi
6e1e: jmp  RTW89Wifi::requestJoin             ; 尾调用，直接转给守护
```

**即：Realtek 的 `setWCL_ASSOCIATE` 只是把请求转交守护进程（channel@+0x130）就返回，
完全不碰 net80211 状态机。**

而我们的实现：`setWCL_ASSOCIATE → mtkGateRun → wclCommand case 1 → beginWCLJoin →
startWCLJoin`，其中同步执行了 `ic_newstate(SCAN)` / `ieee80211_reset_scan` /
`ieee80211_next_scan` —— **在 WCL 调用栈里同步跑 net80211 扫描/状态机**。

这与 Realtek 的架构根本不同，也正是"点连接整机卡死、但我们的函数已正常返回(9083)"
的最好解释：**状态机调用把内核锁/工作队列搞死了，返回后才炸**。

## 结论：A 路线要修的不是"补回调"，而是"改架构"
1. `setWCL_ASSOCIATE` 必须**只入队、立即返回**（fire-and-forget）；
2. 真正的 join 在**自己的 workloop 异步上下文**里做（不持 WCL 闸门、不持 com lock 冲突）；
3. 完成/失败通过 **`postMessage` / `postMessageOutOfOrder`** 异步上报 27
   （RTW89Wifi 里可见这些符号：`__ZN21IO80211InfraInterface11postMessageEjPvmb`、
   `postMessageOutOfOrder`、`IO80211SkywalkerInterface::postMessageIOUCE`）。

这同样印证 B 路线（守护模型）在架构上是对的：scan/join 都该在守护里异步做。

---

# B 路线续：RX 数据环补全 + 一个待修的槽位映射问题（2026-12-11 04:2x）

## 已修
- 补上 HAL 的**全部 5 个 RX ring prefetch**（`0xd4680/88/8c/90/94` = PREFETCH(0,4)/(0x40,4)/(0x80,4)/(0xc0,4)/(0x100,4)）。
  之前只写了 `0xd4680`，**漏了 `0xd4688`（= RX ring2 = 数据环 0xd4520）**，这很可能就是
  RX 数据环一直收不到包的原因之一。

## 暴露的新问题（需修）
- 同一次运行里，有时 `EV4HEX` 能读到真实 beacon（此前几轮成功），有时**整帧全 0**（本轮）。
- 说明 **WA 环(0xd4540) 的 DIDX→缓冲槽 映射不稳定**：我用 `(didx-1)&511` 猜槽 + 固定 `+0x40000` 偏移，
  在 512 槽环上不可靠。
- 正确做法（照 HAL）：按 **DMA 消费指针 mq_cons** 递增读取（`mq_cons` 自己维护、每读一帧 +1），
  而不是用 DIDX 反推槽号；同时用 `desc->ctrl & DMA_DONE` 判定有效性。

## 结论
B 路线当前状态：固件/启动/MAC/寄存器/扫描/TX 均已通；**RX 侧需要把"槽位消费"改成
HAL 的 cons 递增模型**，之后才能稳定收到 auth/assoc 响应与数据帧。

---

# RX 消费模型改造进展与遗留 bug（2026-12-11 04:3x）

## 改动
- 引入 `rd0/rd4` 消费计数器，`drain_ack` 改为**循环排空**（一次调用读走所有待处理帧），
  并按 HAL 思路用 `desc->ctrl` 判定；
- 发现 `DMA_IDX` 语义：**写完槽后自增**，故有效槽 ≈ `(DIDX-1) % count`。

## 三次实验结果
| 版本 | 结果 |
|---|---|
| 原始 `(didx-1)&511` | ✅ 能读到真实 beacon（多轮成功，解出 SSID/BSSID/ch） |
| cons 从 `rd=d` 开始 | ❌ 全 0（错位一槽） |
| cons 从 `rd=d-1` 开始 | ❌ 本轮**没有触发**读取（计数比较不匹配，未打印任何帧） |

## 结论
RX 帧读取的本体是通的（原始版本已多次解出真实网络），问题只在**消费计数器与 DMA_IDX 的对齐**。
建议下一次直接用最简形式：
```
while ((d = rr(base+0xc)) != cons) { idx = cons % count; 读槽; cons = (cons+1); wr(base+8, cons); }
```
并把 `cons` 初值设为**排空时的 DIDX**，读槽用 `cons % count`（不要 ±1），再用一次运行验证；
必要时打印 (DIDX, cons, idx, ctrl) 四元组对比，而不是靠猜。

## 当前仓库状态
- 工具 `rtwbdlload.c` 处于"cons 模型（d-1 版）"，**帧读取暂时失效**；
- 若要立即恢复扫描解析功能，回退到 git 上一版即可（`3c816fc` 版本可读真实帧，只是有偶发全 0）。

---

# ✅ RX 槽位 bug 修复：WA 环 CPU 偏移应为 0（不是 0x40000）2026-12-11 04:4x

## 根因
`WA_CPU_OFF` 之前设为 `0x40000`（早期"首个非零在 0x40000"的误判）。
实际桥把 DMA 缓冲**原样映射**给用户态：**偏移为 0**。
早期能读到真帧，只是当时帧恰好落在槽号 ≥128（0x40000/2048=128）的位置，属巧合。

## 修复
```c
#define WA_CPU_OFF 0x0u      /* 之前误设为 0x40000 */
rd4 = d2;                    /* cons = 排空时 DIDX；有效槽 = cons % 512 */
idx = rd4 & 511; rd4++; wr(0xd4540+8, rd4);
```

## 实测（修复后一次运行）
```
EV4HEX 17 418 a2010138ff3b00804f0c0060…     ← 非零真实帧 ✅
FIRST BSSID 02:00:00:00:00:xx ch=1          ← 稳定解析 ✅
FIRST BSSID 02:00:00:00:00:xx ch=1
CHANNEL_SWITCH ch=1 rc=0                    ✅
AUTH → TX done=1 didx=1 HOST=0x0c500011     ✅
```

## 仍待解决
- **RX 数据环 `0xD4520` 仍为 0**：open auth 已发出（TX-done），但收不到 auth response。
  可能：① 数据环需要不同的 RXD 处理/预取；② 未 associate 时固件丢弃；③ 目标 AP 未回（选的 BSSID 可能不在 ch1 或需重试）。
- 下一步建议：把 `DDATA` 的 4 个槽在 auth 后强制 dump（含 ctrl），并同时看 `HOST_INT_STA` 的 RX 位，
  确认是"没收到"还是"收到了但没读到"。

---

# RX 数据环诊断结论：auth 后 DIDX 恒 0（固件未投递入站帧）2026-12-11 04:5x

## 实测
```
AUTH -> 02:00:00:00:00:xx  TX done=1 didx=1 HOST=0x0c500011   ✅ 帧已发出
rxdata poll t=0..110  didx=0  HOST=0x0c500011                 ← 10 秒内 RX 数据环毫无变化
```

## 判断
- **不是读槽 bug**（WA 环偏移已修正为 0，扫描帧读取稳定）；
- **固件根本没有把入站帧写进 RX 数据环**（DIDX=0 恒定）。
- 最可能原因：**未建立关联状态**（只有 DEV_INFO/BSS_INFO basic active，
  没有 conn_state=connected、没有 STA_REC peer），MT7922 固件在此状态下不向主机投递
  单播/管理响应帧。
- 也可能需要：`mt7921_mcu_set_bss_pm`、`MT_WF_RFCR` 过滤设置（`sc_rxfilter`）、
  或 auth 帧本身被 AP 丢弃（目标 BSSID 与信道需匹配）。

## 下一步（按成本排序）
1. **补 MCU 关联状态**：BSS_INFO_UPDATE(conn_state=1/connected, bssid=目标, phymode) +
   STA_REC_UPDATE（建 peer，wlan_idx=0）→ 再发 auth，看 RX 数据环是否开始收帧；
2. 检查 `MT_WF_RFCR(0)`（RX 过滤）是否把 mgmt 帧滤掉；
3. 若仍无，用原生 HAL 抓一次 auth 前后的 MCU 命令序列（TXDUMP 已具备）。

## 说明
用户态已可用能力：固件下载/启动、读 MAC、MAC 寄存器初始化、扫描并解析真实网络、
TX 通路（含 TX-done）。**关联（收响应）需要补齐 MCU 关联状态**。

---

# 步骤记录：BSS_INFO conn_state=connected 已发，RX 数据环仍 0（2026-12-11 05:0x）

已按 HAL `mt7921_mcu_set_associated_bss(1)` 实现并发送：
```
bss_info_req: bss_idx=0 + basic{tag=0,len=32,active=1,omac=0,hw_bss=0,band=0,
  conn_type=0x00010001(STA|INFRA), conn_state=0(connected), wmm=0,
  bssid=<目标>, bmc/sta_idx=0, bcn_interval=100, dtim=2, phymode=0x06(2G B|G),
  nonht_basic_phy=0x0003}
→ bss_connect rc=0  ✅（固件接受）
```
然后发 open auth：`TX done=1 didx=1` ✅。
但 **RX 数据环 0xd4520 的 DIDX 仍恒 0（10 秒）** → 固件仍不向主机投递入站帧。

## 仍未解决的点（诚实）
- 缺 RLM 通道 TLV、`STA_REC_UPDATE`(peer)、`set_bss_pm`、RX 过滤(`MT_WF_RFCR`)；
- 也可能 RX 数据环的 ring 索引/使能方式与扫描事件环不同（需按 HAL `mt7921_dma_init` 精确建 RXQ_MAIN）。

## 结论
B 路线已完成「固件→启动→MAC→扫描→TX」；**入站收帧（RXQ_MAIN）仍是最后一环**，
需要严格照 HAL 的 RXQ_MAIN 建立方式（ring 索引/描述符/预取/过滤）重做，而非在现有数据环上微调。

---

# ★★★ 突破：RX 数据环恢复工作 —— 根因是 MT_WF_RFCR 过滤寄存器（2026-12-11 05:2x）

## 诊断过程
1. 在 ch1 静听 3 秒，RX 数据环 **DIDX=0**（连 beacon 都没有）→ 证明不是"AP 不回"，是 **RX 路径本身没工作**；
2. 对比后发现：**我们从未写过 `MT_WF_RFCR`（RX 过滤寄存器）**。
   实测读值：`band0(0x820f5000)=0x00000000`、`band1(0x820e5000)=0x001cef1a`
   → band1 有过滤位（会丢弃大量帧），band0 为 0。

## 修复
在 `mac_init()` 末尾把两个 band 的 RFCR 清零（不过滤）：
```c
wr(rg(0x820f5000), 0);   /* MT_WF_RFCR(0) */
wr(rg(0x820e5000), 0);   /* MT_WF_RFCR(1) */
```
（地址不在 HAL fixed_map 内 → 自动走 L1 remap）

## 实测（修复后立竿见影）
```
RFCR before: band0=0x00000000 band1=0x001cef1a
RFCR after : band0=0x00000000 band1=0x00000000
BEACON-SNIFF rxdata didx=64 at 0ms        ← ★ 立刻收到 64 帧
AUTH → TX done=1 HOST=0x0c500015
RXDATA didx=64，slot0 ctrl=0xc0420000 len=0x42(66B)  ← 真实帧内容（RXD+802.11）
slot1 ctrl=0xc0480000 len=0x48(72B)
slot2 ctrl=0xc0540000 len=0x54(84B)
```

## 意义
**B 路线的 RX 通路（RXQ_MAIN）正式打通**：扫描后能持续收到 beacon/管理帧，
为"解析 auth/assoc 响应 → 关联 → WPA2 → 数据面"扫清了最大障碍。

## 下一步
解析 RX 数据帧的 RXD 头（定位 802.11 起点），从 64 帧里找 auth/assoc 响应，
或直接解析 beacon 的 BSSID/SSID/RSSI（比事件环更完整）。

---

# RX 帧布局：需要按 num_rxd 动态剥离 RXD 头（2026-12-11 05:3x）

## 实测
RX 数据环现已出帧（RFCR 修复后），但帧内**前若干 dword 是 RXD**，其后才是 802.11：
```
slot0: 7d000010 ff3b0088 4f040060 01010002 000000c0 00002400 …  ← RXD
```
试过清 `OMIT_RX_INFO_PFET2(bit21)`：布局不变（非此原因）。

## HAL 的剥离逻辑（src093 MtkMwx.cpp:9909）
```c
hdr_gap = num_rxd * sizeof(uint32_t) + 2 * remove_pad;
m_adj(m, hdr_gap);
```
- `num_rxd` 从 **RXD0 的字段**推导（与 pkt type / rx info 选项有关）；
- `remove_pad` 与 802.11 头对齐填充有关；
- 之后 `wh = mtod(m)` 即为 802.11 帧头。

## 下一步（明确）
1. 从 HAL 抄 `num_rxd` 的提取方式（RXD0 的 bit 域）与 `remove_pad` 判定；
2. 在用户态按 `hdr_gap` 跳过，再解析 802.11（beacon 0x80 / auth 0xb0）；
3. 之后从帧里筛 auth/assoc 响应。

> 注：扫描事件帧（0xd4540/WA 环）的 802.11 起点是固定 56 字节，已验证可解析；
> 数据环（0xd4520）的 RXD 长度是可变的，需要按上面公式算。

---

# RX 数据帧解析：结论与遗留（2026-12-11 05:4x）

## 已确认
- RX 数据环**确实在收帧**（`BEACON-SNIFF rxdata didx=65`）；
- 事件环(WA)的 802.11 起点 = **56 字节**（已稳定解析出真实 beacon）；
- HAL 的 RXD 剥离公式：`hdr_gap = num_rxd*4 + 2*remove_pad`，
  其中 `num_rxd=6`，再按 `rxd1` 的 GROUP_1(+4)/GROUP_2(+2)/GROUP_3(+2)/GROUP_4(+4)/GROUP_5(+18) 叠加，
  `remove_pad=(rxd2>>14)&3`。

## 遗留问题（已定位）
当前 dump 循环**直接按槽 0..N 盲读**，而不是按消费指针 `rd4` 读；
导致读到未写入的槽（`L=2048/1849/1683` 这类荒谬长度、地址乱码）。

**正确做法**：用 `drain_ack` 的 `rd4` 消费指针逐帧读，
每帧再按 `hdr_gap` 剥离 RXD → 解析 802.11。

## 下一步（唯一动作）
把 RX 数据环的读取改成"按 rd4 逐帧 + hdr_gap 剥离"，然后：
- 从帧里筛 `fc=0xb0`(auth) / `0x80`(beacon)；
- 验证 802.11 头 addr1/addr2/addr3 合理。

---

# RX 逐帧消费 + 重新武装（2026-12-11 05:5x）

## 已实现
- `rx_consume()`：用 cons 指针逐帧读、按 HAL `hdr_gap=num_rxd*4+2*pad` 剥离 RXD、
  分类（beacon/auth/assoc/data/other），并**回收槽**（重写 buf0/ctrl 后 `__sync_synchronize`）。
- 实测：`RX总=1 ... other=1 (didx=18)` —— 能消费，但**只收到一批就停**（DIDX 不再前进）。

## 判断
RX 环"消费后回收"的语义还不完全对。HAL 用 `mwx_buf_rearm()` + `mwx_queue_fill()`：
1. 先 `bus_dmamap_sync(PREREAD)`；
2. 重写 `buf0/ctrl`（ctrl 只含 SD_LEN0，**不一定带 LAST_SEC0**）；
3. 更新 `mq_cons/mq_prod` 并写 CPU_IDX；
4. DMA 完成后**再补齐**一次（fill），而不是原地重写就完事。

用户态需按同一顺序：读 → 更新 CPU_IDX → 重写描述符 → **再次更新 CPU_IDX**（或按 HAL 的
"fill 到 prod" 方式），否则设备认为无可用缓冲而停。

## 下一步
对照 `mwx_queue_fill()`/`mwx_buf_rearm()` 的精确顺序（含 CPU_IDX 写入时机与 ctrl 位），
重写 rx_consume 的回收部分，然后验证 DIDX 持续前进、能统计出 beacon/auth。

---

# RX 数据环帧类型结论（2026-12-11 06:0x）

## 实测
不回写 CPU_IDX、按 DIDX 增量逐帧解析：
```
BEACON-SNIFF rxdata didx=70 at 0ms
[probe idx=66 L=72 nr=14 pad=0 gap=56] cands: (无)
[probe idx=67 L=72 ...] cands: (无)
[probe idx=68 L=84 ...] cands: 57:fc=5091 (不可信)
RX总=4 ... other=4
```
即在 `0xd4520` 上收到的帧长度只有 **66/72/84 字节**，且**在 36..120 任意偏移都找不到
合法的 802.11 头**（FC/addr 都不合理）。

## 结论
这些短帧**不是 802.11 接收帧**，而是 **TX 完成/状态报告(TXS)** 一类固件内部通知。
原因：我们**没有完成关联**（缺 STA_REC / 密钥 / bss_pm 等），固件不会把入站数据帧交给主机。

## 因此
B 路线"收 802.11 帧"这一步，**必须先完成关联状态机**（auth→assoc→key），
与 HAL 的顺序完全一致；在此之前的短帧只是状态通知。

这点与 A 路线发现的问题同源：**关联是整套状态机**，不是几个命令。

## 后续方案（需决策）
1. 继续补齐关联状态机（STA_REC_UPDATE / 密钥 / bss_pm / RLM），工作量大；
2. 或接受当前成果（固件下载+启动+读MAC+扫描+TX），把"关联/数据面"作为独立阶段。

---

# 关联状态机 1/4：STA_REC_UPDATE 已实现并被固件接受（2026-12-11 06:1x）

按 HAL `mt7921_mcu_set_associated_peer()` 实现：
```
sta_req_hdr(8B: bss_idx=0, wlan_idx_lo=0, tlv_num=2, is_tlv_append=1)
+ sta_rec_basic(20B: tag=0, len=16, conn_type=0x00010001, conn_state=1, qos=0, aid=1, peer=bssid, extra_info=3)
+ sta_rec_state(12B: tag=7, len=8, flags=0, state=1)
→ STA_REC_UPDATE(0x00020003) rc=0   ✅ 固件接受
```

## 但发现新问题：目标 BSSID 选错了
本次输出 `BSSID=09:00:00:08:00:00`（非法 MAC）→ 说明扫描帧的 BSSID 提取**退化了**：
我在 WA 环用"全帧扫描 80 00"的宽松匹配，会命中 RXD 内的假模式；
而**已知正确做法是固定偏移 56**（此前的实现验证过）。

## 下一步（两件事）
1. 把 BSSID 提取改回 **固定偏移 56 + IE 遍历**（不再宽松扫描）；
2. 目标 BSSID 合法后，依次发 BSS_INFO(conn_state) + STA_REC + AUTH，
   观察 RX 数据环是否出现 `0xb0` auth response。

---

# BSSID 提取修复（固定偏移 56）2026-12-11 06:2x

## 修复
WA 环扫描帧的 802.11 起点固定为 **56**：
```
if (L>80 && b[56]==0x80 && b[57]==0x00) {
    cand = b + 72;                     /* addr3 = BSSID */
    校验：非全 0/全 ff、首字节为单播(bit0=0)
    ch = 遍历 b[56+36 ..] 的 DS 参数(IE 0x03)
}
```

## 实测（BSSID 已合法）
```
FIRST BSSID 3e:bc:c7:0c:54:f4 ch=11        ← 真实热点
BSS_INFO conn_state=connected(bssid=3e:bc:c7:0c:54:f4 ch=11)  ✅
STA_REC_UPDATE peer=3e:bc:c7:0c:54:f4  rc=0                   ✅
AUTH(open) -> 3e:bc:c7:0c:54:f4 seq=1                          ✅ TX
RX总=4 beacon=0 auth=0 assoc=0 data=0 other=4                  ← 仍无 auth response
```

## 判断
目标 BSSID/信道/STA_REC 都正确了，但固件仍未回投 auth response。
剩余缺：**BSS_INFO RLM 通道 TLV**（HAL 在 basic 之后紧接着发 `UNI_BSS_INFO_RLM`）与
`set_bss_pm`。这两个是 HAL `set_associated_bss(1)` 的后半段，我们只发了前半段。

---

# 关联 2/4：BSS_INFO RLM 通道 TLV 已实现（2026-12-11 06:3x）

```
== BSS_INFO RLM ch=1 band=1 sizeof=20 ==   bss_rlm rc=0   ✅
STA_REC_UPDATE peer=02:00:00:00:00:xx rc=0                ✅
AUTH(open) → 02:00:00:00:00:xx seq=1                      ✅ TX done
RX总=4 beacon=0 auth=0 assoc=0 data=0 other=4             ← 仍无 auth response
```

RLM 结构：`bss_idx + {tag=2, len=16, control/center/center2_ch, bw, tx/rx_streams, short_st, ht_op_info, sco, band}`。

## 现状判断（三条可能，按可能性）
1. **TX 侧**：TX done 只代表 DMA 完成，不代表空口发出。我们的 TXWI `w6 rate=0`(CCK 1Mbps)、
   `w0 q_idx=0` 等可能与 HAL 不一致 → 帧被硬件丢弃（AP 从未收到，自然无响应）；
2. **缺 bss_pm / 密钥路径**；
3. 目标 AP 为 WPA2，但 open auth 本应先有 auth response —— 若没有，更支持第 1 条。

## 下一步（最有效）
给 HAL 的**数据队列**也加 TXDUMP（现在只 dump MCU 队列），拿它一次真实 auth 的 64B TXWI，
与我们逐字段对比 → 修正 TXWI → 再试。这比继续猜快得多。

---

# ⚠️ 原生驱动 boot 失败 6 次：TXDUMP(数据队列) 回归导致（2026-12-11 06:4x）

## 现象
为抓真实 auth TXWI，把 HAL 的 TXDUMP 扩展到数据队列 `sc_txq` 后，
**连续 6 次无法进入系统**（无 panic 文件 → 属启动期挂起），用户手动关闭驱动才恢复。

## 原因（判断）
- 每次数据帧都执行长格式 `MWX_DEV_LOG`（16 个 %08x），启动期扫描/管理帧密集时
  会**长时间占用/阻塞工作队列**，表现为卡在启动；
- 也可能与 `mtod(m)` 在某些路径上不适用有关。

## 处置（已完成）
1. `git revert` 该改动（源树恢复安全版本）；
2. 重新编译并**替换 EFI 里的 kext 为安全版**（不含数据队列 TXDUMP）；
3. EFI 恢复为**桥模式**：`RTW89BridgeMtk=true`、`AirportMtkWlan27=false`；
4. 当前系统已正常启动（uptime 正常、桥在运行）。

## 结论（重要）
**A 路线（原生 kext）在这台 A2X 机器上风险过高**：
- 之前：能启动、扫描，但点连接整机卡死（已定位为同步跑 net80211 状态机）；
- 现在：加日志都能导致启动失败。
→ 若要继续 A，必须先做"异步化 + 低开销日志"两件事，否则不适合再做启动期实验。

---

# 关联 3/4：set_bss_pm 已加，auth 仍无响应（2026-12-11 06:5x）

```
FIRST BSSID 3e:bc:c7:0c:54:f4 ch=11
BSS_INFO RLM ch=11 → rc=0
bss_pm (CE SET_BSS_CONNECTED 0x40016) → rc=0
STA_REC_UPDATE → rc=0
AUTH TXWI w0=0400003e w1=80026000 w2=8000200b w3=10007800 w6=00000004 w7=000b0000 len=30
RX总=4 beacon=0 auth=0 ... other=4      ← 仍无 auth response
```

## 重要认识：顺序可能反了
HAL 的真实顺序是：
```
auth(mgmt) → assoc req → assoc resp 成功 → set_associated_bss(1) + set_associated_peer
```
即 **BSS_INFO/RLM/STA_REC/bss_pm 都是关联成功之后才做的**。
我们现在在 auth **之前**全发了，固件可能因此不按预期处理。

## 但仍缺"发得出去"的证据
`TX done=1` 只表示 DMA 完成。要确认帧是否真的上空气，唯一可靠办法是**空口验证**
（用另一台设备/Wi-Fi 嗅探看是否出现我们的 auth 帧），或拿到 HAL 的真实 TXWI。

## 结论（诚实）
B 路线已稳定做到：固件下载→启动→读MAC→扫描→TX 环发送（DMA 完成）。
"关联成功"还差：正确的**发送时序 + TXWI 细节 + 完整 join 状态机**，
在没有参考实现（HAL TXDUMP 因启动不稳定不可用）的情况下，靠猜测代价高、收敛慢。

---

# 时序重排（auth → assoc → BSS 配置）+ TXWI 泛化（2026-12-11 07:0x）

## 改动
1. **重排为 HAL 的正确顺序**：
   ```
   set_channel → AUTH → 等 auth resp(0xb0) → ASSOC_REQ → 等 assoc resp(0x10)
   → 才做 BSS_INFO/RLM/bss_pm/STA_REC
   ```
2. 新增 `rx_scan_for(fc0, secs, tag)`：按 DIDX 增量扫 RX 帧、用 hdr_gap 剥离后匹配 fc0；
3. 新增 `do_assoc_req()`：capability=ESS、listen=10、**SSID IE（从 beacon 抓取）**、supported rates IE；
4. `tx_send_frame` 泛化为可指定 subtype（auth=0x0b / assoc=0x00）。

## 实测
```
FIRST BSSID 02:00:00:00:00:xx ch=1
AUTH(open) → ... 
[auth-resp] 未收到 fc=b0      ← 顺序正确了，仍无响应
```

## 结论（当前瓶颈）
时序与 TXWI 字段都已按 mt76 对齐，但 **auth 仍无响应**。
最可能的剩余原因：**TX 帧没有被真正发到空口**（TX-done 只代表 DMA 完成），
而发送是否成功受 `wcid(WLAN_IDX)` 等 TXWI 字段影响 —— 需要逐项试验（每项一轮 ~8 分钟）。

## 备选突破方式（无需原生驱动）
用**另一台设备/手机**观察：点连接时是否出现我们 MAC(`00:41:0e:9f:94:f5`) 的 auth 帧，
即可判定"是否发得出去"，从而区分是 TX 问题还是 RX 解析问题。

---

# 定向连接手机热点（空口对照试验）2026-12-11 07:2x

## 工具增强
- 支持 `argv[5]` 指定目标 SSID：扫描帧里匹配 SSID 后优先选该 BSS（`g_tbssid/g_tchan`）。
- 实测手机热点真实 SSID = **"iQOO Neo9 Pro"**（BSSID `3e:bc:c7:0c:54:f4`，ch11），
  而非用户口述的 "iQOO Neo7"。
- 该轮已对热点发出 open AUTH，但 `auth-resp` 仍未收到。

## 判定依据（等用户确认）
手机热点"已连接设备"里是否出现 `00:41:0e:9f:94:f5`：
- 出现 → 发射+关联成功；
- 不出现 → **TX 帧未真正上空气**（下一步做 wcid/WLAN_IDX 试验）。

---

# ✅ 成功锁定用户热点并发起 AUTH（2026-12-11 07:3x）

扫描实测（9 帧）：
```
e6:41:12:51:69:18  'iQOO Neo7'      ch=6    ← 用户手机热点（2.4GHz/开放）
3e:bc:c7:0c:54:f4  'iQOO Neo9 Pro'  ch=11   ← 另一台热点（同小区邻居/另一设备）
02:00:00:…          CampusWiFi          ch=1/36
9a:fd:3f:f8:9f:2a  帕拉迪的宇是我的宇
```
> 之前扫不到 iQOO Neo7 是因为热点当时未广播；现已能稳定扫到。

工具已自动选中目标并发 AUTH：
```
TARGET SSID 'iQOO Neo7' -> e6:41:12:51:69:18 ch=6
AUTH(open) -> e6:41:12:51:69:18 seq=1
[auth-resp] 未收到 fc=b0
```

## 待确认（决定性）
手机热点"已连接设备"里是否出现 `00:41:0e:9f:94:f5`：
- 有 → 发射+关联成功；
- 无 → TX 未上空气（做 wcid 试验）。

---

# wcid/rate 矩阵试验（6 组）全部无响应（2026-12-11 07:4x）

工具已支持 `wcid ∈ {0,1,19}` × `rate ∈ {CCK-1M(0), OFDM-6M(4)}` 的 AUTH 扫描（每轮等 4s）：

```
try wcid=0  rate=0 → 无
try wcid=0  rate=4 → 无
try wcid=1  rate=0 → 无
try wcid=1  rate=4 → 无
try wcid=19 rate=0 → 无
try wcid=19 rate=4 → 无
```

> 注：本轮未匹配到 iQOO Neo7（帧捕获随机性），回落到邻居热点 3e:bc:c7:0c:54:f4；
> 但结论（6 组全无响应）与目标无关。

## 重要澄清：手机"已连接设备"列表的判据不可靠
热点设备列表**只显示完成关联（assoc+密钥）的客户端**。
我们连 auth 都没过，**无论 TX 是否正常，都不会出现在列表里** —— 所以"没有"不能证明 TX 失败。

## 结论
在没有 **monitor 模式抓包** 或 **HAL 真实 TXWI** 这两者之一的情况下，
继续盲调 TXWI 的性价比已经很低。

## 可选的确定性方案（按成本）
1. 一台 Linux 笔记本（多数内置网卡支持 monitor）：`sudo airmon-ng start wlan0` →
   `sudo tcpdump -i wlan0mon -e -y IEEE802_11 -c 50` 过滤 `00:41:0e:9f:94:f5`；
2. 支持 monitor 的 USB 网卡 + Mac（Wireshark）；
3. 或接受当前里程碑并归档。

---

# ★ 用"TXS 状态报告"判定发射是否发生（2026-12-11 07:5x）

## 原理
MT7922 每发送一帧，固件都会回一条 **TXS（TX status）** 报告（含 wcid/重传次数/是否 ACK），
走 WA 环(0xd4540)。**没有 TXS ⇒ 帧没有真正发送**。

## 实测
在 WA 环对 <128B 的帧打 `TXSDUMP`（应能捕获 TXS），发送 6 次 AUTH 后：
```
TXSDUMP 出现次数 = 0
```
→ **没有任何 TXS 报告 ⇒ 固件根本没有把这 6 个 auth 帧发出去**（不是 AP 不回、也不是我们 RX 解析问题）。

## 结论（明确）
**问题在 TX 侧**：帧在固件/驱动内部就被丢弃（TXWI 或 TX 环配置不满足发送条件），
根本没有到达空口。

## 这一步的价值
- 排除了"AP 不回"和"RX 解析错"两种可能；
- 把问题精确定位到 **TXWI/TX 环配置**；
- 后续只需对照 mt76 `mt7921_mac_write_txwi()` + `mt76_tx()` 的**全部字段**逐项补齐
  （尤其：`MT_TXD1_OWN_MAC`、`MT_TXD2_POWER_OFFSET`、`MT_TXD3_SN_VALID`、
  `MT_TXD4/TXD5`、以及 ring 的 `mt76_queue_tx_cleanup` 依赖的 txwi 槽管理）。

## 其他可用的外部判定方法（无需 monitor 硬件）
1. 手机热点"**黑名单/设备管理**"页面通常能列出"尝试接入"的 MAC（比"已连接"更早）；
2. 家庭路由器后台的**无线日志/DHCP 日志**；
3. 安卓第三方 App（多数只能看 AP 列表，看不了别人的 probe，作用有限）。

---

# ★★ 决定性测试：广播 Probe Request 也无任何响应 ⇒ TX 完全未生效（2026-12-11 08:0x）

Probe Request 是**最纯粹的发射测试**：广播、无需任何 peer/BSS 上下文、任何 AP 都会立即回 probe response。

```
== PROBE_REQ (broadcast) len=36 ==
[probe-resp] 未收到 fc=50
✗ 连 probe response 都没有 → TX 未生效
```

结合"6 次 AUTH 后无任何 TXS"，可以**确定结论**：
> **MT7922 在我们用户态驱动下完全没有把帧发射出去。** 问题 100% 在 TX 侧。

## 与 mt76 公开源码(`mt76_connac_mac.c`)逐字段比对结果
已确认我们的 w0/w1/w2/w3/w6/w7 + txwi.msdu_id/ptr 与
`mt76_connac2_mac_write_txwi()` **基本一致**，仍不发 ⇒ 差异不在这几个字的内容上。

## 剩余可疑点（下一步逐个验证）
1. **TX 环描述符**：`MT_DMA_CTL_SD_LEN0 | LAST_SEC0` 之外，mt76 还要求该槽在
   `mt76_dma_tx_queue_skb()` 里**先 `__sync` 后写 CIDX**，且 **CIDX 用 free-running 计数**；
2. **TX 环是否真的使能**：`MT_WFDMA0_GLO_CFG` bit0 虽置位，但可能被后续
   `rmw(GLO,0,clr)`（line 717 清了 bit0=0x1）**清掉**了 —— 需复查初始化顺序！
   ⚠️ 这是一个高度可疑点：`clr` 里包含 `0x1u`（TX_DMA_EN），如果这行在使能之后执行就会关掉 TX。
3. `MT_TXD5_PID`（pid=0 vs 1）；
4. 是否需要 `MT_WFDMA0_TX_RING0_EXT_CTRL` 的 depth 参数不同。

## 下一步（最高优先级）
**复查 GLO_CFG 初始化顺序**：确认 `TX_DMA_EN(bit0)` 在真正发送时是 1（打印 GLO 值验证），
以及 `clr` 那行是否把刚使能的 TX 关掉了。

---

# TX 使能寄存器实测（2026-12-11 08:1x）

```
[diag] GLO=0x5030b875  TX_EN=1  RX_EN=0
       TXRING base=0x5aba2000 cnt=256 cidx=0 didx=0 ext=0x00000004
写 GLO |= 0x3 后回读仍为 0x5030b875（RX_EN 位无法置 1，疑似保留位/写保护）
```

## 结论
- **TX_DMA_EN(bit0) 确实是 1**，TX 环基址/计数正常 → 传输使能层面没有问题；
- bit1 读回恒 0（不影响，RX 实际能收帧）；
- 所以"没发出去"的原因不在 GLO/环使能，而在更底层（TX 描述符被固件处理失败、
  或桥的 DMA 映射对 TX 数据缓冲不完整）。

## 下一步建议（按性价比）
1. **核对 TX 数据缓冲的 DMA 地址是否对设备可见**：把 PTXWI/PTXPAY 的物理地址打印出来，
   确认 < 4GiB 且与 RX/DMA 分配一致性属性相同；
2. 用 `dmaAlloc` 分配的 TX 缓冲**是否需要在 bridge 侧显式同步/刷新**（ABI 无 sync 调用 →
   可能只能靠一致内存；若桥用的是非一致映射，写内容设备看不到 → 帧内容全 0 → 被丢弃）；
3. 若确认是桥的 TX DMA 限制，则 B 路线到此为止（桥本身不支持我们这种用法）。

## 阶段结论（给用户）
B 路线已完成：固件下载/启动/读MAC/扫描(真实SSID)/RX收帧/TX环提交。
**TX 实际发射是当前唯一硬阻塞**，且已缩小到"DMA 缓冲可见性/桥能力"这一层。

---

# 逆向参考实现 rtw89d（Realtek 守护，带符号）2026-12-11 08:2x

## 可用素材（重大发现）
`/Library/NullMoth/wifi/rtw89d`（1.5MB，**含 5057 个符号，未 strip**）+ `rtw89-bringup.sh`。

关键符号：
```
_rtw89_core_tx_kick_off / _rtw89_core_tx_kick_off_and_wait
_rtw89_hci_tx_kick_off
_rtw89_pci_ops_tx_kick_off
__rtw89_pci_tx_kick_off / _rtw89_pci_tx_kick_off_pending
_rtw89_mac_ctrl_hci_dma_tx
__rtw89_ops_bss_assoc / __rtw89_ops_bss_link_assoc / __rtw89_ops_sta_assoc
_RTW89_SET_FWCMD_CXROLE_ACT_CONNECTED(_V2)
```

反汇编 `_rtw89_pci_ops_tx_kick_off`：
```
set_bit(...); call __rtw89_pci_tx_kick_off
→ 本质仍是"置位 + 写环索引"，与我们做法同类（非神秘 ABI）
```

## 意义
**我们终于有了"参考实现"**：真实可用的驱动（rtw89d）就在本机、带完整符号。
后续可以：
1. 反汇编 `__rtw89_pci_tx_kick_off` 与 ring 初始化，逐条对照我们的 TX 环/描述符；
2. 反汇编 `__rtw89_ops_bss_assoc` 看关联时调用的固件命令序列；
3. 甚至用 `lldb` 附加 rtw89d，在真实连接时打印其寄存器/命令流（**不需要原生 kext，无 boot 风险**）。

## 下一步（推荐路径 A 的具体执行）
用 lldb/反汇编对照 rtw89d 的 TX 环初始化与 kick 时序，找出我们缺失的步骤。

---

# 澄清：rtw89d 是 Realtek 芯片驱动，不能作为 MT7922 的寄存器参考（2026-12-11 08:3x）

## 反汇编结果
`_rtw89_pci_ops_tx_kick_off` → `set_bit` + `__rtw89_pci_tx_kick_off`；
后者调用 **`_rtw89_write16`** 写索引（Realtek 的环索引是 16 位寄存器）。

## 关键澄清
`rtw89d` 是 **RTL8922AE（Realtek 芯片）** 的驱动，**不是 MT7922**。
→ 它只能提供"守护架构"参考，**不能**提供 MT7922 的寄存器/SD 语义参考。
（MT7922 的环索引是 32 位 `MT_DMA_CPU_IDX`，与 rtw89 不同。）

## 对照 HAL(MT7922 同芯片源码) 的结果
```
HAL mwx_dma_txwi_enqueue / tx enqueue: 写 MT_DMA_CPU_IDX = mq_prod  (32 位)
我们的实现:                            写 0xd4300+8 = cidx        (32 位)
→ 完全一致
```
加上此前 TXWI 全字段与 mt76 一致、TX_DMA_EN=1、描述符被消费但无 TXS/无空口信号。

## 结论
MT7922 的 TX 未发射问题，**在本机已无可用的参考实现**（HAL 源码与我们实现一致；
Realtek 驱动是别的芯片）。要突破只剩两条路：
1. **空口抓包**（需第二台设备/Linux monitor 网卡）—— 确认到底有没有发出去；
2. **逐字节移植 HAL 的完整 TX 路径**（queue_alloc + txwi 池 + descriptor 生命周期），
   工作量大，且我们已比对的字段都一致，收益不确定。

---

# 补 WTBL_HDR_TRANS TLV（仍无 TX）（2026-12-11 08:4x）

按 HAL `mt7921_mac_sta_update()` 补上：
```
STA_REC_UPDATE = sta_req_hdr + basic + state + STA_REC_WTBL(tag=0x0d,
   operation=RESET_AND_SET, tlv_num=2, 内含:
     wtbl_generic(tag=0, peer=bssid)
     wtbl_hdr_trans(tag=6, to_ds=0, from_ds=0, no_rx_trans=0))
```
命令被接受；但**广播 probe request 依然无响应**（probe 不依赖 wcid，属最底层发射测试）。

## 结论
补 WTBL 对"最底层发射"无效。结合前面所有证据，问题不在：
- ❌ 关联 MCU 命令（全 rc=0）
- ❌ TXWI 字段（与 mt76/HAL 一致）
- ❌ TX 使能（TX_DMA_EN=1）
- ❌ WTBL/wcid（补了仍不发）

## 唯一剩下的解释
**用户态写进 TX DMA 缓冲的内容，设备侧看不到**（桥的 DMA 映射对 CPU→设备方向不一致），
或桥的 TX 通道根本不是给用户态这样用的。这已是桥的能力边界。

## 建议
1. **收档**：把全部成果与结论固化；
2. 若将来具备 monitor 抓包条件，再回来做决定性验证。

---

# 桥 ABI 完整枚举：确认没有隐藏的 TX 通道（2026-12-11 08:5x）

反汇编 `RTW89BridgeClient::externalMethod`（0x38f0）的 dispatch：
```
cmpl $0x100, ...      ← 0x100/0x101 握手类
cmpl $0x7, %esi       ← 选择子 0..7
jmpq *%rsi            ← 跳转表（8 项）
```
**确认：选择子只有 0–7 + 0x100/0x101，没有任何 TX kick / DMA sync 选择子。**

## 意义
桥是**纯 BAR + DMA 代理**，没有额外能力可借用。
→ 我们的 TX 路径（写描述符 + 写 CPU_IDX）已经是桥能提供的唯一方式。

## 整个 B 路线的最终技术画像（完整）
| 层 | 状态 |
|---|---|
| 桥 ABI（0-7 + 0x100/0x101） | ✅ 已完整逆向，无隐藏能力 |
| BAR0 1MiB 映射 | ✅ |
| DMA 分配/映射（type 0x1000+idx） | ✅ RX 方向验证可用 |
| 固件下载/启动/MAC/寄存器/扫描 | ✅ 全部验证 |
| RX 环（事件/WA/数据） | ✅ 收帧正常（RFCR 修复后） |
| **TX 环（描述符+TXWI+CPU_IDX）** | ⚠️ 描述符被消费，但帧不上空口、无 TXS |
| 关联 MCU 命令 | ✅ 全 rc=0（basic/RLM/pm/STA_REC/WTBL） |

## 最终结论
- **不是命令/字段/使能问题**（全部排除）；
- **TX 数据方向上桥似乎不能让固件读到我们写的内容**（或固件在最后一步丢弃）；
- 由于桥无 sync/kick 扩展、也无抓包条件，**用户态路线到此为止**。

---

# TX 移植第一轮：唯一 msdu_id + 严格写入顺序（仍无 TX）2026-12-11 09:0x

改动（照 HAL `mwx_txwi_enqueue` 的语义）：
- `msdu_id[0] = 0x8000 | 唯一递增 idx`（此前恒 0，可能被固件当作重复包丢弃）；
- 写入顺序：payload → barrier → txwi → barrier → descriptor → barrier → CPU_IDX。

实测：广播 probe 仍无 probe response；auth 仍无响应。

## 结论
唯一 msdu_id 与写入顺序不是问题根因。至此 TX 侧的"可移植细节"已全部试过：
字段、使能、wcid/WTBL、msdu_id、顺序。剩余只能是桥的 DMA 可见性或固件内部拒绝。

---

# ★★ 开机不稳定的真正原因很可能是：EFI 分区被写满（0 字节可用）2026-12-11 13:2x

## 发现
检查 EFI（`disk0s4`，299MB）：
```
已用 299Mi / 可用 0Bi（100%）     ← 完全写满！
config.plist.bak-* 备份 25 份（每份 ~107–167KB）
EFI/OC/Sunrise = 51 MiB          ← 早已放弃的 AppleSunrise 实验残留（dext+固件）
```

**EFI 写满会导致 OpenCore 读写失败/行为异常，典型症状正是"开机要试很多次才能进系统"。**

## 处置（已完成）
1. 删除 25 份备份中的 22 份（保留：`bak-usr`(原始)、`bak-backB3`(桥)、`bak-txd3`(原生)）；
2. 删除 `EFI/OC/Sunrise`（51 MiB，AppleSunrise 实验残留）与 `trash-probe-004721`；
3. **可用空间：0 → 54 MiB**；
4. 新建备份 `config.plist.bak-safeboot-*`。

## 同时完成的驱动侧稳定性改动
| boot-arg | 作用 |
|---|---|
| `mtk_txdump=1` | TXDUMP 改为**opt-in**（默认不打日志，避免日志拖垮启动） |
| `mtk_noscan=1` | **跳过开机自动扫描**（`init begin scan`），减少启动期负载 |
| `mtk_delayms=N` | 固件下载前延时 N 毫秒（可进一步错开启动高峰） |

当前 EFI：原生驱动启用 + `mtk_noscan=1`。

## 预期
- 先验证：**EFI 有空间后开机是否恢复正常**（这是最可能的根因）；
- 若仍不稳，再叠加 `mtk_delayms=15000` 或 `mtk_txdump=0`。

---

# 开机挂死自检清单（2026-12-11 14:5x）

## 已确认无问题
| 项 | 结论 |
|---|---|
| EFI kext == 本地构建 | ✅ 哈希一致 `5533237b…` |
| 代码签名 | ✅ `codesign --verify --deep --strict` 通过 |
| 只启用一个 Wi-Fi kext | ✅ `AirportMtkWlan27=true`，`AirportMtkWlan/MtkWirelessWifi/RTWBuildgeMtk/AppleSunrise=false` |
| boot-args 无危险开关 | ✅ 无 `mtk_gate/mtk_noscan/mtk_delayms/mtk_txdump/mtk_bootscan` |
| 热路径日志已移除 | ✅ 二进制里 `RXDUMP` 计数 0（`TXDUMP` 仅剩 opt-in 可控） |
| EFI 空间 | ✅ 可用 109 MB（此前写满 0 KB 是重要隐患） |
| 已清理残留 | ✅ `Sunrise/`、`*.prev`、`_backups/`、`AppleSunrise.kext` |

## 仍需注意的风险点（无法完全排除）
1. `sc_wcl_ready_pending=1` + 立即上报 `DRIVER_READY`：这是新路径，
   若 27 在 **SCAN 状态之前**就收到 READY，可能触发其它握手逻辑（表现可能仍是启动卡住）；
2. `begin_scan` 内部仍会在用户打开 Wi-Fi 时执行（`SCAN_REQ`），那条路若卡住**只影响 Wi-Fi**，不影响开机；
3. `sizeof(struct ieee80211com)` 内的 `sc_wcl_ready_pending` 依赖 HAL 结构布局，已沿用原有字段。

## 结论
除上述新路径风险外，**没有其余已知问题**。

---

# 外部修复包验证（2026-12-11 15:5x）

## 已确认有效
1. **TX Ring0 prefetch 修复（0xd4600 = PF(0x140,4)）生效**：
   首次出现 `[WA-TXS] ptype=0`（= PKT_TYPE_TXS 发送状态报告），此前从未有过 → **TX 通路被点亮**；
2. **`mac_enable` (MCU_EXT_CMD_MAC_INIT_CTRL 0x46ed) rc=0** ✅（此前从未发送过）。

## 仍失败
- `SET_RATE_TX_POWER (0x4005d)` 始终 `rc=-1`（无 ACK），3/5/8 通道批大小都试过；
  HAL 该命令的 `ver`/`len` 字段恒为 0、`n_chan` 恒为 batch_size(8)、alpha2 来自 `sc_alpha2`；
  我们已按此对齐仍需进一步排查（疑似固件对该命令回"事件"而非 ACK，`mcu_ce` 只等 ACK）。
- `probe-resp` / `auth-resp` 仍无 → 若发射功率为 0，则帧虽由 TXS 报告但 AP 收不到。

## 下一步建议
1. 让 `mcu_ce` 对该命令**同时接受事件**（或直接忽略 ACK 继续）；
2. 或改为按 HAL 精确构造（ver=0/len=0/n_chan=8/alpha2="00"）；
3. TXS 解码：TXS0 含速率，TXS 其余字含重传/ACK，可据此判断"是否真的被 AP 收到"。

---

# B 路线 TX 进展（修复包后，2026-12-11 16:1x）

## 干净启动下的实测结果（重要）
```
txpower_2g n=8 last=0 rc=0      ← 功率表发送成功（fire-and-forget）
TARGET SSID 'iQOO Neo7' -> e6:41:12:51:69:18 ch=1
scan wait done: ring0=0 ring4=33 RXDATA=54 HOST=0x0c500005   ← 扫描/收包正常
CHANNEL_SWITCH ch=1 band=0 rc=0                             ← 信道切对（2.4G band=0 已修）
PROBE_REQ(broadcast) →
[WA-TXS] ptype=0 txs0=00010028                              ← TX 执行并回状态报告
[probe-resp] 未收到 fc=50
```

## TXS0=0x00010028 解码（按 HAL `smtw_txs_account`）
```
(1) ackerr 位 = (0x00010028 >> 16) & 7 = 1  → HAL: if (txs0 & (7<<16)) ackerr++
(2) rate = 0x28 → mode=(0x28&0x3c0)>>6=0(CCK), idx=0x28&0x3f=40
```
- ackerr=1 对**广播 probe** 属正常（广播无 ACK）；**关键要看 AUTH（单播）的 TXS**；
- 但 rate 显示 idx=40 可疑（CCK 合法 idx 仅 0..3），说明 TXWI 的 g_rate 可能未被硬件采用或有误。

## 结论方向
TX 已能"发出并回 TXS"，但**没有任何 AP 回应**。下一步必须拿到 **AUTH（单播）的 TXS ACKERR**：
- ACKERR=0 → AP 收到 → 问题在 RX 解析/auth response 识别；
- ACKERR=1 → AP 没收到 → TX 功率/速率/帧内容仍有问题。

---

# 信道修复验证（2026-12-11 16:3x）关键结论

## 结果（CANCEL_HW_SCAN + 切信道 + 单信道扫描兜底）
```
scan wait done: ring4=30 RXDATA=43
== CANCEL_HW_SCAN then set_channel ==
== CHANNEL_SWITCH ch=1 band=0 ==
[SNIFF] 总帧=16 beacon=3 来自目标=0     ← CANCEL 前为 0/16；现在有 beacon 了
→ 单信道扫描兜底 ch=1
[SNIFF] 总帧=14 beacon=6 来自目标=0
```
**CANCEL_HW_SCAN 有效**：beacon 从 0 → 3 → 6，说明射频开始真正落在目标信道。
但**仍未收到"目标 BSSID"的 beacon**，且 probe/auth 仍 ACKERR=1。

## 重要推论
- RX 能收到同信道其他 AP 的 beacon（说明信道与接收正常）；
- 但**任何 AP 都不回应我们的 probe**（ch1 有强信号 CampusWiFi 也不回）；
- TXS 显示 ACKERR=1 且 rate=0x28(idx=40，非法)。

### → 瓶颈已收敛为"TX 帧无法被 AP 解码"
最可能：TXWI 的固定速率字段未生效 / 速率非法 / 或 TX 帧 payload 未被硬件正确读取。
下一诊断：SNIFF 打印收到的 beacon 的 BSSID+SSID（确认落在哪个信道），并针对**强信号 AP(CampusWiFi)** 做 probe 响应测试。

---

# 测试目标不稳定 → 改用稳定 AP（2026-12-11 16:4x）

## 发现
最近一轮扫描**没有出现 `iQOO Neo7`**（手机热点时有时无/信道漂移），
工具回落到无关 AP(46:7c:d0:8e:30:26 ch6)，导致该轮 beacon=0，结果不可比。

## 决定
改用**长期稳定、信号强**的 `CampusWiFi`（ch1 校园 AP）作为 probe/auth 测试目标，
消除"手机热点时有时无"这个干扰变量。

## 现状（B 路线收敛结论）
| 环节 | 状态 |
|---|---|
| 固件下载/启动/读MAC/扫描/RX收帧 | ✅ |
| TX 执行(TXS 报告) | ✅ |
| 信道切换(需先 CANCEL_HW_SCAN) | ⚠️ 部分有效(beacon 0→3→6) |
| **TX 帧被 AP 接收(ACKERR)** | ❌ 始终 1(ACK_TIMEOUT) |
| probe/auth 响应 | ❌ 无 |

→ 瓶颈 = **TX 帧无法被 AP 解码**（速率/功率/帧内容）。这是 B 路线最后一层，属底层 TX 编码细节。

---

# ★ B 路线最后一道坎确诊：手动设信道不生效（只有固件扫描期间能收）（2026-12-11 17:0x）

## noscan 模式实测（跳过扫描，直接 ch1 + sniff + probe）
```
MODE: noscan
[noscan] 用默认 CampusWiFi BSSID ch=1
[diag] RFCR re-cleared: b0=0 b1=0
== CHANNEL_SWITCH ch=1 ==
[SNIFF] 总帧=2 beacon=0        ← 不扫描、直接设 ch1，也收不到 CampusWiFi 的 beacon
RFCR before/after: 0/0
[SNIFF] 总帧=1 beacon=0
probe-resp: 无
```

## 确诊
- **`CHANNEL_SWITCH(0x8ed)` 返回 rc=0 但不真正调谐射频**：无论扫描后还是完全不扫描，
  设到 ch1 都收不到 beacon（而 CampusWiFi 确实在 ch1）；
- **RX 只在固件自己驱动扫描（channel hopping）期间有效**；
- 因此：手动设信道 → 收不到任何帧 → 也发不到正确信道 → probe/auth 永远 ACKERR=1。

## 根因判断
MT7922 在 **STA idle 状态下需要完整的 band/phy bring-up**（`mt7921_mcu_set_chan_info` +
`set_rx_path` + `set_tx_streams` + band 配置 + 进入 connected/idle 状态）才会真正调谐；
仅发一条 CHANNEL_SWITCH 不够。这正是 HAL `mwx_newstate()` 状态机在做的事。

## 结论（B 路线终点）
B 路线已达成：固件下载/启动/读MAC/MAC寄存器/扫描(真实SSID)/RX收包(扫描期间)/TX执行(TXS)。
**无法达成**：手动调谐信道 + 关联，因为缺 HAL 的完整 newstate/band bring-up 状态机。
继续需要移植相当大的 MAC/PHY 状态机工作量。

---

# ★ B 路线终点确认（2026-12-11 17:3x）——RX 可收帧，但无法调到目标信道

## RX 环重填后实测（干净启动）
```
TARGET SSID 'CampusWiFi' -> 02:00:00:00:00:xx ch=1     ← 扫描确认在 ch1
scan wait done: ring4=26 RXDATA=110
[RXREFILL] all 256 desc returned, CPU_IDX=255, DIDX=110
[SNIFF ch] 总帧=21 beacon=0 ... DIDX 110→115          ← DIDX 前进=RX 在收帧
[SNIFF ch] 总帧=6  beacon=0 ... DIDX 121→121
probe-resp: 无   auth ACKERR 恒 1
```

## 结论（最终）
1. **RX 描述符耗尽假设证伪**：整环重填后 DIDX 仍前进(110→115→121)，说明 RX 通路正常在收帧；
2. **但收到的 21+6 帧里 0 个 beacon**，而 CampusWiFi 明确在 ch1 → **射频没有被 CHANNEL_SWITCH 调到 ch1**；
3. TX 也因此发在错误信道 → `ACKERR=1`(ACK_TIMEOUT)。

## B 路线最终技术结论
- MT7922 在 **STA idle 态**下，`MCU_EXT_CMD_CHANNEL_SWITCH(0x8ed)` 虽返回 ACK(rc=0)，
  **但不真正调谐射频**；RX/TX 只在**固件自己驱动扫描(channel hopping)**期间有效。
- 要真正调谐，需要 HAL `mwx_newstate()` 里 **band/phy 完整 bring-up**
  （mt7921_set_channel 前后的 state 上下文、band enable、bss_pm 等），
  这等价于移植驱动状态机的一大块。

## B 路线成就清单（全部已验证）
✅ 桥绑定/BAR0/DMA/环；✅ 完整固件下载(1.16MB 全ACK)；✅ 启动 N9=0x3；✅ 读 MAC；
✅ MAC 寄存器/通道域/EFUSE；✅ 扫描并解析真实 SSID/BSSID/信道；✅ RX 收帧(含环重填)；
✅ TX 通路(TXWI+TXS 状态报告)；✅ MAC_INIT_CTRL/txpower/EDCA/SNIFFER/BSS/RLM/STA_REC 全部 rc=0。
❌ 手动调谐信道 → 关联/WPA2/数据面 因此无法继续。

---

# ⚠️ 引导问题的真正原因（2026-12-11 17:3x）：EFI 里残留"引用了已删除的 AppleSunrise.kext"

## 根因
之前为腾出 EFI 空间，删除了 `EFI/OC/Kexts/AppleSunrise.kext`（Apple 实验残留），
但 **config.plist 的 `Kernel.Add` 里仍保留其条目** →
OpenCore 启动时引用了一个**不存在的 kext** → 引导不稳定/失败。

## 修复
1. 从 `Kernel.Add` 移除 `AppleSunrise.kext` 条目（50 → 49 项）；
2. 备份 `config.plist.bak-rmSunrise-1211-173434`；
3. 校验：`plutil` OK；**所有被引用的 kext 均存在（无缺失）**；仅 `RTW89BridgeMtk` 启用。

## 结论
此前的"引导改坏"是我删 kext 时留下悬空引用所致，现已修好。

---

# B 路线最终状态（2026-12-11 20:1x）——RX 已通，TX 恒 ACK_TIMEOUT 为止步点

## 本轮修正的重大误判
加了 `DMA_DONE(bit31)` 校验后，确认 **RX 数据环一直在正常收帧**：
```
DUMP ctrl=0xc0540000(bit31=1) L=84  ← 真帧
[SNIFF] 总帧=49  DIDX 213→246        ← 持续收帧
```
之前"0 beacon / 信道没调"是**读到了未填充的陈旧描述符**(ctrl=0x48000000,DMA_DONE=0,len=2048)。
**→ 射频调谐与接收其实是好的。**

## 唯一且顽固的剩余问题：TX 全部 ACK_TIMEOUT
- 所有 TX（probe 广播 / auth 单播）TXS 恒为 `ACKERR=1`（`MT_TXS0_ACK_TIMEOUT` bit16）；
- 已排除：
  - ❌ TXWI 字段（与 mt76 `mt76_connac2_mac_write_txwi` 逐字段一致）
  - ❌ TX 使能（GLO.TX_DMA_EN=1，TX prefetch 已 PF(0x140,4)）
  - ❌ wcid/rate 组合（0/1/19 × CCK/OFDM 全试）
  - ❌ D-cache 一致性（`__builtin___clear_cache` 清理后仍 ACKERR=1）
  - ❌ 目标 AP 不在场（改用"实收 AP"作目标，仍 ACKERR=1）
  - ❌ WTBL(hdr_trans)/MAC_INIT_CTRL/txpower（命令均被固件接受）

## 结论
B 路线能力边界：
✅ 固件下载/启动/读MAC/MAC寄存器/扫描(真实SSID)/**RX 收帧(已确认正常)**/TX 执行(有 TXS)
❌ TX 帧不被 AP ACK（帧未真正有效上空气或功率/PHY 未就绪）—— 需更底层的 MAC/PHY/firmware 级调试。

## 说明：为何无法再靠"猜"推进
TX 侧的可控变量已全部试遍；剩下的在固件/PHY 内部（发射功率校准、band/phy enable 时序、
或 bridge 的 TX DMA 通道语义）。没有可观测手段（抓包/固件日志）时，继续只能盲试。

---

# 2026-12-11 21:0x 深度诊断：RX 帧流向彻底搞清

## 结论 1：WA 环(0xd4540) 只有固件事件，没有普通 RX 数据帧
实测 WA 环里非扫描事件全部是 `ptype=7`（RX_EVENT）、57 字节，内容解码为:
```
;PC log(26)=0x800462  /  ;PC log(27)=0x80057A ...
```
即**固件调试日志事件**。没有 probe/auth response。
（之前日志里 `[auth-resp-WA] FOUND@37 fc=b028` 是**误报**：在固件日志帧内任意偏移
命中了 `b0` 字节，a1/a2 是垃圾地址、fc1=0x28 非法。）

## 结论 2：RX 数据环(0xd4520) 只出 66/84 字节的状态帧
逐字节拆解：
```
字节0-3 : 42 00 00 10   (RXD0 低14位=0x42=66 => 帧长 66)
字节4-7 : ff 3b 00 88   (RXD1)
字节24-39: 全 0
字节40+ : 09 00 04 01 <随机8字节> (递增计数器+尾部)
```
=> 这些是**极小的帧（66/84B）**，不是 beacon(100~300B)/auth resp。
也可能是 **ACK 或空数据帧**（空中确实有东西，但都是短帧）。

## 结论 3：真实 beacon 只在"扫描事件"里出现
扫描时 WA 环的 418 字节帧 = **扫描结果事件**（固件把收到的 beacon 打包进事件）。
普通状态下 firmware 不再向主机投递 802.11 帧。

## 最终判断
- 用户态当前**能收到**：固件事件 + 扫描结果（内含 beacon）。
- **收不到**：普通 802.11 数据/管理帧（auth/assoc response 属于此类）。
- 原因：MT7922 在**未关联（STA 未建立）**时，固件不把入站数据帧交给主机；
  而建立关联又需要先看到 auth/assoc response —— 鸡生蛋问题。
- HAL 原生驱动能过这一关，是因为它有**完整 net80211 状态机 + 固件在关联态的行为**。

## 接下来唯二有意义的做法
1. **空口抓包（必须外部硬件）**：确认 TX 帧是否上空气、AP 是否回。
   —— 这是唯一能打破"看不到 AX/RX"僵局的客观手段。
2. **回 A 路线**（原生 kext）：它有完整状态机，只需解决"开机稳定性 + 异步化"，
   修好后 Wi-Fi 可直接可用（比在用户态重建整套状态机更现实）。

---

# 2026-12-11 21:4x 结论更新（含 26 参照日志）

## 来自 macOS 26 的黄金参照（diag26-1211-2117.txt）
26 上 Wi-Fi 正常工作的驱动是 **com.nullmoth.AirportMtkWlan v0.4.93**（我们 EFI 里的 AirportMtkWlan.kext），
完整跑通：auth → assoc → RUN，VHT80/HE，MAC 00:41:0e:9f:94:f5。
工作 TXWI（assoc req）：`0600009e 80026001 80002000 10007800 00000000 00000001 004b0004 00000000`
→ w5=1(PID=1,无TX_STATUS_HOST)、w7=0。B 路线已照此对齐。

## RX 解析修正
RX 数据环帧的 802.11 起点实测多为 **offset 56**（与 WA 扫描帧一致），但**不同帧 RXD 长度可变**
（有 56 的、也有其它偏移的），需按 rxd1 的 GROUP 位精确计算 num_rxd。

## 当前 B 路线客观状态
- RX：能收到真实帧（QoS data 等，addr 可读，说明信道/接收正常）；
- 但从未观测到 beacon(0x80)/probe-resp(0x50)/auth-resp(0xb0)；
- TX：描述符被消费、TXS 显示排队成功，但单播 ACK_TIMEOUT；
- 无法确认帧是否真正上空气（缺空口抓包）。

## 结论
B 路线（用户态+桥）能到"扫描/收帧/TX提交"，但"TX 上空气 + 关联"这一关在无抓包硬件时无法继续确认。
**更现实的两条路**：(1) 26 上用 nullmoth kext（已可用）；(2) 修 27 原生 kext 的开机挂起（gate 二分已定位到 begin_scan 之后）。

---

# 2026-12-11 21:5x 最终判据（定向 Probe + 帧列表）

## 实测（干净启动，目标 CampusWiFi ch1）
发送：广播 probe + **定向 probe(SSID=CampusWiFi)**；随后列出 RX 数据环收到的帧：

```
fc=0842 ty=2 st=00 a1=33:33:ff:f3:ee:f6 a2=92:f0:52:1e:9a:6e a3=92:f0:52:1e:9a:6e len=176
fc=0842 ... (同 AP 的加密数据帧)
fc=1422/e479/047b ... (control 类)
大量 (非802.11) L=66/72 dw0=10000042/48
```

**关键：没有任何 `fc=50xx`(probe response)、`fc=80xx`(beacon)、`fc=b0xx`(auth)。**

## 结论（B 路线定论）
- **RX 正常且是"混杂"模式**：能收到 AP 发给其他客户端的加密数据帧（addr 可读）→
  说明射频在正确信道、接收链路正常；
- **TX 未上空气**：广播 + 定向 probe 均无任何 AP 回应；
- 结合 TXS 仅 ACK_TIMEOUT、QUEUE_TO=0：**帧进入发送队列并由硬件"发出"，但 AP 收不到/无法解码**。

→ 这是 MT7922 在"未关联"状态下的固件/PHY 行为，用户态（桥）方式无法绕过。
   26 上的成功是内核 kext（完整 net80211 状态机）实现的。

## B 路线最终结论
可达成：桥/BAR/DMA/固件下载/启动/读MAC/寄存器/扫描/混杂收帧/TX 提交。
无法达成：让 TX 帧被 AP 接收 → 因此无法关联/WPA2/上网。

---

# 2026-12-11 22:0x 审核发现：桥 dmaAlloc 返回 0xE00002BD=kIOReturnNoMemory

## 现象
干净启动后工具在 `dmalloc 0x100000`(1MB, WA环) 失败：0xE00002BD = **kIOReturnNoMemory**。
之前的 4×4KB + 8KB 小分配都成功 → 说明不是完全没内存，而是 1MB 分配失败（碎片/上限/被占用）。

## 可能原因
1. 我们把 27 的 AppleSunriseWlan.dext 换成了 26 版，kernelmanagerd "realize" 该 dext 时可能占用了
   IOKit/PCI 资源，影响桥的 DMA 分配 → 已**恢复 27 原版 dext**（arm64e，已签名）以排除；
2. 桥 DMA 堆碎片/上限。

## 待验证
重启后重跑；若仍 NoMemory，则把 WA 环从 512 降到 256(512KB) 并分块分配。

---

# 2026-12-11 22:2x 严格审核后的硬事实（去伪）

## 复核方法
对每条"FOUND"逐一验证 frame control 与地址；对 RX 帧列表逐帧分类。

## 硬事实
1. **"probe/auth response FOUND" 全部是假阳性**：
   - fc=5066 / b05f / b09c 等，fc1 均带 ToDS/FromDS/Protected 等非法位，或地址为垃圾。
2. **RX 确实在收真实帧**：帧列表里出现 `fc=0802`（QoS 数据），
   `a2=02:00:00:00:00:xx`（CampusWiFi 在 ch1 的 AP），len=130~431，a1=广播/组播。
   → 证明：**射频在正确信道(1)、接收链路正常，能收到该 AP 的真实下行数据帧**。
3. **TX 每帧都有完成通知**（ptype=6 NOTIFY 计数与 TX 次数一致）→ 硬件处理了每帧。
4. **从未收到任何 AP 对我们的 probe/auth 的回应**（严格校验后）。

## 结论（可信）
> RX + 信道 + 接收：**正常**。
> TX：帧被硬件"发出"（有完成通知），但 **AP 收不到/不回**。
> 用户态(桥)能做的参数（TXWI/使能/wcid/速率/功率命令/信道/定向/缓存）已尽试，仍不通。
> 这是 MT7922 固件/PHY 在"未关联"态的发射行为，用户态无法突破。

## 可行的真正解法
- **A：修 27 原生 kext 的开机挂起**（0.4.93 在 26 已验证可用；gate 已定位到 begin_scan 之后）。
- **B：日常用 26**（Wi-Fi 确定可用）。

---

# 2026-12-11 22:1x 对照"小螃蟹"(Realtek) 驱动实现

## 反汇编 /Library/NullMoth/wifi/rtw89d（带符号）
1. **桥 ABI 完全一致**：原始 `RTW89Bridge.kext` 的 externalMethod 选择子同样是 **0–7 + 0x100/0x101**，
   与我们反汇编的 RTW89BridgeMtk 一致 → **没有额外的 TX kick / DMA sync 选择子**。
2. **TX kick**：`__rtw89_pci_tx_kick_off` = 读环结构的两个 u32，然后
   `rtw89_write16(reg=idx_reg, val=ring_index&0xffff)` —— **就是写一个 16 位门铃索引**。
   与我们写 MT_DMA_CPU_IDX(32位) 本质相同（只是 16/32 位与寄存器不同）。
3. **HCI DMA TX 使能**：`rtw89_mac_ctrl_hci_dma_tx` 只是 `write32_set/clr` 一个 DMA 控制位。
4. **GLO/EXT_CTRL**：我们已逐位比对，我们的 `MT_WFDMA0_GLO_CFG` 掩码与 HAL
   `mt7921_dma_enable` 的 set 位**完全一致**（TX_WB_DDONE/FIFO_LITTLE_ENDIAN/CLK_GAT_DIS/
   OMIT_TX_INFO/DMA_SIZE(3)/FIFO_DIS_CHECK/RX_WB_DDONE/CSR_DISP/OMIT_RX_INFO_PFET2 + TX/RX_DMA_EN）。

## 结论
**"小螃蟹"驱动做的事和我们完全一样**：桥只提供 BAR+DMA；TX=写门铃；DMA/GLO 配置一致。
**没有可借鉴的隐藏技巧**。它能成是因为它是**内核驱动**（真正的 bus_dmamem 一致内存 + 完整芯片初始化），
不是桥给了特殊能力。

→ 再次印证：B 路线（用户态+桥）的 TX 上空气问题，卡在"CPU→设备 DMA 缓冲一致性/未关联态固件行为"，
无桥级同步 API 可用，用户态无法修复。

---

# A 路线（原生 kext）27 开机挂起：二分 + NVRAM 面包屑 + 代码审查 汇总（2026-12-12 00:3x）

## 二分结果（干净、单 kext、自动定位 EFI）
```
gate=43 ✅ → 49 ✅ → 50 ❌ → 62 ❌ → 60 ❌ → 66 ❌ → 72 ❌ → 70 ❌
```
→ 挂点在 `mwx_init`→`mwx_preinit` 后半段（init_hardware 之后：deep_sleep(1) / 通道表 / drv_pmctrl 之间）。

## NVRAM 面包屑
- NVRAM 写入方式可行（读到 `mtk-mark`），但**只稳定记录到早期**：最近一次仍为
  `adm:prep-dir rv=0`（DMA alloc 的 prepare 成功返回后）。后续阶段可能因 NVRAM 写不稳定未留存。

## 代码审查：这个 27 移植本身已内建多处"macOS 27 DMA 已知故障"的临时规避
- compat.cpp:224 `bus_dmamap_create` 建 cursor 会**死锁**（已改为惰性/不建）
- compat.cpp:255/357 `inTaskWithPhysicalMask` 在 27 被忽略 → 物理地址落在 >4GB，32位基址寄存器无法编程
- compat.cpp:305 `IOBufferMemoryDescriptor::prepare()` 在 27 **死锁**（mode 1/2 处理）
- compat.cpp:694 27 每次只回一页，需手工合并连续段
- MtkMwx.cpp:234 "prepare() 在 27 卡死"
- MtkMwx.cpp:6022 27 改变了 IOBufferMemoryDescriptor 的返回

→ 结论：**27 的 IOKit DMA 层与 26 有实质不兼容**，现有移植用一堆 workaround 硬撑，
真正跑通需要在 DMA 层做系统性适配，属较大工程；不是一两行能修好。

## 当前处置
EFI 已恢复**安全配置**（所有 WiFi kext 关闭），可正常开机。备份齐全。

---

# B 路线 Q_IDX 0..3 扫描（2026-12-12 00:4x）——四档全部 ACK_TIMEOUT

```
QIDX=0/1/2/3 各发定向 probe(SSID=CampusWiFi)：
  全部 TXS: BA_ERR=0 TXOP_TO=0 QUEUE_TO=0 RTS_TO=0 ACK_TO=1   (txs0=00010028)
  全部 无 probe response
```
- TXS 的 rate 字段恒为 0x28(idx=40)，与我们 w6 设定(rate=0)不符 → 硬件未采用我们设定的速率；
- 换 Q_IDX 无效。

## 结论
B 路线 TX 侧已无未试的可控变量（TXWI/使能/wcid/rate/Q_IDX/缓存/功率命令/信道/定向/目标全部试过）。
TX 帧被硬件"完成"但 AP 收不到，属固件/PHY 未关联态行为，用户态（桥）无法突破。

---

# 「小螃蟹」(Realtek) 到底怎么做到能用的 —— 三层架构拆解（2026-12-12 01:0x）

反汇编 /Library/Extensions 下 RTW89 三件套：

## 1) RTW89Bridge.kext（内核）
- IOProviderClass = IOPCIDevice；提供**内核态 API**：
  `dmaAlloc(size,&idx,&phys,&len)` / `dmaFree` / `busLead` / `cfgRead` / `cfgWrite` /
  `irqArm` / `irqWait` / `memoryFor(type)`（type0=BAR）/ `info` / `publishMac`
- 即：**PCI config + BAR 内存 + 连续 DMA 分配 + MSI** 全部由它在内核侧完成。
- （我们对它打过补丁以匹配 MT7922 14c3:0616、并把 BAR 映射从 0x18→0x10。）

## 2) RTW89Wifi.kext（内核，关键！）
- Info.plist：`IOProviderClass = RTW89Bridge`，`IOClass = RTW89Wifi`（IO80211Controller 子类）
- 依赖：IO80211Family / IONetworkingFamily / IOSkywalkFamily（完整接 macOS 网络栈）
- 关键方法：`RTW89Wifi::txPop(IOExternalMethodArguments*)` / `rxPush(...)` / `rxDeliverEvent`
  → 它在**内核**里做 IO80211 控制器与队列，并通过 `txPop/rxPush` 与**用户态交换数据包**。
- 它**不做芯片 MMIO**（没有 RTW89Bridge 符号依赖），只做网络栈集成与包队列。

## 3) rtw89d（用户态守护）
- 真正的**芯片驱动逻辑**：固件下载、PHY/RF、TX/RX 环、描述符、门铃。
- 通过桥的 user client（选择子 0–7 + 0x100/0x101，和我们逆向的一致）操作 BAR/DMA/中断。
- TX kick：`__rtw89_pci_tx_kick_off` → `rtw89_write16(ring_idx_reg, index)`（16 位门铃）。
- Realtek 有 **TX WD ring + TX BD ring** 两级（`rtw89_pci_alloc_tx_wd_ring`/`txch_addrs`）。

## 结论（对 MT7922 的意义）
- **小螃蟹的 TX/RX 数据面其实也在用户态(rtw89d)、走同一个桥** —— 说明 B 路线（用户态+桥）架构上是对的；
- 它和我们的差别是**芯片相关**：Realtek 用 WD/BD 两级环 + 16 位门铃，且**RTW89Wifi 内核 kext 负责把 IO80211 的关联状态接进来**；
- **MT7922 缺的正是"内核侧 IO80211 关联集成"**：没有它，固件始终在"未关联"态，TX 不上空气。

## 由此得到的新可行方案（A-bridge）
写一个 **MT7922 内核 kext，IOProviderClass = RTW89Bridge**（复用我们已有的 MtkMwx HAL 逻辑）：
- BAR/DMA/中断全部走**桥的内核 API**（桥的 dmaAlloc 在 27 上是可用的，避开我们直连 PCI 时
  `IOBufferMemoryDescriptor` 在 27 的崩溃）；
- 同时它是 **IO80211Controller**，具备关联状态集成（补齐 MT7922 缺的那块）。
→ 相当于"把小螃蟹的 RTW89Wifi 换成 MTK 版"，这是目前最有据可依、最可能真正可用的路径。

---

# 2026-12-12 15:2x 回到 B 路线：环境清理与配置

## 现状核查
- 启动 EFI = disk1s4（314.6MB，74MiB 空闲），config.plist 校验 OK，47→48 条 Kernel.Add。
- 之前加载的 `com.nullmoth.RTW89Bridge` / `com.nullmoth.RTW89Wifi` 来自
  **/Library/Extensions**（小螃蟹驱动，原版，只匹配 0x892210ec），本机无 Realtek 卡 → 只有 kext 载入、无实例。
- `AirportMtkWlan.kext`(0.4.93) 在 config 里 Enabled，但 **MaxKernel=25.99.99**，
  在 macOS 27(Darwin 26) 上不会注入 → 这是"开着却没加载、也能正常开机"的原因。

## 关键冲突：类名重复
- 补丁桥 `RTW89BridgeMtk.kext` 与 L/E 原版桥**都定义 OS 类 `RTW89Bridge`**，
  两者共存会导致后加载者失败（duplicate class）。

## 已做处置（可回退）
1. 把 `/Library/Extensions/RTW89Bridge.kext`、`RTW89Wifi.kext` 备份并移出
   → `/Volumes/27-备份/L-E-RTW89-1212-1524/`；
2. `kmutil install -R / --update-all` 重建 KC（bless 警告无害）；
3. EFI 内新增并启用 `RTW89BridgeMtk.kext`（bundle `com.nullmoth.RTW89BridgeMtk`，
   IOMatchCategory 独立，IOPCIMatch=0x061614c3），MinKernel/MaxKernel 均为空（全版本）；
4. 备份 config 到 `/Volumes/27-备份/EFI-change-1212-1524/`；
5. 校验：plutil OK、启用但缺失 kext = 无。

## 下一步（重启后）
- 确认 `RTW89Bridge` 实例挂到 `pci14c3,616`（ioreg 里 RTW89Bridge 节点存在）；
- 用 `/tmp/rtwbdlload`（arm64，已重编）继续 B 路线测试。

---

# 2026-12-12 15:3x B 路线重跑（补丁桥已正常匹配）

## 桥状态（ioreg）
```
RTW89Bridge <class RTW89Bridge>  com.nullmoth.RTW89BridgeMtk
  IOPCIMatch = "0x061614c3"   IOMatchedAtBoot = Yes
  rtwb-version = 1.0.2-park   rtwb-abi = 2
  rtwb-bar2-length = 1048576  rtwb-msi-index = 0
  rtww-state = "waiting for the radio's address"
```
→ 补丁桥成功绑定到 MT7922（14c3:0616）。L/E 里的小螃蟹 kext 已移出。

## 干净启动的一次运行（b2_1）结果
- 固件下载 OK、N9_RDY=1、MAC=00:41:0e:9f:94:f5、扫描到 `CampusWiFi -> 02:00:00:00:00:xx ch=1`
- **sta_rec+wtbl rc=-1**（UNI 命令无响应）
- AUTH 发出去后 TXS 恒为 `ACK_TO=1`（无 ACK）
- RX 帧列表几乎空（DIDX 104→104）

## 关键推断
`STA_REC_UPDATE` 从未真正成功（早期显示的 rc=0 是读了未置 DMA_DONE 的陈旧槽造成的假成功）。
→ 固件里没有该 peer 的 WTBL 表项 → 发出的管理帧被固件丢弃 → 永远收不到 AP 的 ACK。
这解释了"TX 有完成通知但 AP 从不回应"的全部现象。

## 本轮新增诊断
- `wa_peek()`：非破坏性打印 WA 环接下来 10 个槽的 done/ctrl/ptype/w0/w1；
  在 drain_ack 失败时自动调用 → 可确认 MCU 是否真的回了命令响应、以什么 ptype 回。
- 管理帧匹配收紧为 `fc1 == 0`（彻底消除 b09c/b05f/5066 这类假阳性）。

## 注意
一次启动只能跑一次固件下载；被中断的那次会让设备处于坏状态，
后续运行出现"ring4 didx 恒 0、所有命令 rc=-1"→ 必须重启后才有效。

---

# 2026-12-12 16:2x TX 参数矩阵（36 组合）——全部失败

## 本轮前置修复（都已生效）
- ring4 游标重同步：`CHANNEL_SWITCH` 后固件把索引复位为 0，我们 rd4=25 → 一直读空槽。
  修复后 `sta_rec` 拿到真实应答：`ack ring4 slot=68 ctrl=0xc0390000 len=57`，`rc=0`。
- 关联前顺序修正：`bss_connect` + `bss_rlm` 提到 auth 之前 → 两个命令均 `rc=0`。
- `wa_scan_for` 对 auth/assoc 响应校验 `a1 == 本机 MAC`，假阳性全部消除。

## 矩阵实验（一次启动内跑完）
```
wcid ∈ {1,0,19} × qidx ∈ {0,1,2,3} × rate ∈ {0x0,0x4b,0x100}  共 36 组
每组：发定向 probe(SSID) → 读 TXS → 查是否有 probe response
结果：36/36 probe-resp=no，命中 0
```

## 硬件侧证据
- 命令环：`[uni-txd] ... fetched=YES(1ms)`，4/4 命令被固件取走；
- 数据环：TX 描述符被消费（`TX done=1`），且产生 TXS；
- TXS 恒为 `ACK_TO=1`（其余 BA_ERR/TXOP_TO/QUEUE_TO/RTS_TO 全 0）。

→ 帧确实交给了 MAC，MAC 也认为"已发送但没收到 ACK"，但 AP 从不回应任何帧（含 probe）。

## 已排除
TXWI 全部字段、wcid、Q_IDX、rate、TX 功率表（与 HAL `build_sku` 逐字节等价）、
eeprom（EE_MODE_EFUSE/EE_FORMAT_WHOLE 与 HAL 相同）、BSS/STA/WTBL、信道、DMA/GLO、缓存。

## 结论
B 路线（用户态+桥）在"参数层面"已经穷尽，无法让帧真正上空气。
剩余差异只可能在 RF/PHY 或固件内部状态（内核驱动才有的初始化），用户态无法触达。

---

# 2026-12-12 18:2x B 路线终局判定（26 vs 27 差分实验结果）

## 差分实验（同一工具、同一固件、同一张卡）
| 指标 | macOS 26（原生 kext 可用） | macOS 27 |
|---|---|---|
| 固件下载/启动 | ✅ | ✅ |
| 读 MAC | ✅ 00:41:0e:9f:94:f5 | ✅ 同 |
| 扫描到目标 SSID | ✅ | ✅ |
| STA_REC / BSS_CONNECT | rc=0 | rc=0 |
| TXS `ACK_TO=1` | 40/40 | 4/4 |
| 36 组参数矩阵命中 | **0** | **0** |

→ **在"能用"的系统上，用户态方案同样发不出可被接收的帧** ⇒ 不是系统差异，是**用户态初始化不完整**。

## 静态比对（与 HAL 源码逐项核对，均已一致）
- `chan_info` 结构（76B）字段/顺序与 HAL 完全相同
- mac_init：MDP_DCR0/DCR1、WTBL_UPDATE 20 项循环、TMAC_CTCR0(双band)、
  MIB_SCR1、WTBLOFF_TOP_RSCR、DMA_DCR0 —— 工具均已实现
- txpower 表与 HAL `mt7921_mcu_build_sku()` 等价（全 0x28=20dBm）
- eeprom 命令与 HAL 相同（EE_MODE_EFUSE=0 / EE_FORMAT_WHOLE=1）
- TXWI 与 26 工作驱动逐字节一致（w0/w1/w2/w3/w5/w6/w7）

## 结论
B 路线（用户态+桥）在**可静态验证的所有环节**都已与内核驱动一致，但空口仍不辐射。
缺失的部分无法从源码比对得出，且没有空口抓包/PHY 调试手段 → **继续盲试的期望收益极低**。

## 附：26 上无法加载我们 kext 的原因（记录备查）
0.6.43 是 27 目标构建，引用 27 才有的私有符号（vm_kernel_slide、thread_call_cancel_wait、
kernel_map、vm_protect、OSKext::*）。26 内核不导出这些 → kmutil load 必然失败。
已尝试并解决：弱引用检测、PC 相对绑定(type3)、私有符号（改为桩），最终仍受限于 27 专有符号。
