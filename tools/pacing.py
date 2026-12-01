# pacing.py — frame-pace measurement in the panoramic view of Toad Town (fix 26-D).
# Starts the game HIDDEN (build_dev is not needed: it uses build/pmtok-recomp.exe), walks title ->
# kart intro -> section 2 of docs/LIVE.md (the panoramic view, the one in reg_toad.png), leaves the
# view for 60 s WITHOUT touching anything and takes from the log:
#   - mean FPS of the stretch and worst frame (max of the [vk] lines),
#   - % of frames > 36 ms (histogram of gaps between presents, device.c 26-D),
#   - EOWRECOMP_VK_PROF=1 breakdown by category in µs per draw (prof exec/draw/pre/key/dyn/sets/
#     tex/vtx/submit ÷ draws of the stretch).
# It does NOT touch the game while measuring (the view stays still); it stops the game on exit. No vision.
# Usage: tools/venv/Scripts/python.exe tools/pacing.py [segment_seconds=60]
import os, shutil, subprocess, sys, time, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import live  # noqa: E402  (send_one, order protocol %04d.txt / done.txt)

EXE = os.path.abspath(os.environ.get("EOWRECOMP_EXE", os.path.join(ROOT, "build", "pmtok-recomp.exe")))
EXE_ROOT = ROOT  # (the exe may be in build_dev: the game folder is always the project's)
LOG = os.path.join(ROOT, "build", "ritmo.log")
RUTA = os.path.join(ROOT, "docs", "RUTA_M6.md")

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

def secciones_ruta():
    """{number: [order, …]} with the first backticked text of each list line."""
    out, n = {}, 0
    for line in open(RUTA, encoding="utf-8"):
        m = re.match(r"## (\d+)\.", line)
        if m:
            n = int(m.group(1))
        elif n and line.startswith("- "):
            o = re.search(r"`([^`]+)`", line)
            if o:
                out.setdefault(n, []).append(o.group(1))
    return out

def vk_lineas():
    try:
        with open(LOG, "r", errors="replace") as f:
            return f.read().splitlines()
    except OSError:
        return []

def vk_stats(desde_t):
    """Aggregate of the [vk] lines with t >= since_t: (mean_fps, worst_ms, pct36, samples,
    prof_ms {cat: ms}, mean_draws)."""
    fps, peor, n36, nt, ntot, prof_tot, draws_tot = [], 0.0, 0, 0, 0, {}, 0
    for line in vk_lineas():
        m = re.search(r"\[vk\] t=([\d.]+) frame \d+ ([\d.]+) fps max ([\d.]+)ms frames (\d+)"
                      r" >16 (\d+) >24 (\d+) >36 (\d+) >50 (\d+) >100 (\d+) \(([\d.]+)% >36ms\)", line)
        if not m or float(m.group(1)) < desde_t:
            continue
        fps.append(float(m.group(2)))
        peor = max(peor, float(m.group(3)))
        n36 += int(m.group(7))
        ntot += int(m.group(4))
        nt += 1
        mp = re.search(r"cpu exec ([\d.]+) draw ([\d.]+) \(pre ([\d.]+) key ([\d.]+) dyn ([\d.]+) "
                       r"sets ([\d.]+) tex ([\d.]+) \(upload ([\d.]+)\) vtx ([\d.]+)\) submit ([\d.]+) ms", line)
        if mp:
            cats = {"exec": mp.group(1), "draw": mp.group(2), "pre": mp.group(3), "key": mp.group(4),
                    "dyn": mp.group(5), "sets": mp.group(6), "tex": mp.group(7),
                    "vtx": mp.group(9), "submit": mp.group(10)}
            for k, v in cats.items():
                prof_tot[k] = prof_tot.get(k, 0.0) + float(v)
        md = re.search(r"\((\d+) draws", line)
        if md:
            draws_tot += int(md.group(1))
    fps_medio = sum(fps) / len(fps) if fps else 0.0
    prof_ms = {k: v / nt for k, v in prof_tot.items()} if nt else {}
    draws_medio = draws_tot / nt if nt else 0  # per second (the [vk] lines are 1 s each)
    pct36 = n36 / ntot * 100.0 if ntot else 0.0
    return fps_medio, peor, pct36, nt, prof_ms, draws_medio

