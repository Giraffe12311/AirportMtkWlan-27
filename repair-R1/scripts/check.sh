#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p out
cc=${CC:-clang}
"$cc" -std=c11 -Wall -Wextra -Werror -O2 replay.c -o out/replay
./out/replay
src=src/analysis/a2x-src/rtwbdlload.c
{
  cat ring_mock.h
  awk '/^static uint8_t MYMAC/{p=1} /^static int wait_command/{p=0} p' "$src"
  awk '/^static uint32_t rd_be/{p=1} /^#include "mtk_review.h"/{p=0} p' "$src"
  awk '/^static uint8_t \*load_file/{p=1} /^int main\(int argc/{p=0} p' "$src"
  cat ring_cases.h
} > out/ring.c
"$cc" -I . -std=c11 -O2 out/ring.c -o out/ring
./out/ring

if [ "$(uname -s)" = Darwin ]; then
  export SDKROOT="${SDKROOT:-$(xcrun --sdk macosx --show-sdk-path)}"
  for t in interface-start-phase attach-state detach-runtime unbind-runtime attach-race; do
    python3 "src/src093/tests/lifecycle/test-$t.py"
  done
fi
echo "离线检查完成，未加载驱动。"
