# RTW89 驱动对比：为什么它稳、我们卡死

日期：2026-12-09 · 对照对象：`/Library/Extensions/RTW89Wifi.kext`（com.nullmoth.RTW89Wifi 1.0.0）
与本机同批更新（和 NVRM 显卡驱动一起装），在本机**正常工作**。

---

## 一、架构对比：它根本不做我们做的那些事

| | RTW89 | 本项目 |
|---|---|---|
| 二进制大小 | **178 KB** | 3,196 KB |
| 自带 net80211 | **0 个 `ieee80211_*` 符号** | 414 个定义 |
| 谁做 802.11 状态机（扫描/关联/四次握手） | **IO80211Family 自己做** | 我们内嵌 OpenBSD net80211 自己做 |
| 头文件 | 用**真实的 macOS 26/27 私有头**编译 | 手写 `include/Airport/macOS26/`，缺方法 |
| 虚表是否需要运行时改造 | **不需要，1:1 正确** | 需要 `mtkvt484` 常量位移 + 强制 531 |
| PCI/用户态通道 | `RTW89Bridge.kext`（IOPCIDevice + `IOUserClientClass=RTW89BridgeClient`） | 无 |

结论：**RTW89 是"薄前端 + 让 IO80211 干活"**，我们是"在核里重建整套 802.11 栈"。
后者必然要逐字节对齐 Apple 的私有 ABI —— 而我们对错了。

`RTW89Wifi::setWCL_ASSOCIATE` 的实际实现（0x6de0）只有几步：

```
rtww_step(0x2220b)                  ; 诊断打点
if (!request || !this->controller) return kIOReturnBadArgument
rtww_step(0xa)
jmp RTW89Wifi::requestJoin(bssid)   ; 交给自己的 controller
```

也就是说它只把关联请求转给自己的控制器，802.11 流程由内核里的 IO80211 跑。

## 二、★ 用 RTW89 反推出 27 的真实虚表槽位（这是关键产出）

RTW89Wifi 的 vtable（`__ZTV18RTW89WifiInterface` @ `0xea38`）里，
凡是它 override 的槽都直接指向自己的方法，没 override 的为 0（继承 Apple 实现）。
把每个非 0 项按 Itanium ABI 换算成槽号（vptr = vtable+16 → 槽 N = 第 N+2 项），
就得到**macOS 27 `IO80211InfraProtocol` 的真实槽位表**：

| 槽 | 方法 | 槽 | 方法 |
|---|---|---|---|
| 477 | setMacAddress | 566 | setVIRTUAL_IF_CREATE |
| 478–490 | getCHANNEL … getCHANNELS_INFO | 597 | setWCL_LEAVE_NETWORK |
| 503 | **getHW_SUPPORTED_CHANNELS** | 598 | setWCL_REASSOC |
| 518 | **getHW_ADDR** | 603 | **setWCL_SCAN_ABORT** |
| 531 | getWCL_BSS_INFO | 606 | **setWCL_JOIN_ABORT** |
| 535 | **getWCL_CHANNELS_INFO** | 608 | setWCL_SCAN_REQ |
| 556 | **setCIPHER_KEY** | 609 | setWCL_ASSOCIATE |
| 565 | setCLEAR_PMKSA_CACHE | 611 | setWCL_LINK_UP_DONE |

完整表见 `analysis/vtslots_gen.h`（137 条 `{realSlot, ourSlot}` + 65 个需 stub 的槽）。

## 三、★ 我方虚表到底错在哪（这就是卡死的根因）

把运行期 `SimpleMtkWlanVtMap`（我方 460..620 的真实落点）按符号反解，
再和上面的真值逐格对比，发现**我方表是"被压缩过"的，偏移量在 -1 到 -4 之间漂移**：

