# 接口启动阶段修复：2026-12-12

## 已确认缺陷

AirportItlwm::startImpl 在 startupComplete 置真前显式调用 fNetIf->start(this)。原 mtkInterfaceStartAllowed 要求 startupComplete，因此默认 mtkallowstart=0 时必然拒绝首次主接口启动。此为确定的驱动启动失败；不能据此声称整机挂起根因已证实。

## 当前修改

- 新增 interfaceStartReady，默认 false。
- WCL 与非 WCL 路径均在主接口 start 前开启此阶段。
- 接口 start 返回 false 时先关闭该阶段，再进入 stop/cleanup。
- releaseAll 开始时关闭该阶段。
- 保留 startupComplete 对后台生产者的原有语义。
- 删除上一轮未同步的 mwx_reset_mcu_wait_state 清场函数及入口调用；仅屏蔽设备中断不能串行化已在运行的 IRQ handler，不能安全释放 waiter mbuf。
- 撤回本轮尚未完成的全局 workerCleanup/retain 方案。

## 验证

- 新增可重复测试 src093/tests/lifecycle/test-interface-start-phase.py，使用真实 predicate 的全部八种状态组合执行 C++ 编译期 static_assert：通过；检查 init、stop、cleanup 的封锁顺序，以及 WCL/非 WCL 两个显式 start 失败分支。
- init 显式关闭 interfaceStartReady；stop 在调用 super::stop 之前关闭 interfaceStartReady 和 startupComplete。
- 本轮构建 SHA256：ae7e0012ffcd8b01ca7c915c15c05b71871c792c08a70e77cb1d8db51fd33e9c。58 源文件构建、diff 检查和签名验证通过。
- 检查 WCL、非 WCL 两分支设置 ready 和失败关闭：通过（非 WCL 未独立全量构建）。
- 原生目标 58 translation units 全量构建：通过。
- git diff --check：通过。
- codesign --verify --deep --strict：通过。
- 初轮构建 SHA256：848021d6e4c43020a6cc79093b7aa4bc7c6316c397a6df3914c1034b13b0b731。
- 后续保护修复：kernel_thread_start 失败时直接返回 false，禁止在启动线程内同步执行 HAL；worker 发布完成状态后显式 thread_terminate(current_thread())。
- 后续构建 SHA256：e7e124540b14ef67c1d9b8c4a421dffe0f478f5c86e4dc138e461c35b422368e。58 源文件全量构建、源码失败路径检查、git diff --check、签名校验通过。未实机验证。
- 宿主运行测试先遇到 SDK/链接错误，后续运行超时，已停止；不计为运行测试通过。
- 未安装本轮产物到 EFI，未启用驱动，未重启。

## 默认关闭分配压力探针

mtkAttachBody 无条件调用 mtk27_probe_alloc；该函数除四种小块分配外，顺序尝试 8/32/128 MiB 连续低地址内存，只为探测 allocator 行为，不参与实际 DMA ring 的分配。改为仅在 mtk_alloc_probe=1 时执行。正常启动不再运行此调试压力探针；实际 ring 分配不变。源码分支检查通过，接口启动回归测试仍通过。

最新构建 SHA256：1d3dd4d648532e15f89eb4669d107e897fa28e70858883cf88f03289c5acb7f8。58 源文件全量构建、diff 格式检查和签名校验通过；未安装、未实机验证。

## 原始证据

analysis/nvram-panic-captured-20261212-1322.txt 是完整解码的 A2XP 3992 字节载荷，记录 tcp_prr_update divide error、uptime 228.185s、RTW89 loaded；无法确定属于本次失败启动。不能拿它证明 MTK DMA 或 Skywalk panic。

EFI 分区 GUID 一直是 493BF577-A259-4FD4-948E-B3D05F4F64E8；disk0/disk1 是枚举编号变化，不代表之前装错 EFI。

## 尚未解决

HAL attach 的25秒超时只结束主线程等待，不取消 worker。HAL 持有 controller/workloop/gate 引用，所以不能简单称上层 cleanup 立即释放全部依赖；但上层移除 gate event source，晚到 worker 成功后的 IRQ/DMA/taskq 回滚以及 wrapper 释放后的所有权仍有风险。需要每实例状态、同步完成、取消/隔离和完整部分初始化回滚；简单 retain 或全局 deferred cleanup 不足。

当前实际启用驱动后卡引导的位置仍缺新鲜启动现场。本补丁尚未经过硬件验证，不声称整机启动故障已修复。
