#!/usr/bin/env python3
"""battles.py — lists the game's battles (data_btlSet.elf): table, id, battle map and script. Read-only."""
import collections
import os
import struct
import sys
from compression import zstd

ROOT = os.path.dirname((os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__))).rstrip("/"))


def battles():
    d = zstd.decompress(open(os.path.join(ROOT, "extracted", "romfs", "data", "data_btlSet.elf.zst"), "rb").read())
    shoff, = struct.unpack_from("<Q", d, 0x28)
    esz, num, stri = struct.unpack_from("<HHH", d, 0x3A)
    sec = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * esz) for i in range(num)]
    symtab = next(s for s in sec if s[1] == 2)
    strtab = sec[symtab[6]]
    sym = [struct.unpack_from("<IBBHQQ", d, symtab[4] + k * 24) for k in range(symtab[5] // 24)]

    def name(y):
        return d[strtab[4] + y[0]:d.index(b"\0", strtab[4] + y[0])].decode()

    rel = collections.defaultdict(dict)
    for s in sec:
        if s[1] == 4:
            for k in range(s[5] // 24):
                off, info, add = struct.unpack_from("<QQq", d, s[4] + k * 24)
                y = sym[info >> 32]
                rel[s[7]][off] = (y[3], y[4] + add)

    def c_str(p):
        if not p or sec[p[0]][1] == 8:
            return ""
        b = sec[p[0]][4] + p[1]
        return d[b:d.index(b"\0", b)].decode("utf-8", "replace")

    out = []
    for y in sym:
        if not y[0] or (y[1] & 15) != 1:
            continue
        n = name(y)
        if "s_setData_battle_" not in n:
            continue
        for o in range(0, y[5] - 287, 288):
            txt = [c_str(rel[y[3]].get(y[4] + o + k)) for k in range(0, 288, 8)]
            if txt[0]:
                out.append((n.split("s_setData_battle_")[1].rstrip("E"), txt[0], [t for t in txt[1:] if t and t.isascii()]))
    return out


if __name__ == "__main__":
    f = sys.argv[1] if len(sys.argv) > 1 else ""
    for t, i, r in battles():
        if f in t or f in i:
            print("%-10s %-28s %s" % (t, i, " ".join(r)[:110]))
