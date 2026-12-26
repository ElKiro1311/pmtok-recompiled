#!/usr/bin/env python3
"""live.py — live control of the port for an external driver (docs/LIVE.md, fix 16).

The game runs with EOWRECOMP_LIVE=<folder> (runtime/hle/live.c): a game thread polls
<folder>/NNNN.txt (written to .tmp and renamed, atomic) every ~33 ms and runs orders
B <button> <ms> / S <x> <y> <ms> / W <ms> / SHOT <name> / MARK <text> / QUIT; after each one
it writes <folder>/done.txt with its number.

Subcommands:
  start [--seg 1800]      starts the game hidden and without audio (log at build/live.log),
                          saves the PID in build/live.pid; --seg = the game's session limit.
  cmd "<o1; o2; ..."      sends orders (split by ;) and waits for each one's done.txt.
  shot <name>             SHOT + waits for the PNG; prints its path.
  status                  last [vk] line of the log (t, fps, worst frame) and whether it is alive.
  fps <t0> <t1>           mean FPS, worst gap and number of 1 s intervals with a gap > 40 ms
                          between two instants of the log.
  stop                    QUIT; if it does not end in 10 s, kills ONLY its PID.
"""
import argparse
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Several copies at once without stepping on each other: LIVE_EXE (an exe from ANOTHER folder: stop
# closes everything of its folder), LIVE_DIR (orders, screenshots, log and pid) and LIVE_DATA (own save and cache).
# Without them, the usual.
EXE = os.path.abspath(os.environ.get("LIVE_EXE") or os.path.join(ROOT, "build", "pmtok-recomp.exe"))
EXE_DIR = os.path.dirname(EXE).lower()  # 23c: we only manage games of THIS folder
LIVE = os.path.abspath(os.environ.get("LIVE_DIR") or os.path.join(ROOT, "build", "live"))
LOG = os.path.join(LIVE, "game.log") if os.environ.get("LIVE_DIR") else os.path.join(ROOT, "build", "live.log")
PIDF = os.path.join(LIVE, "live.pid") if os.environ.get("LIVE_DIR") else os.path.join(ROOT, "build", "live.pid")


def game_procs(exe_dir=None):
    """{pid: parent pid} of the live pmtok-recomp.exe of one folder (this one's by default).

    23c: without filtering by folder, stop() could kill a game from another place (or let two games be open
    at once). Read from a process snapshot, not from PowerShell: paths with accents come through whole.
    """
    import ctypes
    from ctypes import wintypes

    class Entry(ctypes.Structure):  # PROCESSENTRY32W
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                    ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD),
                    ("cntThreads", wintypes.DWORD), ("th32ParentProcessID", wintypes.DWORD),
                    ("pcPriClassBase", wintypes.LONG), ("dwFlags", wintypes.DWORD),
                    ("szExeFile", wintypes.WCHAR * 260)]

    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k.OpenProcess.restype = wintypes.HANDLE
    k.Process32FirstW.argtypes = k.Process32NextW.argtypes = (wintypes.HANDLE, ctypes.POINTER(Entry))
    k.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                             ctypes.POINTER(wintypes.DWORD))
    k.CloseHandle.argtypes = (wintypes.HANDLE,)
    want = (exe_dir or EXE_DIR).lower()
    procs = {}
    snap = k.CreateToolhelp32Snapshot(2, 0)  # TH32CS_SNAPPROCESS
    entry = Entry(dwSize=ctypes.sizeof(Entry))
    more = k.Process32FirstW(snap, ctypes.byref(entry))
    while more:
        if entry.szExeFile.lower() == "pmtok-recomp.exe":
            h = k.OpenProcess(0x1000, False, entry.th32ProcessID)  # PROCESS_QUERY_LIMITED_INFORMATION
            if h:
                path, size = ctypes.create_unicode_buffer(32768), wintypes.DWORD(32768)
                if k.QueryFullProcessImageNameW(h, 0, path, ctypes.byref(size)) \
                        and os.path.dirname(os.path.abspath(path.value)).lower() == want:
                    procs[entry.th32ProcessID] = entry.th32ParentProcessID
                k.CloseHandle(h)
        more = k.Process32NextW(snap, ctypes.byref(entry))
    k.CloseHandle(snap)
    return procs


def real_pid(root, procs):
    """The process that really runs the game started as `root`, from game_procs().

    When the game's address range is taken the program starts again as a new process and the first one waits for it
    (runtime/platform/windows.c: plat_exec): the game is the last of that chain. None: nothing of it is alive.
    """
    pid = root
    for _ in procs:
        child = next((p for p, parent in procs.items() if parent == pid), None)
        if child is None:
            break
        pid = child
    return pid if pid in procs else None


