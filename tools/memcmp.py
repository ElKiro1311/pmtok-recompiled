# memcmp.py - private memory comparison between executables (fix 23c point C).
# Opens the given game, stays idle 3 min on the title and 3 min in Toad Town measuring
# PrivateUsage every 10 s from the outside (Get-Process): works the same for old exes with no [mem] line.
# Prints the series and the increase per phase. Usage:
#   tools/venv/Scripts/python.exe tools/memcmp.py <ruta_pmtok-recomp.exe> [seg_titulo] [seg_toad]
import os, subprocess, sys, time, datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIVE_DIR = os.path.join(ROOT, "build", "live")

def game_pids(folder):
    """pmtok-recomp PIDs of a folder (Get-Process id|path), like regression.py."""
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "Get-Process pmtok-recomp -ErrorAction SilentlyContinue | "
         "ForEach-Object { \"$($_.Id)|$($_.Path)\" }"],
        capture_output=True, text=True, timeout=20).stdout
    pids = []
    for l in out.splitlines():
        pid, sep, path = l.partition("|")
        if sep:
            try:
                pid = int(pid.strip())
            except ValueError:
                continue
            if os.path.dirname(os.path.abspath(path.strip())).lower() == folder.lower():
                pids.append(pid)
    return sorted(pids)

def priv_bytes(pid):
    """PrivateUsage (private memory of the process, not working set) in bytes."""
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         f"(Get-Process -Id {pid}).PrivateMemorySize64"],
        capture_output=True, text=True, timeout=20).stdout.strip()
    return int(out) if out.isdigit() else 0

def manda(texto, timeout=15):
    """One order per file, the usual live/ protocol (incremental done.txt)."""
    try:
        n = int(open(os.path.join(LIVE_DIR, "done.txt")).read().strip())
    except Exception:
        n = 0
    n += 1
    with open(os.path.join(LIVE_DIR, f"{n:04d}.tmp"), "w") as f:
        f.write(texto + "\n")
    os.replace(os.path.join(LIVE_DIR, f"{n:04d}.tmp"), os.path.join(LIVE_DIR, f"{n:04d}.txt"))
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            if int(open(os.path.join(LIVE_DIR, "done.txt")).read().strip()) == n:
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False

def serie(pid, segundos, etiqueta):
    """Measures PrivateUsage every 10 s; returns (series, increase in GB)."""
    vals = []
    t0 = time.time()
    while time.time() - t0 < segundos:
        if pid not in game_pids(FOLDER):
            print(f"  !! process {pid} died")
            break
        vals.append((time.time() - t0, priv_bytes(pid)))
        time.sleep(10)
    if len(vals) >= 2:
        inc = (vals[-1][1] - vals[0][1]) / 1073741824.0
        print(f"  {etiqueta}: {vals[0][1] / 1073741824.0:.2f} -> {vals[-1][1] / 1073741824.0:.2f} GB "
              f"(inc {inc:+.2f} GB, {datetime.datetime.now().strftime('%H:%M:%S')})")
        for t, v in vals:
            print(f"    t={t:6.0f}s  priv={v / 1073741824.0:.2f} GB")
    return vals

def main():
    global EXE, FOLDER
    EXE = os.path.abspath(sys.argv[1])
    FOLDER = os.path.dirname(EXE)
    seg_tit = int(sys.argv[2]) if len(sys.argv) > 2 else 180
    seg_toad = int(sys.argv[3]) if len(sys.argv) > 3 else 180
    os.makedirs(LIVE_DIR, exist_ok=True)
    running = game_pids(FOLDER)
    if running:  # fix 23c: NEVER two games at once
        print(f"ERROR: a game from that folder is already running (pids {running})")
        return 1
    otros = game_pids(os.path.join(ROOT, "build"))
    if otros:  # another game from THIS repo: out
        print(f"ERROR: another pmtok-recomp from this repo is already running (pids {otros})")
        return 1
    for name in os.listdir(LIVE_DIR):
        if name.endswith((".txt", ".tmp")):
            try:
                os.remove(os.path.join(LIVE_DIR, name))
            except OSError:
                pass
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")
    env.update({"EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
                "EOWRECOMP_LIVE": LIVE_DIR, "EOWRECOMP_LIVE_SEG": "0"})
    log = open(os.path.join(ROOT, "build", "memcmp.log"), "ab")
    p = subprocess.Popen([EXE, "extracted"], cwd=os.path.dirname(os.path.dirname(EXE)),
                         stdout=log, stderr=subprocess.STDOUT, env=env)
    time.sleep(35)
    running = game_pids(FOLDER)
    if not running:
        print("the game died early; check build/memcmp.log")
        p.poll()
        return 1
    pid = running[0]
    print(f"== {EXE}")
    print(f"pid {pid}; title {seg_tit} s:")
    serie(pid, seg_tit, "title")
    print(f"Toad Town {seg_toad} s (skipping the intro dialogues):")
    for c in ["B A 300", "W 2500"] * 10:
        if not manda(c):
            print("  !! no reply to the orders")
            break
    for c in ["S 0 100 2000", "W 600", "B A 300", "W 2000", "S 0 100 2000", "W 600",
              "S 0 100 2000", "W 600", "B A 300", "W 2000"]:
        manda(c, 10)
    time.sleep(6)
    if pid in game_pids(FOLDER):
        serie(pid, seg_toad, "toad")
    running = game_pids(FOLDER)  # fix 23c: final sweep, nothing from this folder is left
    for extra in running:
        subprocess.run(["taskkill", "/PID", str(extra), "/F"], capture_output=True)
    print(f"fin; cerrados {running}")
    return 0

if __name__ == "__main__":
    sys.exit(main())
