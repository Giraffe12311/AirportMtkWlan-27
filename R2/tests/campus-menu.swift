let testDomain = "local.mt7922.test." + UUID().uuidString
let normalTitle = isSimpleClient ? "" : " MTK ●"
let needsLoginTitle = isSimpleClient ? " 需认证" : " MTK 需认证"
let pendingTitle = isSimpleClient ? " 待检查" : " MTK 待检查"
var mockResponse = "success"
var mockAddress = "192.0.2.10"
var mockHTTPDelay = 0.0
var mockHTTPSDelay = 0.0
var browserCount = 0
var httpProbeCount = 0
var httpsProbeCount = 0
var observedProbeInterfaces = [String]()
var observedSecureInterfaces = [String]()

func mockBrowser() -> Bool {
    browserCount += 1
    return true
}

func mockProbe(_ task: Process) {
    let args = task.arguments ?? []
    let secure = args.last?.hasPrefix("https:") == true
    let interface = args.firstIndex(of: "--interface").flatMap { index in
        args.indices.contains(index + 1) ? args[index + 1] : nil
    }
    if secure {
        httpsProbeCount += 1
        if let interface { observedSecureInterfaces.append(interface) }
    } else {
        httpProbeCount += 1
        if let interface { observedProbeInterfaces.append(interface) }
    }

    var result = secure ? "200 \(mockAddress)" : "Success\n200 \(mockAddress)"
    switch mockResponse {
    case "portal":
        result = "\n302 \(mockAddress)"
    case "portalHTML":
        if !secure { result = "<html>login</html>\n200 \(mockAddress)" }
    case "portalButOnline":
        result = secure ? "200 \(mockAddress)" : "\n302 \(mockAddress)"
    case "portalTLSFailure":
        if secure {
            task.executableURL = URL(fileURLWithPath: "/bin/sh")
            task.arguments = ["-c", "/bin/sleep 0.15 && exit 60"]
            return
        }
        result = "\n302 \(mockAddress)"
    case "portalHTTPSUnavailable":
        result = secure ? "\n000 \(mockAddress)" : "\n302 \(mockAddress)"
    case "timeout":
        result = "\n000 \(mockAddress)"
    case "httpTimeout":
        if !secure { result = "\n000 \(mockAddress)" }
    case "httpsTimeout":
        if secure { result = "\n000 \(mockAddress)" }
    case "other":
        result = "\n302 203.0.113.25"
    case "wrongHTTPS":
        if secure { result = "200 203.0.113.25" }
    case "httpEmpty":
        if !secure { result = "\n200 \(mockAddress)" }
    case "transport":
        task.executableURL = URL(fileURLWithPath: "/bin/sh")
        task.arguments = ["-c", "exit 6"]
        return
    default:
        break
    }
    let delay = secure ? mockHTTPSDelay : mockHTTPDelay
    if delay > 0 {
        task.executableURL = URL(fileURLWithPath: "/bin/sh")
        task.arguments = ["-c", "/bin/sleep \(delay); /usr/bin/printf '%s' '\(result)'"]
    } else {
        task.executableURL = URL(fileURLWithPath: "/usr/bin/printf")
        task.arguments = ["%s", result]
    }
}

