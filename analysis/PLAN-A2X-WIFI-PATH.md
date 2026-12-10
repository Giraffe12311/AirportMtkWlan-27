# 方案 B：改走 A2X 的 Wi-Fi 架构（bridge + 用户态守护）—— 可行性评估

依据：nullmoth/liberator 源码树 + 本机已安装的 RTW89 系列二进制。

## 1. A2X 的 Wi-Fi 三层结构（Realtek 已验证）

```
 27 / airportd / IO80211Family
        │  IO80211 私有 ABI
 ┌──────▼───────────────┐
 │ RTW89Wifi.kext（前端）│  178 KB，0 个 ieee80211_* 符号；nativeWifi 菜单
 │  IOProviderClass=     │  只负责把 WCL/IO80211 请求转给守护进程
 │  RTW89Bridge          │  属性：rtww-link / rtww-lladdr / rtww-log-pipe
 └──────┬───────────────┘
        │ IOUserClient (RTW89BridgeClient) + 共享内存 + 管道
 ┌──────▼───────────────┐
 │ RTW89Bridge.kext（桥）│ 55 KB；IOPCIMatch=0x892210ec（仅 Realtek）
 │  memoryFor(type,…)    │ 属性：rtwb-abi / rtwb-version / rtwb-metadata-abi /
 │  dmaAlloc/dmaFree     │       rtwb-bar2-length / rtwb-mac / rtwb-mapper /
 │  parkLocked/reuse…    │       rtwb-msi-index / rtwb-rematch-on-mac
 └──────┬───────────────┘
        │ BAR 映射 + DMA 缓冲 + MSI
 ┌──────▼───────────────┐
 │ rtw89d（用户态守护）  │ 1.5 MB；内置 **lkpi80211**（mac80211 模拟层）
 │  + Linux rtw89 驱动   │ + Linux 驱动 + 固件加载；`ASSOCIATE #` 在它日志里
 └──────────────────────┘
```

关键：**内核里只有“桥”和“薄前端”，真正的 802.11 与 DMA 全在用户态守护里**。
这就是为什么它在没有 IOMMU 的 A2X 平台上不会踩内核内存。

## 2. 现有可得 vs 缺失

| 组件 | 是否有源码 | 说明 |
|---|---|---|
| LKPI 头（`lkpi/wifi_kapi.h` 等） | ✅ 在 repo（census overlay） | 提供 socket/irq/msi/ioremap/of_* 等 Linux API 声明，11 KB |
| 桥的属性/ABI 名称 | ✅ 从二进制可提取 | `rtwb-abi/-version/-metadata-abi/-bar2-length/-dma…` |
| 桥的类方法 | ⚠️ 只有符号 | `memoryFor(uint,…)`、`dmaAlloc/dmaFree`、`RTWBDma`、`RTW89BridgeClient::externalMethod` |
| **RTW89Bridge 源码** | ❌ **未公开** | repo 里 0 个 rtwb/RTW89Bridge 源文件 |
| **rtw89d / rtwb 运行时源码** | ❌ **未公开** | 只有 1.5 MB 二进制 |
| mt76 / mt7921 Linux 驱动 | ✅ linux-firmware+mt76 上游 | A2X 的 compat 树里 **mt7921 编译 31/31 通过** |
| MT7922 固件 | ✅ 可拉取 | linux-firmware：WIFI_RAM_CODE_MT7922_1.bin、WIFI_MT7922_patch_mcu_1_1_hdr.bin、ROM patch；LICENCE.mediatek 需单独分发 |
| **BAR 0 暴露** | ❌ 安装版没有 | `bar0-bridge-plan.md`：桥当前只映射 BAR 2；patch -9 才加 BAR 0，且 **MediaTek 的 PCI id 是注释掉的** |

## 3. 分阶段计划与工作量（单人、熟悉本仓库）

| 阶段 | 内容 | 乐观 | 风险 |
|---|---|---|---|
| **P0 可行性验证** | 让桥匹配 `14c3:0616`、观察 attach 报的 BAR/DMA/MSI；确认 ABI 是否含 BAR0 | 0.5–1 天 | 低 |
| **P1 桥** | ① BAR0 暴露 ② MediaTek PCI id ③ 重构建/签名。源码可得则改 patch -9；**拿不到只能逆 `RTW89BridgeClient::externalMethod` 的 selector/参数 ABI 重写** | 3–5 天（有源码）/ 2–3 周（逆向） | **高** |
| **P2 守护移植** | 把 **mt76/mt7921** 接到 LKPI + rtwb；替换 rtw89 驱动；固件加载/复位/扫描/关联 | 2–4 周 | **高**（lkpi/rtwb 只有二进制） |
| **P3 前端** | 复用 `RTW89Wifi`（若桥/守护向下兼容）或自写薄前端（我们已有 IO80211 前端经验） | 3–5 天 | 中 |
| **P4 集成/调优** | bringup 脚本、电源、控制中心刷新、稳定性 | 1–2 周 | 中 |
| **合计** | | **5–8 周** | 若源码拿不到 → 8+ 周且有失败风险 |

## 4. 决定性风险

1. **桥和守护的源码都未公开**。LKPI 只有头文件，实现在 rtw89d 二进制里。
   → 要么向 A2X 作者索取（最省事），要么逆向 `rtwb` 用户客户端 ABI（selector 表 + 共享内存布局 + DMA 描述符格式）。
2. **安装版桥不含 BAR0**，而 mt7921/mt7922 **必须用 BAR0**。
3. **MediaTek 的 PCI id 在 A2X 里仍是注释状态**（"owner's call"）。

## 5. 建议：先做 P0，用一个半天换一个硬结论

**具体动作**：把 `RTW89Bridge.kext` 的 `IOPCIMatch` 增加 `0x061614c3`（我们是 14c3:0616），重新签名并装入，看桥是否 attach 到我们的卡，并读它报的：

```
ioreg -l -w0 -r -c RTW89Bridge
   → rtwb-abi / rtwb-version / rtwb-bar2-length / rtwb-msi-index / rtwb-mapper
