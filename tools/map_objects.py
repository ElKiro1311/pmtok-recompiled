#!/usr/bin/env python3
"""map_objects.py <map> — named objects of a game map and their position (x right, y up, z towards the camera).

Reads data/map/<map>/dispos_*.elf and maplink.elf from your extracted copy (read-only): characters (Npc), objects
(Mobj, Item), areas that trigger scenes (BShape: box with centre and size), arm circles (Hand), holes (Hole) and exits.
"""
import os
import struct
import sys
from compression import zstd

ROOT = os.environ.get("LIVE_ROOT") or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAPS = os.path.join(ROOT, "extracted", "romfs", "data", "map")


def open_zst(p):
    d = zstd.decompress(open(p, "rb").read())
    shoff, = struct.unpack_from("<Q", d, 0x28)
    esz, num, stri = struct.unpack_from("<HHH", d, 0x3A)
    sec = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * esz) for i in range(num)]
    nom = lambda o: d[sec[stri][4] + o:d.index(b"\0", sec[stri][4] + o)].decode()
    data = next((i for i, s in enumerate(sec) if nom(s[0]) == ".data"), None)
    if data is None:
        return d, b"", {}
    simb = next(s for s in sec if s[1] == 2)
    sym = [struct.unpack_from("<IBBHQQ", d, simb[4] + k * 24) for k in range(simb[5] // 24)]
    rel = {}
    for s in sec:
        if s[1] == 4 and s[7] == data:
            for k in range(s[5] // 24):
                off, info, add = struct.unpack_from("<QQq", d, s[4] + k * 24)
                y = sym[info >> 32]
                if y[3] < len(sec):
                    p = sec[y[3]][4] + y[4] + add
                    e = d.find(b"\0", p)
                    t = d[p:e]
                    if 0 < len(t) < 60:
                        try:
                            rel[off] = t.decode("utf-8")
                        except UnicodeDecodeError:
                            pass
    return d, d[sec[data][4]:sec[data][4] + sec[data][5]], rel


def main():
    map_name = sys.argv[1]
    folder = os.path.join(MAPS, map_name)
    for f in sorted(os.listdir(folder)):
        if not (f.startswith("dispos_") or f.startswith("maplink")) or "Sobj" in f or "Aobj" in f or "Effect" in f:
            continue
        _, dat, rel = abre(os.path.join(folder, f))
        kind = f.split(".")[0].replace("dispos_", "")
        row = []
        for o in sorted(rel):
            if rel[o] != map_name:
                continue
            q, names = o + 8, []
            while q in rel and len(names) < 5 and rel[q] != map_name:
                names.append(rel[q])
                q += 8
            if not names:
                continue
            if kind == "maplink":
                row.append("  exit %-18s -> %s %s" % (names[0], " ".join(names[1:3]), "(%s)" % rel.get(o + 0x20, "")))
                continue
            v = struct.unpack_from("<9f", dat, q) if q + 36 <= len(dat) else ()
            if len(v) < 3 or any(abs(x) > 1e5 for x in v[:3]):
                continue
            extra = "  caja %.0fx%.0fx%.0f" % v[6:9] if kind == "BShape" else ""
            row.append("  %-34s x %.1f  y %.1f  z %.1f%s" % (" ".join(names[:2]), v[0], v[1], v[2], extra))
        if row:
            print(kind)
            print("\n".join(row[:60]))


if __name__ == "__main__":
    sys.exit(main())
