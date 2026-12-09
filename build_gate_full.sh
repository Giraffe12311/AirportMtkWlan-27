#!/bin/bash
# 0.6.43：这个脚本原来是一份"全量重编"的 16-TU 源列表，**它产出的 kext 不可用**。
#
# 证据（2026-12-09 实测）：
#   16-TU 版本：ieee80211_input / ieee80211_encap / ieee80211_ioctl 等全是未定义(U)，
#               只有 114 个 ieee80211_* 定义、1002 个未定义符号
#   能用的 0.6.42：414 个定义、958 个未定义
#   kext 链接允许未解析符号，所以这里"rc=0"并不能说明产物能加载。
#
# 正确入口是 src093/build.sh（读 AirportMtkWlan/build.json 的 58 个源，
# 含 mtk_vttramp.cpp 与全部 net80211/crypto）。
# 本脚本保留下来只做兼容：跑 build.sh，再把二进制复制到旧路径
# build/Release/gate/AirportMtkWlan.bin，方便既有工具继续引用。
set -uo pipefail
cd "$(dirname "$0")/src093" || exit 1

# CLT 不一定在 /Library/Developer/CommandLineTools；本机在 Tahoe 卷上。
CLTROOT=""
for c in /Library/Developer/CommandLineTools \
         "/Volumes/Tahoe/Library/Developer/CommandLineTools" \
         /Volumes/*/Library/Developer/CommandLineTools; do
  if [ -x "$c/usr/bin/clang" ] && "$c/usr/bin/clang" --version 2>/dev/null | grep -q "Apple clang"; then
    CLTROOT="$c"; break
  fi
done
[ -z "$CLTROOT" ] && { echo "CLT not found (clang)"; exit 1; }
export DEVELOPER_DIR="$CLTROOT"      # build.sh 内部用 xcrun --find clang
export PATH="$HOME/.local/bin:$PATH"   # 需要 python3
echo "CLT=$CLTROOT"

bash build.sh || { echo "build.sh failed"; exit 1; }

NEW="build/Release/AirportMtkWlan.kext/Contents/MacOS/AirportMtkWlan"
OUT="build/Release/gate"
[ -f "$NEW" ] || { echo "missing $NEW"; exit 1; }
mkdir -p "$OUT"
cp "$NEW" "$OUT/AirportMtkWlan.bin" || exit 1

echo "== 产物 =="
ls -la "$OUT/AirportMtkWlan.bin"
echo "== 符号自检（应与能用的 kext 一致：414 定义 / 958 未定义）=="
NM="$CLTROOT/usr/bin/llvm-nm"
if [ -x "$NM" ]; then
  printf "  defined ieee80211_* : "; "$NM" "$OUT/AirportMtkWlan.bin" 2>/dev/null | grep -c " [Tt] .*ieee80211_"
  printf "  undefined (U)       : "; "$NM" "$OUT/AirportMtkWlan.bin" 2>/dev/null | grep -c "^ *U "
  printf "  ieee80211_input     : "; "$NM" "$OUT/AirportMtkWlan.bin" 2>/dev/null | grep "ieee80211_inputP6_ifnet" | head -1 | awk '{print $2}'
fi
echo DONE
