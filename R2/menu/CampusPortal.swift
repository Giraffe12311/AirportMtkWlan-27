import Foundation

enum CampusPortal {
    enum ProbeFailure: Equatable {
        case timeout
        case sourceMismatch(String)
        case transport
        case unexpectedHTTP(Int)
    }

    enum HTTPOutcome: Equatable {
        case success
        case portal
        case unavailable(ProbeFailure)
    }

    struct ProbeContext: Equatable {
        let interface: String
        let localIP: String
    }

    struct Trailer: Equatable {
        let code: Int
        let localIP: String
    }

    static let campusSSID = CommandLine.arguments.contains("--self-test") ? "CampusX" : (UserDefaults.standard.string(forKey: "CampusSSID") ?? "CampusX")
    static let login = UserDefaults.standard.string(forKey: "CampusLoginURL").flatMap { URL(string: $0) }.flatMap { url in
        ["http", "https"].contains(url.scheme ?? "") && url.host != nil && url.user == nil && url.password == nil ? url : nil
    } ?? URL(string: probe)!
    static let probe = "http://captive.apple.com/hotspot-detect.html"
    static let secureProbe = "https://www.apple.com/library/test/success.html"
    static let healthyInterval: TimeInterval = 120
    static let retryInterval: TimeInterval = 12

    static func validInterface(_ name: String) -> Bool {
        name.range(of: #"^utun[0-9]{1,4}\z"#, options: .regularExpression) != nil
    }

    static func validIPv4(_ address: String) -> Bool {
        let parts = address.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 4 else { return false }
        return parts.allSatisfy { part in
            guard !part.isEmpty, part.utf8.allSatisfy({ $0 >= 48 && $0 <= 57 }),
                  let value = Int(part), (0...255).contains(value) else { return false }
            return true
        }
    }

    static func probeContext(interface: String, ip: String) -> ProbeContext? {
        guard validInterface(interface), validIPv4(ip) else { return nil }
        return ProbeContext(interface: interface, localIP: ip)
    }

    // Campus handling requires all three facts from the current R2 session:
    // the Campus SSID, a campus IPv4 address, and the actual temp utun interface.
    // An SSID match alone is never enough to show a portal warning.
    static func campusContext(ssid: String, interface: String, ip: String) -> ProbeContext? {
        guard ssid == campusSSID,
              ip != "0.0.0.0",
              let context = probeContext(interface: interface, ip: ip) else { return nil }
        return context
    }

    static func eligible(_ ssid: String, _ ip: String, _ interface: String) -> Bool {
        campusContext(ssid: ssid, interface: interface, ip: ip) != nil
    }

    static func shouldOpen(intercepted: Bool, always: Bool, opened: Bool, sameSource: Bool) -> Bool {
        !opened && sameSource && (intercepted || always)
    }

    static func arguments(for context: ProbeContext, secure: Bool) -> [String] {
        var result = [
            "-q", "-4", "--noproxy", "*",
            "--interface", context.interface,
            "--connect-timeout", secure ? "3" : "2",
            "--max-time", secure ? "8" : "4"
        ]
        if secure {
            result += ["-f", "-s", "-o", "/dev/null"]
        } else {
            result += ["--max-filesize", "65536", "-s"]
        }
        result += ["-w", "\n%{http_code} %{local_ip}", secure ? secureProbe : probe]
        return result
    }

    static func trailer(from data: Data) -> Trailer? {
        let text = String(decoding: data, as: UTF8.self)
            .trimmingCharacters(in: CharacterSet(charactersIn: "\r\n"))
        guard let line = text.split(separator: "\n", omittingEmptySubsequences: false).last else { return nil }
        let fields = line.split(separator: " ", omittingEmptySubsequences: true)
        guard fields.count == 2, let code = Int(fields[0]) else { return nil }
        return Trailer(code: code, localIP: String(fields[1]))
    }

    static func classifyHTTP(data: Data, terminationStatus: Int32, expected: String) -> HTTPOutcome {
        if terminationStatus == 28 { return .unavailable(.timeout) }
        guard terminationStatus == 0 else { return .unavailable(.transport) }
        guard let trailer = trailer(from: data) else { return .unavailable(.transport) }
        guard trailer.localIP == expected else { return .unavailable(.sourceMismatch(trailer.localIP)) }
        if trailer.code == 0 { return .unavailable(.timeout) }
        if [301, 302, 303, 307, 308, 511].contains(trailer.code) { return .portal }
        guard trailer.code == 200, let boundary = data.lastIndex(of: 10) else {
            return .unavailable(.unexpectedHTTP(trailer.code))
        }
        let body = String(decoding: data.prefix(upTo: boundary), as: UTF8.self).lowercased()
        let compact = body.filter { !$0.isWhitespace }
        if compact.contains("<body>success</body>") || compact == "success" { return .success }
        if compact.isEmpty { return .unavailable(.unexpectedHTTP(200)) }
        return .portal
    }

    static func classifyHTTPS(data: Data, terminationStatus: Int32, expected: String) -> ProbeFailure? {
        if terminationStatus == 28 { return .timeout }
        guard terminationStatus == 0 else { return .transport }
        guard let trailer = trailer(from: data) else { return .transport }
        guard trailer.localIP == expected else { return .sourceMismatch(trailer.localIP) }
        if trailer.code == 0 { return .timeout }
        guard trailer.code == 200 else { return .unexpectedHTTP(trailer.code) }
        return nil
    }

    static func httpsSucceeded(data: Data, terminationStatus: Int32, expected: String) -> Bool {
        classifyHTTPS(data: data, terminationStatus: terminationStatus, expected: expected) == nil
    }

    static func failureMessage(_ failure: ProbeFailure, campus: Bool) -> String {
        switch failure {
        case .timeout:
            return campus ? "认证检查超时，未确认认证状态" : "联网检查超时，未确认互联网可用"
        case .sourceMismatch:
            return "探测未使用当前 Wi-Fi 源地址，未确认联网"
        case .transport:
            return campus ? "联网检查失败，未确认认证状态" : "未确认互联网可用，请重试检查"
        case .unexpectedHTTP(let code):
            return campus ? "认证检查返回 HTTP \(code)，未确认认证状态" : "联网检查返回 HTTP \(code)"
        }
    }
}

struct CampusMonitor {
    enum Result: Equatable {
        case online
        case portal
        case unavailable(CampusPortal.ProbeFailure)
    }

