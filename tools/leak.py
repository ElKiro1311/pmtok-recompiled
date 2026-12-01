# leak.py — memory leak check (fix 26-A).
# Like regression.py but without screenshots: starts the game hidden, stays 4 min idle on the
# title, goes to the Toad Town view (the same timeline as regresion), stays another 4 min
# and reports the rss growth ([mem] lines, one per minute) in MB/min per stretch.
# Threshold of 26-A: < 3 MB/min per stretch. With EOWRECOMP_MEMMAP=60 the game adds [mmap] lines
# (deltas per AllocationBase) if the rss does not go down.
# Usage: tools/venv/Scripts/python.exe tools/leak.py [segment_seconds=240]
import os, subprocess, sys, time, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.abspath(os.path.join(ROOT, "build", "pmtok-recomp.exe"))
EXE_ROOT = os.path.dirname(os.path.dirname(EXE))
REG = os.path.join(ROOT, "build", "reg")
LOG = os.path.join(ROOT, "build", "goteo.log")
PIDF = os.path.join(REG, "pid.txt")

def game_pids():
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "Get-Process pmtok-recomp -ErrorAction SilentlyContinue | "
         "ForEach-Object { \"$($_.Id)|$($_.Path)\" }"],
        capture_output=True, text=True, timeout=20).stdout
    pids = []
    for l in out.splitlines():
        pid, sep, path = l.partition("|")
        if not sep:
            continue
        try:
            pid = int(pid.strip())
        except ValueError:
            continue
        if path and os.path.dirname(path).lower() == os.path.dirname(EXE).lower():
            pids.append(pid)
    return sorted(pids)

def read_done():
    try:
        return int(open(os.path.join(REG, "done.txt")).read().strip())
    except Exception:
        return 0

def send_one(text, timeout=12):
    """regression protocol: one order per file %04d.txt; the game writes done.txt."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        n = read_done() + 1
        tmp = os.path.join(REG, "%04d.tmp" % n)
        end = os.path.join(REG, "%04d.txt" % n)
        with open(tmp, "w") as f:
            f.write(text + "\n")
        os.replace(tmp, end)
        while time.time() - t0 < timeout:
            d = read_done()
            if d == n:
                return n
            if d > n:
                break
            time.sleep(0.1)
    return None

def rss_serie(marca):
    """(t, rss MB) from the [mem] lines of the log so far (t is an integer: [mem] t=60 rss 1.97)."""
    pts = []
    try:
        with open(LOG, "r", errors="replace") as f:
            for line in f:
                m = re.search(r"\[mem\] t=(\d+) rss ([\d.]+)", line)
                if m:
                    pts.append((float(m.group(1)), float(m.group(2)) * 1024.0))
    except OSError:
        pass
    return pts

def tasa(pts):
    """MB/min between the first and the last sample (or None if < 2)."""
    if len(pts) < 2:
        return None
    (t0, r0), (t1, r1) = pts[0], pts[-1]
    if t1 <= t0:
        return None
    return (r1 - r0) / (t1 - t0) * 60.0

def stop():
    for _ in range(3):
        running = game_pids()
        if not running:
            break
        for pid in running:
            subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True)
        time.sleep(1.0)
    try:
        os.remove(PIDF)
    except OSError:
        pass

def main():
    tramo = int(sys.argv[1]) if len(sys.argv) > 1 else 240
    os.makedirs(REG, exist_ok=True)
    running = game_pids()
    if running:
        print(f"ERROR: an pmtok-recomp.exe from this folder is already running (pids {running}); not opening another")
        return 1
    for name in os.listdir(REG):  # old orders: out (their done.txt would desync send_one)
        if name.endswith((".txt", ".tmp")):
            try:
                os.remove(os.path.join(REG, name))
            except OSError:
                pass
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")
    env.update({
        "EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
        "EOWRECOMP_LOG_FILES": "1", "EOWRECOMP_FPS_INTERVAL": "1", "EOWRECOMP_SCALE": "1",
        "EOWRECOMP_LIVE": REG, "EOWRECOMP_LIVE_SEG": "0", "EOWRECOMP_MEMMAP": "60",
    })
    try:
        before = game_pids()
        with open(LOG, "wb") as lf:
            p = subprocess.Popen([EXE, "extracted"], cwd=EXE_ROOT,
                                 stdout=lf, stderr=subprocess.STDOUT, env=env)
        pid, adopted = p.pid, False
        deadline = time.time() + 40
        while time.time() < deadline:
            time.sleep(1.0)
            if not adopted and p.poll() is not None:
                extra = [x for x in game_pids() if x not in before and x != p.pid]
                if extra:
                    pid, adopted = sorted(extra)[0], True
                    break
                print("the game died early; check build/goteo.log")
                return 1
            if adopted and pid in game_pids():
                break
        with open(PIDF, "w") as f:
            f.write(str(pid))

        # --- stretch 1: title, idle ---
        print(f"title: {tramo} s idle...")
        time.sleep(30)  # the title settles at ~30 s
        t_tramo0 = time.time()
        time.sleep(tramo - 30 if tramo > 30 else tramo)
        # title stretch rss: samples after it settles (game t >= 30 s)
        pts_title = [(t, r) for t, r in rss_serie(0) if t >= 30]
        mbm_title = tasa(pts_title)

        # --- go to the Toad Town view (regression.py timeline) ---
        print("yendo a Toad Town...")
        ok = True
        for c in ["B A 300", "W 2500"] * 10:
            if not send_one(c, 12):
                ok = False
                break
        if ok:
            for c in ["S 0 100 2000", "W 600", "B A 300", "W 2000", "S 0 100 2000", "W 600",
                      "S 0 100 2000", "W 600", "B A 300", "W 2000"]:
                if not send_one(c, 12):
                    ok = False
                    break
        if not ok:
            print("ERROR: the sequence to Toad Town did not answer (check build/goteo.log)")
            return 1
        time.sleep(20)  # the load settles (the big texture lands in the first minute)

        # --- segment 2: Toad Town, no input ---
        print(f"toad town: {tramo} s without input...")
        base_toad = rss_serie(0)[-1][0] if rss_serie(0) else 0  # game t when the stretch starts
        time.sleep(tramo)
        pts_toad = [(t, r) for t, r in rss_serie(0) if t >= base_toad]
        mbm_toad = tasa(pts_toad)

        def fmt(mbm, pts):
            if mbm is None:
                return "not enough [mem] lines"
            primera, ultima = pts[0], pts[-1]
            return (f"{mbm:+.1f} MB/min "
                    f"({primera[1] / 1024:.2f} GB at t={primera[0]:.0f} -> "
                    f"{ultima[1] / 1024:.2f} GB at t={ultima[0]:.0f}; {len(pts)} samples)")
        print(f"\ntitulo:    {fmt(mbm_title, pts_title)}")
        print(f"toad town: {fmt(mbm_toad, pts_toad)}")
        ok1 = mbm_title is not None and mbm_title < 3.0
        ok2 = mbm_toad is not None and mbm_toad < 3.0
        print(f"\nleak: {'OK' if ok1 and ok2 else 'RISES (< 3 MB/min expected): see the [mmap] lines above'}")
        return 0 if ok1 and ok2 else 1
    finally:
        stop()

if __name__ == "__main__":
    sys.exit(main())
