#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
bash check.sh
cd kext-src
CONFIG=Release bash build.sh native
k=build/Release/AirportMtkWlan.kext
codesign --verify --deep --strict "$k"
shasum -a 256 "$k/Contents/MacOS/AirportMtkWlan"
echo "仅构建和验证，未安装。"
