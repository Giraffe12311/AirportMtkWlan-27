#!/usr/bin/env python3
"""从 RTW89Wifi.kext 反推 macOS 27 的真实虚表槽位，并生成我方修复表。

用法：
  # 1) 先抓我方运行期落点（需要驱动已加载）
  ioreg -l -w0 | grep SimpleMtkWlanVtMap | sed 's/^.*= "//; s/"$//' > /tmp/vtmap.txt
  # 2) 生成
  CLT_ROOT=/Library/Developer/CommandLineTools python3 build_vtslots.py \
      --rtw /Library/Extensions/RTW89Wifi.kext/Contents/MacOS/RTW89Wifi \
      --ours src093/build/Release/AirportMtkWlan.kext/Contents/MacOS/AirportMtkWlan \
      --vtmap /tmp/vtmap.txt --out analysis/vtslots_gen.h

前提：RTW89Wifi 必须是用真实 macOS 26/27 私有头编译的（本机 /Library/Extensions 里那份即是），
它的 vtable 就是 27 的权威槽位表。我方 vtable 的槽号从其符号表 + VtMap 反解。
"""

import argparse
import os
import re
import struct
import subprocess

TC = (os.environ.get("CLT_ROOT") or "/Library/Developer/CommandLineTools") + "/usr/bin"


def nm_syms(path):
    out = subprocess.run([TC + "/llvm-nm", "-n", path], capture_output=True).stdout.decode()
    r = []
    for line in out.split("\n"):
        q = line.split()
        if len(q) == 3:
            try:
                r.append((int(q[0], 16), q[2]))
            except ValueError:
                pass
    r.sort()
    return r


def demangle(name):
    return subprocess.run([TC + "/llvm-cxxfilt"], input=name.encode(),
                          capture_output=True).stdout.decode().strip()


def at(syms, addr):
    lo, hi, best = 0, len(syms) - 1, None
    while lo <= hi:
        mid = (lo + hi) // 2
        if syms[mid][0] <= addr:
            best = syms[mid]
            lo = mid + 1
        else:
            hi = mid - 1
    return best


def short_name(sym_name):
    d = demangle(sym_name).split("(", 1)[0]
    if d[:1].isdigit():
        d = d.lstrip("0123456789")
    return d.split("::")[-1] if "::" in d else None


def real_slots(rtw_path):
    """读 RTW89WifiInterface 的 vtable，按 Itanium ABI 换算真实槽号。"""
    data = open(rtw_path, "rb").read()
    # 找 vtable 符号偏移
    vt = None
    for addr, name in nm_syms(rtw_path):
        if name == "__ZTV18RTW89WifiInterface":
            vt = addr
            break
    if vt is None:
        raise SystemExit("找不到 __ZTV18RTW89WifiInterface")
    syms = nm_syms(rtw_path)
    raw = struct.unpack("<800Q", data[vt:vt + 800 * 8])
    real = {}
    for i, v in enumerate(raw):
        slot = i - 2                      # vptr = vtable + 16
        if slot < 0 or v == 0:
            continue
        s = at(syms, v)
        if not s:
            continue
        d = demangle(s[1])
        if "RTW89WifiInterface::" in d:
            real[slot] = d.split("RTW89WifiInterface::")[-1].split("(")[0]
    return real


def our_post_map(ours_path, vtmap_path):
    """我方运行期 VtMap：后置表槽号 -> 方法名。"""
    syms = nm_syms(ours_path)
    stub = [a for a, n in syms if n == "__ZL11mtk_vt_stubv"][0]
    post = {}
    for kv in open(vtmap_path).read().strip().split(","):
        if ":" not in kv:
            continue
        k, v = kv.split(":")
        k, v = int(k), int(v)
        if v < 0:
            continue
        s = at(syms, stub + v)
        if s:
            n = short_name(s[1])
            if n:
                post[k] = n
    return post


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rtw", required=True)
    ap.add_argument("--ours", required=True)
    ap.add_argument("--vtmap", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    real = real_slots(args.rtw)
    post = our_post_map(args.ours, args.vtmap)

    # 后置表槽 -> 原始 vtable(ovt) 槽：477..607 曾被 +1 位移覆盖，其余 1:1
    name2ovt = {}
    for s, n in sorted(post.items()):
        ovt = s + 1 if 477 <= s < 608 else s
        name2ovt.setdefault(n, ovt)

    skip = {"~RTW89WifiInterface", "getMetaClass", "free", "enable", "disable",
            "MetaClass::~MetaClass", "MetaClass::alloc"}
    pairs, missing = [], []
    for R in sorted(real):
        n = real[R]
        if n in skip:
            continue
        if n in name2ovt:
            pairs.append((R, name2ovt[n], n))
        else:
            missing.append((R, n))

    lines = [
        "// 自动生成，勿手改：build_vtslots.py",
        "// 由 RTW89Wifi.kext（macOS 27 真实 IO80211 头编译）反推的槽位表。",
        "// 用途：按名字修复我方虚表，替代 mtkvt484 的常量位移。",
        "#ifndef MTK_VTSLOTS_GEN_H",
        "#define MTK_VTSLOTS_GEN_H",
        "",
        "struct MtkVtSlotFix { unsigned short realSlot; unsigned short ourSlot; };",
        "",
        "// realSlot = 27 真实槽号；ourSlot = 我方原始 vtable(ovt) 里同名方法的槽号",
        "static const MtkVtSlotFix kMtkVtSlotFix[] = {",
    ]
    for R, O, n in pairs:
        lines.append("    {%4d, %4d},  // %s" % (R, O, n))
    lines += ["};", "",
              "// 我方没有同名方法，必须用安全 stub 兜底（返回 unsupported，不碰缓冲）",
              "static const unsigned short kMtkVtStubSlots[] = {",
              "    " + ", ".join(str(R) for R, _ in missing) if missing else "    0",
              "};", "", "#endif"]
    open(args.out, "w").write("\n".join(lines) + "\n")
    print("写出 %s：%d 条映射，%d 个需 stub" % (args.out, len(pairs), len(missing)))


if __name__ == "__main__":
    main()
