#!/usr/bin/env python3
"""stress.py [logical CPUs=2] [first CPU=8] [minutes=15] [seed=1] [regex] - hunts races: map jumps with the game pinned to few CPUs.

A busy PC (or a slow one) changes which thread gets there first. The game (LIVE_EXE / LIVE_DIR / LIVE_DATA, like live.py) is pinned
to `logical CPUs` CPUs starting at `first CPU` and jumps between random maps, with random waits. A crash saves the end of the log; a
hang (25 s without a frame) saves every thread's backtrace with gdb. Output: <LIVE_DIR>/stress/<time>_<crash|hang>.txt and a summary.
"""
import ctypes
import os
import random
import re
import subprocess
import sys
import time

sys.path.insert(0, os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402
import map_tour  # noqa: E402

GDB = r"C:\msys64\ucrt64\bin\gdb.exe"
OUT = os.path.join(live.LIVE, "stress")
MEM = os.path.join(OUT, "mem.tsv")
# (maps that need a partner or a story state the saved game doesn't have: they crash on the console too.
# W6C2_GrowRoom: its script (From_MainHall) dereferences a null in the SDK's script heap from an early save -
# 3/3 with the executable of 0.11.5 as well, same exception c0000005 at 0x30 and same guest lr, so it is the map
# and not the runtime.
# W6C2_MainHall crashes from an early save in the same way (c0000005 at 0x30, f_7000391700); it has not
# been tested on the console or with 0.11.5)
BAD = re.compile(r"W1G1_BattleLab|W1G1_SearchKnp|W2G1_MomijiMountain|W3G3_SuiteRoom|W2C5_|W2C2_PuzzleHard|"
                 r"W2C4_HangingScroll|W3C3_EntranceWay|W3C4_Disco|W6C2_GrowRoom|W6C2_MainHall")


def pin(pid, n, first):
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    h = k.OpenProcess(0x0200 | 0x0400, False, pid)
    ok = k.SetProcessAffinityMask(h, ctypes.c_size_t(((1 << n) - 1) << first)) if h else 0
    if h:
        k.CloseHandle(h)
    return bool(ok)


class _PMC(ctypes.Structure):
    """PROCESS_MEMORY_COUNTERS_EX: PrivateUsage is `Get-Process PrivateMemorySize64`, the figure the
    long-session notes quote."""
    _fields_ = [("cb", ctypes.c_ulong), ("PageFaultCount", ctypes.c_ulong),
                ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
                ("PrivateUsage", ctypes.c_size_t)]


def private_mb():
    """the game's private memory in MB, or None if it is not alive (read in-process: one sample per jump,
    a PowerShell per sample would be too slow for a run of a hundred)"""
    pid = live.my_pid()
    if not pid:
        return None
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.OpenProcess.argtypes = (ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong)
    k.OpenProcess.restype = ctypes.c_void_p
    k.CloseHandle.argtypes = (ctypes.c_void_p,)
    h = k.OpenProcess(0x0400 | 0x0010, False, pid)  # PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
    if not h:
        return None
    ps = ctypes.WinDLL("psapi")
    ps.GetProcessMemoryInfo.argtypes = (ctypes.c_void_p, ctypes.POINTER(_PMC), ctypes.c_ulong)
    m = _PMC()
    m.cb = ctypes.sizeof(m)
    ok = ps.GetProcessMemoryInfo(ctypes.c_void_p(h), ctypes.byref(m), m.cb)
    k.CloseHandle(ctypes.c_void_p(h))
    return m.PrivateUsage / (1024.0 * 1024.0) if ok else None


def mem_line(n, secs, name, note="ok"):
    """one line per jump (number, seconds, map, private MB, outcome) into <LIVE_DIR>/stress/mem.tsv,
    so a run's memory curve can be fitted afterwards instead of read off 20 s samples"""
    mb = private_mb()
    text = "%s" % ("?" if mb is None else "%.0f" % mb)
    os.makedirs(OUT, exist_ok=True)
    with open(MEM, "a", encoding="utf-8") as f:
        f.write("%d\t%.1f\t%s\t%s\t%s\n" % (n, secs, name, text, note))
    print("  mem %3d %7.1fs %-34s %s MB %s" % (n, secs, name, text, "" if note == "ok" else note), flush=True)


def frames():
    """number of the last frame in the log"""
    try:
        with open(live.LOG, "rb") as f:
            f.seek(0, 2)
            f.seek(max(0, f.tell() - 80000))
            m = re.findall(r"\[vk\] t=[\d.]+ frame (\d+)", f.read().decode("utf-8", "replace"))
            return int(m[-1]) if m else -1
    except OSError:
        return -1


def tail(n=220):
    with open(live.LOG, "rb") as f:
        f.seek(0, 2)
        f.seek(max(0, f.tell() - 120000))
        return "\n".join(f.read().decode("utf-8", "replace").splitlines()[-n:])


def stacks(pid):
    try:
        r = subprocess.run([GDB, "-p", str(pid), "-batch", "-nx", "-ex", "set pagination off", "-ex", "thread apply all bt 24"],
                           capture_output=True, timeout=180, creationflags=0x08000000)
        return r.stdout.decode("utf-8", "replace") + r.stderr.decode("utf-8", "replace")[-3000:]
    except Exception as e:
        return "gdb: %s" % e


def save(kind, what, extra=""):
    os.makedirs(OUT, exist_ok=True)
    p = os.path.join(OUT, "%s_%s.txt" % (time.strftime("%H%M%S"), kind))
    open(p, "w", encoding="utf-8").write(what + "\n\n" + extra + "\n\n" + tail())
    return p


def alive_or(what, secs):
    """waits `secs` watching the game; returns None, 'crash' or 'hang'"""
    end, last, t_last = time.time() + secs, frames(), time.time()
    while time.time() < end:
        time.sleep(0.5)
        if not map_tour.alive():
            print("  CRASH", what, save("crash", what), flush=True)
            return "crash"
        f = frames()
        if f != last:
            last, t_last = f, time.time()
        if time.time() - t_last > 25:
            pid = live.my_pid()
            print("  HANG", what, save("hang", what, stacks(pid)), flush=True)
            return "hang"
    return None


def start(n, first):
    live.do_stop()
    time.sleep(2)
    if live.do_start(0):
        return False
    pin(live.my_pid(), n, first)
    end = time.time() + 120
    while time.time() < end and frames() < 500:
        time.sleep(1)
    mem_line(0, 0.0, "title")  # (the title screen, before "Continue": the number the notes quote)
    for _ in range(20):  # (the title and "Continue": A until the saved map loads)
        if live.send_one("B A 250", 120, quiet=True) is None or live.send_one("W 4000", 120, quiet=True) is None:
            return False
        if "read map/field/" in tail(4000):
            return live.send_one("W 9000", 120, quiet=True) is not None
    return False


def main():
    a = sys.argv[1:]
    n, first = int(a[0]) if a else 2, int(a[1]) if len(a) > 1 else 8
    mins, seed = float(a[2]) if len(a) > 2 else 15, int(a[3]) if len(a) > 3 else 1
    rx = re.compile(a[4]) if len(a) > 4 else None
    rnd = random.Random(seed)
    maps = [m for m in sorted(os.listdir(map_tour.MAPS_DIR)) if not BAD.search(m) and (not rx or rx.search(m))]
    if os.environ.get("STRESS_MAPS"):  # (a file with the maps to use, one per line)
        ok = set(open(os.environ["STRESS_MAPS"], encoding="utf-8").read().split())
        maps = [m for m in maps if m in ok]
    end = time.time() + mins * 60
    jumps = bad = 0
    up = False
    os.makedirs(OUT, exist_ok=True)
    with open(MEM, "w", encoding="utf-8") as f:  # (one line per jump: n, seconds, map, private MB)
        f.write("# n\tseconds\tmap\tprivate_MB\toutcome  (stress %d %d %g %d)\n" % (n, first, mins, seed))
    while time.time() < end:
        if not up:
            if not start(n, first):
                print("  does not start", flush=True)
                bad += 1
                if bad > 8:
                    break
                continue
            up = True
        m = rnd.choice(maps)
        link = map_tour.best_link(m)
        t0 = time.time()
        if live.send_one("MAP %s %s" % (m, link), 40, quiet=True) is None:
            r = alive_or("MAP %s (the order got no answer)" % m, 30) or "no answer"
        else:
            r = alive_or("%s %s" % (m, link), rnd.choice((4, 7, 10, 14)))
        jumps += 1
        mem_line(jumps, time.time() - t0, m, r or "ok")
        if r:
            bad += 1
            up = False
            if bad > 8:
                break
    print("jumps %d, bad %d" % (jumps, bad), flush=True)
    live.do_stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
