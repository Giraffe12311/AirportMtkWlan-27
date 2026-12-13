# Realtek(RTW89) 连接路径 vs 我们(MTK) —— 逐阶段对照

数据来源：`/Library/NullMoth/wifi/rtw89-bringup.sh`、RTW89Bridge/RTW89Wifi 的
Info.plist、RTW89Wifi 二进制符号、本机实时 ioreg/wdutil。

## Realtek 的 5 步（脚本原文顺序）

1. 开机：`RTW89Bridge.kext` 匹配 `0x892210ec` → 发布桥节点，`rtwb-rematch-on-mac=True`
2. launchd 执行 `rtw89-bringup.sh`
3. **radio daemon (address)**：起 `rtw89d`，通过 `RTW89BridgeClient` 打开桥、
   映射 BAR、读无线 MAC → 写桥属性 `rtwb-mac`；等 `rtwb-rematched-on-mac=Yes`
4. **Wi-Fi driver**：`loadkc.bin com.nullmoth.RTW89Wifi` 加载前端 →
   其 personality 是 `IOProviderClass=RTW89Bridge`、`IONetworkRootType=airport`、
   `IOResourceMatch=IOBSD` → 发布 `RTW89WifiInterface`
5. **network port**：`rtwdbg 4` → 创建 BSD 端口
6. **radio daemon (attach)**：重启守护进程，挂到已存在的驱动上
7. **power on**：`networksetup` 打开 → airportd 发 WCL 命令 → 守护进程扫描/关联
   （守护进程日志里出现 `ASSOCIATE #`）

前端 RTW89Wifi 只做转发：它有 `requestJoin()`、`currentBss()`、
`getWCL_BSS_INFO/apple80211_beacon_msg`、`getBEACON_INFO` —— 802.11 状态在守护进程里。

## 我们的对应阶段（本机实测，2026-12-10 22:0x，驱动 0.6.x 已加载）

| Realtek 步骤 | 我们的等价物 | 实测结果 | 状态 |
|---|---|---|---|
| 桥匹配 | `IOPCIEDeviceWrapper`（匹配 0x061614c3） | 1 个实例，registered/matched/active | ✅ |
| 驱动前端 | `AirportItlwm` + `AirportItlwmSkywalkInterface` | 均 matched/active，retain 32/23 | ✅ |
| MAC/端口 | `hw=00:41:0e:9f:94:f5`；networksetup | **Hardware Port: Wi-Fi, Device: en1** | ✅ |
| 电源 | `networksetup -getairportpower en1` | **On**；wdutil: Op Mode STA | ✅ |
| 扫描 | `SimpleMtkWlanSlots` / `SimpleMtkWlanSsids` | **Scan Cache Count 22**，nodes=35，bcnIn=294，`total=35` | ✅ |
| 扫描命令 | cmdMask / slots | `490×159, 535×1, 608×14(SCAN_REQ), 612×15`，ScanDone `sdE=14` | ✅ |
| 取 BSS 详情 | 531 `getWCL_BSS_INFO` / 538 `EXTENDED_BSS` | **bsi5=0（531 从未调用）**；538 也 0 | ❌ |
| 关联 | cmdMask bit1 / join | **bit1 缺失，join=0，assoc=0** | ❌ |

## 卡点结论

**我们卡在"扫描完成 → 取 BSS 详情 → 关联"这一段。**

- 扫描、缓存、端口、电源全部正常（比预想走得远）
- 27 **从未调用** `getWCL_BSS_INFO(531)` / `getWCL_EXTENDED_BSS_INFO(538)`
- 27 **从未发出**关联命令（`join=0`）
- 用户点击网络时，27 的第一步是 `setWCL_SCAN_ABORT(603)`，我们**在这一步就挂死**，
  所以永远走不到 531/538/associate

## 与 Realtek 的关键差异

Realtek 的 `setWCL_SCAN_ABORT` 在薄前端里只是**转发一条消息给守护进程**，一步返回；
我们的 `setWCL_SCAN_ABORT` → `mtkGateRun(wclCommand,4)` → `finishWCLScan()`，
这是**一大串内核操作**（cancelTimeout、postMessage(ScanDone)、resumeWCLJoin、
publish_ssids…），就在这里面死掉。

## 建议动作（按顺序）

1. **把 603 abort 做成"轻量转发"**（模仿 Realtek）：abort 时不跑 finishWCLScan 全套，
   只做：`scanPending=false; scanCompleted=false; scanSource->cancelTimeout();
   ic_wcl_scan_requested=false;` 然后立刻返回（不 post ScanDone、不 resumeWCLJoin）。
2. 下次冻结读 `gc=`（轮询器已修为追加，不再被清空），确认死在 9001/9002/9004/9005 哪一步。
3. 若 603 修好仍不关联：检查 531 返回内容；538 当前要求 `ic_state==RUN`
   （关联后才成立），若 27 在关联前就需要它，需放宽为允许 pre-assoc 返回速率信息。

## 实施（0.6.56）

`wclCommand case 4`（603 的分发）改为调用新函数 `finishWCLScanAbortLight()`：

```cpp
scanPending = false;
scanCompleted = false;
wclScanId = 0;
if (scanSource) scanSource->cancelTimeout();
if (fHalService) ic->ic_wcl_scan_requested = false;
```

不 postMessage(ScanDone)、不 resumeWCLJoin、不 publish_ssids、不做任何可能阻塞的操作。
面包屑：9030 进入 / 9031 完成。构建 414/958（零新增符号）。

## 0.6.60/0.6.61：清空所有"闸门内 setProperty"

0.6.60：`mtk_tl_pub()` 的 19 处 + `beginWCLJoin`/`startWCLJoin` 的 3 处 → 延迟发布
0.6.61：其余 28 处（beginWCLScan 4、finishWCLJoin 3、abortWCLJoin 1、
leaveWCLNetwork 4、handleWCLLink 1、handleWCLEvent 8、mtkHookWCLChannel 6、
wclCommand 1）全部改为 `mtk_pp_u64()` / `mtk_pp_str()`，由 `mtk_wcl_report`
（闸门外）统一 setProperty。

审计结果：**闸门可达函数内 setProperty 剩余 0 处。**
构建 414/956（无新增符号）。
