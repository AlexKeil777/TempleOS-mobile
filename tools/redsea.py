"""redsea.py - read every file out of a TempleOS ISO: its RedSea file system,
with ".Z" files expanded.  Formats from TempleOS's own sources (public domain):

  RedSea (Kernel/KernelA.HH CRedSeaBoot, CDirEntry; Kernel/BlkDev/FileSysRedSea.HC)
    boot block: byte 3 = 0x88, 55 AA at 510; I64 drv_offset @8, sects @16,
    root_clus @24; cluster n = 512-byte block n.  A directory entry is
    U16 attr, U8 name[38], I64 clus, I64 size, I64 datetime; entry 0 is the
    directory itself (its size), entry 1 its parent.
  ".Z" (Kernel/Compress.HC, Linux/TOSZ.CPP): u64 compressed size, u64
    expanded size, u8 type (1 stored, 2/3 LZW from 7/8 bits up to 12 bits).

python redsea.py ISO [outdir]  lists the files, and writes them out if asked.
"""
import struct
import sys

ATTR_DIR, ATTR_DELETED = 0x10, 0x100
ARC_MAX_BITS = 12


def expand(data):
    csize, esize, typ = struct.unpack_from("<QQB", data, 0)
    if typ == 1:
        return data[17:17 + esize]
    if typ not in (2, 3) or csize != len(data):
        raise ValueError("not a TempleOS .Z file")
    min_bits = 7 if typ == 2 else 8
    min_entry = 1 << min_bits
    n = 1 << ARC_MAX_BITS
    basecode, ch, nxt, hsh = [0] * n, [0] * n, [-1] * n, [-1] * n
    src_pos, src_size = 17 * 8, csize * 8
    padded = data + b"\0\0\0\0"

    def rd(pos, nb):  # nb <= 12 bits, least significant bit first
        b = pos >> 3
        return (int.from_bytes(padded[b:b + 4], "little") >> (pos & 7)) & ((1 << nb) - 1)

    st = {"free_idx": min_entry, "next_bits": min_bits + 1, "free_limit": 1 << (min_bits + 1),
          "entry_used": True, "cur": -1, "next": -1}

    def entry_get():  # Compress.HC ArcGetEntry
        if not st["entry_used"]:
            return
        i = st["free_idx"]
        st["entry_used"] = False
        st["cur"] = st["next"]
        if st["next_bits"] < ARC_MAX_BITS:
            st["next"] = i
            i += 1
            if i == st["free_limit"]:
                st["next_bits"] += 1
                st["free_limit"] = 1 << st["next_bits"]
        else:
            while True:
                i += 1
                if i == st["free_limit"]:
                    i = min_entry
                if hsh[i] < 0:
                    break
            st["next"] = i
            b = basecode[i]  # take entry i out of its hash chain
            p = hsh[b]
            if p == i:
                hsh[b] = nxt[i]
            else:
                while p >= 0 and nxt[p] != i:
                    p = nxt[p]
                if p >= 0:
                    nxt[p] = nxt[i]
        st["free_idx"] = i

    entry_get()
    st["entry_used"] = True
    out = bytearray()
    nb = st["next_bits"]
    lastcode = rd(src_pos, nb)
    src_pos += nb
    out.append(lastcode & 0xFF)
    entry_get()
    last_ch = lastcode
    stk = []
    while len(out) < esize and src_pos + st["next_bits"] <= src_size:
        nb = st["next_bits"]
        base = rd(src_pos, nb)
        src_pos += nb
        if st["cur"] == base:
            stk.append(last_ch)
            code = lastcode
        else:
            code = base
        while code >= min_entry:
            stk.append(ch[code])
            code = basecode[code]
        stk.append(code)
        last_ch = code
        st["entry_used"] = True
        t = st["cur"]
        basecode[t], ch[t] = lastcode, last_ch
        nxt[t], hsh[lastcode] = hsh[lastcode], t
        entry_get()
        while stk:
            out.append(stk.pop() & 0xFF)
        lastcode = base
    return bytes(out[:esize])


def load(path, expand_z=True):
    """-> {path: bytes}; ".Z" is dropped from the names of expanded files."""
    img = open(path, "rb").read()
    root = None
    for off in range(0, min(len(img), 1 << 20), 512):
        if img[off + 3] == 0x88 and img[off + 510:off + 512] == b"\x55\xaa":
            drv_offset, sects, root_clus, bitmap = struct.unpack_from("<4q", img, off + 8)
            if drv_offset * 512 == off:
                root = root_clus
                break
    if root is None:
        raise ValueError("no RedSea boot block")
    files = {}

    def walk(clus, prefix):
        size = struct.unpack_from("<q", img, clus * 512 + 48)[0]
        d = img[clus * 512:clus * 512 + size]
        for i in range(2, size // 64):
            attr, name, c, sz, dt = struct.unpack_from("<H38sqqq", d, i * 64)
            name = name.split(b"\0")[0].decode("latin-1")
            if not name:
                break
            if attr & ATTR_DELETED:
                continue
            if attr & ATTR_DIR:
                walk(c, prefix + name + "/")
                continue
            data = img[c * 512:c * 512 + sz]
            if expand_z and name.endswith(".Z"):
                data, name = expand(data), name[:-2]
            files[prefix + name] = data

    walk(root, "")
    return files


if __name__ == "__main__":
    f = load(sys.argv[1])
    print(len(f), "files,", sum(map(len, f.values())), "bytes")
    if len(sys.argv) > 2:
        import os
        for p, d in f.items():
            q = os.path.join(sys.argv[2], p)
            os.makedirs(os.path.dirname(q) or ".", exist_ok=True)
            open(q, "wb").write(d)
