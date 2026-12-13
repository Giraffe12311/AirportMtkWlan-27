let testDomain = "local.mt7922.test." + UUID().uuidString
var mockResponse = "success"
var browserCount = 0
func mockBrowser() -> Bool {
    browserCount += 1
    return true
}
func mockProbe(_ task: Process) {
    let secure = task.arguments?.last?.hasPrefix("https:") == true
    let address = "192.0.2.10"
    var result = secure ? "200 \(address)" : "Success\n200 \(address)"
    task.executableURL = URL(fileURLWithPath:"/usr/bin/printf")
    if mockResponse == "portal" && !secure { result = "\n302 \(address)" }
    if mockResponse == "timeout" { result = "\n000 \(address)" }
    if mockResponse == "other" { result = "\n302 10.0.0.1" }
    task.arguments = ["%s",result]
}

func settle() {
    let limit = Date().addingTimeInterval(4)
    while delegate.check != nil && Date() < limit {
        RunLoop.main.run(until:Date().addingTimeInterval(0.02))
    }
    precondition(delegate.check == nil)
}

func advance(_ response:String, _ expected:Double) {
    mockResponse = response
    guard let timer = delegate.portalTimer else { fatalError("missing timer") }
    precondition(abs(timer.fireDate.timeIntervalSinceNow - expected) < 2)
    timer.fire()
    settle()
    print(response,delegate.bar.button?.title ?? "",delegate.connectivity)
}

delegate.applicationDidFinishLaunching(Notification(name:NSApplication.didFinishLaunchingNotification))
delegate.networks = ["1 0","11 0","149 0","36 1"].compactMap { NetworkInfo("MTK_NETWORK " + $0 + " 41") }
delegate.refresh()
for ch in [1,11,149,36] {
    let row = delegate.menu.item(withTitle:"A  ·  信道 " + String(ch))
    precondition(row?.tag == ch && row?.isEnabled == (ch != 36))
}
delegate.networks = []
print("PASS dual-band menu with identical SSIDs, channel tags and locked exclusion")
delegate.active = true
delegate.target = "CampusWiFi"
delegate.session.localIP = "192.0.2.10"
delegate.timer = Timer(timeInterval:500,repeats:false){ _ in }
delegate.verifyInternet()
settle()
precondition(delegate.monitor.verified)
advance("portal",120)
precondition(!delegate.monitor.needsLogin)
advance("portal",12)
precondition(delegate.bar.button?.title == " MTK 需认证" && !delegate.portalOpened)
advance("success",120)
precondition(delegate.bar.button?.title == " MTK ●")
advance("other",120)
advance("timeout",12)
precondition(delegate.bar.button?.title == " MTK 待检查" && !delegate.monitor.needsLogin)
advance("success",120)
guard let toggle = delegate.menu.item(withTitle:"定期检查校园网认证") else { fatalError("missing toggle") }
delegate.menu.performActionForItem(at:delegate.menu.index(of:toggle))
precondition(delegate.portalTimer == nil && !delegate.monitorEnabled)
delegate.toggleMonitor()
let pendingTimer = delegate.portalTimer!
delegate.finish(34)
precondition(!pendingTimer.isValid && delegate.portalTimer == nil && !delegate.active && !delegate.monitor.verified)
precondition(browserCount == 0)
delegate.active = true
delegate.timer = Timer(timeInterval:500,repeats:false){ _ in }
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(browserCount == 1 && delegate.portalRetries == 5)
for _ in 1...5 { advance("portal",12) }
precondition(browserCount == 1 && delegate.portalRetries == 0)
advance("success",120)
precondition(!delegate.monitor.needsLogin && delegate.monitor.verified)
delegate.finish(34)
let eventFile = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
try Data().write(to:eventFile)
let writer = try FileHandle(forWritingTo:eventFile)
delegate.log = try FileHandle(forReadingFrom:eventFile)
delegate.worker = getpid()
delegate.operation = "online"
delegate.session = SessionLog()
delegate.timer = Timer(timeInterval:500,repeats:false){ _ in }
func feed(_ event:String) {
    writer.write(Data((event+"\n").utf8))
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
mockResponse = "portal"
delegate.verifyInternet()
settle()
precondition(delegate.monitor.needsLogin && browserCount == 1)
feed("MTK_LINK_LOST ap_disconnect\nMTK_RECONNECT 2 4 40\nMTK_ATTEMPT 2\n接口 utun9 地址 192.0.2.10 网关 5 DNS 6")
precondition(delegate.active && !delegate.monitor.needsLogin && delegate.session.address.contains("utun9"))
feed("MTK_EXIT 34")
precondition(delegate.timer == nil && !delegate.active)
try writer.close()
try FileManager.default.removeItem(at:eventFile)
print("PASS reconnect menu, stale interface removal, replacement in one read, portal recheck without browser and exit")
delegate.defaults.removePersistentDomain(forName:testDomain)
print("PASS AppKit menu alerts, recovery, monitor toggle, disconnect cleanup")