def game_pids():
    """PIDs of the live pmtok-recomp.exe of THIS folder."""
    return set(game_procs())


def last_pid(procs):
    """The last process of a chain from game_procs(): the one that is nobody's parent
    (the newest by pid if several chains are loose)."""
    parents = set(procs.values())
    ends = [p for p in procs if p not in parents]
    return max(ends) if ends else max(procs)


def game_pid(root, exe_dir=None, wait=0):
    """The pid that really is the game started as `root` in `exe_dir` (this folder by default):
    the last process of its re-exec chain (real_pid), chosen the same way as start() does.
    If the chain's start is already gone but the folder still has processes (an older exe that
    re-execs and exits), the last one of the folder: callers only start when it has none.
    Looks at the process list for up to `wait` seconds (0: just now); gives up early if nothing
    of the chain is alive. None: nothing of it is left.
    """
    folder = (exe_dir or EXE_DIR).lower()
    end = time.time() + max(0.0, wait)
    while True:
        procs = game_procs(folder)
        pid = real_pid(root, procs)
        if pid is None and procs:
            pid = last_pid(procs)
        if pid is None or time.time() >= end:
            return pid
        time.sleep(0.2)


def my_pid():
    """PID of the game of the saved start (the one to measure, pin or attach to)."""
    try:
        root = int(open(PIDF).read().strip())
    except Exception:
        return None
    return real_pid(root, game_procs()) or root


def read_done():
    try:
        return int(open(os.path.join(LIVE, "done.txt")).read().strip())
    except Exception:
        return 0


