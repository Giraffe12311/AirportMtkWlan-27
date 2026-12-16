# 由入口脚本加载，可显式指定工具链与开发包。
if [ "$(uname -s)" = Darwin ]; then
  tc=${MTK_TOOLS:-/Library/Developer/CommandLineTools}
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
export MTK_SIGN_IDENTITY="${MTK_SIGN_IDENTITY:--}"
sign_bin() { [ "$(uname -s)" = Darwin ] && [ -f "$1" ] && codesign -f -s - "$1" >/dev/null 2>&1 || true; }
sign_release() { [ "$(uname -s)" = Darwin ] && codesign --force --sign "${MTK_SIGN_IDENTITY:--}" "$1"; }
