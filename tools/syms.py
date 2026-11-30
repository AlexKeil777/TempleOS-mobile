"""syms.py - name the functions behind addresses in an ELF (there is no aarch64
binutils on Windows to do it).   python syms.py build/x.elf ADDR [ADDR...]"""
import bisect
import struct
import sys


def load(path):
    d = open(path, "rb").read()
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x3A)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * shentsize) for i in range(shnum)]
    syms = []
    for s in secs:
        if s[1] != 2:  # SHT_SYMTAB
            continue
        strtab = secs[s[6]]
        for off in range(s[4], s[4] + s[5], 24):
            name, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", d, off)
            if value and (info & 15) in (0, 1, 2):
                n = d[strtab[4] + name:d.index(b"\0", strtab[4] + name)].decode()
                if n and not n.startswith("$"):
                    syms.append((value, size, n))
    syms.sort()
    return syms


def lookup(syms, addr):
    i = bisect.bisect_right([s[0] for s in syms], addr) - 1
    if i < 0:
        return "?"
    v, size, n = syms[i]
    return f"{n}+{addr - v:#x}"


if __name__ == "__main__":
    s = load(sys.argv[1])
    for a in sys.argv[2:]:
        a = int(a, 16)
        print(f"{a:#x} {lookup(s, a)}")
