import Cocoa
import Security
import Darwin

enum LaunchAgent {
    static let label = "com.laobamac.SimpleMTK.R2"
    static var plistURL: URL {
        FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/LaunchAgents/\(label).plist")
    }
    static var isEnabled: Bool {
        FileManager.default.fileExists(atPath: plistURL.path)
    }
    @discardableResult
    static func setEnabled(_ enable: Bool, bundlePath: String = Bundle.main.bundlePath) -> Bool {
        let fm = FileManager.default
        if !enable {
            try? fm.removeItem(at: plistURL)
            return !isEnabled
        }
        let dir = plistURL.deletingLastPathComponent()
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        let plist: [String: Any] = [
            "Label": label,
            "ProgramArguments": ["/usr/bin/open", "-a", bundlePath],
            "RunAtLoad": true,
            "LimitLoadToSessionType": "Aqua"
        ]
        guard let data = try? PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0) else {
            return false
        }
        do {
            try data.write(to: plistURL, options: .atomic)
            return true
        } catch {
            return false
        }
    }
}

enum WiFiKeychain {
    static let service = "com.laobamac.SimpleMTK.R2.wifi"

    @discardableResult
    static func save(ssid: String, password: String) -> Bool {
        let data = Data(password.utf8)
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: ssid
        ]
        let attrs: [String: Any] = [kSecValueData as String: data]
        let status = SecItemUpdate(query as CFDictionary, attrs as CFDictionary)
        if status == errSecItemNotFound {
            var add = query
            add[kSecValueData as String] = data
            return SecItemAdd(add as CFDictionary, nil) == errSecSuccess
        }
        return status == errSecSuccess
    }

    static func load(ssid: String) -> String? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: ssid,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne
        ]
        var result: AnyObject?
        guard SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess,
              let data = result as? Data,
              let pwd = String(data: data, encoding: .utf8),
              (8...64).contains(pwd.utf8.count) else { return nil }
        return pwd
    }

    static func delete(ssid: String) {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: ssid
        ]
        SecItemDelete(query as CFDictionary)
    }

    static func savedSSIDs() -> [String] {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecReturnAttributes as String: true,
            kSecMatchLimit as String: kSecMatchLimitAll
        ]
        var result: AnyObject?
        guard SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess,
              let items = result as? [[String: Any]] else { return [] }
        return items.compactMap { $0[kSecAttrAccount as String] as? String }.sorted()
    }
}

struct NetworkInfo {
    static func hex(_ name: String) -> String {
        name.utf8.map { String(format:"%02x",$0) }.joined()
    }
    let ssid: String
    let channel: Int
    let locked: Bool
    let rssi: Int?

    init?(_ line: String) {
        let fields = line.split(separator: " ")
        guard (fields.count == 4 || fields.count == 5), fields[0] == "MTK_NETWORK",
              let number = Int(fields[1]), (1...13).contains(number) || [36,40,44,48,52,56,60,64,149,153,157,161,165].contains(number),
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
        var dbm: Int? = nil
        if fields.count == 5 {
            guard let parsed = Int(fields[4]), (-110...0).contains(parsed) else { return nil }
            dbm = parsed
        }
        ssid = name
        channel = number
        locked = fields[2] == "1"
        rssi = dbm
    }
}

struct MergedNetwork {
    let ssid: String
    let locked: Bool
    let bestChannel: Int
    let bestRSSI: Int?
    let has5G: Bool
    let has2G: Bool
    let bandBadge: String
    let tooltipDetail: String

    static func merge(_ list: [NetworkInfo]) -> [MergedNetwork] {
        struct Key: Hashable { let ssid: String; let locked: Bool }
        var groups = [Key: [NetworkInfo]]()
        for item in list {
            groups[Key(ssid: item.ssid, locked: item.locked), default: []].append(item)
        }
        var result = [MergedNetwork]()
        for (key, items) in groups {
            let fives = items.filter { $0.channel > 13 }
            let twos = items.filter { $0.channel <= 13 }
            let has5 = !fives.isEmpty
            let has2 = !twos.isEmpty
            let best5 = fives.max { ($0.rssi ?? -999) < ($1.rssi ?? -999) }
            let best2 = twos.max { ($0.rssi ?? -999) < ($1.rssi ?? -999) }
            let chosen = best5 ?? best2 ?? items[0]
            let bestRSSI = items.compactMap(\.rssi).max()
            let badge: String
            if has5 && has2 {
                badge = "2.4 / 5 GHz"
            } else if has5 {
                badge = "5 GHz · Ch \(chosen.channel)"
            } else {
                badge = "2.4 GHz · Ch \(chosen.channel)"
            }
            let parts = items.sorted {
                let a5 = $0.channel > 13, b5 = $1.channel > 13
                if a5 != b5 { return a5 }
                return ($0.rssi ?? -999) > ($1.rssi ?? -999)
            }.map { n -> String in
                let b = n.channel > 13 ? "5 GHz" : "2.4 GHz"
                let r = n.rssi.map { " \($0) dBm" } ?? ""
                return "\(b) 信道 \(n.channel)\(r)"
            }
            result.append(MergedNetwork(
                ssid: key.ssid,
                locked: key.locked,
                bestChannel: chosen.channel,
                bestRSSI: bestRSSI,
                has5G: has5,
                has2G: has2,
                bandBadge: badge,
                tooltipDetail: parts.joined(separator: " · ")
            ))
        }
        return result.sorted {
            if $0.has5G != $1.has5G { return $0.has5G }
            let ar = $0.bestRSSI ?? -999, br = $1.bestRSSI ?? -999
            if ar != br { return ar > br }
            if $0.locked != $1.locked { return !$0.locked }
            return $0.ssid < $1.ssid
        }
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
    var channel: Int = 0
    var bandLabel: String { channel > 13 ? "5 GHz" : (channel > 0 ? "2.4 GHz" : "") }
    var rssi: Int? = nil
    var iface = ""
    var routerIP = ""
    var dnsIP = ""
    var txStats = ""
    var renewStats = ""
    var wpa2Active = false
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
        iface = ""
        localIP = ""
        routerIP = ""
        dnsIP = ""
        gateway = ""
        accessPoint = ""
        channel = 0
        rssi = nil
        counters = ""
        txStats = ""
        renewStats = ""
        wpa2Active = false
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
            case "[WPA2]":
                if line.contains("等待 4 次握手") { phase = "正在进行 WPA2 密钥协商…" }
                if line.contains("4 次握手完成") { wpa2Active = true; phase = "WPA2 握手完成，正在获取 IP…" }
            case "MTK_WPA2":
                wpa2Active = true
            case "MTK_RADIO":
                for f in fields.dropFirst() where f.hasPrefix("rcpi=") {
                    if let rcpi = Int(f.dropFirst(5)), rcpi > 0 && rcpi <= 220 {
                        rssi = (rcpi / 2) - 110
                    }
                }
            case "MTK_DHCP_RENEW":
                if fields.count >= 4 && fields[1] == "ok" {
                    var cnt = "", dur = ""
                    for f in fields.dropFirst(2) {
                        if f.hasPrefix("count=") { cnt = String(f.dropFirst(6)) }
                        else if f.hasPrefix("duration=") { dur = String(f.dropFirst(9)) }
                    }
                    if !cnt.isEmpty { renewStats = "已续期 \(cnt) 次" + (dur.isEmpty ? "" : "（\(dur)s）") }
                }
            case "MTK_ADAPT":
                var s = "", a = "", e = ""
                for f in fields.dropFirst() {
                    if f.hasPrefix("samples=") { s = String(f.dropFirst(8)) }
                    else if f.hasPrefix("accepted=") { a = String(f.dropFirst(9)) }
                    else if f.hasPrefix("errors=") { e = String(f.dropFirst(7)) }
                }
                if !s.isEmpty && !a.isEmpty { txStats = "有效 \(a)/\(s) · 错误 \(e.isEmpty ? "0" : e)" }
            case "[地址分配]" where fields.count == 4:
                if fields[2] == "discover" { phase = "正在获取 IP 地址 · \(fields[3])" }
                if fields[2] == "request" { phase = "正在确认 IP 租约 · \(fields[3])" }
            case "[DHCP事件]":
                if line.contains("开始事务2") { phase = "正在重新获取 IP 地址…" }
                if line.contains("租约确认") { phase = "正在配置网关和网络接口…" }
            case "MTK_NETWORK":
                if let network = NetworkInfo(line) { found.append(network) }
            case "接口" where fields.count >= 8 && fields[1].hasPrefix("utun"):
                iface = String(fields[1])
                address = "\(fields[1])  ·  \(fields[3])"
                localIP = String(fields[3])
                routerIP = String(fields[5])
                dnsIP = String(fields[7])
                gateway = "网关 \(fields[5])  ·  DNS \(fields[7])"
            case "IPv4" where fields.count >= 5 && fields[1] == "累计发送":
                counters = "↑ \(fields[2])  ↓ \(fields[4])"
            case "MTK_EXIT" where fields.count == 2:
                choosing = false
                result = Int(fields[1]) ?? -1
            default:
                if line.hasPrefix("== START_HW_SCAN ") { phase = "正在扫描接入点…" }
                if line.hasPrefix("目标=") {
                    accessPoint = line
                    phase = "正在确认接入点…"
                    for f in fields where f.hasPrefix("信道=") {
                        if let ch = Int(f.dropFirst(3)) { channel = ch }
                    }
                }
                if line.hasPrefix("== AUTH(open)") { phase = "正在认证…" }
                if line.hasPrefix("== ASSOC_REQ ") { phase = "正在关联接入点…" }
            }
        }
    }
}