def send_one(text, timeout, quiet=False):
    """Writes the next order (atomic) and waits for ITS hecho (==, not >=: it jumps if they desync)."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        n = read_done() + 1
        tmp = os.path.join(LIVE, "%04d.tmp" % n)
        end = os.path.join(LIVE, "%04d.txt" % n)
        with open(tmp, "w") as f:
            f.write(text + "\n")
        os.replace(tmp, end)
        # wait until done.txt is exactly n; if it goes past (d > n), renumber and resend
        while time.time() - t0 < timeout:
            d = read_done()
            if d == n:
                if not quiet:
                    print(f"ok {n}: {text}")
                return n
            if d > n:
                break
            time.sleep(0.1)
    print(f"TIMEOUT: {text} (done={read_done()})")
    return None


def do_cmd(spec, timeout):
    for c in [x.strip() for x in spec.split(";") if x.strip()]:
        if send_one(c, timeout) is None:
            return 1
    return 0


def do_shot(name):
    if send_one(f"SHOT {name}", 30) is None:
        return 1
    png = os.path.join(LIVE, f"{name}.png")
    t0 = time.time()
    while time.time() - t0 < 15:
        if os.path.exists(png) and os.path.getsize(png) > 0:
            print(png)
            return 0
        time.sleep(0.2)
    print(f"no PNG at {png}")
    return 1


VK_RE = re.compile(r"\[vk\] t=([\d.]+) frame (\d+) ([\d.]+) fps max (\d+)ms")


def vk_lines():
    try:
        with open(LOG, "r", errors="replace") as f:
            for line in f:
                m = VK_RE.search(line)
                if m:
                    t, fr, fps, mx = m.groups()
                    yield float(t), int(fr), float(fps), int(mx)
    except FileNotFoundError:
        return


def do_status():
    pid = my_pid()
    alive = pid in game_pids() if pid else False
    last = None
    for row in vk_lines():
        last = row
    if last:
        t, fr, fps, mx = last
        print(f"t={t:.0f}s frame {fr} {fps:.1f} fps worst {mx} ms | live={'yes' if alive else 'NO'} (pid {pid})")
    else:
        print(f"no [vk] lines yet | live={'yes' if alive else 'NO'} (pid {pid})")
    return 0 if alive else 1


def do_fps(t0, t1):
    rows = [r for r in vk_lines() if t0 <= r[0] <= t1]
    if not rows:
        print("no [vk] lines in that stretch")
        return 1
    fps = [r[2] for r in rows]
    worst = max(r[3] for r in rows)
    over = sum(1 for r in rows if r[3] > 40)
    frames = rows[-1][1] - rows[0][1] + 1
    print(f"t {t0}-{t1}: mean FPS {sum(fps)/len(fps):.2f} | worst gap {worst} ms | "
          f"1 s intervals with a gap > 40 ms: {over} of {len(rows)} | ~{frames} frames")
    return 0


def do_start(seg):
    os.makedirs(LIVE, exist_ok=True)
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    # 23c: NEVER two games at once. If one from this folder is alive it is not ours: error and out.
    running = game_pids()
    if running:
        print(f"ERROR: a pmtok-recomp.exe from this folder is already running (pids {running}); not opening another")
        return 1
    for name in os.listdir(LIVE):  # old orders and hecho: cleaned (the PNGs stay)
        if name.endswith((".txt", ".tmp")):
            try:
                os.remove(os.path.join(LIVE, name))
            except OSError:
                pass
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")
    env.update({
        "EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
        "EOWRECOMP_LOG_FILES": "1", "EOWRECOMP_FPS_INTERVAL": "1", "EOWRECOMP_SCALE": "1",
        "EOWRECOMP_LIVE": LIVE, "EOWRECOMP_LIVE_SEG": str(seg or 0),
    })
    env.setdefault("EOWRECOMP_GAME_LIB", os.path.join(ROOT, "build", "eowgame.dll"))
    if os.environ.get("LIVE_DATA"):
        os.makedirs(os.environ["LIVE_DATA"], exist_ok=True)
        env["EOWRECOMP_DATA_ROOT"] = os.path.abspath(os.environ["LIVE_DATA"])
    before = game_pids()
    with open(LOG, "wb") as lf:
        p = subprocess.Popen([EXE, os.path.join(ROOT, "extracted")],
                             cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT, env=env)
    # the game may start itself again (plat_exec, at once): wait a little, then follow the chain to the real one
    deadline = time.time() + 6
    while time.time() < deadline:
        time.sleep(0.5)
        if p.poll() is not None and not game_pids() - before:
            print("the game died early; check the log")
            return 1
    pid = real_pid(p.pid, game_procs()) or p.pid
    with open(PIDF, "w") as f:
        f.write(str(pid))
    print(f"live: pid {pid} (folder {LIVE})")
    return 0


def do_stop():
    """23c: closes by PID the saved game and, if another one of this folder were left (a straggler child),
    that one too."""
    pid = my_pid()
    if not pid:
        print("no pid saved")
        running = game_pids()
        for extra in sorted(running):
            subprocess.run(["taskkill", "/PID", str(extra), "/F"], capture_output=True, timeout=20)
        if running:
            print(f"closed stragglers {sorted(running)}")
        return 1
    if pid in game_pids():
        # QUIT dies with _exit(0) without writing done.txt: it is sent directly and the process is watched
        n = read_done() + 1
        tmp = os.path.join(LIVE, "%04d.tmp" % n)
        with open(tmp, "w") as f:
            f.write("QUIT\n")
        os.replace(tmp, os.path.join(LIVE, "%04d.txt" % n))
        for _ in range(100):
            if pid not in game_pids():
                break
            time.sleep(0.1)
        if pid in game_pids():
            subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True, timeout=20)
            time.sleep(1.0)
    for extra in sorted(game_pids()):  # 23c: end sweep, nothing of this folder may be left
        subprocess.run(["taskkill", "/PID", str(extra), "/F"], capture_output=True, timeout=20)
    print(f"stopped (pid {pid})")
    try:
        os.remove(PIDF)
    except OSError:
        pass
    return 0


def main():
    ap = argparse.ArgumentParser(description="live control of the port (docs/LIVE.md)")
    sub = ap.add_subparsers(dest="what", required=True)
    s = sub.add_parser("start")
    s.add_argument("--seg", type=int, default=1800)
    c = sub.add_parser("cmd")
    c.add_argument("orders")
    c.add_argument("--wait", type=int, default=300, help="timeout per order (s)")
    sh = sub.add_parser("shot")
    sh.add_argument("name")
    m = sub.add_parser("mark")
    m.add_argument("text")
    sub.add_parser("status")
    f = sub.add_parser("fps")
    f.add_argument("t0", type=float)
    f.add_argument("t1", type=float)
    sub.add_parser("stop")
    a = ap.parse_args()
    if a.what == "start":
        return do_start(a.seg)
    if a.what == "cmd":
        return do_cmd(a.orders, a.wait)
    if a.what == "shot":
        return do_shot(a.name)
    if a.what == "mark":
        return 0 if send_one(f"MARK {a.text}", 30, quiet=True) is not None else 1
    if a.what == "status":
        return do_status()
    if a.what == "fps":
        return do_fps(a.t0, a.t1)
    if a.what == "stop":
        return do_stop()
    return 1


if __name__ == "__main__":
    sys.exit(main())
