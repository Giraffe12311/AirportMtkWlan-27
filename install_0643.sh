#!/bin/bash
# 安装 0.6.43（P0 探针：SimpleMtkWlanGlue）
#
# 与 install_0640/0641/0642 的区别：那些脚本把 ROOT / ESP 编号 / sudo 密码写死成
# 原机器的值。本机实测过：install_0642.sh 会去改 Kernel:Add:47，而这里 47 是
# NVRMFB.kext —— 真跑一遍会把别的驱动覆盖掉。所以这一版只接受显式路径，
# 不猜任何东西，默认 dry-run，且**不碰 config.plist**。
#
# 用法：
#   bash install_0643.sh <AirportMtkWlan.kext 路径>            # 只看会做什么
#   bash install_0643.sh <AirportMtkWlan.kext 路径> --apply    # 真的写
#
# 例：
#   bash install_0643.sh /Volumes/EFI/EFI/OC/Kexts/AirportMtkWlan27.kext --apply
#
# 它做的事：
#   1. 自检构建产物（版本串 + 探针字符串 + 414/958 符号计数）
#   2. 把 Contents/MacOS 里的旧 *.bak-* 移到同级 _backups 目录
#      （它们会让 codesign --deep 直接失败，也会让 OpenCore 困惑）
#   3. 备份当前二进制与 Info.plist，再覆盖
#   4. codesign --force --deep --sign -，plutil -lint，比对 sha
#
# 回退：见脚本末尾打印的命令。
set -u

SRC="$(cd "$(dirname "$0")" && pwd)/src093/build/Release/AirportMtkWlan.kext"
VER="0.6.43"
STAMP="$(date +%m%d-%H%M%S)"

KEXT="${1:-}"
APPLY=0
[ "${2:-}" = "--apply" ] && APPLY=1

die() { echo "!! $*"; exit 1; }

[ -n "$KEXT" ] || die "用法: bash install_0643.sh <AirportMtkWlan.kext> [--apply]"
[ -d "$KEXT" ] || die "不是目录: $KEXT"
KEXT="$(cd "$KEXT" && pwd -P)"       # 规范化；后面所有写操作都落在这个前缀下
EXE="$KEXT/Contents/MacOS/AirportMtkWlan"
PLIST="$KEXT/Contents/Info.plist"
BIN="$SRC/Contents/MacOS/AirportMtkWlan"
SRCPLIST="$SRC/Contents/Info.plist"

[ -f "$BIN" ] || die "没有构建产物: ${BIN}（先跑 bash build_gate_full.sh 或 src093/build.sh）"
[ -f "$EXE" ] || die "kext 里没有可执行文件: $EXE"
[ -f "$PLIST" ] || die "kext 里没有 Info.plist: $PLIST"

echo "== 目标 =="
echo "kext  = $KEXT"
echo "src   = $SRC"
echo "apply = $APPLY"
echo

echo "== 构建产物自检 =="
for s in "Rebuilt-0.6.43-glue" "SimpleMtkWlanGlue" "mtkglue"; do
  if LC_ALL=C /bin/cat "$BIN" | LC_ALL=C /usr/bin/tr '\000' '\n' | LC_ALL=C /usr/bin/grep -aq "$s"; then
    echo "   字符串 $s : ok"
  else
    die "构建产物里缺字符串 $s —— 不是这一版，中止"
  fi
done
NM="${DEVELOPER_DIR:-/Library/Developer/CommandLineTools}/usr/bin/llvm-nm"
[ -x "$NM" ] || NM="${CLT_ROOT:-/Library/Developer/CommandLineTools}/usr/bin/llvm-nm"
if [ -x "$NM" ]; then
  ND=$("$NM" "$BIN" 2>/dev/null | grep -c " [Tt] .*ieee80211_")
  NU=$("$NM" "$BIN" 2>/dev/null | grep -c "^ *U ")
  echo "   ieee80211_* 定义 = ${ND}（应为 414）"
  echo "   未定义符号      = ${NU}（应为 958）"
  [ "$ND" = "414" ] || die "定义符号数不对，说明不是用 build.sh 全量编出来的"
  # 0.6.53 起基线从 958 变 960（新增 weak_import: PEWriteNVRAMProperty 等），
  # 所以给一个窄区间；超出区间仍视为构建异常。
  [ "$NU" -ge 956 ] && [ "$NU" -le 968 ] \
      || die "未定义符号数异常($NU)，检查 build.json 是否含 mtk_vttramp.cpp"
