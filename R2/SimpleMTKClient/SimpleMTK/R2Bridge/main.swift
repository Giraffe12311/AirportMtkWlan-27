import Cocoa

enum CampusPortal {
    static func shouldOpen(intercepted: Bool, always: Bool, opened: Bool, sameSource: Bool) -> Bool {
        !opened && (intercepted || (always && sameSource))
    }
    static let login = URL(string: ProcessInfo.processInfo.environment["MTK_PORTAL_URL"] ?? "http://captive.apple.com/")!
    static let probe = "http://captive.apple.com/hotspot-detect.html"
    static func eligible(_ ssid: String, _ ip: String) -> Bool {
        ssid == (ProcessInfo.processInfo.environment["MTK_PORTAL_SSID"] ?? "CampusWiFi") && (ip.hasPrefix("192.0.2.") || ip.hasPrefix("198.51.100.") || ip.hasPrefix("172.16.") || ip.hasPrefix("10."))
    }
    static func intercepted(_ data: Data, expected: String) -> Bool {
        guard let boundary = data.lastIndex(of: 10) else { return false }
        let fields = String(decoding:data.suffix(from:boundary+1),as:UTF8.self).split(separator:" ")
        guard fields.count == 2, fields[1] == expected, let code = Int(fields[0]) else { return false }
        if [301,302,303,307,308,511].contains(code) { return true }
        guard code == 200, boundary > 0 else { return false }
        let body = String(decoding:data.prefix(upTo:boundary),as:UTF8.self).lowercased()
        let compact = body.filter { !$0.isWhitespace }
        return !compact.contains("<body>success</body>") && compact != "success"
    }
}

struct CampusMonitor {
    enum Result { case online, portal, unavailable }
    private(set) var verified = false
    private(set) var needsLogin = false
    private(set) var confirming = false
    private(set) var failures = 0

    mutating func record(_ result: Result) {
        switch result {
        case .online:
            verified = true
            confirming = false
            needsLogin = false
            failures = 0
        case .portal:
            failures = 0
            needsLogin = needsLogin || !verified || confirming
            confirming = !needsLogin
        case .unavailable:
            confirming = false
            failures = min(2,failures + 1)
        }
    }

    func delay(enabled: Bool, retries: Int) -> TimeInterval? {
        if retries > 0 { return 12 }
        guard enabled else { return nil }
        return confirming || failures == 1 ? 12 : 120
    }
}

struct NetworkInfo {
    static func hex(_ name: String) -> String {
        name.utf8.map { String(format:"%02x",$0) }.joined()
    }
    let ssid: String
    let channel: Int
    let locked: Bool

    init?(_ line: String) {
        let fields = line.split(separator: " ")
        guard fields.count == 4, fields[0] == "MTK_NETWORK",
              let number = Int(fields[1]), (1...13).contains(number) || [36,40,44,48,149,153,157,161,165].contains(number),
              fields[2] == "0" || fields[2] == "1",
              fields[3].count <= 64, fields[3].count % 2 == 0 else { return nil }
        var hex = fields[3]
        var bytes = [UInt8]()
        while !hex.isEmpty {
            guard let byte = UInt8(hex.prefix(2), radix: 16) else { return nil }
            bytes.append(byte)
            hex = hex.dropFirst(2)
        }
        guard let name = String(bytes: bytes, encoding: .utf8),
              name.rangeOfCharacter(from: .controlCharacters) == nil else { return nil }
        ssid = name
        channel = number
        locked = fields[2] == "1"
    }
}

