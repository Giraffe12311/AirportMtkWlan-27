#!/usr/bin/env python3
"""从 BootKernelExtensions.kc 里按名字抽出一个 kext 的 __TEXT 原始字节。

用法：
  kc_dump.py --list
  kc_dump.py --entry com.apple.iokit.IO80211Family --text-out /tmp/io80211_text.bin
  kc_dump.py --entry com.apple.iokit.IO80211Family --syms-json /tmp/io80211_syms.json

说明：
  - 只读系统文件，不修改任何东西。
  - 抽出来的 __TEXT 是"静态地址"映像：文件偏移 0 对应加载地址 base。
    27 上 IIO80211Family 的静态基址是 0xffffff8001e80000（与 26 的
    0x...0c00000 不同），KASLR slide 之后才是运行地址。
  - 本机没有 capstone/keystone，反汇编请用
      /Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-objdump
    （先按 KC 里的原样品段写成一份最小 Mach-O，见 mk_seg.py）。
"""

import argparse
import json
import struct
import sys

KC = "/System/Library/KernelCollections/BootKernelExtensions.kc"
KC_SYS = "/System/Library/KernelCollections/SystemKernelExtensions.kc"

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_FILESET_ENTRY = 0x35  # 内核集合里带 CMDSIZE 扩展位：0x80000035


def load(path):
    with open(path, "rb") as f:
        return f.read()


def fileset_entries(data):
    magic, cputype, cpusub, ftype, ncmds, sizeofcmds, flags = struct.unpack(
        "<IiiIIII", data[:28]
    )
    if magic != 0xFEEDFACF:
        raise SystemExit("not a 64-bit Mach-O: magic=%#x" % magic)
    off = 32
    out = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack("<II", data[off:off + 8])
        if (cmd & 0x7FFFFFFF) == LC_FILESET_ENTRY:
            vmaddr, fileoff, entry_id, _res = struct.unpack(
                "<QQII", data[off + 8:off + 32]
            )
            raw = data[off + 32:off + 32 + 64]
            eid = raw.split(b"\0")[0].decode("utf-8", "replace")
            out.append((eid, vmaddr, fileoff))
        off += cmdsize
    return out


def kext_segments(data, base):
    magic, _, _, _, ncmds, _, _ = struct.unpack("<IiiIIII", data[base:base + 28])
    if magic != 0xFEEDFACF:
        raise SystemExit("entry at %#x is not a Mach-O (magic %#x)" % (base, magic))
    off = base + 32
    segs = {}
    symtab = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack("<II", data[off:off + 8])
        if cmd == LC_SEGMENT_64:
            name = data[off + 8:off + 24].split(b"\0")[0].decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack(
                "<QQQQ", data[off + 24:off + 56]
            )
            segs[name] = (vmaddr, vmsize, fileoff, filesize)
        elif cmd == LC_SYMTAB:
            symtab = struct.unpack("<IIII", data[off + 8:off + 24])
        off += cmdsize
    return segs, symtab


def symbols(data, symtab):
    symoff, nsyms, stroff, strsize = symtab
    out = {}
    for i in range(nsyms):
        so = symoff + i * 16
        strx, typ, sect, desc, val = struct.unpack("<IBBHQ", data[so:so + 16])
        if strx == 0:
            continue
        end = data.find(b"\0", stroff + strx)
        name = data[stroff + strx:end].decode("utf-8", "replace")
        out[name] = val
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kc", default=KC)
    ap.add_argument("--entry")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--text-out")
    ap.add_argument("--syms-json")
    ap.add_argument("--show-segments", action="store_true")
    args = ap.parse_args()

    data = load(args.kc)
    entries = fileset_entries(data)
    if args.list or not args.entry:
        for eid, vm, fo in entries:
            print("%#010x %#010x %s" % (vm, fo, eid))
        return

    hit = [e for e in entries if e[0] == args.entry]
    if not hit:
        sys.exit("no such entry: %s" % args.entry)
    _eid, vmaddr, fileoff = hit[0]
    segs, symtab = kext_segments(data, fileoff)
    if args.show_segments or (not args.text_out and not args.syms_json):
        for name, (v, vs, fo, fs) in segs.items():
            print("%-14s vm=%#010x size=%#x fileoff=%#x filesize=%#x"
                  % (name, v, vs, fo, fs))
    if args.text_out:
        v, vs, fo, fs = segs["__TEXT"]
        with open(args.text_out, "wb") as f:
            f.write(data[fo:fo + fs])
        print("wrote %s base=%#010x size=%#x" % (args.text_out, v, fs))
    if args.syms_json:
        syms = symbols(data, symtab)
        with open(args.syms_json, "w") as f:
            json.dump(syms, f)
        print("wrote %s symbols=%d" % (args.syms_json, len(syms)))


if __name__ == "__main__":
    main()
