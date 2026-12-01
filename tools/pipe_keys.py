#!/usr/bin/env python3
"""pipe_keys.py <output> <input...> — merges several pipe_keys3.bin tables (PMP3: program variants and recorded pipes),
without duplicates. It serves to gather what the map walk, the battle walk and the sessions recorded in
data/pipe_keys3.bin (the pre-baked table that ships: only hashes and state keys, nothing of the game).

The record sizes come from the file itself (they are tried until everything adds up), so it works after a PipeKey change.
Shadow-pass pipes recorded before 0.9.2 (no depth clamp: bit 1 of poly_fill) are no longer used: if the same one
exists with the bit set, the old one is discarded.
"""
import struct
import sys

MAGIC = 0x33504D50


def trocea(d, tam=None):
    def matches(P, Q):
        o, n = 4, 0
        while o < len(d):
            if o + 4 > len(d):
                return False
            t, = struct.unpack_from("<I", d, o)
            if t == 1:
                o += 4 + P
            elif t == 2:
                o += 4 + Q
            elif t == 3:  # a compute program: its key
                o += 4 + 8
            else:
                return False
            n += 1
        return o == len(d)

    if tam is None:
        for P in range(16, 1200, 4):
            if 8 + P + 4 > len(d) or struct.unpack_from("<I", d, 8 + P)[0] not in (1, 2, 3):
                continue
            for Q in range(P, 4000, 4):
                if matches(P, Q):
                    tam = (P, Q)
                    break
            if tam:
                break
    if not tam or not matches(*tam):
        raise SystemExit("no reconozco el formato")
    o, out = 4, []
    while o < len(d):
        t, = struct.unpack_from("<I", d, o)
        n = 8 if t == 3 else tam[t - 1]
        out.append((t, d[o + 4:o + 4 + n]))
        o += 4 + n
    return out, tam


def main():
    sal, ent = sys.argv[1], sys.argv[2:]
    vistos, regs, tam = set(), [], None
    for f in ent:
        d = open(f, "rb").read()
        if struct.unpack_from("<I", d)[0] != MAGIC:
            raise SystemExit(f + ": no es PMP3")
        r, tam = trocea(d, tam)
        nuevos = [x for x in r if x not in vistos]
        vistos.update(nuevos)
        regs += list(dict.fromkeys(nuevos))
        print("%-60s %5d programas %5d tuberias (%d nuevos)" % (f[-60:], sum(t == 1 for t, _ in r), sum(t == 2 for t, _ in r), len(nuevos)))
    # PipeKey.poly_fill is at byte 643 of the keys (after 16 of hashes and 104 of shader keys): bit 1 is the
    # depth clamp
    P = tam[1] - 680 + 643
    if tam[1] == 800:
        con = {b[:P] + bytes([b[P] & 1]) + b[P + 1:] for t, b in regs if t == 2 and b[P] & 2}
        antes = len(regs)
        regs = [(t, b) for t, b in regs if not (t == 2 and not b[P] & 2 and b in con)]
        print("old pipelines without the depth clamp dropped:", antes - len(regs))
    regs.sort(key=lambda x: x[0])  # programs first: each pipe finds its variant while loading
    with open(sal, "wb") as f:
        f.write(struct.pack("<I", MAGIC))
        for t, b in regs:
            f.write(struct.pack("<I", t) + b)
    print("%s: %d programs, %d pipelines, %d compute programs, %d bytes (records of %d and %d)" % (
        sal, sum(t == 1 for t, _ in regs), sum(t == 2 for t, _ in regs), sum(t == 3 for t, _ in regs),
        4 + sum(4 + len(b) for _, b in regs), *tam))


if __name__ == "__main__":
    main()
