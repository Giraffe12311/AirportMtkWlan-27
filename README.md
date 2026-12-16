# AirportMtkWlan-27 · MT7922 / RZ616 Wi-Fi for macOS

**当前维护版本为 SimpleMTK 0.2.35.2。** 主分支仅维护桥接驱动和 SimpleMTK 客户端。原生驱动实验、旧客户端及其安装工具已从主分支移除，历史版本可通过 Git 提交记录查阅。

这是 MT7922 / RZ616 的实验性 macOS 适配源码，目标平台为 x86_64。SimpleMTK 构建 41 配套 R2 引擎和辅助服务 0.2.35。菜单通过专用 PCI 桥和用户态引擎连接网络，以临时 utun 接口提供 IPv4 和 DNS。当前版本使用独立菜单栏入口，尚未集成系统原生 Wi-Fi 菜单。

支持 2.4 GHz 和 5 GHz 的 20 MHz 信道、开放网络、WPA2-Personal CCMP、校园网认证检查。最高 54 Mbps 为传统 OFDM 发送档位，实际吞吐因网络而异。睡眠恢复、长期稳定性和 WPA3 仍需工作。

## 构建

准备 macOS 命令行工具、Swift 编译器和兼容 SDK。使用自定义工具链时将 MTK_TOOLS 指向 CommandLineTools 目录。默认使用临时签名。自行取得有权使用的固件，按 R2/firmware/SHA256SUMS 中的名称放入同一目录。

```bash
cd R2
(cd firmware && shasum -a 256 -c SHA256SUMS)
bash build-simplemtk.sh
bash tests/campus-menu.sh
```

产物在 R2/out/SimpleMTK.app。构建脚本会运行用户态离线测试。实机联网需要另行准备兼容的 RTW89BridgeMtk 内核桥。RTW89BridgeMtk 目录为重建的桥接参考源码，check.sh 用 KERNEL_HEADERS 指定的 MacKernelSDK 头文件编译并对比符号，不能直接生成可安装的 kext。启用系统联网模式会切换默认 IPv4 和 DNS。安装辅助服务需要管理员授权，请先审阅 R2/menu/install-helper.sh 与 helper.sh。

## 校园网

发布版使用虚构示例网络 CampusX。使用前替换下面的示例值并重启应用。认证网址须由网络运营方提供，不要将凭据写入网址。

```bash
defaults write com.laobamac.SimpleMTK.R2 CampusSSID -string 'CampusX'
defaults write com.laobamac.SimpleMTK.R2 CampusLoginURL -string 'https://example.org/'
```

探测绑定实际网络接口并检查源地址。登录过程中每 12 秒复查，成功后通常每 120 秒复查。HTTPS 确认期间暂缓显示需认证，证书或传输错误只表示状态未确认。

## 来源及范围

本仓库保留 [GPL v2 许可文本](LICENSE)。本快照只包含 SimpleMTK 维护路线、桥接参考源码和脱敏测试。历史实机日志、依赖这些日志的回放数据、EFI、预编译产物与固件均未包含。测试使用示例地址。

菜单组件取自 [laobamac/SimpleMTKClient](https://github.com/laobamac/SimpleMTKClient)，包含 OpenIntelWireless 贡献者的工作，保留 [BSD 3-Clause 许可](R2/SimpleMTKClient/LICENSE) 及 Credits。该许可适用于对应的上游组件。其他文件保留各自的权利声明。
