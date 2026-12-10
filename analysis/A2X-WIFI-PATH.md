# A2X（nullmoth/liberator）的 Wi-Fi 路径调查

来源：https://github.com/nullmoth/liberator （C，macOS 27 on PCs）
调查日期：2026-12-10

## 两套 Wi-Fi 栈

| 栈 | 组成 | 适用于 | 源码是否公开 |
|---|---|---|---|
| **Realtek 路径** | `RTW89Bridge.kext`(PCI/DMA/IRQ 经纪) + `rtw89d`(用户态守护, 1.5 MB) + `RTW89Wifi.kext`(前端) + `rtw89-bringup.sh` | RTL8922AE | **否**（repo 里 0 个 rtwb/RTW89Bridge 源文件） |
| **MediaTek 路径** | `AirportMtkWlan`（= SimpleMtkWlan）原生 kext | MT7921/MT7922 | 是（flxxxxddd/SimpleMtkWlan，v1.5.0） |

## 关键实测

- 本机 `rtw89d` 二进制里 **rtw89/realtek 字符串 2665 个，mt792/mt76 字符串 0 个** → 守护进程纯 Realtek，无 MTK。
- 已装 `RTW89Bridge` 1.0.0：`IOPCIMatch = 0x892210ec`（仅 Realtek）；属性有 `rtwb-bar2-length`，**没有 bar0** → 安装版早于 patch -9（BAR0/ABI 3）。
- `docs/bar0-bridge-plan.md`：mt7921 需要 BAR 0，桥只映射 BAR 2；patch -9 加了 BAR0 但 **MediaTek 的 PCI id 是注释掉的**（"Adding match ids is the owner's call"）。
- `docs/wifi-bt-status-1202.md`：mt7921/mt7922 **只到编译通过（31/31）**，硬件"BAR 0 length、personality ids、firmware load、scan"均 UNVERIFIED。
- `p1401/netsupport.py`：`MEDIATEK_WIFI_KEXT_IDS` 只含 7961/0608/7922；**RZ616 0616 明确"no driver"**；mt76 端口 `MT76_PORT_BUILT=false`（"in development"）。

## 上游 1.5.0 制品（A2X pin 的那个）

mirror.json 固定：
```
https://github.com/flxxxxddd/SimpleMtkWlan/releases/download/v1.5.0/AirportMtkWlan-Tahoe-1.5.0-RELEASE.zip
sha256 3b3f354f88d2ff3a3987d7adbeeb3a96b7929a22909115fab602fbaa6b22dcc0  size 1848113
```
下载校验 **完全一致**。

其 Info.plist：
- id `com.flxxxxddd.AirportMtkWlan`，ver `1.5.0`，`OSBundleRequired = Network-Root`（第三方 Wi-Fi kext 必须删）
- `IOPCIPrimaryMatch = 0x796114c3 0x060814c3 0x792214c3 0x061614c3` → **包含我们的 0616**
- 未定义符号 943（我们 0.6.54 是 958），差异 44 个，含 27 才有的 `IO80211VirtualInterface/metaClass`、`IOSkywalkNetworkInterface::reportLinkStatus`

结论：它是 **Tahoe(26) 时代**的制品；A2X 自己在 27 上不给 0616 装它。

## 结论

**A2X 目前没有"RZ616(14c3:0616) + macOS 27"的可用 Wi-Fi 路径。**
本项目的移植是目前唯一能走 27 WCL 的 MTK 驱动。A2X 的 bridge+daemon 只服务 Realtek，且源码未公开。
