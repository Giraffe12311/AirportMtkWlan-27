# 由入口脚本加载，可显式指定工具链与开发包。
if [ "$(uname -s)" = Darwin ]; then
  tc=${MTK_TOOLS:-/Volumes/Tahoe/Library/Developer/CommandLineTools}
  if [ -x "$tc/usr/bin/clang" ]; then
    export PATH="$tc/usr/bin:$PATH"
    : "${CC:=$tc/usr/bin/clang}"
    : "${CXX:=$tc/usr/bin/clang++}"
    for sdk in "$tc/SDKs/MacOSX26.5.sdk" "$tc/SDKs/MacOSX.sdk"; do
      if [ -d "$sdk" ]; then : "${SDKROOT:=$sdk}"; break; fi
    done
  fi
  : "${SDKROOT:=$(xcrun --sdk macosx --show-sdk-path)}"
  : "${CC:=$(xcrun --find clang)}"
  : "${CXX:=$(xcrun --find clang++)}"
  [ -d "$SDKROOT" ] && [ -n "$CC" ] && [ -n "$CXX" ] || { echo "需要指定 SDKROOT、CC 和 CXX"; exit 2; }
  export SDKROOT CC CXX
fi
mkdir -p out
# 本机 macOS 27 对未签名的 Mach-O 会在 exec 阶段挂住（ps 状态 U）。
# 编译产物统一做 ad-hoc 签名；arm64 链接器本来就会自动签，这里对 x86_64 也补齐。
sign_bin() { [ "$(uname -s)" = Darwin ] && [ -f "$1" ] && codesign -f -s - "$1" >/dev/null 2>&1 || true; }