struct SessionLog {
    static func preferred(_ saved: [String:String]?, for name: String) -> String? {
        guard let ssid = saved?["ssid"], ssid.utf8.elementsEqual(name.utf8),
              let address = saved?["bssid"],
              address.range(of: #"^[0-9a-fA-F][02468aAcCeE](:[0-9a-fA-F]{2}){5}\z"#, options: .regularExpression) != nil,
              address != "00:00:00:00:00:00" else { return nil }
        return address
    }
    var bssid: String? {
        guard accessPoint.hasPrefix("目标=") else { return nil }
        return accessPoint.dropFirst(3).split(separator: " ").first.map(String.init)
    }
    var remaining = Data()
    var found = [NetworkInfo]()
    var attempt = 1
    var recovery = 0
    var linkTimeouts = 0
    var silentLoss = false
    var revision = 0
    mutating func clearLink() {
        linkTimeouts = 0
        revision += 1
        address = ""
        localIP = ""
        gateway = ""
        accessPoint = ""
        counters = ""
    }
    var retry = ""
    var address = ""
    var localIP = ""
    var gateway = ""
    var accessPoint = ""
    var counters = ""
    var result: Int?
    var choosing = false
    var secondsLeft = 90
    var phase = "正在准备网卡…"
    var selectionTitle: String { "选择网络还剩 \(secondsLeft) 秒" }

    mutating func append(_ bytes: Data) {
        remaining.append(bytes)
        while let end = remaining.firstIndex(of: 10) {
            let line = String(decoding: remaining[..<end], as: UTF8.self)
            remaining.removeSubrange(...end)
            let fields = line.split(separator: " ")
            guard let event = fields.first else { continue }
            switch event {
            case "MTK_CHOOSE":
                choosing = true
                secondsLeft = 90
            case "MTK_REMAIN" where choosing && fields.count == 2:
                if let seconds = Int(fields[1]), (0...secondsLeft).contains(seconds) {
                    secondsLeft = seconds
                }
            case "MTK_CHOSEN":
                choosing = false
            case "MTK_WATCH" where fields.count == 4:
                if fields[3].hasPrefix("streak="), let count = Int(fields[3].dropFirst(7)), (0...3).contains(count) {
                    linkTimeouts = count
                }
            case "MTK_WATCH_RESET":
                linkTimeouts = 0
            case "MTK_LINK_LOST":
                silentLoss = fields.last == "silent"
                clearLink()
                phase = silentLoss ? "无线链路持续无应答，正在清理…" : "无线连接中断，正在释放旧接口…"
            case "MTK_RECONNECT" where fields.count == 4:
                guard let count = Int(fields[1]), (1...3).contains(count) else { continue }
                clearLink()
                recovery = count
                attempt = count
                let reason = silentLoss ? "无线链路无应答" : "连接中断"
                retry = "\(reason) · \(fields[2]) 秒后重连"
            case "MTK_ATTEMPT" where fields.count == 2:
                attempt = Int(fields[1]) ?? 1
                phase = "正在准备网卡…"
                retry = ""
                clearLink()
                found.removeAll()
            case "MTK_RETRY" where fields.count == 3:
                let reason = ["11":"未找到网络","13":"接入点已变化","18":"获取 IP 超时",
                              "19":"确认租约超时","35":"认证超时","36":"关联超时","37":"网关未响应"]
                retry = "\(reason[String(fields[1])] ?? "连接失败") · \(fields[2]) 秒后重试"
            case "[地址分配]" where fields.count == 4:
                if fields[2] == "discover" { phase = "正在获取 IP 地址 · \(fields[3])" }
                if fields[2] == "request" { phase = "正在确认 IP 租约 · \(fields[3])" }
            case "[DHCP事件]":
                if line.contains("开始事务2") { phase = "正在重新获取 IP 地址…" }
                if line.contains("租约确认") { phase = "正在配置网关和网络接口…" }
            case "MTK_NETWORK":
                if let network = NetworkInfo(line) { found.append(network) }
            case "接口" where fields.count >= 8 && fields[1].hasPrefix("utun"):
                address = "\(fields[1])  ·  \(fields[3])"
                localIP = String(fields[3])
                gateway = "网关 \(fields[5])  ·  DNS \(fields[7])"
            case "IPv4" where fields.count >= 5 && fields[1] == "累计发送":
                counters = "IPv4 包  ↑ \(fields[2])  ↓ \(fields[4])"
            case "MTK_EXIT" where fields.count == 2:
                choosing = false
                result = Int(fields[1]) ?? -1
            default:
                if line.hasPrefix("== START_HW_SCAN ") { phase = "正在扫描接入点…" }
                if line.hasPrefix("目标=") { accessPoint = line; phase = "正在确认接入点…" }
                if line.hasPrefix("== AUTH(open)") { phase = "正在认证…" }
                if line.hasPrefix("== ASSOC_REQ ") { phase = "正在关联接入点…" }
            }
        }
    }
}

final class MTKIcons: StatusBarIconProvider {
    var transition: CATransition? { nil }
    var off: NSImage { NSImage(systemSymbolName: "wifi.slash")! }
    var connected: NSImage { NSImage(systemSymbolName: "wifi")! }
    var disconnected: NSImage { off }
    var warning: NSImage { NSImage(systemSymbolName: "wifi.exclamationmark") ?? off }
    var scanning: [NSImage] {
        ["wifi", "ellipsis", "wifi"].map { NSImage(systemSymbolName: $0) ?? off }
    }
    func getRssiImage(_ RSSI: Int16) -> NSImage? { nil }
}

final class MTKMenu: NSObject, NSApplicationDelegate, NSMenuDelegate {
    let bar = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    let menu = NSMenu()
    var networks = [NetworkInfo]()
    var primary = true
    var check: Process?
    var connectivity = ""
    var portalOpened = false
    var portalRetries = 0
    var portalTimer: Timer?
    var monitor = CampusMonitor()
    var monitorEnabled: Bool { !defaults.bool(forKey:"disableCampusMonitor") }
    var initialCheck = true
    var reconnectEnabled: Bool { !defaults.bool(forKey:"disableReconnect") }
    var campus: Bool { active && primary && CampusPortal.eligible(target,session.localIP) }
    var pending = false
    var active = false
    var cancelling = false
    var session = SessionLog()
    var log: FileHandle?
    var worker: Int32 = 0
    var state = "未连接"
    var detail = "选择开放网络，或扫描附近网络"
    var operation = ""
    var target = ""
    var logPath = ""
    var timer: Timer?
    var icon: StatusBarIcon!
    weak var countdown: NSMenuItem?
    let defaults = UserDefaults.standard