    private(set) var verified = false
    private(set) var needsLogin = false
    private(set) var confirming = false
    private(set) var failures = 0
    private(set) var lastFailure: CampusPortal.ProbeFailure?
    private(set) var awaitingAuthentication = false

    mutating func beginReview() {
        if awaitingAuthentication { needsLogin = false }
    }

    mutating func beginAuthentication() {
        awaitingAuthentication = true
    }

    mutating func record(_ result: Result) {
        switch result {
        case .online:
            verified = true
            confirming = false
            needsLogin = false
            failures = 0
            lastFailure = nil
            awaitingAuthentication = false
        case .portal:
            failures = 0
            lastFailure = nil
            if awaitingAuthentication || !verified || confirming {
                needsLogin = true
                confirming = false
            } else if !needsLogin {
                confirming = true
            }
        case .unavailable(let failure):
            confirming = false
            failures = min(2, failures + 1)
            lastFailure = failure
            // A timed-out or mismatched probe is not a portal observation.
            // Do not keep asserting that login is required after an unknown
            // result. A later portal observation can restore that state.
            needsLogin = false
        }
    }

    func delay(enabled: Bool) -> TimeInterval? {
        // Once the login page has been opened, keep checking until HTTPS
        // confirms connectivity (or the session ends), including when the
        // normal 120-second periodic monitor is disabled.
        if awaitingAuthentication { return CampusPortal.retryInterval }
        guard enabled else { return nil }
        return confirming || failures == 1 ? CampusPortal.retryInterval : CampusPortal.healthyInterval
    }
}

func runCampusPortalSelfTests() {
    var monitor = CampusMonitor()
    monitor.record(.portal)
    precondition(monitor.needsLogin && !monitor.verified)
    monitor.record(.online)
    precondition(monitor.verified && !monitor.needsLogin && monitor.delay(enabled: true) == 120)
    monitor.record(.portal)
    precondition(monitor.confirming && !monitor.needsLogin && monitor.delay(enabled: true) == 12)
    monitor.record(.unavailable(.timeout))
    precondition(!monitor.confirming && monitor.failures == 1 && monitor.lastFailure == .timeout)
    precondition(!monitor.needsLogin && monitor.delay(enabled: true) == 12)
    monitor.record(.unavailable(.sourceMismatch("203.0.113.25")))
    precondition(monitor.failures == 2 && !monitor.needsLogin)
    precondition(monitor.lastFailure == .sourceMismatch("203.0.113.25"))
    precondition(monitor.delay(enabled: true) == 120)
    monitor.record(.portal)
    precondition(monitor.confirming && !monitor.needsLogin && monitor.failures == 0)
    monitor.record(.portal)
    precondition(monitor.needsLogin && monitor.failures == 0)
    monitor.beginAuthentication()
    precondition(monitor.awaitingAuthentication && monitor.delay(enabled: false) == 12)
    monitor.record(.unavailable(.timeout))
    precondition(!monitor.needsLogin && monitor.failures == 1 && monitor.awaitingAuthentication)
    precondition(monitor.delay(enabled: true) == 12)
    monitor.record(.unavailable(.timeout))
    precondition(!monitor.needsLogin && monitor.failures == 2 && monitor.awaitingAuthentication)
    precondition(monitor.delay(enabled: true) == 12)
    monitor.record(.portal)
    precondition(monitor.needsLogin && monitor.failures == 0 && monitor.awaitingAuthentication)
    for _ in 0..<8 { monitor.record(.portal) }
    precondition(monitor.needsLogin && monitor.awaitingAuthentication && monitor.delay(enabled: false) == 12)
    monitor.record(.online)
    precondition(monitor.verified && !monitor.needsLogin && monitor.failures == 0 && !monitor.awaitingAuthentication)
    precondition(monitor.delay(enabled: false) == nil)
    print("PASS campus portal/timeout separation, continuous login follow-up and recovery")

    let ip = "192.0.2.10"
    precondition(CampusPortal.eligible("CampusX", ip, "utun5"))
    precondition(CampusPortal.eligible("CampusX", "198.51.100.1", "utun0"))
    precondition(!CampusPortal.eligible("other", ip, "utun5"))
    precondition(!CampusPortal.eligible("CampusX", "0.0.0.0", "utun5"))
    precondition(!CampusPortal.eligible("CampusX", "192.0.2.bad", "utun5"))
    precondition(!CampusPortal.eligible("CampusX", ip, ""))
    precondition(!CampusPortal.eligible("CampusX", ip, "en0"))
    precondition(CampusPortal.validInterface("utun0") && !CampusPortal.validInterface("utun5/other"))

    precondition(CampusPortal.shouldOpen(intercepted: true, always: false, opened: false, sameSource: true))
    precondition(CampusPortal.shouldOpen(intercepted: false, always: true, opened: false, sameSource: true))
    precondition(!CampusPortal.shouldOpen(intercepted: true, always: true, opened: true, sameSource: true))
    precondition(!CampusPortal.shouldOpen(intercepted: false, always: true, opened: false, sameSource: false))
    precondition(!CampusPortal.shouldOpen(intercepted: true, always: true, opened: false, sameSource: false))

    let context = CampusPortal.ProbeContext(interface: "utun5", localIP: ip)
    let httpArgs = CampusPortal.arguments(for: context, secure: false)
    precondition(httpArgs.last == CampusPortal.probe)
    precondition(httpArgs.contains("--interface"))
    precondition(httpArgs[httpArgs.firstIndex(of: "--interface")! + 1] == "utun5")
    let httpsArgs = CampusPortal.arguments(for: context, secure: true)
    precondition(httpsArgs.last == CampusPortal.secureProbe && httpsArgs.contains("-f"))
    precondition(httpsArgs[httpsArgs.firstIndex(of: "--interface")! + 1] == "utun5")

    func http(_ body: String, _ status: Int32 = 0) -> CampusPortal.HTTPOutcome {
        CampusPortal.classifyHTTP(data: Data(body.utf8), terminationStatus: status, expected: ip)
    }
    precondition(http("\n302 \(ip)") == .portal)
    precondition(http("\n511 \(ip)") == .portal)
    precondition(http("<html>login</html>\n200 \(ip)") == .portal)
    precondition(http("<HTML><BODY>Success</BODY></HTML>\n200 \(ip)") == .success)
    precondition(http("Success\n200 \(ip)") == .success)
    precondition(http("\n200 \(ip)") == .unavailable(.unexpectedHTTP(200)))
    precondition(http("\n000 \(ip)") == .unavailable(.timeout))
    precondition(http("\n302 \(ip)", 28) == .unavailable(.timeout))
    precondition(http("\n302 203.0.113.25") == .unavailable(.sourceMismatch("203.0.113.25")))
    precondition(http("", 6) == .unavailable(.transport))
    precondition(CampusPortal.httpsSucceeded(data: Data("200 \(ip)".utf8), terminationStatus: 0, expected: ip))
    precondition(!CampusPortal.httpsSucceeded(data: Data("200 203.0.113.25".utf8), terminationStatus: 0, expected: ip))
    precondition(!CampusPortal.httpsSucceeded(data: Data("302 \(ip)".utf8), terminationStatus: 0, expected: ip))
    precondition(!CampusPortal.httpsSucceeded(data: Data("000 \(ip)".utf8), terminationStatus: 0, expected: ip))
    print("PASS Campus interface/source binding, portal parsing, timeout separation and duplicate-popup guards")
}
