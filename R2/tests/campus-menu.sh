#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
source env.sh
work=$(mktemp -d "$PWD/out/campus-menu.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
main=HeliPort-master/HeliPort/MT7922/main.swift
mkdir -p "$work/HeliPort-master/HeliPort/MT7922"
for entry in Appearance "Supporting files"; do
    ln -s "$PWD/HeliPort-master/HeliPort/$entry" "$work/HeliPort-master/HeliPort/$entry"
done
cp HeliPort-master/LICENSE "$work/HeliPort-master/"
for entry in src tests menu firmware logs-26 logs-27; do
    ln -s "$PWD/$entry" "$work/$entry"
done
cp build-menu.sh build-user.sh run.sh env.sh check.sh "$work/"
head -1 tests/campus-menu.swift > "$work/$main"
awk '
    /^app.delegate = delegate/ {exit}
    /let defaults = UserDefaults.standard/ {print "    let defaults = UserDefaults(suiteName:testDomain)!"; next}
    /task.standardOutput = pipe/ {print "        mockProbe(task)"}
    /if NSWorkspace.shared.open\(CampusPortal.login\)/ {print "        if mockBrowser() {";next}
    {print}
' "$main" >> "$work/$main"
tail -n +2 tests/campus-menu.swift >> "$work/$main"
cd "$work"
bash build-menu.sh
"out/MTK Wi-Fi.app/Contents/MacOS/MTKMenu"
