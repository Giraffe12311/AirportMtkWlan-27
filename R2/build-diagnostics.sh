#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source env.sh
work=$(mktemp -d "$PWD/out/diagnostics.XXXXXXXX")
echo "$work"
cp -R src tests menu env.sh check.sh build-user.sh build-menu.sh run.sh "$work/"
for entry in logs-26 logs-27 firmware HeliPort-master; do
  ln -s "$PWD/$entry" "$work/$entry"
done
plist="$work/menu/Info.plist"
plutil -replace CFBundleIdentifier -string local.mt7922.WiFiMenu.Diagnostics "$plist"
plutil -replace CFBundleName -string 'MTK Wi-Fi Diagnostics' "$plist"
plutil -replace CFBundleVersion -string 7 "$plist"
app="$PWD/out/MTK Wi-Fi Diagnostics.app"
if [ -e "$app" ]; then echo "诊断包已存在，请先归档"; exit 1; fi
(cd "$work"; bash build-menu.sh > build.log 2>&1)
mv "$work/out/MTK Wi-Fi.app" "$app"
codesign --verify --deep --strict "$app"
shasum -a 256 "$app/Contents/Resources/out/rtwbdlload-r2"
