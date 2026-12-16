#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
MTK_ARCH=x86_64 bash build-user.sh
app="out/SimpleMTK.app"
resources="$app/Contents/Resources"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$resources/out" "$resources/firmware"
cp SimpleMTKClient/SimpleMTK/R2Bridge/Info.plist "$app/Contents/"
cp menu/ENGINE_VERSION menu/authorize.applescript menu/session.sh menu/helper.sh menu/install-helper.sh run.sh "$resources/"
cp firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin firmware/mwx_mt7922_ram_code_1.bin "$resources/firmware/"
cp out/rtwbdlload-r2 "$resources/out/"
cp SimpleMTKClient/LICENSE "$resources/SimpleMTK-LICENSE.txt"
cp SimpleMTKClient/SimpleMTK/Credits.rtf "$resources/Credits.rtf"

# Build AppIcon.icns from SimpleMTKClient's AppIcon PNGs
iconset=$(mktemp -d "$PWD/out/SimpleMTK.XXXXXX.iconset")
trap 'rm -rf "$iconset"' EXIT
src_icons="SimpleMTKClient/SimpleMTK/Assets.xcassets/AppIcon.appiconset"
cp "$src_icons/AppIcon_64.png"                     "$iconset/icon_32x32@2x.png"
cp "$src_icons/AppIcon_128.png"                    "$iconset/icon_128x128.png"
cp "$src_icons/AppIcon_256.png"                    "$iconset/icon_128x128@2x.png"
cp "$src_icons/AppIcon_256.png"                    "$iconset/icon_256x256.png"
cp "$src_icons/AppIcon_512.png"                    "$iconset/icon_256x256@2x.png"
cp "$src_icons/AppIcon_512.png"                    "$iconset/icon_512x512.png"
iconutil -c icns "$iconset" -o "$resources/AppIcon.icns" || cp "$src_icons/AppIcon_512.png" "$resources/AppIcon.png"

upstream="SimpleMTKClient/SimpleMTK"
swift-frontend -emit-object -module-name SimpleMTK -target x86_64-apple-macosx26.0 \
  -sdk "$SDKROOT" -swift-version 5 -o out/SimpleMTK.o \
  menu/HelperCompatibility.swift \
  menu/CampusPortal.swift \
  "$upstream"/Appearance/StatusMenu/MenuItemView/{HidableMenuItemView,KeyValueMenuItemView,SelectableMenuItemView,SectionMenuItemView,StateSwitchMenuItemView}.swift \
  "$upstream"/Appearance/StatusBarIcon/StatusBarIconManager.swift \
  "$upstream/Supporting files"/{NSImage+Extensions,NSMenuItem+Extensions}.swift \
  "$upstream"/R2Bridge/main.swift

"$CC" -arch x86_64 -isysroot "$SDKROOT" -mmacosx-version-min=26.0 \
  -L"$tc/usr/lib/swift/macosx" -L"$SDKROOT/usr/lib/swift" -framework Cocoa -framework Security \
  out/SimpleMTK.o -o "$app/Contents/MacOS/SimpleMTK"

sign_release "$app"
codesign --verify --deep --strict "$app"
"$app/Contents/MacOS/SimpleMTK" --self-test
echo "已构建 SimpleMTK.app（辅助服务 $(cat menu/ENGINE_VERSION) · 签名：${MTK_SIGN_IDENTITY:--}）。"