final class MTKIcons: StatusBarIconProvider {
    private static func wifiSymbol(level: Double) -> NSImage {
        let img = NSImage(systemSymbolName: "wifi", variableValue: level, accessibilityDescription: "Wi-Fi")
            ?? NSImage(systemSymbolName: "wifi")!
        img.isTemplate = true
        return img
    }
    var transition: CATransition? { nil }
    var off: NSImage {
        let img = NSImage(systemSymbolName: "wifi.slash")!
        img.isTemplate = true
        return img
    }
    var connected: NSImage { Self.wifiSymbol(level: 1.0) }
    var disconnected: NSImage { Self.wifiSymbol(level: 0.0) }
    var warning: NSImage {
        let img = NSImage(systemSymbolName: "wifi.exclamationmark") ?? off
        img.isTemplate = true
        return img
    }
    var scanning: [NSImage] {
        [0.0, 0.34, 0.67, 1.0].map { Self.wifiSymbol(level: $0) }
    }
    func getRssiImage(_ RSSI: Int16) -> NSImage? {
        if RSSI >= -55 { return Self.wifiSymbol(level: 1.0) }
        if RSSI >= -70 { return Self.wifiSymbol(level: 0.67) }
        return Self.wifiSymbol(level: 0.34)
    }
}

private final class ModernCircleSignalView: NSView {
    private let signalView = NSImageView()
    private var isActive = false

    static func signalLevel(_ rssi: Int?) -> Double {
        guard let rssi else { return 1.0 }
        if rssi >= -55 { return 1.0 }
        if rssi >= -70 { return 0.66 }
        return 0.33
    }

    init(active: Bool, rssi: Int? = nil) {
        self.isActive = active
        super.init(frame: .zero)
        translatesAutoresizingMaskIntoConstraints = false
        let img = NSImage(systemSymbolName: "wifi", variableValue: Self.signalLevel(rssi), accessibilityDescription: nil)?
            .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 13, weight: .semibold))
        signalView.image = img
        signalView.imageScaling = .scaleProportionallyUpOrDown
        signalView.contentTintColor = active ? .white : .controlTextColor
        signalView.translatesAutoresizingMaskIntoConstraints = false
        addSubview(signalView)
        NSLayoutConstraint.activate([
            signalView.centerXAnchor.constraint(equalTo: centerXAnchor),
            signalView.centerYAnchor.constraint(equalTo: centerYAnchor),
            signalView.widthAnchor.constraint(equalToConstant: 16),
            signalView.heightAnchor.constraint(equalToConstant: 16)
        ])
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func draw(_ dirtyRect: NSRect) {
        super.draw(dirtyRect)
        let path = NSBezierPath(ovalIn: NSRect(x: 1, y: 1, width: 26, height: 26))
        (isActive ? NSColor.controlAccentColor : NSColor.quaternaryLabelColor).setFill()
        path.fill()
    }
}

private final class ModernNetworkRowView: SelectableMenuItemView {
    init(ssid: String, bandText: String, is5G: Bool, locked: Bool, connected: Bool, rssi: Int? = nil) {
        super.init(height: .networkModern, hoverStyle: .greytint)
        let circle = ModernCircleSignalView(active: connected, rssi: rssi)
        let ssidLabel = NSTextField(labelWithString: ssid)
        ssidLabel.font = NSFont.menuFont(ofSize: 0)
        ssidLabel.textColor = .controlTextColor
        ssidLabel.lineBreakMode = .byTruncatingTail
        ssidLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        let bandLabel = NSTextField(labelWithString: bandText)
        bandLabel.font = NSFont.systemFont(ofSize: 11, weight: .medium)
        bandLabel.textColor = is5G ? .controlAccentColor : .secondaryLabelColor
        bandLabel.setContentHuggingPriority(.required, for: .horizontal)
        bandLabel.setContentCompressionResistancePriority(.required, for: .horizontal)

        let lockView = NSImageView()
        lockView.image = NSImage(systemSymbolName: "lock.fill")?
            .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 11, weight: .medium))
        lockView.contentTintColor = .secondaryLabelColor
        lockView.isHidden = !locked
        lockView.setContentHuggingPriority(.required, for: .horizontal)

        addSubview(circle)
        addSubview(ssidLabel)
        addSubview(bandLabel)
        addSubview(lockView)
        setupLayout()

        var constraints: [NSLayoutConstraint] = [
            circle.centerYAnchor.constraint(equalTo: centerYAnchor),
            circle.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 12),
            circle.widthAnchor.constraint(equalToConstant: 28),
            circle.heightAnchor.constraint(equalToConstant: 28),

            ssidLabel.centerYAnchor.constraint(equalTo: centerYAnchor),
            ssidLabel.leadingAnchor.constraint(equalTo: circle.trailingAnchor, constant: 8),

            lockView.centerYAnchor.constraint(equalTo: centerYAnchor),
            lockView.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -12),
            lockView.widthAnchor.constraint(equalToConstant: locked ? 14 : 0),

            bandLabel.centerYAnchor.constraint(equalTo: centerYAnchor),
            bandLabel.leadingAnchor.constraint(greaterThanOrEqualTo: ssidLabel.trailingAnchor, constant: 8),
            bandLabel.trailingAnchor.constraint(equalTo: lockView.leadingAnchor, constant: locked ? -6 : 0)
        ]
        if bandText.isEmpty {
            bandLabel.isHidden = true
            constraints.append(ssidLabel.trailingAnchor.constraint(lessThanOrEqualTo: lockView.leadingAnchor, constant: -6))
        }
        NSLayoutConstraint.activate(constraints)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func mouseUp(with event: NSEvent) {
        performMenuItemAction()
    }
}

private final class ModernClickRowView: SelectableMenuItemView {
    init(title: String, checked: Bool = false, enabled: Bool = true) {
        super.init(height: .textModern, hoverStyle: enabled ? .greytint : .none)
        let label = NSTextField(labelWithString: title)
        label.font = NSFont.menuFont(ofSize: 0)
        label.textColor = enabled ? .controlTextColor : .tertiaryLabelColor
        addSubview(label)
        var constraints: [NSLayoutConstraint] = [
            label.centerYAnchor.constraint(equalTo: centerYAnchor),
            label.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 14)
        ]
        if checked {
            let mark = NSImageView()
            mark.image = NSImage(systemSymbolName: "checkmark")?
                .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 11, weight: .semibold))
            mark.contentTintColor = .controlAccentColor
            addSubview(mark)
            constraints += [
                mark.centerYAnchor.constraint(equalTo: centerYAnchor),
                mark.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -14),
                label.trailingAnchor.constraint(lessThanOrEqualTo: mark.leadingAnchor, constant: -8)
            ]
        } else {
            constraints.append(label.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor, constant: -14))
        }
        setupLayout()
        NSLayoutConstraint.activate(constraints)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func mouseUp(with event: NSEvent) {
        performMenuItemAction()
    }
}

