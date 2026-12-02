# regression.py - automatic image test (fix 23 point 3; metrics 23c).
# Starts the game hidden (like live.py, with its own build/reg folder), takes three screenshots
# (title, kart, Toad Town) and validates them against references in build/ref/ with THREE metrics that
# do not depend on the exact moment of the shot (the camera moves: the fixed-time grid gave
# false FAILs; 23c):
#   1) 8x8x8 colour histogram intersection (RGB) against the good references >= 0.55
#      (the good ones give > 0.7; the broken executable gives ~0);
#   2) percentage of blacks (luma < 10) < 35 % (black screen / transition);
#   3) vertical high-frequency energy (variation between neighbouring rows) <= threshold calibrated
#      with good screenshots (detects the stripes and grids of the player-3 bug).
# Prints OK or FAIL per screenshot and exits with code 1 if any of them fails.
#
# Usage:  tools/venv/Scripts/python.exe tools/regression.py          [EOWRECOMP_EXE=other.exe]
#       tools/venv/Scripts/python.exe tools/regression.py genhist <scene> <shot.png> <out.json>
# Permanent rule (fix 23): NOTHING that touches runtime/nvn or runtime/hle is committed without running it;
# docs/STATUS.md carries the "regression: OK" line with its time.
# fix 23c: NEVER two games at once. Before opening, it checks that no pmtok-recomp from THIS folder is
# alive (if there is one: error, it is not ours); at the end (also if it fails or aborts,
# with finally) whatever is left of this folder is closed by PID.
import os, subprocess, sys, time, json
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Another executable can be tested (e.g. the broken one of a worktree) without touching this one.
EXE = os.path.abspath(os.environ.get("EOWRECOMP_EXE", os.path.join(ROOT, "build", "pmtok-recomp.exe")))
EXE_DIR = os.path.dirname(EXE).lower()            # folder whose pmtok-recomp this script manages
EXE_ROOT = os.path.dirname(os.path.dirname(EXE))  # the game's cwd: it looks for ./extracted there
REG = os.path.abspath(os.environ.get("REG_DIR") or os.path.join(ROOT, "build", "reg"))  # another copy at once: own REG_DIR
REF = os.path.join(ROOT, "build", "ref")
LOG = os.path.join(REG, "regression.log") if os.environ.get("REG_DIR") else os.path.join(ROOT, "build", "regression.log")
PIDF = os.path.join(REG, "pid.txt")
# An installed copy, started the way RecompLauncher does it: REG_PLAY=<the game's folder> runs `--play <folder>`, and
# REG_DATA_ROOT=<data root> is the one it uses (the Launcher's {data}) instead of REG/data.
PLAY = os.environ.get("REG_PLAY")
if os.environ.get("REG_DATA_ROOT"):
    DATA_ROOT = os.path.abspath(os.environ["REG_DATA_ROOT"])
elif PLAY:  # {data} is the folder that holds the extracted/ --play was given (the launcher's own)
    DATA_ROOT = os.path.dirname(os.path.abspath(PLAY))
else:
    DATA_ROOT = os.path.join(REG, "data")

HIST_BINS = 8
HIST_INTER_MIN = 0.55  # 23c: the good ones give > 0.7; the broken executable gives ~0
BLACKS_MAX = 0.35      # 23c: fraction of pixels with luma < 10
# 23c: vertical high-frequency energy (mean of |mean luma(y+1) - mean luma(y)|, 0-255).
# Threshold calibrated with 5 good screenshots of the title and the kart: max 3.03; 6.0 = twice that. The
# stripes/grids of the bug that broke the renderer push it up.
HF_LIMIT = {"title": 6.0, "kart": 6.0, "toad": 6.0}
HF_DEFAULT = 6.0

def powershell():
    """powershell by its full path: the launcher's PATH (System32 + Windows only) has no WindowsPowerShell in it."""
    p = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "WindowsPowerShell", "v1.0",
                     "powershell.exe")
    return p if os.path.exists(p) else "powershell"

