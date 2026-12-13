#!/bin/zsh
# 安装 0.6.41（实验 A：ScanResult 投递改为异步）
#
# 唯一改动：publishWCLBeacon 里 postMessage 的 sync 参数 true → false。
# 据此验证：27 的 "Scan Cache Count" 是否从 0 变成非 0。
#
# 判读口径：
#   Scan Cache Count > 0  → sync=true 是丢包原因，卡死也随之解决
#   Scan Cache Count = 0  → sync 不是关键，改天查消息号 201 是否被 27 挪位
#
# 回退（27 起不来时，从 26 系统执行）：
#   sh "/Volumes/<ESP>/restore_kext_prev.sh"     # .prev = 0.6.37，已验证可开机
#
# 注意：本机 FAT 空间统计有问题，diskutil 常常拒挂，必须用 mount -t msdos 兜底。
set -u
ROOT="${MTK_ROOT:?请先 export MTK_ROOT=<kext 所在目录>}"
BUN="$ROOT/gate-bundle/AirportMtkWlan27.kext"
NEW="$ROOT/src093/build/Release/gate/AirportMtkWlan.bin"
TS=$(date +%m%d-%H%M%S)
BAK="$ROOT/gate-bundle-0641-$TS"
ARCH="$HOME/Desktop/mtk-esp-kext-archive/0.6.40-$TS"
PW="${SUDO_PW:?请先 export SUDO_PW=<root 密码>}"   # 本仓库不保存任何密码
S() { echo "$PW" | sudo -S -p '' "$@"; }

[ -f "$NEW" ] || { echo "NO BIN"; exit 1; }

echo "== 备份本地 bundle =="
cp -R "$BUN" "$BAK" && echo "bak=$BAK"

echo "== 更新本地 bundle =="
cp "$NEW" "$BUN/Contents/MacOS/AirportMtkWlan" || exit 1
/usr/libexec/PlistBuddy -c "Set :CFBundleVersion 0.6.41" "$BUN/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString 0.6.41" "$BUN/Contents/Info.plist" 2>/dev/null
printf "local CFBundleVersion="; /usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$BUN/Contents/Info.plist"
shasum -a 256 "$BUN/Contents/MacOS/AirportMtkWlan" | cut -c1-32

echo "== 找 ESP =="
ESP=""
for d in $(diskutil list 2>/dev/null | awk '/ EFI /{print $NF}'); do
  S diskutil mount "/dev/$d" >/dev/null 2>&1
  mp=$(diskutil info "/dev/$d" 2>/dev/null | awk -F': +' '/^ *Mount Point/{print $NF}')
  if [ -z "$mp" ] || [ ! -d "$mp" ]; then
    mkdir -p /tmp/_esp_$d
    S mount -t msdos "/dev/$d" "/tmp/_esp_$d" >/dev/null 2>&1
    mp="/tmp/_esp_$d"
  fi
  if [ -f "$mp/EFI/OC/config.plist" ]; then ESP="$mp"; echo "ESP=/dev/$d -> $mp"; break; fi
done
[ -z "$ESP" ] && { echo "NO ESP"; exit 1; }

K="$ESP/EFI/OC/Kexts/AirportMtkWlan27.kext"
PREV="$ESP/EFI/OC/Kexts/AirportMtkWlan27.kext.prev"
[ -d "$K" ] || { echo "!! 没有 AirportMtkWlan27.kext"; exit 1; }

echo "== 装机前状态 =="
printf "current="; /usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$K/Contents/Info.plist"
printf "prev   ="; /usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$PREV/Contents/Info.plist" 2>/dev/null || echo "(缺失)"

echo "== 归档 ESP 上的旧二进制（0.6.40）=="
mkdir -p "$ARCH"
cp "$K/Contents/MacOS/AirportMtkWlan" "$ARCH/AirportMtkWlan-0640" \
  && shasum -a 256 "$ARCH/AirportMtkWlan-0640" | cut -c1-40 \
  && echo "arch=$ARCH"

echo "== 确保 .prev 是可开机的 0.6.37 =="
PV=$(/usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$PREV/Contents/Info.plist" 2>/dev/null)
if [ "$PV" != "0.6.37" ]; then
  echo "!! .prev 不是 0.6.37（实际=$PV），中止，不改动"
  S umount "$ESP" >/dev/null 2>&1
  exit 1
fi
echo ".prev = 0.6.37 OK"

echo "== 替换 current 的二进制 =="
S cp "$NEW" "$K/Contents/MacOS/AirportMtkWlan" || { echo "CP FAIL"; exit 1; }
S /usr/libexec/PlistBuddy -c "Set :CFBundleVersion 0.6.41" "$K/Contents/Info.plist"
S /usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString 0.6.41" "$K/Contents/Info.plist" 2>/dev/null
printf "installed CFBundleVersion="; /usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$K/Contents/Info.plist"
echo -n "installed sha="; shasum -a 256 "$K/Contents/MacOS/AirportMtkWlan" | cut -c1-32
echo -n "build    sha="; shasum -a 256 "$NEW" | cut -c1-32
echo -n "版本串自检: "; /bin/cat "$K/Contents/MacOS/AirportMtkWlan" | /usr/bin/tr '\000' '\n' | /usr/bin/grep -a -m1 "Rebuilt-0.6.41" || echo "!! 二进制里没有 0.6.41 版本串"

P="$ESP/EFI/OC/config.plist"
echo "== 开关 [47] =="
S /usr/libexec/PlistBuddy -c "Set :Kernel:Add:47:Enabled true" "$P"
S /usr/libexec/PlistBuddy -c "Set :Kernel:Add:47:Comment V0.6.41 | ScanResult 改异步（sync=false）" "$P"
echo -n "[47]Enabled="; /usr/libexec/PlistBuddy -c "Print :Kernel:Add:47:Enabled" "$P"
echo -n "[47]Kernel=";  /usr/libexec/PlistBuddy -c "Print :Kernel:Add:47:MinKernel" "$P"
echo -n "[47]Path=";    /usr/libexec/PlistBuddy -c "Print :Kernel:Add:47:BundlePath" "$P"
/usr/bin/plutil -lint "$P"

echo "== 剩余空间 =="
df -h "$ESP" | tail -1

sync
case "$ESP" in
  /tmp/_esp_*) S umount "$ESP" >/dev/null 2>&1 ;;
  *)           S diskutil unmount "$ESP" >/dev/null 2>&1 ;;
esac
echo "unmounted: $ESP"
echo DONE
