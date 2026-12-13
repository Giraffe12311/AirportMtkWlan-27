#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p out
sdk="${SDKROOT:-$(xcrun --sdk macosx --show-sdk-path)}"
cc="${CC:-$(xcrun --find clang)}"
arch="${MTK_ARCH:-arm64}"
case "$arch" in
  arm64|x86_64) ;;
  *) echo "不支持的架构"; exit 2 ;;
esac
"$cc" -std=gnu11 -O1 -Wall -arch "$arch" -isysroot "$sdk" -mmacosx-version-min=26.0 \
  src/analysis/a2x-src/rtwbdlload.c -framework IOKit -framework CoreFoundation \
  -o out/rtwbdlload-r1
file out/rtwbdlload-r1
shasum -a 256 out/rtwbdlload-r1
echo "构建完成，未访问网卡。"
