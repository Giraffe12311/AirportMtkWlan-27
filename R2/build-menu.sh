#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
MTK_ARCH=x86_64 bash build-user.sh
app="out/MTK Wi-Fi.app"
resources="$app/Contents/Resources"
mkdir -p "$app/Contents/MacOS" "$resources/out" "$resources/firmware"
cp menu/Info.plist "$app/Contents/"
cp menu/authorize.applescript menu/session.sh run.sh "$resources/"
cp firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin firmware/mwx_mt7922_ram_code_1.bin "$resources/firmware/"
cp out/rtwbdlload-r2 "$resources/out/"
upstream=HeliPort-master/HeliPort
cp HeliPort-master/LICENSE "$resources/HeliPort-LICENSE.txt"
swift-frontend -emit-object -module-name MTKMenu -target x86_64-apple-macosx26.0 \
  -sdk "$SDKROOT" -swift-version 5 -o out/MTKMenu.o \
  "$upstream"/Appearance/StatusMenu/MenuItemView/{HidableMenuItemView,KeyValueMenuItemView,SelectableMenuItemView,SectionMenuItemView,StateSwitchMenuItemView,WiFiMenuItemView,WiFiMenuItemViewModern}.swift \
  "$upstream"/Appearance/StatusBarIcon/StatusBarIconManager.swift \
  "$upstream/Supporting files"/{NSImage+Extensions,NSMenuItem+Extensions}.swift \
  "$upstream"/MT7922/main.swift
"$CC" -arch x86_64 -isysroot "$SDKROOT" -mmacosx-version-min=26.0 \
  -L"$tc/usr/lib/swift/macosx" -L"$SDKROOT/usr/lib/swift" -framework Cocoa \
  out/MTKMenu.o -o "$app/Contents/MacOS/MTKMenu"
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"
"$app/Contents/MacOS/MTKMenu" --self-test
