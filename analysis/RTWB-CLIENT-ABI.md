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
