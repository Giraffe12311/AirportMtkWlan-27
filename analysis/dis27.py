#!/usr/bin/env python3
"""按符号名反汇编 27.2 (26B123) 的 IO80211Family。

用法：
  dis27.py --list 'WCLScan'            # 模糊查符号（显示静态地址）
  dis27.py -s __ZN17WCLScanCacheStore20updateOrAddBeaconER14BeaconMetaDataPh
  dis27.py -n WCLScanCacheStore::updateOrAddBeacon     # 用 demangle 后的名字
  dis27.py -a 0xffffff800205662c -l 0x120              # 直接给地址+长度

依赖：
  /tmp/io_text.bin /tmp/io_syms.json  （由 kc_dump.py 生成）
  $CLT_ROOT/usr/bin/llvm-objdump   （CLT_ROOT 默认 /Library/Developer/CommandLineTools）
  $CLT_ROOT/usr/bin/llvm-cxxfilt

设计说明：
  - __TEXT 里有大量内部函数没有符号。反汇编时用 "下一个符号的地址" 当上界，
    只对同一段内的符号可信；跨段（例如调到 __DATA 里的 vtable）要显式给 -l。
  - 输出 S 后缀会去掉 # 注释里的 Mach-O 重定位噪声。
"""

import argparse
import json
import os
import struct
import subprocess
import sys

TC = (os.environ.get("CLT_ROOT") or
      "/Library/Developer/CommandLineTools") + "/usr/bin"
OBJDUMP = os.path.join(TC, "llvm-objdump")
CXXFILT = os.path.join(TC, "llvm-cxxfilt")
SYMS = "/tmp/io_syms.json"
TEXT = "/tmp/io_text.bin"
BASE = 0xFFFFFF8001E80000


def load():
    syms = json.load(open(SYMS))
    return syms


def demangle(names):
    if not names:
        return []
    out = subprocess.run(
        [CXXFILT], input="\n".join(names).encode(), capture_output=True
    ).stdout.decode("utf-8", "replace").split("\n")
    return out


def find(syms, needle):
    """先按 mangled 子串，再按 demangle 子串找。"""
    hits = [(n, v) for n, v in syms.items() if v and needle in n]
    if hits:
        return hits
    dem = demangle(list(syms))
    hits = []
    for (n, v), d in zip(syms.items(), dem):
        if v and needle in d:
            hits.append((n, v))
    return hits


def text_syms(syms):
    lo, hi = BASE, BASE + os.path.getsize(TEXT)
    return sorted(v for v in syms.values() if v and lo <= v < hi)


def next_sym(sorted_addrs, addr, limit):
    hi = addr + limit
    for a in sorted_addrs:
        if a > addr:
            hi = min(hi, a)
            break
    return hi


def disasm(addr, length):
    out = subprocess.run(
        [OBJDUMP, "-d", "--no-show-raw-insn",
         "--start-address=%#x" % addr, "--stop-address=%#x" % (addr + length),
         "/tmp/io.elf"],
        capture_output=True,
    )
    return out.stdout.decode("utf-8", "replace")


def ensure_elf():
    if not os.path.exists("/tmp/io.elf"):
        subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "mk_seg.py"),
                        TEXT, "/tmp/io.elf", "%#x" % BASE], check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-l", "--list", dest="listq")
    ap.add_argument("-s", "--symbol")
    ap.add_argument("-n", "--demangled")
    ap.add_argument("-a", "--addr")
    ap.add_argument("--len", type=lambda s: int(s, 0), default=0x200)
    args = ap.parse_args()

    ensure_elf()
    syms = load()
    addrs = text_syms(syms)

    if args.listq:
        for n, v in sorted(find(syms, args.listq), key=lambda x: x[1])[:80]:
            d = demangle([n])[0]
            print("%#010x  %s" % (v, d))
        return

    if args.addr:
        addr = int(args.addr, 0)
        length = args.len
    else:
        key = args.symbol or args.demangled
        if not key:
            sys.exit("need -s/-n/-a/-l")
        hits = find(syms, key)
        if not hits:
            sys.exit("no symbol matching %r" % key)
        if len(hits) > 1:
            hits = [h for h in hits if h[0] == key] or hits
        n, addr = hits[0]
        print(";; %s  @ %#010x" % (demangle([n])[0], addr))
        length = next_sym(addrs, addr, args.len if args.len != 0x200 else 0x4000) - addr
        length = min(length, 0x4000)
    print(disasm(addr, length))


if __name__ == "__main__":
    main()