| 27 真实槽 | 27 要调的方法 | 我方该槽实际落点 | 偏差 |
|---|---|---|---|
| 503 | getHW_SUPPORTED_CHANNELS | `getTRAP_INFO` | **-3** |
| 518 | getHW_ADDR | `getBSS_BLACKLIST` | **-3** |
| 535 | getWCL_CHANNELS_INFO | `getRSN_XE` | **-1** |
| 556 | **setCIPHER_KEY** | `setRATE` | **-4** |
| 565 | setCLEAR_PMKSA_CACHE | `setOFFLOAD_NDP` | **-4** |
| 566 | setVIRTUAL_IF_CREATE | `setGAS_REQ` | **-4** |
| 597 | setWCL_LEAVE_NETWORK | `setWCL_REASSOC` | **-1** |
| 603 | **setWCL_SCAN_ABORT** | `setWCL_REAL_TIME_MODE` | **-1** |
| 606 | **setWCL_JOIN_ABORT** | `setWCL_TRIGGER_CC` | **-1** |
| 608 | setWCL_SCAN_REQ | `setWCL_SCAN_REQ` | 0（位移刚好抵消） |
| 609 | setWCL_ASSOCIATE | `setWCL_ASSOCIATE` | 0 |

137 个能对上名字的槽里，**只有 45 个是对的，其余 92 个都落在错误函数上**。

### 为什么这会卡死而不是报错

点一个网络时，27 会按顺序调这几个槽：

1. `setWCL_SCAN_ABORT`(603) —— 我方落在 `setWCL_REAL_TIME_MODE`，
   两个结构体大小/字段完全不同，读野指针；
2. `getWCL_CHANNELS_INFO`(535) —— 我方落在 `getRSN_XE`，
   27 给的 `apple80211ChannelInfo*` 缓冲（0x2720 字节）被当成 RSN 结构写；
3. `getHW_SUPPORTED_CHANNELS`(503) —— 我方落在 `getTRAP_INFO`，同类越界写；
4. WPA 网络还会 `setCIPHER_KEY`(556) —— 我方落在 `setRATE`。

任何一条都是"往别人栈上的缓冲区里按错误结构写"，内核态直接表现为
**无 panic、无日志、整机冻结** —— 与实测现象完全一致。

而 `mtkvt484=1` 的 `shiftAt=477 / base27=608` 只能把 477–607 整体 +1，
无法同时满足 -1/-3/-4 三种不同偏移，所以**这个方案从原理上就治不好**。

## 四、修复方案（已生成数据，待实现）

把 `mtkvt484` 的"常量位移"换成**按名字查表**：

1. 用 `analysis/vtslots_gen.h` 的 `kMtkVtSlotFix[]`，在装虚表时执行：
   ```c
   for (auto &f : kMtkVtSlotFix)
       if (f.realSlot < cp) nb[2 + f.realSlot] = ovt[f.ourSlot];
   ```
2. `kMtkVtStubSlots[]` 里的 65 个槽（我方没有同名方法）统一指向
   `mtk_vt_stub`（返回 `kIOReturnUnsupported`，不碰任何缓冲）——
   比"跳到错误函数"安全得多。
3. 保留 477–490 的既有正确区间；`mtkvt484=2` 作为纯拷贝对照组保留。

这样 27 点网络时调到的每个槽，要么是名字匹配的正确实现，要么是无副作用 stub，
**不会再出现野跳**。

## 五、更彻底的方案（如果前者仍不够）

照 RTW89 的路子：不内嵌 net80211，只做 WCL 前端把请求转给 HAL，
让 IO80211 自己跑 802.11。这是重写量级（要拆掉 `mtk80211/` 与关联状态机），
不建议在验证阶段做。先把"按名字修虚表"走通 —— 它成本低、可回退、能直接验证根因。

## 六、复现本分析

```bash
# RTW89 真值
llvm-nm -n /Library/Extensions/RTW89Wifi.kext/Contents/MacOS/RTW89Wifi | grep ZTV
# 我方运行期落点
ioreg -l -w0 | grep SimpleMtkWlanVtMap
# 生成修复表（脚本见 analysis/build_vtslots.py）
python3 analysis/build_vtslots.py
```