func settle() {
    let limit = Date().addingTimeInterval(4)
    while delegate.check != nil && Date() < limit {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    precondition(delegate.check == nil)
}

func waitUntil(_ timeout: Double = 3, _ condition: () -> Bool) {
    let limit = Date().addingTimeInterval(timeout)
    while !condition() && Date() < limit {
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
    }
    precondition(condition())
}

func advance(_ response: String, _ expected: Double) {
    mockResponse = response
    guard let timer = delegate.portalTimer else { fatalError("missing timer") }
    precondition(abs(timer.fireDate.timeIntervalSinceNow - expected) < 2)
    timer.fire()
    settle()
    print(response, delegate.bar.button?.title ?? "", delegate.connectivity)
}

func startSession(ssid: String = "CampusX", interface: String = "utun5", ip: String = "192.0.2.10") {
    delegate.clearPortalChecks()
    delegate.active = true
    delegate.primary = true
    delegate.cancelling = false
    delegate.target = ssid
    delegate.timer = Timer(timeInterval: 500, repeats: false) { _ in }
    delegate.session = SessionLog()
    delegate.session.iface = interface
    delegate.session.localIP = ip
    delegate.session.address = "\(interface)  ·  \(ip)"
    mockAddress = ip
    mockResponse = "success"
    mockHTTPDelay = 0
    mockHTTPSDelay = 0
    delegate.initialCheck = true
}

delegate.applicationDidFinishLaunching(Notification(name: NSApplication.didFinishLaunchingNotification))
if !isSimpleClient {
    delegate.networks = ["1 0","11 0","149 0","36 1"].compactMap { NetworkInfo("MTK_NETWORK " + $0 + " 41") }
    delegate.refresh()
    for ch in [1,11,149,36] {
        let row = delegate.menu.item(withTitle:"A  ·  信道 " + String(ch))
        let info = row?.representedObject as? NetworkInfo
        precondition(row?.tag == ch && row?.isEnabled == true)
        precondition(info?.channel == ch && info?.locked == (ch == 36))
    }
    delegate.networks = []
}
print("PASS dual-band menu with identical SSIDs, channel tags and selectable WPA2 entries")

// A matching SSID without the R2 interface/IP or outside campus address space
// must not enter campus warning mode or issue an unbound probe.
startSession(ssid: "CampusX", interface: "utun5", ip: "0.0.0.0")
precondition(!delegate.campus)
delegate.verifyInternet()
settle()
precondition(!delegate.monitor.needsLogin && delegate.connectivity.contains("互联网检查通过"))
precondition(observedProbeInterfaces.isEmpty && observedSecureInterfaces == ["utun5"])
let beforeMissingInterface = httpProbeCount + httpsProbeCount
startSession(ssid: "CampusX", interface: "", ip: "192.0.2.10")
precondition(!delegate.campus)
delegate.verifyInternet()
precondition(httpProbeCount + httpsProbeCount == beforeMissingInterface)
precondition(delegate.connectivity.contains("缺少 Wi-Fi 接口"))
print("PASS Campus SSID alone does not enable portal handling; probes require a real session interface and source IP")

// Healthy connection -> one portal observation is only a confirmation,
// the second confirms login expiry, and success returns to bounded 120 s checks.
startSession()
delegate.verifyInternet()
settle()
precondition(delegate.monitor.verified && delegate.bar.button?.title == normalTitle)
precondition(observedProbeInterfaces.last == "utun5" && observedSecureInterfaces.last == "utun5")
advance("portal", 120)
precondition(delegate.monitor.confirming && !delegate.monitor.needsLogin)
precondition(delegate.bar.button?.title == normalTitle)
advance("portal", 12)
precondition(delegate.bar.button?.title == needsLoginTitle && !delegate.portalOpened)
advance("success", 120)
precondition(delegate.bar.button?.title == normalTitle && delegate.monitor.verified)

// Timeouts and mismatched sources are unknown, never portal observations and
// never reported as online. Two failures switch to the neutral "待检查" state.
advance("timeout", 120)
precondition(delegate.monitor.failures == 1 && delegate.monitor.lastFailure == .timeout)
precondition(!delegate.monitor.needsLogin && !delegate.monitor.confirming)
precondition(delegate.connectivity.contains("超时"))
advance("timeout", 12)
precondition(delegate.monitor.failures == 2 && delegate.bar.button?.title == pendingTitle)
precondition(!delegate.monitor.needsLogin)
advance("other", 120)
precondition(delegate.monitor.lastFailure == .sourceMismatch("203.0.113.25"))
precondition(delegate.connectivity.contains("源地址") && delegate.bar.button?.title == pendingTitle)
advance("success", 120)
precondition(delegate.monitor.verified && delegate.monitor.failures == 0)

// HTTP timeout can still be recovered by a real HTTPS 200 from the exact
// interface/source. A failed HTTPS check cannot be promoted to success by HTTP.
advance("httpTimeout", 120)
precondition(delegate.monitor.verified && delegate.monitor.failures == 0)
advance("httpsTimeout", 120)
precondition(delegate.monitor.failures == 1 && delegate.connectivity.contains("超时"))
advance("wrongHTTPS", 12)
precondition(delegate.monitor.lastFailure == .sourceMismatch("203.0.113.25"))
precondition(!delegate.connectivity.contains("互联网检查通过"))
advance("success", 120)
precondition(delegate.monitor.verified && delegate.monitor.failures == 0)

guard let toggle = delegate.menu.item(withTitle:"定期检查校园网认证") else { fatalError("missing toggle") }
delegate.menu.performActionForItem(at:delegate.menu.index(of:toggle))
precondition(delegate.portalTimer == nil && !delegate.monitorEnabled)
delegate.toggleMonitor()
let pendingTimer = delegate.portalTimer!
delegate.finish(34)
precondition(!pendingTimer.isValid && delegate.portalTimer == nil && !delegate.active && !delegate.monitor.verified)
precondition(browserCount == 0)
print("PASS online/portal/timeout/source checks, periodic rechecks and monitor toggle")

// Auto-open at most once per connection. Opening the portal starts continuous
// 12 s follow-up without reopening the browser, even past the old five-check
// limit. A stale HTTP portal response is resolved by same-source HTTPS 200.
startSession()
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(browserCount == 1 && delegate.portalOpened && delegate.monitor.awaitingAuthentication)
for _ in 1...8 { advance("portal", 12) }
precondition(browserCount == 1 && delegate.monitor.needsLogin && delegate.monitor.awaitingAuthentication)
precondition(delegate.portalTimer != nil)
advance("portalButOnline", 12)
precondition(browserCount == 1 && !delegate.monitor.needsLogin && delegate.monitor.verified)
precondition(!delegate.monitor.awaitingAuthentication && delegate.monitor.failures == 0)
precondition(delegate.bar.button?.title == normalTitle)
precondition(abs((delegate.portalTimer?.fireDate.timeIntervalSinceNow ?? 0) - 120) < 2)

// A post-login timeout is an unknown result, not proof that the user still
// needs to authenticate. Follow-up remains on the short cadence until HTTPS
// confirms connectivity.
let popupBeforeTimeout = browserCount
startSession()
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(browserCount == popupBeforeTimeout + 1 && delegate.monitor.awaitingAuthentication)
advance("portalHTTPSUnavailable", 12)
precondition(!delegate.monitor.needsLogin && delegate.monitor.awaitingAuthentication)
precondition(delegate.connectivity.contains("认证状态待确认"))
advance("timeout", 12)
precondition(!delegate.monitor.needsLogin && delegate.monitor.failures == 2)
precondition(delegate.monitor.awaitingAuthentication && delegate.monitor.delay(enabled: true) == 12)
precondition(delegate.bar.button?.title == pendingTitle && delegate.connectivity.contains("超时"))
advance("success", 12)
precondition(delegate.monitor.verified && !delegate.monitor.awaitingAuthentication)
precondition(browserCount == popupBeforeTimeout + 1)

// Login follow-up continues while the regular periodic monitor is disabled,
// then stops once online verification succeeds.
startSession()
delegate.defaults.set(true, forKey: "disableCampusMonitor")
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(delegate.monitor.awaitingAuthentication && delegate.portalTimer != nil)
for _ in 1...6 { advance("portal", 12) }
precondition(delegate.monitor.needsLogin && delegate.portalTimer != nil)
advance("portalButOnline", 12)
precondition(delegate.monitor.verified && !delegate.monitor.awaitingAuthentication && delegate.portalTimer == nil)
delegate.defaults.removeObject(forKey: "disableCampusMonitor")

// Replay the observed HTTP redirects and certificate failures, then recovery.
let beforeTLSReplay = browserCount
startSession()
mockResponse = "portal"
delegate.verifyInternet()
settle()
mockResponse = "portalTLSFailure"
let secureBeforeReplay = httpsProbeCount
delegate.portalTimer!.fire()
waitUntil { httpsProbeCount > secureBeforeReplay && delegate.check != nil }
precondition(delegate.bar.button?.title != needsLoginTitle && !delegate.monitor.needsLogin)
print("HTTPS in progress: [\(delegate.bar.button?.title ?? "")] \(delegate.connectivity)")
settle()
for _ in 1...8 {
    advance("portalTLSFailure", 12)
    precondition(!delegate.monitor.needsLogin && delegate.monitor.awaitingAuthentication)
    precondition(delegate.bar.button?.title != needsLoginTitle)
}
advance("success", 12)
precondition(delegate.monitor.verified && !delegate.monitor.awaitingAuthentication)
precondition(delegate.bar.button?.title == normalTitle && browserCount == beforeTLSReplay + 1)
print("PASS 10 redirects, 9 curl 60 failures, HTTP/HTTPS recovery and one popup")

// A delayed callback from an old Wi-Fi session must not start another probe.
mockResponse = "success"
mockHTTPDelay = 0.35
delegate.verifyInternet()
let oldHTTPInterfaceCount = observedProbeInterfaces.filter { $0 == "utun5" }.count
delegate.finish(34)
startSession(interface: "utun8", ip: "198.51.100.20")
delegate.verifyInternet()
settle()
precondition(delegate.monitor.verified && delegate.session.iface == "utun8")
RunLoop.main.run(until: Date().addingTimeInterval(0.55))
precondition(observedProbeInterfaces.filter { $0 == "utun5" }.count == oldHTTPInterfaceCount)
precondition(observedProbeInterfaces.last == "utun8" && delegate.monitor.verified)
precondition(delegate.connectivity == "互联网检查通过 · MT7922")

// A delayed HTTPS completion from the old session must not overwrite the new
// session's verified state or connectivity text.
startSession(interface: "utun11", ip: "192.0.2.10")
mockResponse = "success"
mockHTTPDelay = 0
mockHTTPSDelay = 0.35
let secureBefore = httpsProbeCount
delegate.verifyInternet()
waitUntil { httpsProbeCount > secureBefore }
let oldEpoch = delegate.probeEpoch
delegate.finish(34)
startSession(interface: "utun12", ip: "198.51.100.21")
delegate.verifyInternet()
settle()
precondition(delegate.probeEpoch > oldEpoch && delegate.monitor.verified && delegate.session.iface == "utun12")
let secureAfterNew = httpsProbeCount
RunLoop.main.run(until: Date().addingTimeInterval(0.55))
precondition(httpsProbeCount == secureAfterNew)
precondition(delegate.connectivity == "互联网检查通过 · MT7922" && delegate.monitor.verified)
precondition(observedSecureInterfaces.last == "utun12")
print("PASS one automatic popup and stale HTTP/HTTPS callbacks cannot cross sessions")

let eventFile = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
try Data().write(to:eventFile)
let writer = try FileHandle(forWritingTo:eventFile)
delegate.finish(34)
delegate.log = try FileHandle(forReadingFrom:eventFile)
delegate.worker = getpid()
delegate.operation = "online"
delegate.primary = true
delegate.session = SessionLog()
delegate.timer = Timer(timeInterval: 500, repeats: false) { _ in }
mockResponse = "success"
mockAddress = "192.0.2.10"
func feed(_ event: String) {
    writer.write(Data((event + "\n").utf8))
    delegate.poll()
}
feed("MTK_ATTEMPT 1\n接口 utun5 地址 192.0.2.10 网关 1 DNS 2")
delegate.verifyInternet()
settle()
let previousMonitor = delegate.portalTimer!
feed("MTK_WATCH status=2 errors=1 streak=1")
precondition(delegate.active && delegate.session.linkTimeouts == 1)
feed("MTK_WATCH_RESET")
precondition(delegate.active && delegate.session.linkTimeouts == 0)
feed("MTK_LINK_LOST silent\nMTK_RECONNECT 1 2 40")
precondition(delegate.detail.contains("无线链路无应答"))
precondition(!delegate.active && delegate.pending && delegate.session.localIP.isEmpty)
precondition(!previousMonitor.isValid && delegate.menu.item(withTitle:"取消重连")?.isEnabled == true)
feed("MTK_ATTEMPT 1\n接口 utun8 地址 192.0.2.10 网关 3 DNS 4")
precondition(delegate.active && delegate.session.address.contains("utun8") && !delegate.initialCheck)
let popupBeforeReconnect = browserCount
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(delegate.monitor.needsLogin && browserCount == popupBeforeReconnect)
feed("MTK_LINK_LOST ap_disconnect\nMTK_RECONNECT 2 4 40\nMTK_ATTEMPT 2\n接口 utun9 地址 192.0.2.10 网关 5 DNS 6")
precondition(delegate.active && !delegate.monitor.needsLogin && delegate.session.address.contains("utun9"))
feed("MTK_EXIT 34")
precondition(delegate.timer == nil && !delegate.active)
try writer.close()
try FileManager.default.removeItem(at:eventFile)
print("PASS reconnect menu, stale interface removal, replacement in one read, portal recheck without browser and exit")
delegate.defaults.removePersistentDomain(forName:testDomain)
print("PASS AppKit menu alerts, recovery, monitor toggle, disconnect cleanup")
