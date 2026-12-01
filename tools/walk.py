#!/usr/bin/env python3
"""walk.py x,z [x,z ...] [--tol 1.0] [--skip] — walks to each point (map_objects.py coordinates) reading Mario's position.

With no arguments: says where Mario is and in which map. Uses live.py's variables (LIVE_EXE / LIVE_DIR / LIVE_DATA).
If it gets stuck for 1.2 s: jump, and if it still is, go around (one side and then the other). Ends on arrival, or says where
it got stuck. Position: pointer at main+0x183f300, floats at +0x260 (x right, y up, z towards the camera).
"""
import ctypes as C
import ctypes.wintypes as W
import math
import os
import struct
import sys
import time

sys.path.insert(0, os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402

K = C.WinDLL("kernel32", use_last_error=True)
K.OpenProcess.restype = W.HANDLE
MAIN = 0x7000000000
HP = None


def lee(a, n):
    global HP
    if HP is None:
        HP = K.OpenProcess(0x0410, False, live.my_pid())
    b = C.create_string_buffer(n)
    got = C.c_size_t()
    return b.raw if K.ReadProcessMemory(HP, C.c_void_p(a), b, n, C.byref(got)) else None


def pos():
    p = lee(MAIN + 0x183f300, 8)
    p = struct.unpack("<Q", p)[0] if p else 0
    b = lee(p + 0x260, 12) if p else None
    return struct.unpack("<3f", b) if b else None


def mapa():
    b = lee(MAIN + 0x17f0c18, 64)
    return b.split(b"\0")[0].decode("ascii", "replace") if b else "?"


def orden(t, limite=30):
    for c in [s.strip() for s in t.split(";") if s.strip()]:
        if live.send_one(c, limite, quiet=True) is None:
            sys.exit("no reply to " + c)


def step(x, z, tol, skip):
    t0 = t_av = time.time()
    p0 = pos()
    detour = 0
    m0 = mapa()
    while time.time() - t0 < 40:
        p = pos()
        if p is None:
            return "no position"
        if mapa() != m0:
            return "map change: " + mapa()
        dx, dz = x - p[0], z - p[2]
        d = math.hypot(dx, dz)
        if d < tol:
            orden("SH 0 0")
            return None
        v = min(100, 45 + d * 25)
        orden("SH %d %d; W 110" % (round(dx / d * v), round(-dz / d * v)))
        if math.hypot(p[0] - p0[0], p[2] - p0[2]) > 0.6:
            p0, t_av = p, time.time()
        elif time.time() - t_av > 1.2:
            detour += 1
            if detour > 8:
                break
            if detour % 3 == 1 or skip:
                orden("B A 400; W 350")
            else:
                s = 1 if detour % 2 else -1
                orden("SH %d %d; W 900" % (round(s * dz / d * 100), round(s * dx / d * 100)))
            t_av = time.time()
    orden("SH 0 0")
    return "atascado"


def main():
    args = [a for a in sys.argv[1:] if "," in a]
    tol = float(sys.argv[sys.argv.index("--tol") + 1]) if "--tol" in sys.argv else 1.0
    for a in args:
        x, z = (float(v) for v in a.split(",")[:2])
        r = step(x, z, tol, "--skip" in sys.argv)
        p = pos()
        print("%s -> %s  Mario at x %.1f y %.1f z %.1f (%s)" % ((a, r or "arrived") + p + (mapa(),)), flush=True)
        if r:
            return 1
    if not args:
        p = pos()
        print("Mario at x %.1f y %.1f z %.1f (%s)" % (p + (mapa(),)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
