import Foundation
import Security

enum HelperCompatibility {
    static let root = "/usr/local/libexec/simplemtk-r2"
    static let files = ["helper.sh", "session.sh", "run.sh", "out/rtwbdlload-r2",
                        "firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin", "firmware/mwx_mt7922_ram_code_1.bin"]
    static func version(_ file: String) -> String? {
        guard let text = try? String(contentsOfFile: file, encoding: .utf8) else { return nil }
        let value = text.trimmingCharacters(in: .whitespacesAndNewlines)
        return value.range(of: #"^[0-9]+\.[0-9]+\.[0-9]+\z"#, options: .regularExpression) == nil ? nil : value
    }
    // A new signing timestamp changes the file bytes without changing the CodeDirectory.
    private static func codeHash(_ path: String) -> Data? {
        var code: SecStaticCode?
        var info: CFDictionary?
        guard SecStaticCodeCreateWithPath(URL(fileURLWithPath:path) as CFURL, [], &code) == errSecSuccess,
              let code, SecStaticCodeCheckValidity(code, [], nil) == errSecSuccess,
              SecCodeCopySigningInformation(code, SecCSFlags(rawValue:kSecCSSigningInformation), &info) == errSecSuccess,
              let values = info as? [String:Any] else { return nil }
        return values[kSecCodeInfoUnique as String] as? Data
    }
    static func matches(_ base: String, installed: String = root) -> Bool {
        let fm = FileManager.default
        guard let required = version(base + "/ENGINE_VERSION"),
              version(installed + "/VERSION") == required else { return false }
        for name in files {
            let a = base + "/" + name, b = installed + "/" + name
            guard fm.isReadableFile(atPath:a), fm.isReadableFile(atPath:b),
                  name.hasPrefix("firmware/") || fm.isExecutableFile(atPath:b) else { return false }
            if fm.contentsEqual(atPath:a,andPath:b) { continue }
            guard name == "out/rtwbdlload-r2", let expected = codeHash(a),
                  codeHash(b) == expected else { return false }
        }
        return true
    }
}