    func applicationDidFinishLaunching(_ notification: Notification) {
        if defaults.string(forKey: "lastOpenSSID") == nil,
           let legacy = UserDefaults(suiteName: "local.mt7922.WiFiMenu") {
            if let ssid = legacy.string(forKey: "lastOpenSSID") {
                defaults.set(ssid, forKey: "lastOpenSSID")
            }
            if let pref = legacy.dictionary(forKey: "preferredAP") {
                defaults.set(pref, forKey: "preferredAP")
            }
        }
        icon = StatusBarIcon.shared(statusBar: bar, icons: MTKIcons())
        bar.button?.title = ""
        bar.button?.imagePosition = .imageLeading
        menu.autoenablesItems = false
        menu.minimumWidth = 310
        menu.delegate = self
        bar.menu = menu
        if let session = defaults.dictionary(forKey: "session") as? [String:String],
           let path = session["path"], Self.validPath(path),
           let pid = Int32(session["pid"] ?? ""), pid > 1,
           FileManager.default.fileExists(atPath: path) {
            operation = session["operation"] ?? ""
            target = session["target"] ?? ""
            primary = operation != "scoped" && operation != "browse-scoped"
            follow(path, pid)
        }
        refresh()
        if CommandLine.arguments.contains("--scan") && !pending && !active { scan() }
    }

