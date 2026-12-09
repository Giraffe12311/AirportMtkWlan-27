#!/usr/bin/env python3
"""按符号名画调用图 / 反汇编整个函数（自动找结束边界）。

  callgraph.py 0xffffff8001fdda3e            # 从某地址开始，顺着 call/jcc 走
  callgraph.py -s 'IO80211ScanSanitizer'     # 符号名子串

输出：
  每个基本块的地址、指令数，以及 call 目标（带 demangle 的根符号名）。
用于回答“这个函数到底会问谁、问几个通道、失败分支长什么样”。
"""

import argparse
import json
import os
import re
import struct
import subprocess
import sys

BASE = 0xFFFFFF8001E80000
TEXT = "/tmp/io_text.bin"
SYMS = "/tmp/io_syms.json"
OBJDUMP = "/Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-objdump"
CXXFILT = "/Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-cxxfilt"

text = open(TEXT, "rb").read()
raw_syms = json.load(open(SYMS))
addrs = sorted(v for v in raw_syms.values() if v and BASE <= v < BASE + len(text))
by_addr = {v: k for k, v in raw_syms.items() if v}
_dem_cache = {}


def dem(addr):
    if addr in _dem_cache:
        return _dem_cache[addr]
    n = by_addr.get(addr)
    if n is None:
        return ""
    out = subprocess.run([CXXFILT], input=n.encode(), capture_output=True).stdout.decode()
    _dem_cache[addr] = out.strip()
    return _dem_cache[addr]


def symbol_at_containing(addr):
    lo, hi = 0, len(addrs) - 1
    best = None
    while lo <= hi:
        mid = (lo + hi) // 2
        if addrs[mid] <= addr:
            best = addrs[mid]
            lo = mid + 1
        else:
            hi = mid - 1
    return best


# --- 一个极简的 x86-64 指令游走：只关心 call/jmp/ret/条件跳转/rip 相对 lea ---
OPS_TERMINAL = {"retq", "ret", "hlt", "ud2"}
OPS_JCC = re.compile(r"^(j[a-z]+|loop[a-z]*)$")


def instruction_target(line, addr):
    """解析 llvm-objdump 的 `callq 0xffffff8001fdd544 <+0x...>` / `jmp 0x...`。"""
    m = re.search(r">\s+(callq|call|jmpq|jmp|je|jne|jb|jbe|ja|jae|jl|jle|jg|jge|js|jns|jz|jnz)\s+(\S+)", line)
    if not m:
        return None, None
    op = m.group(1)
    m2 = re.search(r"0x([0-9a-f]+)", line.split(m.group(0))[1] if m.group(0) in line else m.group(2))
    if not m2:
        return op, None
    return op, int(m2.group(1), 16)


def disasm_range(lo, hi):
    out = subprocess.run(
        [OBJDUMP, "-d", "--no-show-raw-insn",
         "--start-address=%#x" % lo, "--stop-address=%#x" % hi, "/tmp/io.elf"],
        capture_output=True).stdout.decode("utf-8", "replace")
    ins = []
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]{8,16}):\s+(\S+)\s*(.*)$", line)
        if not m:
            continue
        ins.append((int(m.group(1), 16), m.group(2), m.group(3)))
    return ins


def walk(start, limit=0x2000, rounds=3):
    seen = set()
    work = [start]
    calls, jumps, blocks = set(), set(), set()
    for _ in range(rounds + 1):
        new = []
        for a in work:
            if a in seen or not (BASE <= a < BASE + len(text)):
                continue
            seen.add(a)
            hi = min(a + limit, BASE + len(text))
            for (ia, op, rest) in disasm_range(a, hi):
                m = re.search(r"<\+0x([0-9a-f]+)>", rest)
                tgt = None
                if m:
                    tgt = int(m.group(1), 16)
                # rip 相对注释： # 0xffffff8001e...
                m3 = re.search(r"#\s*0x([0-9a-f]{8,16})", rest)
                direct = tgt if (op.startswith("call") and tgt) else None
                if op in ("callq", "call") and tgt:
                    calls.add(tgt)
                if op in ("jmpq", "jmp") and tgt:
                    jumps.add(tgt)
                    new.append(tgt)
                elif op not in OPS_TERMINAL and not re.match(r"^(callq|call|jmpq|jmp)$", op) and ("<+0x" in rest):
                    if op.startswith("j") and tgt:
                        new.append(tgt)
                if op in OPS_TERMINAL:
                    break
                # 顺序执行到下一条；遇到 jmp 结束块
                if op in ("jmpq", "jmp"):
                    break
        work = new
        if not work:
            break
    return sorted(seen), calls, jumps


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("addr", nargs="?")
    ap.add_argument("-s", "--symbol")
    ap.add_argument("--no-walk", action="store_true")
    args = ap.parse_args()
    if args.symbol:
        hits = [a for a in addrs if args.symbol in dem(a)]
        for a in hits[:20]:
            print("%#010x %s" % (a, dem(a)))
        return
    addr = int(args.addr, 0)
    print("root: %#010x %s" % (addr, dem(addr)))
    if args.no_walk:
        return
    starts, calls, jumps = walk(addr)
    # 每个块只打印前 4 条 + 调用目标
    for a in starts[:40]:
        print("B %#010x %s" % (a, dem(a)))
    print("\ncalls:")
    for c in sorted(calls):
        n = dem(c)
        print("  %#010x %s" % (c, n if n else "(no symbol)"))
    print("\njumps:")
    for j in sorted(jumps)[:60]:
        print("  %#010x %s" % (j, dem(j) if by_addr.get(j) else ""))


if __name__ == "__main__":
    main()