final class PasswordWindow: NSWindow, NSTextFieldDelegate {
    private let secureField = NSSecureTextField()
    private let plainField = NSTextField()
    private let showBox = NSButton(checkboxWithTitle: "显示密码", target: nil, action: nil)
    private let rememberBox = NSButton(checkboxWithTitle: "记住此网络（保存到钥匙串）", target: nil, action: nil)
    private let errorLabel = NSTextField(labelWithString: "")
    private let connectButton = NSButton(title: "连接", target: nil, action: nil)
    private var onSubmit: ((String, Bool) -> Void)?

    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { true }

    init(ssid: String, primary: Bool, onSubmit: @escaping (String, Bool) -> Void) {
        self.onSubmit = onSubmit
        super.init(
            contentRect: NSRect(x: 0, y: 0, width: 380, height: 215),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        title = "连接 WPA2 网络"
        isReleasedWhenClosed = false
        level = .floating

        let content = NSView(frame: NSRect(x: 0, y: 0, width: 380, height: 215))

        let titleLabel = NSTextField(labelWithString: "Wi-Fi 网络「\(ssid)」需要 WPA2 密码")
        titleLabel.font = NSFont.boldSystemFont(ofSize: 13)
        titleLabel.frame = NSRect(x: 20, y: 174, width: 340, height: 20)

        let subLabel = NSTextField(labelWithString: primary ? "连接后将切换系统默认 IPv4 和 DNS。" : "仅测试接口，保留当前默认网络。")
        subLabel.font = NSFont.systemFont(ofSize: 11)
        subLabel.textColor = .secondaryLabelColor
        subLabel.frame = NSRect(x: 20, y: 152, width: 340, height: 16)

        let pwdLabel = NSTextField(labelWithString: "密码：")
        pwdLabel.font = NSFont.systemFont(ofSize: 13)
        pwdLabel.alignment = .right
        pwdLabel.frame = NSRect(x: 20, y: 115, width: 52, height: 20)

        let fieldFrame = NSRect(x: 78, y: 113, width: 282, height: 24)
        secureField.frame = fieldFrame
        secureField.placeholderString = "8–63 位 WPA2 密码"
        secureField.delegate = self

        plainField.frame = fieldFrame
        plainField.placeholderString = "8–63 位 WPA2 密码"
        plainField.isHidden = true
        plainField.delegate = self

        showBox.frame = NSRect(x: 78, y: 84, width: 120, height: 20)
        showBox.target = self
        showBox.action = #selector(toggleShow)

        rememberBox.frame = NSRect(x: 78, y: 58, width: 260, height: 20)
        rememberBox.state = .on

        errorLabel.font = NSFont.systemFont(ofSize: 11)
        errorLabel.textColor = .systemRed
        errorLabel.frame = NSRect(x: 78, y: 36, width: 282, height: 16)

        let cancelButton = NSButton(title: "取消", target: self, action: #selector(cancelClicked))
        cancelButton.frame = NSRect(x: 196, y: 12, width: 78, height: 28)
        cancelButton.keyEquivalent = "\u{1b}"

        connectButton.target = self
        connectButton.action = #selector(connectClicked)
        connectButton.frame = NSRect(x: 282, y: 12, width: 78, height: 28)
        connectButton.keyEquivalent = "\r"
        connectButton.bezelStyle = .rounded

        [titleLabel, subLabel, pwdLabel, secureField, plainField, showBox, rememberBox, errorLabel, cancelButton, connectButton]
            .forEach { content.addSubview($0) }
        contentView = content
        initialFirstResponder = secureField
    }

    func showAndFocus() {
        center()
        NSApp.activate(ignoringOtherApps: true)
        makeKeyAndOrderFront(nil)
        makeFirstResponder(showBox.state == .on ? plainField : secureField)
    }

    private var currentPassword: String {
        showBox.state == .on ? plainField.stringValue : secureField.stringValue
    }

    @objc private func toggleShow() {
        if showBox.state == .on {
            plainField.stringValue = secureField.stringValue
            secureField.isHidden = true
            plainField.isHidden = false
            makeFirstResponder(plainField)
        } else {
            secureField.stringValue = plainField.stringValue
            plainField.isHidden = true
            secureField.isHidden = false
            makeFirstResponder(secureField)
        }
    }

    @objc private func cancelClicked() {
        onSubmit = nil
        close()
    }

    @objc private func connectClicked() {
        let pwd = currentPassword
        guard (8...64).contains(pwd.utf8.count) else {
            errorLabel.stringValue = "密码长度需为 8–63 位字符（或 64 位十六进制）"
            makeFirstResponder(showBox.state == .on ? plainField : secureField)
            return
        }
        let remember = rememberBox.state == .on
        let callback = onSubmit
        onSubmit = nil
        close()
        callback?(pwd, remember)
    }
}

final class MTKMenu: NSObject, NSApplicationDelegate, NSMenuDelegate {
    let bar = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    let menu = NSMenu()
    var networks = [NetworkInfo]()
    var primary = true
    var check: Process?
    var connectivity = ""
    var portalOpened = false
    var portalTimer: Timer?
    var probeEpoch = 0
    var monitor = CampusMonitor()
    var monitorEnabled: Bool { !defaults.bool(forKey:"disableCampusMonitor") }
    var initialCheck = true
    var reconnectEnabled: Bool { !defaults.bool(forKey:"disableReconnect") }
    var autoConnectEnabled: Bool { !defaults.bool(forKey:"disableAutoConnect") }
    var autoConnecting = false
    var wifiProbeContext: CampusPortal.ProbeContext? {
        guard active, primary else { return nil }
        return CampusPortal.probeContext(interface: session.iface, ip: session.localIP)
    }
    var campus: Bool {
        active && primary && CampusPortal.eligible(target, session.localIP, session.iface)
    }
    var pending = false
    var active = false
    var cancelling = false
    var usingPSK = false
    var usedSavedPSK = false
    var pendingSavePassword: (ssid: String, password: String)?
    var pendingConnect: (ssid: String, channel: Int, pskFile: String?)?
    var passwordWindow: PasswordWindow?
    var savedSSIDsCache = [String]()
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
    var transitionTimer: Timer?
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
        savedSSIDsCache = WiFiKeychain.savedSSIDs()
        checkHelper()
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
            usingPSK = session["psk"] == "1"
            primary = operation != "scoped" && operation != "browse-scoped"
            follow(path, pid)
        }
        refresh()
        if CommandLine.arguments.contains("--scan") && !pending && !active {
            scan()
        } else if !CommandLine.arguments.contains("--no-auto-connect"),
                  autoConnectEnabled, helperReady, timer == nil, !pending, !active, hasKnownNetworks {
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) { [weak self] in
                guard let self, self.autoConnectEnabled, self.helperReady,
                      self.timer == nil, !self.pending, !self.active, self.hasKnownNetworks else { return }
                self.autoConnecting = true
                self.scan()
            }
        }
    }

    var hasKnownNetworks: Bool {
        if let open = defaults.string(forKey: "lastOpenSSID"), !open.isEmpty { return true }
        if !savedSSIDsCache.isEmpty { return true }
        if let last = defaults.dictionary(forKey: "lastConnected") as? [String:String],
           let ssid = last["ssid"], !ssid.isEmpty { return true }
        return false
    }

    static func pickAutoConnect(_ merged: [MergedNetwork], lastSSID: String?, lastOpen: String?, savedWPA2: Set<String>) -> MergedNetwork? {
        let candidates = merged.filter { net in
            if net.locked { return savedWPA2.contains(net.ssid) }
            return net.ssid == lastOpen || net.ssid == lastSSID
        }
        guard !candidates.isEmpty else { return nil }
        if let lastSSID, let preferred = candidates.first(where: { $0.ssid == lastSSID }) {
            return preferred
        }
        return candidates.first
    }

    static let helperPath = HelperCompatibility.root + "/helper.sh"
    var helperInstalled: Bool { FileManager.default.isExecutableFile(atPath: Self.helperPath) }
    // Do not compare firmware on every status animation or log refresh.
    var helperReady = false
    func checkHelper() {
        helperReady = Bundle.main.resourcePath.map { HelperCompatibility.matches($0) } ?? false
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

    @discardableResult
    func addClick(_ title: String, _ action: Selector, enabled: Bool = true, checked: Bool = false) -> NSMenuItem {
        let row = add(title, action, enabled: enabled)
        row.view = ModernClickRowView(title: title, checked: checked, enabled: enabled)
        return row
    }

    func addInfo(_ key: String, _ value: String, inset: KeyValueMenuItemView.Inset = .staInfo) {
        guard !value.isEmpty else { return }
        add(key + value).view = KeyValueMenuItemView(key: key, value: value, inset: inset)
    }

    func playPowerTransition(turningOn: Bool) {
        transitionTimer?.invalidate()
        transitionTimer = nil
        let frames: [NSImage] = turningOn
            ? [0.0, 0.34, 0.67, 1.0].map {
                let img = NSImage(systemSymbolName: "wifi", variableValue: $0, accessibilityDescription: nil) ?? NSImage(systemSymbolName: "wifi")!
                img.isTemplate = true
                return img
            }
            : ([1.0, 0.67, 0.34, 0.0].map {
                let img = NSImage(systemSymbolName: "wifi", variableValue: $0, accessibilityDescription: nil) ?? NSImage(systemSymbolName: "wifi")!
                img.isTemplate = true
                return img
            } + [{ let img = NSImage(systemSymbolName: "wifi.slash")!; img.isTemplate = true; return img }()])
        var idx = 0
        let t = Timer(timeInterval: 0.08, repeats: true) { [weak self] timer in
            guard let self else { timer.invalidate(); return }
            if idx >= frames.count {
                timer.invalidate()
                self.transitionTimer = nil
                return
            }
            self.bar.button?.image = frames[idx]
            idx += 1
        }
        transitionTimer = t
        RunLoop.main.add(t, forMode: .common)
        t.fire()
    }

    func applyBarIcon(warning: Bool) {
        guard transitionTimer == nil else { return }
        if cancelling {
            icon.off()
        } else if pending {
            icon.connecting()
        } else if warning {
            icon.warning()
        } else if active {
            if let rssi = session.rssi {
                icon.signalStrength(rssi: Int16(clamping: rssi))
            } else {
                icon.connected()
            }
        } else if state == "扫描完成" {
            icon.disconnected()
        } else if state == "未连接" {
            icon.off()
        } else {
            icon.warning()
        }
    }

    func refresh() {
        let warning = campus && !cancelling && (monitor.needsLogin || monitor.failures >= 2)
        applyBarIcon(warning: warning)
        bar.button?.toolTip = "SimpleMTK · \(state) · \(detail)"
        menu.removeAllItems()
        bar.button?.title = cancelling ? " 断开中" : ""
        if warning {
            bar.button?.title = monitor.needsLogin ? " 需认证" : " 待检查"
            bar.button?.toolTip = "SimpleMTK · \(connectivity)"
        }

        let switchItem = NSMenuItem()
        let switchView = StateSwitchMenuItemView(title: "Wi-Fi") { [weak self] sender in
            guard let self else { return }
            self.menu.cancelTracking()
            if sender.state == .on {
                if !self.active && !self.pending && self.timer == nil {
                    self.playPowerTransition(turningOn: true)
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

        if !active && (pending || cancelling || (state != "未连接" && state != "扫描完成")) {
            addInfo("状态：", "\(state) · \(detail)", inset: .standard)
        }
        menu.addItem(.separator())

        if timer != nil && !choosing {
            if active {
                add("已知网络").view = SectionMenuItemView(title: "已知网络")
                let is5G = session.channel > 13
                let bandText = session.channel > 0 ? "\(session.bandLabel) · Ch \(session.channel)" : ""
                let secured = usingPSK || session.wpa2Active
                let curRow = add(target, #selector(stop), enabled: !cancelling)
                curRow.view = ModernNetworkRowView(ssid: target, bandText: bandText, is5G: is5G, locked: secured, connected: !cancelling, rssi: session.rssi)
                curRow.toolTip = "点击断开 \(target)"

                addInfo("接口：", session.iface)
                addInfo("IP 地址：", session.localIP)
                addInfo("路由器：", session.routerIP)
                addInfo("DNS：", session.dnsIP)
                if primary {
                    addInfo("互联网：", connectivity.isEmpty ? "已接管系统默认网络" : connectivity)
                } else {
                    addInfo("模式：", "仅测试接口（保留原默认网络）")
                }
                addInfo("安全性：", secured ? "WPA2-Personal (CCMP-128)" : "开放网络")
                if let bssid = session.bssid { addInfo("BSSID：", bssid) }
                if session.channel > 0 { addInfo("信道：", "\(session.channel) (\(session.bandLabel))") }
                if let dbm = session.rssi { addInfo("信号强度：", "\(dbm) dBm") }
                if !session.renewStats.isEmpty { addInfo("租约续期：", session.renewStats) }
                if !session.counters.isEmpty { addInfo("数据流量：", session.counters) }
                if session.linkTimeouts > 0 {
                    addInfo("无线链路：", "复核中 · 确认超时 \(session.linkTimeouts)/3")
                } else if !session.txStats.isEmpty {
                    addInfo("无线回执：", session.txStats)
                }

                menu.addItem(.separator())
                addClick("断开 \(target)", #selector(stop), enabled: !cancelling)
                if secured && savedSSIDsCache.contains(target) {
                    let forget = addClick("忘记「\(target)」密码", #selector(forgetSaved(_:)), enabled: !cancelling)
                    forget.representedObject = target
                }
                if primary {
                    if campus {
                        addClick("打开校园网认证页", #selector(openPortal), enabled: !cancelling)
                        addClick("定期检查校园网认证", #selector(toggleMonitor), enabled: !cancelling, checked: monitorEnabled)
                    }
                    addClick("重新检查联网", #selector(verifyInternet), enabled: check == nil && !cancelling)
                }
            } else {
                let cancel = browsing ? "取消扫描" : session.recovery > 0 ? "取消重连" : "取消连接"
                addClick(cancel, #selector(stop), enabled: !cancelling)
                if browsing {
                    let merged = MergedNetwork.merge(networks)
                    let savedSet = Set(savedSSIDsCache)
                    if !merged.isEmpty {
                        menu.addItem(.separator())
                        add("已发现网络  (\(merged.count))").view = SectionMenuItemView(title: "已发现网络  (\(merged.count))")
                        for net in merged {
                            let savedTag = (net.locked && savedSet.contains(net.ssid)) ? " · 已存" : ""
                            let row = add(net.ssid, #selector(join(_:)), enabled: !cancelling)
                            row.representedObject = net
                            row.tag = net.bestChannel
                            row.toolTip = "\(net.locked ? "WPA2-Personal" : "开放网络") · \(net.tooltipDetail)\(savedTag)"
                            row.view = ModernNetworkRowView(
                                ssid: net.ssid,
                                bandText: "\(net.bandBadge)\(savedTag)",
                                is5G: net.has5G,
                                locked: net.locked,
                                connected: false,
                                rssi: net.bestRSSI
                            )
                        }
                    }
                }
            }
        } else {
            let merged = MergedNetwork.merge(networks)
            let savedWPA2 = savedSSIDsCache
            let savedSet = Set(savedWPA2)
            let recentOpen = defaults.string(forKey: "lastOpenSSID") ?? ""
            let knownOpenMissing = !choosing && !recentOpen.isEmpty && !merged.contains(where: { $0.ssid == recentOpen })
            let knownWPA2Missing = !choosing ? savedWPA2.filter { s in !merged.contains(where: { $0.ssid == s }) } : []
            if knownOpenMissing || !knownWPA2Missing.isEmpty {
                add("已知网络").view = SectionMenuItemView(title: "已知网络")
                if knownOpenMissing {
                    let row = add(recentOpen, #selector(join(_:)), enabled: !pending)
                    row.representedObject = recentOpen
                    row.view = ModernNetworkRowView(ssid: recentOpen, bandText: "开放", is5G: false, locked: false, connected: false)
                }
                for ssid in knownWPA2Missing {
                    let row = add(ssid, #selector(joinSavedWPA2(_:)), enabled: !pending)
                    row.representedObject = ssid
                    row.view = ModernNetworkRowView(ssid: ssid, bandText: "已存密码", is5G: false, locked: true, connected: false)
                }
                menu.addItem(.separator())
            }

            let title = merged.isEmpty ? "其他网络" : "其他网络  (\(merged.count))"
            add(title).view = SectionMenuItemView(title: title)
            if choosing {
                let cd = add(session.selectionTitle)
                cd.view = KeyValueMenuItemView(key: "", value: session.selectionTitle, inset: .standard)
                countdown = cd
                addClick("结束本次选择", #selector(stop), enabled: !cancelling)
            }

            for net in merged {
                let savedTag = (net.locked && savedSet.contains(net.ssid)) ? " · 已存" : ""
                let row = add(net.ssid, #selector(join(_:)), enabled: !pending && !cancelling)
                row.representedObject = net
                row.tag = net.bestChannel
                row.toolTip = "\(net.locked ? "WPA2-Personal" : "开放网络") · \(net.tooltipDetail)\(savedTag)"
                row.view = ModernNetworkRowView(
                    ssid: net.ssid,
                    bandText: "\(net.bandBadge)\(savedTag)",
                    is5G: net.has5G,
                    locked: net.locked,
                    connected: false,
                    rssi: net.bestRSSI
                )
            }

            if !choosing {
                addClick("扫描附近网络", #selector(scan), enabled: !pending)
                addClick("其他网络…", #selector(enterSSID), enabled: !pending)
            }
        }

        menu.addItem(.separator())
        addInfo("网络模式：", primary ? "系统默认 IPv4 / DNS" : "仅测试接口", inset: .standard)
        if primary && !pending && !cancelling && (!active || campus) {
            addClick("连接校园网时总是打开认证页", #selector(togglePortal), checked: defaults.bool(forKey: "alwaysOpenCampus"))
        }
        if timer == nil && !pending && !active {
            if primary {
                addClick("掉线后自动重连（最多 3 次）", #selector(toggleReconnect), checked: reconnectEnabled)
            }
            addClick("开机自动启动", #selector(toggleLaunchAtLogin), checked: LaunchAgent.isEnabled)
            addClick("启动时自动连接已知网络", #selector(toggleAutoConnect), checked: autoConnectEnabled)
            addClick("仅测试接口", #selector(toggleMode), checked: !primary)
            if !helperInstalled {
                addClick("启用免密扫描与连接…", #selector(installHelper))
            } else if !helperReady {
                addClick("更新免密辅助服务…", #selector(installHelper))
            } else {
                addClick("免密辅助服务已启用（点击卸载…）", #selector(uninstallHelper))
            }
            if !savedSSIDsCache.isEmpty {
                addClick("管理已保存 Wi-Fi 密码…", #selector(manageSavedPasswords))
            }
        }
        if !logPath.isEmpty { addClick("查看本次日志", #selector(showLog)) }
        menu.addItem(.separator())
        addClick("关于 SimpleMTK", #selector(about))
        addClick("退出 SimpleMTK", #selector(quit), enabled: timer == nil && !pending && !active)
    }

    var browsing: Bool { operation == "browse" || operation == "browse-scoped" || operation == "list" }
    var choosing: Bool { browsing && session.choosing && timer != nil }
    @objc func scan() { start("list", "") }
    @objc func toggleReconnect() {
        guard timer == nil && !pending && !active else { return }
        defaults.set(reconnectEnabled, forKey:"disableReconnect")
        refresh()
    }
    @objc func toggleLaunchAtLogin() {
        guard timer == nil && !pending && !active else { return }
        _ = LaunchAgent.setEnabled(!LaunchAgent.isEnabled)
        refresh()
    }
    @objc func toggleAutoConnect() {
        guard timer == nil && !pending && !active else { return }
        defaults.set(autoConnectEnabled, forKey:"disableAutoConnect")
        refresh()
    }
    @objc func toggleMode() {
        guard !pending && !active else { return }
        primary.toggle()
        refresh()
    }
    @objc func enterSSID() {
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            let dialog = NSAlert()
            dialog.messageText = "连接 2.4 GHz 或 5 GHz 开放网络"
            dialog.informativeText = self.primary ? "将更改系统默认 IPv4 和 DNS。开放网络不加密。" : "仅测试接口，不改变默认网络。"
            let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
            field.placeholderString = "网络名称（SSID）"
            dialog.accessoryView = field
            dialog.addButton(withTitle: "连接")
            dialog.addButton(withTitle: "取消")
            dialog.layout()
            dialog.window.initialFirstResponder = field
            NSApp.activate(ignoringOtherApps: true)
            dialog.window.makeKeyAndOrderFront(nil)
            DispatchQueue.main.async {
                NSApp.activate(ignoringOtherApps: true)
                dialog.window.makeFirstResponder(field)
            }
            guard dialog.runModal() == .alertFirstButtonReturn else { return }
            self.connect(field.stringValue)
        }
    }
    @objc func stop() {
        guard timer != nil, !cancelling else { return }
        if mkdir(logPath + ".stop", 0o700) == 0 || errno == EEXIST {
            cancelling = true
            clearPortalChecks()
            state = active ? "正在断开…" : "正在取消…"
            detail = "等待工具清理完成"
            if active { playPowerTransition(turningOn: false) }
            timer?.invalidate()
            let fast = Timer(timeInterval: 0.25, repeats: true) { [weak self] _ in self?.poll() }
            timer = fast
            RunLoop.main.add(fast, forMode: .common)
        } else {
            detail = "无法提交停止请求，请重试"
        }
        refresh()
    }
    @objc func showLog() { NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: logPath), URL(fileURLWithPath: logPath + ".portal")].filter { FileManager.default.fileExists(atPath: $0.path) }) }
    @objc func installHelper() {
        guard timer == nil, !pending, !active, let base = Bundle.main.resourcePath else { return }
        guard let engineVersion = HelperCompatibility.version(base + "/ENGINE_VERSION") else {
            detail = "缺少有效的辅助服务版本，请重新构建应用"
            refresh()
            return
        }
        let user = NSUserName()
        let script = "on run args\n"
            + "set s to quoted form of (item 1 of args)\n"
            + "set b to quoted form of (item 2 of args)\n"
            + "set u to quoted form of (item 3 of args)\n"
            + "set v to quoted form of (item 4 of args)\n"
            + "do shell script \"/bin/bash \" & s & \" \" & b & \" \" & u & \" \" & v with administrator privileges with prompt \"安装 SimpleMTK 免密辅助服务到 /usr/local/libexec/simplemtk-r2（root 只读），以后扫描和连接 Wi-Fi 不再重复要求输入管理员密码。\"\n"
            + "end run"
        pending = true
        state = "等待系统授权"
        detail = "安装免密辅助服务（仅需一次）"
        refresh()
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        task.arguments = ["-e", script, "--", base + "/install-helper.sh", base, user, engineVersion]
        task.standardOutput = FileHandle.nullDevice
        task.standardError = FileHandle.nullDevice
        task.terminationHandler = { process in
            DispatchQueue.main.async {
                self.pending = false
                self.checkHelper()
                if process.terminationStatus == 0 && self.helperReady {
                    self.state = "未连接"
                    self.detail = "免密辅助服务已启用"
                } else if process.terminationStatus == 0 {
                    self.state = "未连接"
                    self.detail = "辅助服务文件与应用不一致，请重新更新"
                } else {
                    self.state = "未连接"
                    self.detail = "安装已取消或失败"
                }
                self.refresh()
            }
        }
        do { try task.run() } catch { pending = false; detail = "无法启动授权工具"; refresh() }
    }
    @objc func uninstallHelper() {
        guard timer == nil, !pending, !active, let base = Bundle.main.resourcePath else { return }
        let script = "on run args\n"
            + "set s to quoted form of (item 1 of args)\n"
            + "do shell script \"/bin/bash \" & s & \" --uninstall\" with administrator privileges with prompt \"卸载 SimpleMTK 免密辅助服务并移除 /etc/sudoers.d/simplemtk-r2。\"\n"
            + "end run"
        pending = true
        state = "等待系统授权"
        detail = "卸载免密辅助服务"
        refresh()
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        task.arguments = ["-e", script, "--", base + "/install-helper.sh"]
        task.standardOutput = FileHandle.nullDevice
        task.standardError = FileHandle.nullDevice
        task.terminationHandler = { process in
            DispatchQueue.main.async {
                self.pending = false
                self.state = "未连接"
                self.detail = process.terminationStatus == 0 ? "免密辅助服务已卸载" : "卸载已取消或失败"
                self.refresh()
            }
        }
        do { try task.run() } catch { pending = false; detail = "无法启动授权工具"; refresh() }
    }
    @objc func quit() { NSApp.terminate(nil) }
    @objc func about() {
        NSApp.activate(ignoringOtherApps: true)
        NSApp.orderFrontStandardAboutPanel(options: [.credits: NSAttributedString(
            string: "基于 laobamac / SimpleMTKClient & OpenIntelWireless / HeliPort\n适配 R2 桥接引擎（MT7922 · RTW89BridgeMtk · 0.2.35）")])
    }
    @objc func forgetSaved(_ sender: NSMenuItem) {
        guard let ssid = sender.representedObject as? String else { return }
        WiFiKeychain.delete(ssid: ssid)
        savedSSIDsCache = WiFiKeychain.savedSSIDs()
        detail = "已移除「\(ssid)」保存的密码"
        refresh()
    }
    @objc func manageSavedPasswords() {
        savedSSIDsCache = WiFiKeychain.savedSSIDs()
        let saved = savedSSIDsCache
        guard !saved.isEmpty else { return }
        let dialog = NSAlert()
        dialog.messageText = "已保存的 WPA2 网络密码"
        dialog.informativeText = "选择要从 macOS 钥匙串中移除的网络："
        let popup = NSPopUpButton(frame: NSRect(x: 0, y: 0, width: 260, height: 26), pullsDown: false)
        popup.addItems(withTitles: saved)
        dialog.accessoryView = popup
        dialog.addButton(withTitle: "忘记此网络")
        dialog.addButton(withTitle: "取消")
        NSApp.activate(ignoringOtherApps: true)
        guard dialog.runModal() == .alertFirstButtonReturn, let chosen = popup.titleOfSelectedItem else { return }
        WiFiKeychain.delete(ssid: chosen)
        savedSSIDsCache = WiFiKeychain.savedSSIDs()
        detail = "已移除「\(chosen)」保存的密码"
        refresh()
    }
    @objc func joinSavedWPA2(_ sender: NSMenuItem) {
        guard sender.isEnabled, let ssid = sender.representedObject as? String else { return }
        guard let pwd = WiFiKeychain.load(ssid: ssid), let pskPath = Self.writeTempPSK(pwd) else {
            openPasswordWindow(ssid: ssid, channel: 0)
            return
        }
        pendingSavePassword = nil
        usedSavedPSK = true
        start(primary ? "online" : "scoped", ssid, channel: 0, pskFile: pskPath)
    }
    static func writeTempPSK(_ password: String) -> String? {
        let chars = Array("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")
        var suffix = ""
        for _ in 0..<8 { suffix.append(chars[Int.random(in: 0..<chars.count)]) }
        let path = "/var/tmp/mtk-psk." + suffix
        let data = Data(password.utf8)
        guard FileManager.default.createFile(atPath: path, contents: data, attributes: [.posixPermissions: 0o600]) else { return nil }
        return path
    }
    func openPasswordWindow(ssid: String, channel: Int) {
        passwordWindow?.close()
        passwordWindow = nil
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [weak self] in
            guard let self else { return }
            let win = PasswordWindow(ssid: ssid, primary: self.primary) { [weak self] pwd, remember in
                guard let self else { return }
                self.passwordWindow = nil
                guard let path = Self.writeTempPSK(pwd) else {
                    self.state = "操作失败"
                    self.detail = "无法创建临时密钥文件"
                    self.refresh()
                    return
                }
                self.pendingSavePassword = remember ? (ssid, pwd) : nil
                self.usedSavedPSK = false
                self.queueOrStart(ssid, channel: channel, pskFile: path)
            }
            self.passwordWindow = win
            win.showAndFocus()
        }
    }
    func queueOrStart(_ ssid: String, channel: Int, pskFile: String?) {
        if timer != nil || pending || active {
            if let old = pendingConnect?.pskFile { unlink(old) }
            pendingConnect = (ssid, channel, pskFile)
            if timer != nil && !cancelling { stop() }
        } else {
            start(primary ? "online" : "scoped", ssid, channel: channel, pskFile: pskFile)
        }
    }
    @objc func join(_ sender: NSMenuItem) {
        guard sender.isEnabled else { return }
        if let net = sender.representedObject as? MergedNetwork {
            if net.locked {
                if let savedPwd = WiFiKeychain.load(ssid: net.ssid), let path = Self.writeTempPSK(savedPwd) {
                    pendingSavePassword = nil
                    usedSavedPSK = true
                    queueOrStart(net.ssid, channel: net.bestChannel, pskFile: path)
                } else {
                    if browsing && timer != nil && !cancelling { stop() }
                    openPasswordWindow(ssid: net.ssid, channel: net.bestChannel)
                }
            } else if browsing && timer != nil && !choosing {
                queueOrStart(net.ssid, channel: net.bestChannel, pskFile: nil)
            } else {
                connect(net.ssid, channel: net.bestChannel)
            }
        } else if let name = sender.representedObject as? String {
            connect(name, channel: sender.tag)
        }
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
        defaults.set(!defaults.bool(forKey:"alwaysOpenCampus"), forKey:"alwaysOpenCampus")
        refresh()
    }
    @objc func toggleMonitor() {
        defaults.set(monitorEnabled, forKey:"disableCampusMonitor")
        schedulePortalCheck()
        refresh()
    }
    @objc func openPortal() {
        guard campus, !cancelling else { return }
        cancelActiveCheck()
        portalOpened = true
        monitor.beginAuthentication()
        if NSWorkspace.shared.open(CampusPortal.login) {
            connectivity = "请在浏览器中完成校园网认证"
            schedulePortalCheck()
        } else {
            connectivity = "请在浏览器中打开校园网认证页"
            schedulePortalCheck()
        }
        refresh()
    }
    private func cancelActiveCheck() {
        probeEpoch &+= 1
        if let check, check.isRunning { check.terminate() }
        check = nil
    }
    func schedulePortalCheck() {
        portalTimer?.invalidate()
        portalTimer = nil
        let epoch = probeEpoch
        guard campus, !cancelling, check == nil,
              let delay = monitor.delay(enabled:monitorEnabled) else { return }
        let timer = Timer(timeInterval:delay,repeats:false) { [weak self] fired in
            guard let self, self.portalTimer === fired, self.probeEpoch == epoch,
                  self.campus, !self.cancelling else { return }
            self.verifyInternet()
        }
        portalTimer = timer
        RunLoop.main.add(timer,forMode:.common)
    }
    @objc func verifyInternet() {
        guard active, primary, !cancelling, check == nil else { return }
        portalTimer?.invalidate()
        portalTimer = nil
        guard let context = wifiProbeContext else {
            connectivity = "缺少 Wi-Fi 接口或源地址，未确认联网"
            refresh()
            return
        }
        if !campus {
            probeHTTPS(context)
            return
        }
        let allowPopup = initialCheck
        initialCheck = false
        probeEpoch &+= 1
        let epoch = probeEpoch
        let path = logPath
        let revision = session.revision
        let task = Process()
        let pipe = Pipe()
        task.executableURL = URL(fileURLWithPath:"/usr/bin/curl")
        task.arguments = CampusPortal.arguments(for: context, secure: false)
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        check = task
        connectivity = "正在检查校园网认证…"
        refresh()
        do { try task.run() } catch {
            guard self.check === task, self.probeEpoch == epoch,
                  self.logPath == path, self.session.revision == revision else { return }
            self.check = nil
            self.monitor.record(.unavailable(.transport))
            self.connectivity = CampusPortal.failureMessage(.transport, campus: true)
            self.schedulePortalCheck()
            self.refresh()
            return
        }
        DispatchQueue.global(qos:.utility).async {
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            task.waitUntilExit()
            let outcome = CampusPortal.classifyHTTP(data: data, terminationStatus: task.terminationStatus,
                                                   expected: context.localIP)
            DispatchQueue.main.async {
                guard self.check === task, self.probeEpoch == epoch,
                      self.logPath == path, self.session.revision == revision,
                      self.active, self.primary, self.campus, !self.cancelling else { return }
                self.check = nil
                self.recordProbe("http", context: context, status: task.terminationStatus, data: data)
                switch outcome {
                case .portal:
                    // A redirect during login is provisional until HTTPS completes.
                    if !self.monitor.awaitingAuthentication { self.monitor.record(.portal) }
                    if allowPopup && CampusPortal.shouldOpen(intercepted: true,
                        always: self.defaults.bool(forKey: "alwaysOpenCampus"),
                        opened: self.portalOpened, sameSource: true) {
                        self.openPortal()
                        return
                    }
                    if self.monitor.awaitingAuthentication {
                        // A captive gateway can briefly keep serving its portal
                        // after browser login. Confirm online with same-source
                        // HTTPS before keeping the login warning on screen.
                        self.probeHTTPS(context, portalPending: true)
                        return
                    }
                    self.connectivity = self.monitor.confirming
                        ? (self.monitorEnabled ? "疑似认证失效，稍后自动复核" : "疑似认证失效，请重新检查")
                        : "校园网待认证 · 请在浏览器登录"
                    self.schedulePortalCheck()
                    self.refresh()
                case .success:
                    if allowPopup && CampusPortal.shouldOpen(intercepted: false,
                        always: self.defaults.bool(forKey: "alwaysOpenCampus"),
                        opened: self.portalOpened, sameSource: true) {
                        self.openPortal()
                        return
                    }
                    self.probeHTTPS(context)
                case .unavailable(let failure):
                    if case .sourceMismatch = failure {
                        self.monitor.record(.unavailable(failure))
                        self.connectivity = CampusPortal.failureMessage(failure, campus: true)
                        self.schedulePortalCheck()
                        self.refresh()
                    } else {
                        self.probeHTTPS(context)
                    }
                }
            }
        }
    }
    private func recordProbe(_ kind: String, context: CampusPortal.ProbeContext, status: Int32, data: Data) {
        guard !logPath.isEmpty else { return }
        let trailer = CampusPortal.trailer(from: data)
        let line = "MTK_PORTAL kind=\(kind) interface=\(context.interface) expected=\(context.localIP) curl=\(status) http=\(trailer?.code ?? 0) source=\(trailer?.localIP ?? "unknown")\n"
        let fd = open(logPath + ".portal", O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW, 0o600)
        guard fd >= 0 else { return }
        defer { close(fd) }
        line.withCString { bytes in _ = write(fd, bytes, strlen(bytes)) }
    }

    private func probeHTTPS(_ context: CampusPortal.ProbeContext, portalPending: Bool = false) {
        guard active, primary, !cancelling, check == nil else { return }
        guard let current = wifiProbeContext, current == context else { return }
        probeEpoch &+= 1
        let epoch = probeEpoch
        let path = logPath
        let revision = session.revision
        let task = Process()
        let pipe = Pipe()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/curl")
        task.arguments = CampusPortal.arguments(for: current, secure: true)
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        task.terminationHandler = { process in
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            let failure = CampusPortal.classifyHTTPS(data: data, terminationStatus: process.terminationStatus,
                                                     expected: current.localIP)
            DispatchQueue.main.async {
                guard self.check === process, self.probeEpoch == epoch,
                      self.logPath == path, self.session.revision == revision,
                      self.active, self.primary, !self.cancelling else { return }
                self.check = nil
                self.recordProbe("https", context: context, status: process.terminationStatus, data: data)
                let ok = failure == nil
                if ok {
                    if self.campus { self.monitor.record(.online) }
                    self.connectivity = "互联网检查通过 · MT7922"
                    self.portalTimer?.invalidate()
                    self.portalTimer = nil
                    if !self.usingPSK {
                        self.defaults.set(self.target, forKey: "lastOpenSSID")
                        if let address = self.session.bssid {
                            self.defaults.set(["ssid":self.target,"bssid":address], forKey:"verifiedAP")
                        }
                    }
                } else if portalPending, case .unexpectedHTTP(let code)? = failure,
                          [301, 302, 303, 307, 308, 511].contains(code) {
                    self.monitor.record(.portal)
                    self.connectivity = "校园网仍返回认证重定向 · 请检查登录状态"
                } else if portalPending {
                    if self.campus { self.monitor.record(.unavailable(failure ?? .transport)) }
                    self.connectivity = "认证状态待确认 · " + CampusPortal.failureMessage(failure ?? .transport, campus: self.campus)
                } else {
                    if self.campus { self.monitor.record(.unavailable(failure ?? .transport)) }
                    self.connectivity = CampusPortal.failureMessage(failure ?? .transport, campus: self.campus)
                }
                self.schedulePortalCheck()
                self.refresh()
            }
        }
        check = task
        if portalPending { monitor.beginReview() }
        connectivity = portalPending ? "正在确认认证状态…" : "正在检查互联网…"
        do { try task.run() } catch {
            guard self.check === task, self.probeEpoch == epoch,
                  self.logPath == path, self.session.revision == revision else { return }
            self.check = nil
            if self.campus {
                self.monitor.record(.unavailable(.transport))
            }
            self.connectivity = CampusPortal.failureMessage(.transport, campus: self.campus)
            self.schedulePortalCheck()
            self.refresh()
            return
        }
        refresh()
    }

    func start(_ action: String, _ ssid: String, channel: Int = 0, pskFile: String? = nil) {
        guard timer == nil, !pending, !active, let base = Bundle.main.resourcePath else {
            if let pskFile { unlink(pskFile) }
            return
        }
        logPath = ""
        pending = true
        checkHelper()
        let useHelper = helperReady
        let automatic = autoConnecting
        let isScan = action.hasPrefix("browse") || action == "list"
        if isScan { networks.removeAll() }
        state = useHelper ? (isScan ? "正在扫描…" : "正在连接…") : "等待系统授权"
        detail = isScan ? "正在搜索 2.4 / 5 GHz 网络…" : ssid
        refresh()

        let allowRecovery = reconnectEnabled && (action == "online" || action == "browse")
        var opArgs = [allowRecovery ? action + "-reconnect" : action, ssid, String(getuid())]
        if action == "browse", let saved = defaults.dictionary(forKey:"verifiedAP") as? [String:String],
           let name = saved["ssid"], let address = SessionLog.preferred(saved, for:name) {
            opArgs[1] = NetworkInfo.hex(name) + "/" + address
        }
        if channel > 0 {
            opArgs.append(contentsOf: ["standard", "channel:" + String(channel)])
        } else if action == "online", pskFile == nil,
           let address = SessionLog.preferred(defaults.dictionary(forKey:"verifiedAP") as? [String:String], for:ssid) {
            opArgs.append(contentsOf: ["standard", "prefer:" + address])
        } else if pskFile != nil {
            opArgs.append(contentsOf: ["standard", ""])
        }
        if let pskFile {
            opArgs.append("psk:" + pskFile)
        }

        func launchViaAppleScript() {
            if automatic {
                if let pskFile { unlink(pskFile) }
                self.usedSavedPSK = false
                self.autoConnecting = false
                self.pending = false
                self.state = "未连接"
                self.detail = "自动连接已暂停，请检查免密辅助服务"
                self.refresh()
                return
            }
            self.state = "等待系统授权"
            self.refresh()
            let task = Process()
            task.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
            task.arguments = [base + "/authorize.applescript", base] + opArgs
            let pipe = Pipe()
            task.standardOutput = pipe
            task.standardError = FileHandle.nullDevice
            task.terminationHandler = { process in
                let result = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
                DispatchQueue.main.async {
                    if process.terminationStatus != 0 {
                        if let pskFile { unlink(pskFile) }
                        self.pending = false
                        self.state = "操作未完成"
                        self.detail = "授权已取消或工具启动失败"
                        self.refresh()
                    } else if let path = result.split(whereSeparator: \.isWhitespace).last,
                              Self.validPath(String(path)),
                              let pid = Int32(result.prefix(while: \.isNumber)), pid > 1 {
                        self.operation = action
                        self.target = ssid
                        self.usingPSK = pskFile != nil
                        self.follow(String(path), pid)
                    } else { self.finish(-1) }
                }
            }
            do { try task.run() } catch { self.pending = false; self.state = "授权工具不可用"; self.refresh() }
        }

        if useHelper {
            let task = Process()
            task.executableURL = URL(fileURLWithPath: "/usr/bin/sudo")
            task.arguments = ["-n", Self.helperPath] + opArgs
            let pipe = Pipe()
            task.standardOutput = pipe
            task.standardError = FileHandle.nullDevice
            task.terminationHandler = { process in
                let result = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
                DispatchQueue.main.async {
                    if process.terminationStatus == 0,
                       let path = result.split(whereSeparator: \.isWhitespace).last,
                       Self.validPath(String(path)),
                       let pid = Int32(result.prefix(while: \.isNumber)), pid > 1 {
                        self.operation = action
                        self.target = ssid
                        self.usingPSK = pskFile != nil
                        self.follow(String(path), pid)
                    } else {
                        launchViaAppleScript()
                    }
                }
            }
            do { try task.run() } catch { launchViaAppleScript() }
        } else {
            launchViaAppleScript()
        }
    }

    func follow(_ path: String, _ pid: Int32) {
        clearPortalChecks()
        logPath = path
        worker = pid
        log = FileHandle(forReadingAtPath: path)
        session = SessionLog()
        cancelling = FileManager.default.fileExists(atPath: path + ".stop")
        defaults.set(["path":path,"operation":operation,"target":target,"pid":String(pid),"psk":usingPSK ? "1" : "0"], forKey:"session")
        state = browsing ? "正在扫描…" : "正在连接…"
        pending = true
        timer?.invalidate()
        let watch = Timer(timeInterval: browsing ? 0.25 : 1, repeats: true) { [weak self] _ in self?.poll() }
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
        let previousTxStats = session.txStats
        let previousRenew = session.renewStats
        let previousFound = session.found.count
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
            (countdown?.view as? KeyValueMenuItemView)?.value = session.selectionTitle
        } else if !cancelling && browsing {
            if session.found.count != previousFound {
                networks = session.found
                let count = MergedNetwork.merge(networks).count
                detail = "已发现 \(count) 个网络…"
                refresh()
            }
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
            if newlyActive {
                defaults.set(["ssid": target, "locked": (usingPSK || session.wpa2Active) ? "1" : "0"], forKey: "lastConnected")
                if let toSave = pendingSavePassword, toSave.ssid == target {
                    WiFiKeychain.save(ssid: toSave.ssid, password: toSave.password)
                    savedSSIDsCache = WiFiKeychain.savedSSIDs()
                    pendingSavePassword = nil
                }
            }
            let verb = session.recovery > 0 ? "重连" : "连接"
            state = active ? "已连接 · \(target)" : "\(verb) \(target) · \(session.attempt)/3"
            if newlyActive && primary {
                let path = logPath
                let revision = session.revision
                let epoch = probeEpoch
                if session.recovery > 0 { initialCheck = false }
                connectivity = "正在等待系统切换网络…"
                DispatchQueue.main.asyncAfter(deadline: .now() + 2) { [weak self] in
                    if self?.logPath == path && self?.session.revision == revision && self?.probeEpoch == epoch {
                        self?.verifyInternet()
                    }
                }
            }
            detail = active ? session.address : session.retry.isEmpty ? session.phase : session.retry
            if previous != state || previousDetail != detail || previousCounters != session.counters || previousTimeouts != session.linkTimeouts || previousTxStats != session.txStats || previousRenew != session.renewStats {
                refresh()
            }
        }
    }

    func clearPortalChecks() {
        portalTimer?.invalidate()
        portalTimer = nil
        portalOpened = false
        cancelActiveCheck()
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
        let hadSavedPSK = usedSavedPSK
        let failedTarget = target
        active = false
        pending = false
        usingPSK = false
        usedSavedPSK = false
        pendingSavePassword = nil
        if code == 41 && hadSavedPSK && !failedTarget.isEmpty {
            WiFiKeychain.delete(ssid: failedTarget)
            savedSSIDsCache = WiFiKeychain.savedSSIDs()
        }
        let wasAutoConnecting = autoConnecting
        autoConnecting = false
        if let next = pendingConnect {
            pendingConnect = nil
            start(primary ? "online" : "scoped", next.ssid, channel: next.channel, pskFile: next.pskFile)
            return
        }
        if wasAutoConnecting && browsing && code == 0 {
            let merged = MergedNetwork.merge(networks)
            let lastSSID = (defaults.dictionary(forKey: "lastConnected") as? [String:String])?["ssid"]
            let lastOpen = defaults.string(forKey: "lastOpenSSID")
            let savedWPA2 = Set(savedSSIDsCache)
            if let pick = Self.pickAutoConnect(merged, lastSSID: lastSSID, lastOpen: lastOpen, savedWPA2: savedWPA2) {
                if pick.locked, let pwd = WiFiKeychain.load(ssid: pick.ssid), let path = Self.writeTempPSK(pwd) {
                    pendingSavePassword = nil
                    usedSavedPSK = true
                    autoConnecting = true
                    start(primary ? "online" : "scoped", pick.ssid, channel: pick.bestChannel, pskFile: path)
                    return
                } else if !pick.locked {
                    autoConnecting = true
                    start(primary ? "online" : "scoped", pick.ssid, channel: pick.bestChannel)
                    return
                }
            }
        }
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
                      37:"网关未响应",40:"无线连接已中断，请重新连接",
                      41: hadSavedPSK ? "已保存密码可能已变更，已清除，请重新点击输入" : "WPA2 握手失败，请检查密码"][code] ?? "请查看本次日志"
        } else if browsing {
            state = "扫描完成"
            let mergedCount = MergedNetwork.merge(networks).count
            detail = mergedCount == 0 ? "未发现网络，请重新扫描" : "发现 \(mergedCount) 个网络"
        } else {
            state = "未连接"
            detail = "已断开"
        }
        refresh()
    }
}

if CommandLine.arguments.contains("--check-helper"), let base = Bundle.main.resourcePath {
    let ready = HelperCompatibility.matches(base)
    print(ready ? "HELPER_READY" : "HELPER_UPDATE_REQUIRED")
    exit(ready ? 0 : 1)
}
if CommandLine.arguments.contains("--self-test") {
    runCampusPortalSelfTests()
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
    precondition(NetworkInfo("MTK_NETWORK 1 0 43616d70757358")?.ssid == "CampusX")
    precondition(NetworkInfo("MTK_NETWORK 6 1 412042")?.locked == true)
    precondition(NetworkInfo("MTK_NETWORK 149 1 41 -42")?.rssi == -42)
    var rssiLog = SessionLog()
    rssiLog.append(Data("MTK_RADIO band=5 channel=149 width=20 rcpi=142\n".utf8))
    precondition(rssiLog.rssi == -39)
    let mlist = [
        NetworkInfo("MTK_NETWORK 1 0 43616d70757358 -52")!,
        NetworkInfo("MTK_NETWORK 36 0 43616d70757358 -41")!,
        NetworkInfo("MTK_NETWORK 11 1 486f6d65 -60")!
    ]
    let merged = MergedNetwork.merge(mlist)
    precondition(merged.count == 2 && merged[0].ssid == "CampusX" && merged[0].bandBadge == "2.4 / 5 GHz" && merged[0].bestChannel == 36 && merged[0].bestRSSI == -41)
    precondition(merged[1].ssid == "Home" && merged[1].bandBadge == "2.4 GHz · Ch 11" && merged[1].locked)
    precondition(MTKMenu.pickAutoConnect(merged, lastSSID: "Home", lastOpen: "CampusX", savedWPA2: ["Home"])?.ssid == "Home")
    precondition(MTKMenu.pickAutoConnect(merged, lastSSID: "Home", lastOpen: "CampusX", savedWPA2: [])?.ssid == "CampusX")
    precondition(MTKMenu.pickAutoConnect(merged, lastSSID: "Other", lastOpen: nil, savedWPA2: ["Home"])?.ssid == "Home")
    precondition(MTKMenu.pickAutoConnect(merged, lastSSID: "Other", lastOpen: nil, savedWPA2: []) == nil)
    precondition(NetworkInfo("MTK_NETWORK 6 0 0a") == nil)
    precondition(NetworkInfo("MTK_NETWORK 6 0 ff") == nil)
    for ch in [1,6,11,13,36,40,44,48,52,56,60,64,149,153,157,161,165] {
        precondition(NetworkInfo("MTK_NETWORK " + String(ch) + " 0 41")?.channel == ch)
    }
    for ch in [0,14,35,68,100,166] {
        precondition(NetworkInfo("MTK_NETWORK " + String(ch) + " 0 41") == nil)
    }
    precondition(MTKMenu.validPath("/var/tmp/mtk-menu.kFmf9oxi"))
    precondition(!MTKMenu.validPath("/var/tmp/mtk-menu.12345678/other"))
    var sample = SessionLog()
    sample.append(Data("目标=02:00:00:00:00:11 信道=1\n".utf8))
    precondition(sample.bssid == "02:00:00:00:00:11")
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