    static func validPath(_ path: String) -> Bool {
        path.range(of: #"^/var/tmp/mtk-menu\.[a-zA-Z0-9]{8}\z"#, options: .regularExpression) != nil
    }
    func menu(_ menu: NSMenu, willHighlight item: NSMenuItem?) {
        for row in menu.items {
            (row.view as? SelectableMenuItemView)?.isMouseOver = row === item && row.isEnabled
        }
    }

    @discardableResult
    func add(_ title: String, _ action: Selector? = nil, enabled: Bool = true) -> NSMenuItem {
        let row = NSMenuItem(title: title)
        row.action = action
        row.target = self
        row.isEnabled = enabled && action != nil
        menu.addItem(row)
        return row
    }

    func refresh() {
        let warning = campus && !cancelling && (monitor.needsLogin || monitor.failures >= 2)
        if pending { icon.connecting() }
        else if warning { icon.warning() }
        else if active { icon.connected() }
        else if state == "未连接" || state == "扫描完成" { icon.disconnected() }
        else { icon.warning() }
        bar.button?.toolTip = "SimpleMTK · \(state) · \(detail)"
        menu.removeAllItems()
        bar.button?.title = cancelling ? " 断开中" : pending ? "" : active ? "" : ""
        if warning {
            bar.button?.title = monitor.needsLogin ? " 需认证" : " 待检查"
            bar.button?.toolTip = "SimpleMTK · \(connectivity)"
        }
        let switchItem = NSMenuItem()
        let switchView = StateSwitchMenuItemView(title: "Wi-Fi") { [weak self] sender in
            guard let self else { return }
            if sender.state == .on {
                if !self.active && !self.pending && self.timer == nil {
                    if let recent = self.defaults.string(forKey: "lastOpenSSID"), !recent.isEmpty {
                        self.connect(recent)
                    } else {
                        self.scan()
                    }
                }
            } else {
                if self.timer != nil { self.stop() }
            }
        }
        switchView.state = active || (timer != nil && !cancelling)
        switchView.isEnabled = !cancelling
        switchItem.view = switchView
        menu.addItem(switchItem)
        add(state).view = KeyValueMenuItemView(key: "SimpleMTK", value: state, inset: .standard)
        add(detail).view = KeyValueMenuItemView(key: "", value: detail, inset: .standard)
        menu.addItem(.separator())
        if timer != nil && !choosing {
            if active {
                if session.linkTimeouts > 0 {
                    add("正在复核无线链路 · 确认超时 \(session.linkTimeouts)/3")
                }
                if primary {
                    add(connectivity)
                    if campus {
                        add("打开校园网认证页", #selector(openPortal), enabled: !cancelling).image = NSImage(systemSymbolName:"safari")
                        add("定期检查校园网认证", #selector(toggleMonitor), enabled: !cancelling).state = monitorEnabled ? .on : .off
                    }
                    add("重新检查联网", #selector(verifyInternet), enabled: check == nil && !cancelling)
                }
                for info in [session.gateway, session.accessPoint, session.counters] where !info.isEmpty {
                    add(info)
                }
            }
            let cancel = browsing ? "取消扫描" : session.recovery > 0 ? "取消重连" : "取消连接"
            add(active ? "断开 \(target)" : cancel, #selector(stop), enabled: !cancelling)
        } else {
            if choosing {
                countdown = add(session.selectionTitle)
                add("结束本次选择", #selector(stop), enabled: !cancelling)
            } else {
                if let recent = defaults.string(forKey: "lastOpenSSID"), !recent.isEmpty,
                   !networks.contains(where: { $0.ssid == recent }) {
                    let row = add("连接 \(recent)", #selector(join(_:)), enabled: !pending)
                    row.representedObject = recent
                    row.image = NSImage(systemSymbolName: "wifi")
                }
                add("扫描附近网络", #selector(scan), enabled: !pending).image = NSImage(systemSymbolName: "arrow.clockwise")
                add("输入开放网络名称…", #selector(enterSSID), enabled: !pending)
            }
            for high in [true,false] {
                let rows = networks.filter { ($0.channel > 13) == high }
                guard !rows.isEmpty else { continue }
                let band = high ? "5 GHz" : "2.4 GHz"
                add(band).view = SectionMenuItemView(title: band + "  ·  仅支持开放网络")
                for network in rows {
                    let row = add("\(network.ssid)  ·  信道 \(network.channel)", #selector(join(_:)), enabled: !network.locked && !pending && !cancelling)
                    row.representedObject = network.ssid
                    row.tag = network.channel
                    row.toolTip = network.locked ? "暂不支持加密网络" : "开放网络 · " + band
                    row.image = NSImage(systemSymbolName: network.locked ? "lock.fill" : "wifi")
                }
            }
        }
        menu.addItem(.separator())
        add(primary ? "连接后用作系统默认 IPv4 和 DNS" : "仅测试接口，保留原网络")
        if primary && !pending && !cancelling && (!active || campus) {
            add("连接校园网时总是打开认证页", #selector(togglePortal)).state =
                defaults.bool(forKey:"alwaysOpenPortal") ? .on : .off
        }
        if timer == nil && !pending && !active {
            if primary {
                add("掉线后自动重连（最多 3 次）", #selector(toggleReconnect)).state = reconnectEnabled ? .on : .off
            }
            add("仅测试接口", #selector(toggleMode)).state = primary ? .off : .on
        }
        if !logPath.isEmpty { add("查看本次日志", #selector(showLog)) }
        add("关于 SimpleMTK", #selector(about))
        add("退出 SimpleMTK", #selector(quit), enabled: timer == nil && !pending && !active)
    }

    var browsing: Bool { operation == "browse" || operation == "browse-scoped" || operation == "list" }
    var choosing: Bool { browsing && session.choosing && timer != nil }
    @objc func scan() { start(primary ? "browse" : "browse-scoped", "") }
    @objc func toggleReconnect() {
        guard timer == nil && !pending && !active else { return }
        defaults.set(reconnectEnabled, forKey:"disableReconnect")
        refresh()
    }
    @objc func toggleMode() {
        guard !pending && !active else { return }
        primary.toggle()
        refresh()
    }
    @objc func enterSSID() {
        let dialog = NSAlert()
        dialog.messageText = "连接 2.4 GHz 或 5 GHz 开放网络"
        dialog.informativeText = primary ? "将更改系统默认 IPv4 和 DNS。开放网络不加密。" : "仅测试接口，不改变默认网络。"
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        field.placeholderString = "网络名称（SSID）"
        dialog.accessoryView = field
        dialog.window.initialFirstResponder = field
        dialog.addButton(withTitle: "连接")
        dialog.addButton(withTitle: "取消")
        NSApp.activate(ignoringOtherApps: true)
        guard dialog.runModal() == .alertFirstButtonReturn else { return }
        connect(field.stringValue)
    }
    @objc func stop() {
        guard timer != nil, !cancelling else { return }
        if mkdir(logPath + ".stop", 0o700) == 0 || errno == EEXIST {
            cancelling = true
            clearPortalChecks()
            state = active ? "正在断开…" : "正在取消…"
            detail = "等待工具清理完成"
        } else {
            detail = "无法提交停止请求，请重试"
        }
        refresh()
    }
    @objc func showLog() { NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: logPath)]) }
    @objc func quit() { NSApp.terminate(nil) }
    @objc func about() {
        NSApp.activate(ignoringOtherApps: true)
        NSApp.orderFrontStandardAboutPanel(options: [.credits: NSAttributedString(
            string: "基于 laobamac / SimpleMTKClient & OpenIntelWireless / HeliPort\n适配 R2 桥接引擎（MT7922 · RTW89BridgeMtk · 0.2.20）")])
    }
    @objc func join(_ sender: NSMenuItem) {
        guard sender.isEnabled, let name = sender.representedObject as? String else { return }
        connect(name, channel: sender.tag)
    }
    func connect(_ name: String, channel: Int = 0) {
        guard (1...32).contains(name.utf8.count), name.rangeOfCharacter(from: .controlCharacters) == nil else {
            state = "网络名称无效"
            detail = "请输入 1 至 32 字节的网络名称"
            refresh()
            return
        }
        if choosing {
            guard !cancelling, !pending, networks.contains(where: { !$0.locked && $0.channel == channel && $0.ssid.utf8.elementsEqual(name.utf8) }) else { return }
            let marker = logPath + ".stop.pick/" + NetworkInfo.hex(name) + "." + String(channel)
            guard mkdir(marker, 0o700) == 0 else {
                detail = "本次选择已结束，请重新连接"
                refresh()
                return
            }
            operation = primary ? "online" : "scoped"
            target = name
            pending = true
            state = "正在连接…"
            detail = name
            defaults.set(["path":logPath,"operation":operation,"target":target,"pid":String(worker)], forKey:"session")
            refresh()
            return
        }
        start(primary ? "online" : "scoped", name, channel: channel)
    }
    @objc func togglePortal() {
        defaults.set(!defaults.bool(forKey:"alwaysOpenPortal"), forKey:"alwaysOpenPortal")
        refresh()
    }
    @objc func toggleMonitor() {
        defaults.set(monitorEnabled, forKey:"disableCampusMonitor")
        schedulePortalCheck()
        refresh()
    }
    @objc func openPortal() {
        guard campus, !cancelling else { return }
        if let check, check.isRunning { check.terminate() }
        check = nil
        portalOpened = true
        if NSWorkspace.shared.open(CampusPortal.login) {
            connectivity = "请在浏览器中完成校园网认证"
            portalRetries = 5
            schedulePortalCheck()
        } else {
            connectivity = "请在浏览器中打开认证页"
            schedulePortalCheck()
        }
        refresh()
    }
    func schedulePortalCheck() {
        portalTimer?.invalidate()
        portalTimer = nil
        guard campus, !cancelling, check == nil,
              let delay = monitor.delay(enabled:monitorEnabled,retries:portalRetries) else { return }
        let timer = Timer(timeInterval:delay,repeats:false) { [weak self] fired in
            guard let self, self.portalTimer === fired, self.campus, !self.cancelling else { return }
            self.portalRetries = max(0,self.portalRetries - 1)
            self.verifyInternet()
        }
        portalTimer = timer
        RunLoop.main.add(timer,forMode:.common)
    }
    @objc func verifyInternet() {
        guard active, primary, !cancelling, check == nil else { return }
        portalTimer?.invalidate()
        portalTimer = nil
        if !campus { verifyHTTPS(); return }
        let allowPopup = initialCheck
        initialCheck = false
        let task = Process()
        let pipe = Pipe()
        let expected = session.localIP
        task.executableURL = URL(fileURLWithPath:"/usr/bin/curl")
        task.arguments = ["-q","-4","--noproxy","*","--max-time","4","--max-filesize","65536",
                          "-s","-w","\n%{http_code} %{local_ip}",CampusPortal.probe]
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        check = task
        connectivity = "正在检查校园网认证…"
        refresh()
        do { try task.run() } catch { check = nil; verifyHTTPS(); return }
        DispatchQueue.global(qos:.utility).async {
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            task.waitUntilExit()
            let intercepted = task.terminationStatus == 0 && CampusPortal.intercepted(data,expected:expected)
            let sameSource = data.suffix(expected.utf8.count+1).elementsEqual((" " + expected).utf8)
            DispatchQueue.main.async {
                guard self.check === task else { return }
                self.check = nil
                guard self.campus, !self.cancelling else { return }
                if intercepted { self.monitor.record(.portal) }
                if allowPopup && CampusPortal.shouldOpen(intercepted:intercepted,always:self.defaults.bool(forKey:"alwaysOpenPortal"),
                                           opened:self.portalOpened,sameSource:sameSource) {
                    self.openPortal()
                    return
                }
                if !intercepted { self.verifyHTTPS(); return }
                self.connectivity = self.monitor.confirming
                    ? (self.monitorEnabled ? "疑似认证失效，稍后自动复核" : "疑似认证失效，请重新检查")
                    : "校园网待认证 · 请在浏览器登录"
                self.schedulePortalCheck()
                self.refresh()
            }
        }
    }
    func verifyHTTPS() {
        guard active, primary, !cancelling, check == nil else { return }
        let task = Process()
        let pipe = Pipe()
        let expected = session.localIP
        task.executableURL = URL(fileURLWithPath: "/usr/bin/curl")
        task.arguments = ["-q","-4","--noproxy","*","--max-time","8","-fs","-o","/dev/null",
                          "-w","%{http_code} %{local_ip}","https://www.apple.com/library/test/success.html"]
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        task.terminationHandler = { process in
            let response = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
            DispatchQueue.main.async {
                guard self.check === process else { return }
                self.check = nil
                if self.cancelling { return }
                let ok = process.terminationStatus == 0 && response == "200 \(expected)"
                if self.campus { self.monitor.record(ok ? .online : .unavailable) }
                self.connectivity = ok ? "互联网检查通过 · MT7922" : "未确认互联网可用，请重试检查"
                if ok {
                    self.portalRetries = 0
                    self.portalTimer?.invalidate()
                    self.defaults.set(self.target, forKey: "lastOpenSSID")
                    if let address = self.session.bssid {
                        self.defaults.set(["ssid":self.target,"bssid":address], forKey:"verifiedAP")
                    }
                } else if self.campus {
                    self.connectivity = self.monitor.needsLogin ? "认证状态待确认，请重新检查" : "网络检查失败，请检查连接"
                }
                self.schedulePortalCheck()
                self.refresh()
            }
        }
        check = task
        connectivity = "正在检查互联网…"
        do { try task.run() } catch {
            check = nil
            connectivity = "无法启动联网检查"
            if campus { monitor.record(.unavailable) }
            schedulePortalCheck()
        }
        refresh()
    }

    func start(_ action: String, _ ssid: String, channel: Int = 0) {
        guard timer == nil, !pending, !active, let base = Bundle.main.resourcePath else { return }
        logPath = ""
        pending = true
        state = "等待系统授权"
        detail = action.hasPrefix("browse") ? "扫描约需 20 秒" : ssid
        refresh()
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        let allowRecovery = reconnectEnabled && (action == "online" || action == "browse")
        task.arguments = [base + "/authorize.applescript",base,allowRecovery ? action + "-reconnect" : action,ssid,String(getuid())]
        if action == "browse", let saved = defaults.dictionary(forKey:"verifiedAP") as? [String:String],
           let name = saved["ssid"], let address = SessionLog.preferred(saved, for:name) {
            task.arguments?[3] = NetworkInfo.hex(name) + "/" + address
        }
        if channel > 0 {
            task.arguments?.append(contentsOf: ["standard", "channel:" + String(channel)])
        } else if action == "online",
           let address = SessionLog.preferred(defaults.dictionary(forKey:"verifiedAP") as? [String:String], for:ssid) {
            task.arguments?.append(contentsOf: ["standard", "prefer:" + address])
        }
        let pipe = Pipe()
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        task.terminationHandler = { process in
            let result = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
            DispatchQueue.main.async {
                if process.terminationStatus != 0 {
                    self.pending = false
                    self.state = "操作未完成"
                    self.detail = "授权已取消或工具启动失败"
                    self.refresh()
                } else if let path = result.split(whereSeparator: \.isWhitespace).last,
                          Self.validPath(String(path)),
                          let pid = Int32(result.prefix(while: \.isNumber)), pid > 1 {
                    self.operation = action
                    self.target = ssid
                    self.follow(String(path), pid)
                } else { self.finish(-1) }
            }
        }
        do { try task.run() } catch { pending = false; state = "授权工具不可用"; refresh() }
    }

    func follow(_ path: String, _ pid: Int32) {
        logPath = path
        worker = pid
        log = FileHandle(forReadingAtPath: path)
        session = SessionLog()
        cancelling = FileManager.default.fileExists(atPath: path + ".stop")
        defaults.set(["path":path,"operation":operation,"target":target,"pid":String(pid)], forKey:"session")
        state = browsing ? "正在扫描…" : "正在连接…"
        pending = true
        timer?.invalidate()
        let watch = Timer(timeInterval: 1, repeats: true) { [weak self] _ in self?.poll() }
        timer = watch
        refresh()
        RunLoop.main.add(watch, forMode: .common)
        poll()
    }

    func poll() {
        guard let log else { finish(-1); return }
        let ended = kill(worker, 0) != 0 && errno == ESRCH
        let previousCounters = session.counters
        let previousTimeouts = session.linkTimeouts
        let oldRevision = session.revision
        do { session.append(try log.readToEnd() ?? Data()) }
        catch { finish(-1); return }
        if let result = session.result {
            if browsing && (result == 0 || result == 39) {
                networks = session.found.sorted {
                    $0.locked == $1.locked ? $0.ssid < $1.ssid : !$0.locked
                }
            }
            finish(result)
        } else if ended {
            finish(-1)
        } else if !cancelling && choosing && pending {
            networks = session.found.sorted { $0.locked == $1.locked ? $0.ssid < $1.ssid : !$0.locked }
            pending = false
            state = "扫描完成"
            detail = "点击开放网络即可连接，无需再次授权"
            refresh()
        } else if !cancelling && choosing {
            countdown?.title = session.selectionTitle
        } else if !cancelling && !browsing {
            if oldRevision != session.revision && active {
                clearPortalChecks()
                active = false
            }
            let previous = state
            let previousDetail = detail
            let newlyActive = !active && !session.address.isEmpty
            active = !session.address.isEmpty
            pending = !active
            let verb = session.recovery > 0 ? "重连" : "连接"
            state = active ? "已连接 · \(target)" : "\(verb) \(target) · \(session.attempt)/3"
            if newlyActive && primary {
                let path = logPath
                let revision = session.revision
                if session.recovery > 0 { initialCheck = false }
                connectivity = "正在等待系统切换网络…"
                DispatchQueue.main.asyncAfter(deadline: .now() + 2) { [weak self] in
                    if self?.logPath == path && self?.session.revision == revision { self?.verifyInternet() }
                }
            }
            detail = active ? session.address : session.retry.isEmpty ? session.phase : session.retry
            if previous != state || previousDetail != detail || previousCounters != session.counters || previousTimeouts != session.linkTimeouts {
                refresh()
            }
        }
    }

    func clearPortalChecks() {
        portalTimer?.invalidate()
        portalTimer = nil
        portalOpened = false
        portalRetries = 0
        if let check, check.isRunning { check.terminate() }
        check = nil
        connectivity = ""
        monitor = CampusMonitor()
        initialCheck = true
    }

    func finish(_ code: Int) {
        clearPortalChecks()
        timer?.invalidate()
        timer = nil
        try? log?.close()
        log = nil
        if cancelling { rmdir(logPath + ".stop") }
        cancelling = false
        defaults.removeObject(forKey: "session")
        active = false
        pending = false
        if code == 34 {
            state = "未连接"
            detail = session.address.isEmpty ? "已取消" : "已断开"
        } else if code == 39 {
            state = "扫描完成"
            detail = "选择已超时，再次连接时需授权"
        } else if code != 0 {
            state = session.recovery > 0 ? "重连失败 · \(code)" : "操作失败 · \(code)"
            detail = [3:"检查 MT7922 专用桥和固件",5:"已有会话或设备忙",11:"没有找到目标网络",
                      13:"目标接入点已变化",15:"认证失败",16:"关联失败",18:"未收到 DHCP 报价",
                      19:"租约未确认",26:"网关未响应",27:"连接中断",28:"接口配置失败",
                      20:"地址请求被拒绝",23:"固件清理失败",24:"DMA 未能停止",
                      29:"租约已到期",33:"暂不支持加密网络",35:"认证超时",36:"关联超时",
                      37:"网关未响应",40:"无线连接已中断，请重新连接"][code] ?? "请查看本次日志"
        } else if browsing {
            state = "扫描完成"
            detail = networks.isEmpty ? "未发现网络，请重新扫描" : "发现 \(networks.count) 个网络"
        } else {
            state = "未连接"
            detail = "已断开"
        }
        refresh()
    }
}

if CommandLine.arguments.contains("--self-test") {
    var monitor = CampusMonitor()
    monitor.record(.portal)
    precondition(monitor.needsLogin)
    monitor.record(.online)
    precondition(!monitor.needsLogin && monitor.delay(enabled:true,retries:0) == 120)
    monitor.record(.portal)
    precondition(monitor.confirming && !monitor.needsLogin && monitor.delay(enabled:true,retries:0) == 12)
    monitor.record(.unavailable)
    monitor.record(.unavailable)
    precondition(monitor.failures == 2 && !monitor.needsLogin && !monitor.confirming)
    monitor.record(.portal)
    precondition(!monitor.needsLogin)
    monitor.record(.portal)
    precondition(monitor.needsLogin && monitor.failures == 0)
    monitor.record(.online)
    precondition(!monitor.needsLogin && monitor.delay(enabled:false,retries:0) == nil)
    precondition(monitor.delay(enabled:false,retries:5) == 12)
    print("PASS campus expiry confirmation, transient failures, recovery and monitoring opt-out")
    let ip = "192.0.2.10"
    precondition(CampusPortal.shouldOpen(intercepted:true,always:false,opened:false,sameSource:true))
    precondition(CampusPortal.shouldOpen(intercepted:false,always:true,opened:false,sameSource:true))
    precondition(!CampusPortal.shouldOpen(intercepted:true,always:true,opened:true,sameSource:true))
    precondition(!CampusPortal.shouldOpen(intercepted:false,always:true,opened:false,sameSource:false))
    precondition(CampusPortal.eligible("CampusWiFi",ip) && CampusPortal.eligible("CampusWiFi","198.51.100.1"))
    precondition(!CampusPortal.eligible("other",ip) && !CampusPortal.eligible("CampusWiFi","203.0.113.1"))
    for response in ["\n302 \(ip)", "\n511 \(ip)", "<html>login</html>\n200 \(ip)"] {
        precondition(CampusPortal.intercepted(Data(response.utf8),expected:ip))
    }
    for response in ["<HTML><BODY>Success</BODY></HTML>\n200 \(ip)", "\n000 \(ip)", "\n302 10.0.0.1", "\n200 \(ip)", ""] {
        precondition(!CampusPortal.intercepted(Data(response.utf8),expected:ip))
    }
    print("PASS captive portal redirect, login HTML, success, timeout and source address checks")
    var choice = SessionLog()
    choice.append(Data("MTK_NETWORK 1 0 412042\nMTK_CHOOSE 90\n".utf8))
    precondition(choice.choosing && NetworkInfo.hex(choice.found[0].ssid) == "412042")
    choice.append(Data("MTK_REMAIN 81\nMTK_REMAIN 88\nMTK_REMAIN -1\n".utf8))
    precondition(choice.secondsLeft == 81)
    choice.append(Data("MTK_CHOSEN 412042\nMTK_ATTEMPT 1\n".utf8))
    precondition(!choice.choosing && choice.found.isEmpty)
    choice.append(Data("[地址分配] 事务1 discover 第2次\n".utf8))
    precondition(choice.phase == "正在获取 IP 地址 · 第2次")
    choice.append(Data("MTK_RETRY 18 2\n".utf8))
    precondition(choice.retry.contains("获取 IP 超时"))
    choice.append(Data("MTK_ATTEMPT 2\n".utf8))
    precondition(choice.retry.isEmpty && choice.phase == "正在准备网卡…")
    precondition(NetworkInfo("MTK_NETWORK 1 0 43616d70757357694669")?.ssid == "CampusWiFi")
    precondition(NetworkInfo("MTK_NETWORK 6 1 412042")?.locked == true)
    precondition(NetworkInfo("MTK_NETWORK 6 0 0a") == nil)
    precondition(NetworkInfo("MTK_NETWORK 6 0 ff") == nil)
    for ch in [1,6,11,13,36,40,44,48,149,153,157,161,165] {
        precondition(NetworkInfo("MTK_NETWORK " + String(ch) + " 0 41")?.channel == ch)
    }
    for ch in [0,14,35,52,100,166] {
        precondition(NetworkInfo("MTK_NETWORK " + String(ch) + " 0 41") == nil)
    }
    precondition(MTKMenu.validPath("/var/tmp/mtk-menu.kFmf9oxi"))
    precondition(!MTKMenu.validPath("/var/tmp/mtk-menu.12345678/other"))
    var sample = SessionLog()
    sample.append(Data("目标=02:00:00:00:00:18 信道=1\n".utf8))
    precondition(sample.bssid == "02:00:00:00:00:18")
    let preferred = ["ssid":"test","bssid":sample.bssid!]
    precondition(SessionLog.preferred(preferred, for:"test") == sample.bssid)
    precondition(SessionLog.preferred(preferred, for:"Test") == nil)
    precondition(SessionLog.preferred(["ssid":"test","bssid":"ff:ff:ff:ff:ff:ff"], for:"test") == nil)
    precondition(SessionLog.preferred(["ssid":"é","bssid":sample.bssid!], for:"e\u{301}") == nil)
    for byte in "MTK_ATTEMPT 1\n接口 utun8 地址 1 网关 2 DNS 3\nIPv4 累计发送 12 收到 34 去重 0\n".utf8 {
        sample.append(Data([byte]))
    }
    precondition(sample.address.contains("utun8") && sample.counters.contains("34") && sample.bssid == nil)
    sample.append(Data("MTK_RETRY 11 2\nMTK_ATTEMPT 2\nMTK_EXIT 3".utf8))
    precondition(sample.attempt == 2 && sample.address.isEmpty && sample.result == nil)
    sample.append(Data("4\n".utf8))
    precondition(sample.result == 34)
    print("PASS SimpleMTK R2 network parsing and session transitions")
    exit(0)
}
let app = NSApplication.shared
let delegate = MTKMenu()
app.delegate = delegate
app.run()
