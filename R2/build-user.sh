#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
bash check.sh user
arch=${MTK_ARCH:-x86_64}
case "$arch" in arm64|x86_64) ;; *) exit 2 ;; esac
"$CC" -std=gnu11 -O1 -Wall -arch "$arch" -isysroot "$SDKROOT" -mmacosx-version-min=26.0 \
  src/rtwbdlload.c -framework IOKit -framework CoreFoundation -framework SystemConfiguration -o out/rtwbdlload-r2
sign_release out/rtwbdlload-r2
codesign --verify --strict out/rtwbdlload-r2
file out/rtwbdlload-r2
shasum -a 256 out/rtwbdlload-r2
echo "已构建第二版用户态工具，未访问网卡。"