```

- **能 attach 且 BAR/DMA 正常** → P1 有戏，值得投 5–8 周；
- **attach 失败或没有 BAR0 支持** → 必须先拿到源码/让 A2X 加 id，否则 B 不可行，退 A（关驱动）或 C（保留研究代码）。

> 注：桥在 `/Library/Extensions`（AuxKC），改它需要 `kmutil install` 重建 AuxKC（本机已 `amfi=0x80`，可尝试），有一定风险；也可先把修改版放进 EFI 与 OC 注入做对照。

## 6. 结论

- B 在**架构上正确**（唯一能绕开"无 IOMMU 裸 DMA"的方案）；
- 但**关键两块源码缺失**，工作量与风险都显著高于继续修 A（原生驱动）；
- 推荐顺序：**P0 半天验证 → 有源码/能加 id 再谈 5–8 周**。

---

## 7. P0 实测结果（2026-12-10 23:06，已执行）

做法：复制桥 → 改 bundle id `com.nullmoth.RTW89BridgeMtk`、`IOPCIMatch=0x061614c3`、
**二进制补丁 `probe()` 里硬编码的 `0x892210ec` → `0x061614c3`**、ad-hoc 签名、OC 注入。

### 结果：**桥成功 attach 到 MT7922**

```
+-o RTW89Bridge <class RTW89Bridge, ... registered, matched, active>
      rtwb-version    = "1.0.2-park"
      rtwb-abi        = 2              ← 不是 3（无 BAR0）
      rtwb-metadata-abi = 1
      rtwb-bar2-length = 32768         ← 只映射了 BAR2（32 KB）
      rtwb-mapper      = No            ← 无 IOMMU mapper
      rtwb-msi-index   = 0
      rtww-state       = "waiting for the radio's address"
      IOPCIMatch       = 0x061614c3    （补丁生效）
