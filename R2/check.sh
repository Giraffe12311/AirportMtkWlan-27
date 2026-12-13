#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
bash tests/menu-session.sh
bash tests/radio.sh
cc=${CC:-clang}
for t in replay lease link adaptive link-watch; do
  "$cc" -std=c11 -Wall -Wextra -Werror -Wno-unused-function -I . -O2 "tests/$t.c" -o "out/$t"
  sign_bin "out/$t"
  "./out/$t"
done
src=src/rtwbdlload.c
{
  cat tests/ring_mock.h
  awk '/^#define DMA_MAX_HANDLES/{p=1} /^static uint32_t rd_be/{p=0} p' "$src"
  awk '/^static uint8_t MYMAC/{p=1} /^static int wait_command/{p=0} /^\/\* 重新武装/{p=0} /^static unsigned pump\(/{p=1} p' "$src"
  awk '/^static uint32_t rd_be/{p=1} /^#include "mtk_review.h"/{p=0} p' "$src"
  awk '/^#define TXRING /{p=1} /^\/\* HAL mt7921_mcu_set_chan_info/{p=0} p' "$src"
  awk '/^static uint8_t \*load_file/{p=1} /^int main\(int argc/{p=0} p' "$src"
  cat tests/ring_cases.h
} > out/ring.c
"$cc" -I . -I src -std=c11 -O2 out/ring.c -o out/ring
sign_bin out/ring
./out/ring
if [ "$(uname -s)" = Darwin ] && [ "${1:-}" != user ]; then
  for t in init-gates interface-start-phase attach-state detach-runtime unbind-runtime attach-race; do
    python3 "kext-src/tests/lifecycle/test-$t.py"
  done
fi
echo "离线测试完成，未访问网卡。"
