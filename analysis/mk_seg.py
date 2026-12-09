#!/usr/bin/env python3
"""把一段原始字节包成最小 ELF，供 llvm-objdump 反汇编 27 的内核集合映像。

    mk_seg.py <raw.bin> <out.elf> <vm_base_hex> [--slice 0xstart 0xlen]

之后：

    OBJDUMP=/Volumes/Tahoe/Library/Developer/CommandLineTools/usr/bin/llvm-objdump
    $OBJDUMP -d --start-address=0xffffff8001e91ab6 \\
                    --stop-address=0xffffff8001e91b60 /tmp/io_text.elf

为什么不包成 Mach-O：本机 LLVM 21 的 llvm-objdump 不接受手工拼出来的
Mach-O（无论是 __TEXT 单段还是补了 __LINKEDIT 的版本，都报
"load command 0 extends past end of file"）。最小 ELF 一次通过，
而且可以按任意静态地址直接反汇编，输出是 Intel 语法。

27.2 上 IO80211Family 的静态布局（26B123，从 BootKernelExtensions.kc 抽）：
    __TEXT        0xffffff8001e80000  filesize 0x2fd000
    __DATA        0xffffff800217d000  filesize 0x3f000
    __DATA_CONST  0xffffff80021c2000  filesize 0xb000
运行时地址 = 静态地址 + KASLR slide（slide 从 _kernel_map 之类符号反推）。
"""

import struct
import sys

EH_SIZE = 64
SH_SIZE = 64
TEXT_OFF = 0x1000


def main():
    src, dst, base = sys.argv[1], sys.argv[2], int(sys.argv[3], 0)
    data = open(src, "rb").read()
    if "--slice" in sys.argv:
        i = sys.argv.index("--slice")
        start = int(sys.argv[i + 1], 0)
        length = int(sys.argv[i + 2], 0)
        data = data[start:start + length]
        base += start

    shoff = (TEXT_OFF + len(data) + 7) & ~7
    total = shoff + SH_SIZE * 2
    buf = bytearray(total)
    buf[TEXT_OFF:TEXT_OFF + len(data)] = data

    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    header = ident + struct.pack(
        "<HHIQQQIHHHHHH",
        1,      # ET_REL
        62,     # EM_X86_64
        1,      # version
        0,      # entry
        0,      # phoff
        shoff,
        0,      # flags
        EH_SIZE,
        0,      # phentsize
        0,      # phnum
        SH_SIZE,
        2,      # shnum
        0,      # shstrndx（全 0 名字的表）
    )
    buf[0:EH_SIZE] = header

    def sh(name, typ, flags, addr, offset, size, link=0, info=0, align=1, entsize=0):
        return struct.pack("<IIQQQQIIQQ", name, typ, flags, addr, offset, size,
                           link, info, align, entsize)

    sections = [
        sh(0, 0, 0, 0, 0, 0),                          # NULL
        sh(0, 1, 6, base, TEXT_OFF, len(data)),        # SHT_PROGBITS, AX
    ]
    buf[shoff:shoff + SH_SIZE * len(sections)] = b"".join(sections)
    with open(dst, "wb") as f:
        f.write(bytes(buf))
    print("wrote %s base=%#010x size=%#x" % (dst, base, len(data)))


if __name__ == "__main__":
    main()