def game_pids():
    """PIDs of the live pmtok-recomp.exe of THIS folder (the one of the exe this script launches).

    23c: the old tasklist /FO CSV had ONE header line and splitlines()[3:] skipped up to two real
    games (that is why two were left open and the PC ran out of memory); and the PIDs must be
    filtered by path so games from other places are not touched.
    """
    out = subprocess.run(
        [powershell(), "-NoProfile", "-Command",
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
        if os.path.dirname(os.path.abspath(path.strip())).lower() == EXE_DIR:
            pids.append(pid)
    return sorted(pids)

def my_pid():
    try:
        return int(open(PIDF).read().strip())
    except Exception:
        return None

def read_done():
    try:
        return int(open(os.path.join(REG, "done.txt")).read().strip())
    except Exception:
        return 0

def send_one(text, timeout):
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

PLAZO = 240  # the timeline with ONE order per file (the game runs the W 2500s in
             # sequence) needs ~2 min; PLAZO 88 matched the joined-order design
             # with ';' that the game ignored.

def time_left(t0):
    """False when it has to abort: the test fails FAST if the game does not answer."""
    return time.time() - t0 < PLAZO

def shot(name, t0=None):
    if t0 is not None and not time_left(t0):
        return None
    if send_one(f"SHOT {name}", 12) is None:
        return None
    png = os.path.join(REG, f"{name}.png")
    t_init = time.time()
    while time.time() - t_init < 15:
        if os.path.exists(png) and os.path.getsize(png) > 0:
            return png
        time.sleep(0.2)
    return None

def stop():
    """23c: close by PID every pmtok-recomp of THIS folder that is still alive.

    main()'s pre-check guarantees that none was running at start: any live one
    on arriving here belongs to this run.
    """
    for _ in range(3):  # several passes in case the re-exec leaves stragglers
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

# ---- metrics 23c ----

def hist_rgb(path):
    """8x8x8 (RGB) colour histogram, normalised (512 bins, sampling step 2)."""
    im = Image.open(path).convert("RGB")
    px = im.load()
    w, h = im.size
    h8 = [0] * (HIST_BINS ** 3)
    n = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = px[x, y]
            h8[((r >> 5) << 6) | ((g >> 5) << 3) | (b >> 5)] += 1
            n += 1
    return [v / n for v in h8]

def hist_inter(a, b):
    """Intersection of two normalised histograms: sum(min), in [0,1]."""
    return sum(min(x, y) for x, y in zip(a, b))

def luma_stats(path):
    """(fraction of blacks with luma<10, vertical hf by row mean).

    hf: mean over rows of |mean luma(y+1) - mean luma(y)| (0-255). The stripes/grids
    alternate light and dark rows -> huge hf; normal texture detail cancels out when
    the row is averaged -> small hf.
    """
    im = Image.open(path).convert("RGB")
    px = im.load()
    w, h = im.size
    blacks = 0
    n = 0
    prev_row = None
    hf = 0.0
    nf = 0
    for y in range(h):
        s = 0.0
        for x in range(0, w, 2):
            r, g, b = px[x, y]
            l = 0.299 * r + 0.587 * g + 0.114 * b
            if l < 10.0:
                blacks += 1
            s += l
            n += 1
        m = s / len(range(0, w, 2))
        if prev_row is not None:
            hf += abs(m - prev_row)
            nf += 1
        prev_row = m
    return blacks / n, hf / nf

def gen_hist(scene, png, out):
    with open(out, "w") as f:
        json.dump({"bins": [round(v, 6) for v in hist_rgb(png)]}, f)
    print(f"histogram {scene}: {png} -> {out}")

def compara(name, cap):
    """(ok, info) of a screenshot against the histogram references of its scene."""
    refs = [os.path.join(REF, n) for n in sorted(os.listdir(REF))
            if n.startswith(f"hist_{name}_") and n.endswith(".json")]
    if not refs:
        return False, "no histogram reference"
    h = hist_rgb(cap)
    inter = max(hist_inter(h, json.load(open(r))["bins"]) for r in refs)
    blacks, hf = luma_stats(cap)
    hf_limit = HF_LIMIT.get(name, HF_DEFAULT)
    ok = inter >= HIST_INTER_MIN and blacks < BLACKS_MAX and hf <= hf_limit
    info = (f"inter={inter:.2f} blacks={blacks * 100:.0f}% hf={hf:.2f}/{hf_limit:.0f}"
            f" (refs {len(refs)})")
    return ok, info

def main():
    t0 = time.time()
    os.makedirs(REG, exist_ok=True)
    os.makedirs(REF, exist_ok=True)
    # 23c: if there is already a game from this folder, it is NOT from this run: error and out.
    running = game_pids()
    if running:
        print(f"ERROR: an pmtok-recomp.exe from this folder is already running (pids {running}); not opening another")
        return 1
    for name in os.listdir(REG):  # old orders: out (every run overwrites the PNGs)
        if name.endswith((".txt", ".tmp")):
            try:
                os.remove(os.path.join(REG, name))
            except OSError:
                pass
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")
    # (fix 28) OWN data root: the game's save stops being the player's (the advanced save
    # was overwriting the intro scenes: kart/toad compared against other scenes and, worse,
    # the regression OVERWROTE the player's save/save_0). The root has extracted/ as a junction
    # to the repo's (create it once: New-Item -ItemType Junction ... -Target <repo>/extracted) and a
    # save that is deleted on every run: the sequence always starts with a new game.
    data_root = DATA_ROOT
    os.makedirs(data_root, exist_ok=True)
    if not os.environ.get("REG_DIR") and not os.environ.get("REG_PLAY") and not os.environ.get("REG_DATA_ROOT") \
            and not os.path.isdir(os.path.join(data_root, "extracted")):
        print(f"ERROR: {data_root}\\extracted is missing (junction to the repo's extracted); the regression")
        print("       no longer touches the player's save: create it before going on")
        return 1
    import shutil
    # 28 + ZCode 6: only a data root this tool made is cleaned. Its own root is REG/data (with or without REG_DIR) and
    # carries a marker; a root handed in by the environment (an installed copy, the launcher's {data}) may be a
    # player's, and their save is not ours to delete.
    marker = os.path.join(data_root, ".regression-root")
    own = os.path.abspath(data_root) == os.path.abspath(os.path.join(REG, "data"))
    if own or os.path.exists(marker):
        try:
            with open(marker, "w", encoding="utf-8") as f:
                f.write("regression.py's own data root: its save/ is deleted on every run\n")
        except OSError:
            pass
        shutil.rmtree(os.path.join(data_root, "save"), ignore_errors=True)
    else:
        print(f"note: leaving {data_root}\\save alone (a data root this tool did not make); the run starts from it")
    env.update({
        "EOWRECOMP_DATA_ROOT": data_root,
        "EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
        "EOWRECOMP_LOG_FILES": "1", "EOWRECOMP_FPS_INTERVAL": "1", "EOWRECOMP_SCALE": "1",
        "EOWRECOMP_LIVE": REG, "EOWRECOMP_LIVE_SEG": "0",
    })
    try:
        before = game_pids()
        args = [EXE, "--play", PLAY] if PLAY else \
               [EXE, os.path.join(ROOT, "extracted") if os.environ.get("REG_DIR") else "extracted"]
        with open(LOG, "wb") as lf:
            p = subprocess.Popen(args,
                                 cwd=ROOT if os.environ.get("REG_DIR") else EXE_ROOT, stdout=lf, stderr=subprocess.STDOUT, env=env)
        pid, adopted = p.pid, False  # the game may re-exec (plat_exec) and another process is left
        deadline = time.time() + 40
        while time.time() < deadline:
            time.sleep(1.0)
            if not adopted and p.poll() is not None:
                extra = [x for x in game_pids() if x not in before and x != p.pid]
                if extra:
                    pid, adopted = sorted(extra)[0], True
                    break
                print("the game died early; check build/regression.log")
                return 1
            if adopted and pid in game_pids():
                break
        else:
            pid = p.pid
        with open(PIDF, "w") as f:
            f.write(str(pid))
        time.sleep(30)  # the title settles at ~30 s (startup log)
        failures = 0
        results = []

        def scene(name, cap):
            """Phase-tolerant screenshot: the title/kart go through legitimate states (white
            fade, transition to black) with a different palette; if one shot lands in the middle,
            another one 10 s later no longer does. The broken executable (stripes/black) does not pass in ANY phase."""
            ok, info = compara(name, cap) if cap else (False, "no screenshot")
            if not ok and time_left(t0):
                time.sleep(10)
                cap2 = shot(f"reg_{name}_b", t0)
                if cap2:
                    ok2, info2 = compara(name, cap2)
                    if ok2 or (cap2 and not cap):
                        cap, ok, info = cap2, ok2, info2
            results.append((name, ok, info))

        # 1) title screen
        scene("title", shot("reg_title", t0))
        # 2) kart: A and screenshots at +8 s (and +10 if it landed in a transition)
        if not time_left(t0) or send_one("B A 300", 12) is None:
            results.append(("kart", False, "no A"))
        else:
            time.sleep(8)
            scene("kart", shot("reg_kart", t0))
        # 3) Toad Town: intro dialogues skipped + walking.
        # ONE order per file, like live.py; with ';' the game only sees an invalid order.
        def send_seq(cmds):
            for c in cmds:
                if not time_left(t0) or send_one(c, 12) is None:
                    return False
            return True
        if not send_seq(["B A 300", "W 2500"] * 10):
            results.append(("toad", False, "no dialogs"))
        else:
            send_seq(["S 0 100 2000", "W 600", "B A 300", "W 2000", "S 0 100 2000", "W 600",
                      "S 0 100 2000", "W 600", "B A 300", "W 2000"])
            if time_left(t0):
                time.sleep(6)
            scene("toad", shot("reg_toad", t0))
        print()
        for name, ok, info in results:
            print(f"{'OK   ' if ok else 'FAIL'} {name:8s} {info}")
            if not ok:
                failures += 1
        print(f"\nregression: {'OK' if failures == 0 else f'FAIL ({failures})'}  "
              f"[{time.time() - t0:.0f} s]")
        return 1 if failures else 0
    finally:
        stop()  # 23c: even if it fails or aborts, no game is left open

if __name__ == "__main__":
    if len(sys.argv) == 5 and sys.argv[1] == "genhist":
        gen_hist(sys.argv[2], sys.argv[3], sys.argv[4])
        sys.exit(0)
    sys.exit(main())
