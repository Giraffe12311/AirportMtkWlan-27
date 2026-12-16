#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source env.sh
work=$(mktemp -d "$PWD/out/compat.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
cat >"$work/main.swift" <<'SWIFT'
import Foundation
let fm = FileManager.default
let root = CommandLine.arguments[1]
let base = root + "/app", installed = root + "/installed"
func put(_ path:String, _ text:String) throws {
    try fm.createDirectory(atPath:(path as NSString).deletingLastPathComponent,withIntermediateDirectories:true)
    try Data(text.utf8).write(to:URL(fileURLWithPath:path))
    try fm.setAttributes([.posixPermissions:0o755],ofItemAtPath:path)
}
func check(_ expected:Bool) {
    precondition(HelperCompatibility.matches(base,installed:installed)==expected)
}
try put(base+"/ENGINE_VERSION","0.2.35\n")
for name in HelperCompatibility.files {
    try put(base+"/"+name,name)
    try put(installed+"/"+name,name)
}
check(false)
for version in ["0.2.25","", "broken"] {
    try put(installed+"/VERSION",version)
    check(false)
}
try put(installed+"/VERSION","0.2.35\n")
check(true)
for name in HelperCompatibility.files {
    let path = installed+"/"+name
    try put(path,"changed")
    check(false)
    try fm.removeItem(atPath:path)
    check(false)
    try put(path,name)
    check(true)
}
try fm.setAttributes([.posixPermissions:0o644],ofItemAtPath:installed+"/helper.sh")
check(false)
print("PASS helper version, missing and changed payloads, executable mode and recovery")
SWIFT
swift-frontend -emit-object -module-name HelperTest -target x86_64-apple-macosx26.0 \
  -sdk "$SDKROOT" -swift-version 5 -o "$work/test.o" menu/HelperCompatibility.swift "$work/main.swift"
"$CC" -arch x86_64 -isysroot "$SDKROOT" -mmacosx-version-min=26.0 \
  -L"$tc/usr/lib/swift/macosx" -L"$SDKROOT/usr/lib/swift" -framework Foundation -framework Security \
  "$work/test.o" -o "$work/test"
sign_bin "$work/test"
"$work/test" "$work"