else
  echo "   (跳过符号自检：找不到 llvm-nm)"
fi
echo

echo "== 当前状态 =="
echo "current CFBundleVersion = $(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$PLIST" 2>/dev/null || echo '?')"
echo -n "current sha = "; /usr/bin/shasum -a 256 "$EXE" | cut -c1-40
echo

if [ "$APPLY" -eq 0 ]; then
  echo "== dry-run：--apply 时会做的事 =="
  echo "  1) mkdir '$(dirname "$KEXT")/_AirportMtkWlan27-backups'，把 Contents/MacOS/*.bak-* 移进去"
  echo "  2) cp '$EXE'   '<backups>/AirportMtkWlan.bak-$STAMP'"
  echo "  3) cp '$PLIST' '<backups>/Info.plist.bak-$STAMP'"
  echo "  4) cp '$BIN'      '$EXE'"
  echo "  5) cp '$SRCPLIST' '$PLIST'      （CFBundleVersion -> ${VER}）"
  echo "  6) cp CodeResources，然后 codesign --force --deep --sign - 并 --verify"
  echo "  7) plutil -lint '$PLIST'"
  echo
  echo "确认无误后重跑：bash install_0643.sh '$KEXT' --apply"
  exit 0
fi

BACK="$(dirname "$KEXT")/_AirportMtkWlan27-backups"
mkdir -p "$BACK" || die "建不了备份目录 $BACK"

echo "== 1. 移出 bundle 里的旧备份 =="
for f in "$KEXT/Contents/MacOS/"*.bak-* "$KEXT/Contents/"Info.plist.bak-*; do
  [ -e "$f" ] || continue
  mv "$f" "$BACK/" && echo "   moved $(basename "$f")"
done
echo

echo "== 2. 备份当前版本 =="
cp "$EXE"   "$BACK/AirportMtkWlan.bak-$STAMP" || die "备份二进制失败，中止"
cp "$PLIST" "$BACK/Info.plist.bak-$STAMP"     || die "备份 plist 失败，中止"
echo "   $BACK/AirportMtkWlan.bak-$STAMP"
echo

echo "== 3. 覆盖 =="
cp "$BIN" "$EXE" || die "拷贝失败，用上面的备份恢复"
cp "$SRCPLIST" "$PLIST" || die "拷贝 plist 失败"
mkdir -p "$KEXT/Contents/_CodeSignature"
cp "$SRC/Contents/_CodeSignature/CodeResources" "$KEXT/Contents/_CodeSignature/CodeResources" 2>/dev/null || true
echo

echo "== 4. 签名与校验 =="
/usr/bin/codesign --force --deep --sign - "$KEXT" 2>&1 | head -2
/usr/bin/codesign --verify --deep --strict "$KEXT" || die "codesign 校验失败"
/usr/bin/plutil -lint "$PLIST" || die "Info.plist 不合法"
echo "   installed CFBundleVersion = $(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$PLIST")"
echo "   installed sha = $(/usr/bin/shasum -a 256 "$EXE" | cut -c1-40)"
echo "   build     sha = $(/usr/bin/shasum -a 256 "$BIN" | cut -c1-40)"
echo

cat <<EOF
== 完成。启动前还要在 OpenCore 里做一件事 ==

config.plist -> Kernel:Add 里必须有本 kext 的条目（本脚本不动它，因为索引因机器而异）：

  Arch           = x86_64
  BundlePath     = $(basename "$KEXT")
  Enabled        = true
  ExecutablePath = Contents/MacOS/AirportMtkWlan
  MinKernel      = 27.0.0      # 本机 uname -r = 27.2.0
  MaxKernel      = ''          # 留空，和 NVRM/NVRMFB 一致
  PlistPath      = Contents/Info.plist

== 启动后怎么读（先等 30 秒）==
  ioreg -l -w0 | grep SimpleMtkWlanGlue
  log show --last 5m --predicate 'eventMessage CONTAINS "glue is not active"'

== 出问题怎么退 ==
  cp '$BACK/AirportMtkWlan.bak-$STAMP' '$EXE'
  cp '$BACK/Info.plist.bak-$STAMP'     '$PLIST'
  codesign --force --deep --sign - '$KEXT'
  或者 boot-args 加 mtkglue=0（只关探针，不用改文件）
EOF
