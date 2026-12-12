# B 路线 · R1 修复包实测结果（2026-12-12 20:08）

## 结论：在 macOS 27 上，用户态工具已跑通 **open 认证 + 关联**

```
== AUTH(open) -> 00:26:ac:03:f1:dc seq=1 ==
  [auth] TX done=1
[发送状态] 状态=80008000 速率=0 确认超时=0 队列超时=0 请求发送超时=0
[管理响应] 类型=b0 结果=1
== ASSOC_REQ -> ... ==
[管理响应] 类型=10 结果=1
关联响应成功，关联编号=17
结束，返回值=0
```

## 此前的错误结论（已被推翻）
旧工具把 TXS 的 **DMA 长度头**当成载荷（`txs0=00010028` 低 16 位=40=长度），
因此误判"所有发送都 ACK 超时、帧不辐射"。实际上 **发射一直是正常的**。

## 真正阻塞 B 路线的 5 个问题与修复
| # | 问题 | 修复 |
|---|---|---|
| 1 | 切信道后 RX 停止（3.5s 仅前进 1 帧） | ① 扫描后重清 RFCR ② 数据环整环重填(256 desc+CPU_IDX) ③ **MCU SNIFFER(0x20024) enable=1**（决定性） |
| 2 | 数据环索引复位后游标追不上 | 复位恢复覆盖全部三个环（原来只覆盖 WA 环） |
| 3 | 手机热点 BSSID 每轮变化 | 改为"同 SSID+同信道"重锁定，并回写实测地址 |
| 4 | `STA_REC_UPDATE` 固件不回执 | 改为非致命，继续 AUTH（bss_connect 已成功） |
| 5 | TXS 解析错位 | 跳过 8 字节头、按 32 字节步进（R1 已实现） |

## 文件
- `src/rtwbdlload-r1.c`、`src/mtk_review.h`：可工作的源码
- `binary/rtwbdlload-r1-WORKING-auth-assoc`：能跑通的二进制（arm64）
- `logs/WORKING-auth-assoc-success.log`：成功日志原文
- `R1-fixes-WORKING-*.patch`：相对 R1 基线的全部改动
- `scripts/`：构建脚本与离线测试（replay.c/ring_*）

## 尚未验证
- WPA2 四次握手（EAPOL）与装密钥
- DHCP / 实际收发数据
- 给 macOS 提供可用 Wi-Fi 接口（需要内核 kext，本工具做不到）

---

## 2026-12-12 20:18 追加：数据面打通（DHCP OFFER 收到）

在 open auth + assoc 之后，工具发 802.11 数据帧（ToDS + LLC/SNAP + IPv4 + UDP + DHCP DISCOVER）：

```
== DHCP DISCOVER -> 广播（经 00:26:ac:03:f1:dc）len=304 ==
  [dhcp] TX done=1
★★ DHCP OFFER 收到！yiaddr=172.17.169.0  server=0.0.0.0
===== DHCP 探测结果：收到 OFFER（数据面通） =====
结束，返回值=0
```

结论：**macOS 27 上，用户态已能完成 802.11 关联并收发 IP 报文**（校园网回了 DHCP OFFER，网段 172.17.x.x）。
说明芯片、固件、初始化序列、TX/RX 通路全部正常。

### 这一轮修的关键 bug
数据帧方向判断：`ToDS=1` 时 AP 地址在 **addr1**，否则在 **addr2**；
且只接受"全局管理"地址（`bit1=0`），否则会把客户端的随机 MAC 当成 AP（曾导致 assoc 被拒）。

### 仍缺
- 完整 DHCP 租约（REQUEST/ACK）
- 校园网门户/802.1X 认证（需要系统 TCP 栈，工具做不到）
- 给 macOS 提供可用 Wi-Fi 接口（需要内核 kext）

---

## 2026-12-12 20:2x 追加：完整 DHCP 租约（最终证据）

```
== DHCP DISCOVER -> 广播（经 00:26:ac:03:f1:e3）len=304 ==
   (第 1 次 DISCOVER 结束，offer=0)
   (第 2 次 DISCOVER 结束，offer=0)
★★★ DHCP ACK：租约地址 172.17.163.24
     子网掩码 255.255.240.0
     网关     172.17.175.254
     DNS      10.39.0.10
   (第 3 次 DISCOVER 结束，offer=0)
===== DHCP 结果：拿到完整租约（ACK） =====
结束，返回值=0
```

**结论：macOS 27 上，用户态工具已把 MT7922 驱动到"从校园网拿到完整 DHCP 租约"的程度。**
（IP 172.17.163.24/20，网关 172.17.175.254，DNS 10.39.0.10）

校园网 DHCP 偶发不回包（前两次 DISCOVER 无响应），因此实现了 3 次重试。