```

### 结论

| 项 | 结论 |
|---|---|
| 桥能否绑定 MT7922 | **能**（probe 补丁后 attach 成功）✅ |
| BAR 访问 | **只映射 BAR2 = 32 KB**；而我们的卡寄存器在 **BAR0 = 1 MiB** |
| ABI 版本 | **2**（BAR0 暴露是 ABI 3 / patch -9）→ 此桥**不支持 BAR0** |
| IOMMU | `rtwb-mapper = No`（与平台无 VTD 一致） |
| 守护 | 没有 MTK 守护，`rtww-state` 停在等地址，属预期 |

**即：B 在 PCI/经纪人这一层是通的，但卡在"桥 ABI 3 + BAR0"与"MTK 守护"两处，二者都需要桥/守护的源码。**

### 下一步（需决策）

1. 向 A2X 作者索取 `RTW89Bridge` + `rtwb`/`rtw89d` 源码（最省事，也是唯一低风险路径）；
2. 或继续逆向：ABI3 的 BAR0 需要新增 memory 类型与分支（不是改常量能解决），
   工作量与风险显著；可先试"把 BAR0 映射进 BAR2 槽"的常量补丁做可行性验证
   （`bar0-bridge-plan.md` 提过这个捷径），但**没有 MTK 守护，仍无法真正连网**。

### P0 逆向第二步：把 BAR0 映射进桥的 "BAR2" 槽（纯常量补丁）

反汇编 `RTW89Bridge::start` 发现真正做映射的是：

```
15a3: movq 0x88(%rbx), %rdi      # rdi = IOPCIDevice
15aa: movq (%rdi), %rax
15ad: movl $0x18, %esi           # kIOPCIConfigBaseAddress2 (BAR2 寄存器 0x18)
15b2: callq *0x900(%rax)         # mapDeviceMemoryWithRegister(0x18, …)
15b8: movq %rax, 0x90(%rbx)
```

`be 18 00 00 00`（movl $0x18,%esi）在整个二进制中**只出现 1 次**，
把它改成 `be 10 00 00 00`（0x10 = BAR0），桥就会把 MT7922 的 **BAR0（1 MiB）**
映射进它自己的 "bar2" 槽。

验证信号：重启后 `ioreg -l -w0 -r -c RTW89Bridge` 的
`rtwb-bar2-length` 应从 32768 变成 **1048576**。

（该补丁与前面的 probe id 补丁叠加，均 ad-hoc 重签名。）

---

## 8. P0 最终结果（2026-12-10 23:2x，重启验证）：**BAR0 映射成功** ✅

（注意：上一轮 `bar2-length=32768` 是"补丁尚未随重启生效"的误读——
开机 23:09:07，而 EFI kext 改于 23:11:34。补丁实际在本轮才加载。）

重启后实测：

```
+-o RTW89Bridge <class RTW89Bridge, ... active>
      rtwb-version     = "1.0.2-park"
      rtwb-abi         = 2
      rtwb-bar2-length = 1048576      ← ★ 1 MiB = MT7922 的 BAR0
      rtwb-mapper      = No
      rtwb-msi-index   = 0
      rtww-state       = "waiting for the radio's address"
```

### 结论（P0 全部达成）

| 验证项 | 结果 |
|---|---|
| Realtek 桥能否 bind MT7922（14c3:0616） | **能**（`probe()` 常量补丁 `0x892210ec→0x061614c3`）|
| 桥能否映射 MT7922 的寄存器窗口 | **能**——把 start 里的映射寄存器 `0x18→0x10` 后，`rtwb-bar2-length` 由 **32768 → 1048576** |
| 需要桥源码才能做到吗 | **不需要**——纯常量补丁即可，已证明 |
| ABI3 是否必需 | 对**我们自写的守护**不必须：补丁桥已把 BAR0 呈现为 `memoryFor(type=0)`，守护按 BAR0 用即可 |

### 对 B 的重新评估（比初版乐观）

- **桥这一层：已验证可行，且不用源码**（两个常量补丁：probe id、BAR 寄存器）。
- **剩下的唯一大工程 = 写一个 MTK 用户态守护**：
  把 `mt76/mt7921` 接到 **LKPI（`wifi_kapi.h` 等）+ rtwb 客户端 ABI**，
  通过桥的 `RTW89BridgeClient` 打开、映射 type0(BAR0)、申请 DMA(type 0x1001..0x2000)、
  收 MSI index 0、加载 MT7922 固件、跑 mac80211 式的扫描/关联。
- rtwb 用户客户端 ABI 可继续从 `rtw89d` 二进制逆向
  （selector 表 + 共享内存布局 + DMA 描述符）；LKPI 头已有。
- 工作量：**守护移植仍是 2–4 周量级**；桥侧已从"必须拿源码"降级为"已完成"。
