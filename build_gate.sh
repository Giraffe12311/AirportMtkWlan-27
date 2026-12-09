#!/bin/bash
# Rebuild AirportMtkWlan.kext on macOS 27 without python (CLT on the Tahoe volume).
# Only AirportItlwmV2.cpp is recompiled; the other 58 objects are reused.
set -uo pipefail
cd "$(dirname "$0")/src093" || exit 1
ROOT=$(pwd)
# CLT 不一定在 /Volumes/Tahoe（卷名会随挂载变化），按顺序探测
CLTROOT=""
for c in /Library/Developer/CommandLineTools \
         "/Volumes/Tahoe/Library/Developer/CommandLineTools" \
         /Volumes/*/Library/Developer/CommandLineTools; do
  if [ -x "$c/usr/bin/clang" ] && "$c/usr/bin/clang" --version 2>/dev/null | grep -q "Apple clang"; then
    CLTROOT="$c"; break
  fi
done
[ -z "$CLTROOT" ] && { echo "CLT not found (clang)"; exit 1; }
echo "CLT=$CLTROOT"
T="$CLTROOT/usr/bin"
CC="$T/clang"
SDK="$ROOT/MacKernelSDK"
SDKH="$SDK/Headers"
CFLAGS_SDK=$(ls -d "$CLTROOT"/SDKs/MacOSX.sdk 2>/dev/null | head -1)
OBJ="$ROOT/build/Release/native/obj"
OUT=${1:-$ROOT/build/Release/gate}
mkdir -p "$OUT"

[ -x "$CC" ] || { echo "clang missing"; exit 1; }

# -iquote for every directory that holds headers (mirrors build-xcode-kext.py)
IQUOTES=""
while IFS= read -r d; do
  case "$d" in
    */MacKernelSDK/*|*/.git/*|*/build/*|*/macOS[0-9]*) continue ;;
  esac
  IQUOTES="$IQUOTES -iquote $d"
done < <(find "$ROOT/AirportMtkWlan" "$ROOT/SimpleMtkWlan/hal_mwx" "$ROOT/include" "$ROOT/mtk80211" -type d \( -name 'macOS[0-9]*' -o -name build -o -name '.git' \) -prune -o -type d -print 2>/dev/null)

DEFS="-DITLWM_VERSION=\"0.4.48\" -DAIRPORT_WCL -DAIRPORT_VTD -D__IO80211_TARGET=__MAC_26_0 -DAIRPORT -D__PRIVATE_SPI__ -DIO80211FAMILY_V2 -DIEEE80211_STA_ONLY -DGIT_COMMIT=\"Rebuilt-0.5.61-coreup\" -DSMTW_VERSION=\"0.4.48\" -DSMTW_OPEN_AMPDU_EXPERIMENT"

FLAGS="-x c++ -std=gnu++17 -arch x86_64 -mmacosx-version-min=26.0 -mkernel -fapple-kext \
 -nostdinc -nostdinc++ -fno-builtin -fno-common -fno-exceptions -fno-rtti \
 -fno-stack-protector -mno-red-zone -g -O1 -Wno-everything \
 -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT $DEFS \
 -include $ROOT/AirportMtkWlan/PrivateSPI.pch \
 -isystem $ROOT/mtk80211/openbsd -isystem $ROOT/mtk80211 -isystem $ROOT/include \
 -I$SDKH -I$SDKH/IOKit"

echo "== 编译 AirportItlwmV2.cpp =="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/AirportMtkWlan/AirportItlwmV2.cpp" -o "$OBJ/AirportMtkWlan_AirportItlwmV2.cpp.o"
rc=$?
echo "compile rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 MtkMwx.cpp（HAL 闸门）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/SimpleMtkWlan/hal_mwx/MtkMwx.cpp" -o "$OBJ/SimpleMtkWlan_hal_mwx_MtkMwx.cpp.o"
rc=$?
echo "compile mwx rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 compat.cpp（DMA 垫片面包屑）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/mtk80211/compat.cpp" -o "$OBJ/mtk80211_compat.cpp.o"
rc=$?
echo "compile compat rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 _task.cpp（taskq 诊断）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/mtk80211/openbsd/sys/_task.cpp" -o "$OBJ/mtk80211_openbsd_sys__task.cpp.o"
rc=$?
echo "compile task rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 MtkLog.cpp（启动快照 + 信道计数器属性）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/AirportMtkWlan/MtkLog.cpp" -o "$OBJ/AirportMtkWlan_MtkLog.cpp.o"
rc=$?
echo "compile mtklog rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 WCL.cpp（WCL 命令计数）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/AirportMtkWlan/WCL/WCL.cpp" -o "$OBJ/AirportMtkWlan_WCL_WCL.cpp.o"
rc=$?
echo "compile wcl rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 AirportItlwmSkywalkInterface.cpp（信道判据修复）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/AirportMtkWlan/AirportItlwmSkywalkInterface.cpp" -o "$OBJ/AirportMtkWlan_AirportItlwmSkywalkInterface.cpp.o"
rc=$?
echo "compile skywalk-if rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 mtk_vttramp.cpp（虚表全槽位追踪蹦床）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/AirportMtkWlan/mtk_vttramp.cpp" -o "$OBJ/AirportMtkWlan_mtk_vttramp.cpp.o"
rc=$?
echo "compile vttramp rc=$rc"
[ $rc -ne 0 ] && exit $rc

echo "== 编译 ieee80211.c（ic_chan_active 修复）=="
# shellcheck disable=SC2086
$CC $FLAGS $IQUOTES -c "$ROOT/mtk80211/openbsd/net80211/ieee80211.c" -o "$OBJ/mtk80211_openbsd_net80211_ieee80211.c.o"
rc=$?
echo "compile ieee80211 rc=$rc"
[ $rc -ne 0 ] && exit $rc

KMODCXX=$(ls "$CFLAGS_SDK"/usr/lib/libkmodc++.a 2>/dev/null | head -1)
CCKEXT=$(ls "$T"/../lib/clang/*/lib/darwin/libclang_rt.cc_kext.a 2>/dev/null | tail -1)
[ -z "$KMODCXX" ] && { echo "libkmodc++.a missing"; exit 1; }
[ -z "$CCKEXT" ] && { echo "libclang_rt.cc_kext.a missing"; exit 1; }
echo "kmodcxx=$KMODCXX"
echo "cckext=$CCKEXT"

echo "== 链接 =="
BIN="$OUT/AirportMtkWlan.bin"
$CC -arch x86_64 -mmacosx-version-min=26.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic \
    "$OBJ"/*.o "$SDK/Library/x86_64/libkmod.a" "$KMODCXX" "$CCKEXT" -o "$BIN"
rc=$?
echo "link rc=$rc"
[ $rc -ne 0 ] && exit $rc
ls -la "$BIN"
echo DONE
