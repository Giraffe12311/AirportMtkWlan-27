# 启动测试候选（最终离线检查）

SHA256: c8837f837c10b512291cb988798d1fbe430161ba755ff5b11024b117d1a10925

## 当前状态

已安装到 EFI GUID 493BF577-A259-4FD4-948E-B3D05F4F64E8 的 EFI/OC/Kexts/AirportMtkWlan27.kext；安装时设备为 disk1s4，挂载点 /Volumes/NO NAME。不要依赖设备编号识别分区。
配置字节未变，AirportMtkWlan27 Enabled=False。未重启，未验证真实无线连接。

数据卷回退：diagnostics/boot-fix-final-20261212/previous.kext、config-driver-disabled.plist。
EFI 回退：Kexts/_AirportMtkWlan27-backups/AirportMtkWlan.bak-1212-144216 和 Info.plist.bak-1212-144216。

## 完成的代码路径

- 独立 interfaceStartReady 解除 startupComplete/start 循环拒绝；init/stop/releaseAll 保持接口封锁。
- 每实例原子 attach 完成/超时仲裁。Running 与 Abandoned 均保护控制器/wrapper停止和清理。
- worker 显式 retain HAL、PCI device、wrapper/provider。正常完成释放 worker 引用；Abandoned 终态保留依赖至重启。晚到结果不发布成功；不强杀阻塞的内核线程。
- wrapper 在发布全局 workloop 前获取唯一 owner；free 只释放自身 owner。HAL 在创建全局 taskq 之前取得 gMwxHal owner。
- 正常 releaseAll 在 producer、接口和 HAL detach 后 unbindController，解除 HAL/controller 引用环；unbind 幂等。
- partial attach 同步失败执行 detach；taskq 成功即登记ownership；诊断早退清理；IRQ映射即登记sc_ih；establish失败保留handle供detach。
- TXWI只对mt_inlist节点执行LIST_REMOVE；descriptor segment分配后提前登记归属；queue/TXWI descriptor map显式销毁。
- detach 释放缓冲前关闭PCI bus mastering。
- 分配压力探针仅mtk_alloc_probe=1开启；线程创建失败直接false，无inline HAL回退。

## 验证

实际函数体测试：64种partial/full detach资源组合及重复detach；8种unbind绑定组合及重复调用。
实际原子helper由ctypes调用：1000次两线程finish/abandon竞争，单一赢家和终态不可逆，两个赢家分支均出现。
真实接口predicate的8状态编译断言及WCL/非WCL调用顺序。
58源文件全量构建、git diff --check、codesign verify通过。
新增未解析符号仅_current_thread/_thread_terminate；当前BootKernelExtensions.kc均存在T定义。
独立只读review未确认剩余P0/P1；宿主mock与原子race不证明真实IOKit调度、firmware或DMA硬件稳定。

## 实机验证边界

下一次需用户明确启用此候选（当前仍关闭），从同GUID的EFI启动；不使用mtk_att=25/26，不打开分配压力探针。进入桌面后先不连接AP，收集HAL attach结果、接口是否注册和运行uuid。超时隔离只保证软件不主动拆除worker依赖，不能保证硬件或Apple内核API永不挂住。
如卡引导，先禁用该bundle恢复启动并保留新NVRAM/启动日志；不要把关闭驱动的成功启动计为候选通过。