def main():
    tramo = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    pids = game_pids()
    if pids:
        print(f"ERROR: an pmtok-recomp.exe from this folder is already running (pids {running}); not opening another")
        return 1
    for name in os.listdir(live.LIVE):  # orders from old sessions: out (they would desync send_one)
        if name.endswith((".txt", ".tmp")):
            try:
                os.remove(os.path.join(live.LIVE, name))
            except OSError:
                pass
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")
    env.update({
        "EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
        "EOWRECOMP_LOG_FILES": "1", "EOWRECOMP_FPS_INTERVAL": "1", "EOWRECOMP_SCALE": "1",
        "EOWRECOMP_VK_PROF": "1",            # breakdown by category in the [vk] line
        "EOWRECOMP_LIVE": live.LIVE, "EOWRECOMP_LIVE_SEG": "0",
        "EOWRECOMP_GAME_LIB": os.path.join(ROOT, "build", "eowgame.dll"),
    })
    # own save (not the player's: with a saved one, A on the title says "Continue" and the route is no good)
    datos = os.path.join(ROOT, "build", "ritmo_data")
    for sub in ("save", "cache"):
        os.makedirs(os.path.join(datos, sub), exist_ok=True)
    for f in os.listdir(os.path.join(ROOT, "cache")) if os.path.isdir(os.path.join(ROOT, "cache")) else []:
        o = os.path.join(ROOT, "cache", f)
        if os.path.isfile(o):
            shutil.copy2(o, os.path.join(datos, "cache", f))
    for d, _, fs in os.walk(os.path.join(datos, "save")):
        for f in fs:
            os.remove(os.path.join(d, f))
    env["EOWRECOMP_DATA_ROOT"] = datos
    ok = False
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
                print("the game died early; check build/ritmo.log")
                return 1
            if adopted and pid in game_pids():
                break
        print("title -> intro kart -> section 2 (panoramic view)...", flush=True)
        sec = secciones_ruta()
        for n in [int(x) for x in os.environ.get("RITMO_SECC", "1").split(",")]:  # 1 = reaching Toad Town (the heavy one)
            for orden in sec.get(n, []):
                for c in [x.strip() for x in orden.split(";") if x.strip()]:
                    if live.send_one(c, 60, quiet=True) is None:
                        print(f"no reply to '{c}'; check build/ritmo.log")
                        return 1
                time.sleep(6.0)  # route.py pause: let the scenes finish
        print(f"panoramic view: {tramo} s without touching anything...", flush=True)
        # the game t where the stretch starts: the last [vk] printed so far
        ts = [float(m.group(1)) for m in
              (re.search(r"\[vk\] t=([\d.]+) frame", l) for l in vk_lineas()) if m]
        desde_t = ts[-1] if ts else 0.0
        if os.environ.get("RITMO_MUESTREO"):  # sampling profile during the stretch (tools/sampler.py)
            subprocess.run([sys.executable, os.path.join(ROOT, "tools", "sampler.py"), "20", "3"],
                           env=dict(os.environ, MUESTREO_PID=str(sorted(game_pids())[0])))
        time.sleep(tramo)
        fps, peor, pct36, nt, prof, draws = vk_stats(desde_t)
        if not nt:
            print("no [vk] lines in that stretch; check build/ritmo.log")
            return 1
        print(f"\nVISTA PANORAMICA ({nt} muestras):")
        print(f"  mean fps: {fps:.1f}   worst frame: {peor:.0f} ms   frames >36 ms: {pct36:.1f}%")
        print(f"  draws per second: {draws:.0f}")
        if prof:
            print("  breakdown per second (ms/s) and per draw (µs):")
            for k in ("exec", "draw", "pre", "key", "dyn", "sets", "tex", "vtx", "submit"):
                ms = prof.get(k)
                if ms is not None:
                    print(f"    {k:6s} {ms:8.1f} ms/s   {ms * 1000.0 / draws if draws else 0:7.1f} µs/draw")
        ok = True
        return 0
    finally:
        for _ in range(3):
            running = game_pids()
            if not running:
                break
            for q in running:
                subprocess.run(["taskkill", "/PID", str(q), "/F"], capture_output=True)
            time.sleep(1.0)

if __name__ == "__main__":
    sys.exit(main())
