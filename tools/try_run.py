#!/usr/bin/env python3
"""try_run.py — a single tool for ALL the port's tests (docs/PLAN.md, Step 1).

Starts build/pmtok-recomp.exe hidden and without audio, logging to build/prueba_<ts>.log, takes
screenshots with the base's means (EOWRECOMP_SCREENSHOT_FROM/_EVERY -> build/frames/) and closes
ONLY the game's PID (no taskkill /IM). At the end it prints at most 40 lines:

  - frames presented, mean / worst 1 % FPS / worst frame in ms
  - FATAL and "unimplemented" lines from the log
  - per screenshot: % of non-black pixels and number of colours

Usage: tools/venv/Scripts/python.exe tools/try_run.py <seconds> [--fotos N] [--input SPEC]
     [--log name] [--env KEY=VAL ...]

The --input SPEC is the EOWRECOMP_INPUT format of runtime/hle/input.c: "frame:BUTTON:frames,...".
If the process re-execs (plat_exec: guest address collision) the new process is adopted
and that one is closed. Needs pillow for the pixel statistics (uses tools' venv).
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def game_pids():
    """PIDs of every live pmtok-recomp.exe (tasklist, no dependencies)."""
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq pmtok-recomp.exe", "/FO", "CSV", "/NH"],
                             capture_output=True, text=True, timeout=15).stdout
    except Exception:
        return set()
    pids = set()
    for line in out.splitlines():
        parts = line.split('","')
        if len(parts) >= 2 and parts[0].strip('"').lower() == "pmtok-recomp.exe":
            try:
                pids.add(int(parts[1]))
            except ValueError:
                pass
    return pids


def shot_stats(path):
    """% of non-black pixels and number of colours (coarsely quantised) of a screenshot."""
    try:
        from PIL import Image
    except ImportError:
        return None
    try:
        im = Image.open(path).convert("RGB")
    except Exception:
        return ("(PNG ilegible)", "?")
    im.thumbnail((320, 180))
    px = list(im.getdata())  # type: ignore[reportGeneralTypeIssues]  # ImagingCore is iterable at runtime
    nz = sum(1 for r, g, b in px if r > 8 or g > 8 or b > 8)
    colors = len(set(((r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)) for r, g, b in px))
    return (f"{100.0 * nz / len(px):.1f}%", str(colors))


def main():
    ap = argparse.ArgumentParser(description=(__doc__ or "run the port and report").splitlines()[0])
    ap.add_argument("segundos", type=int)
    ap.add_argument("--fotos", type=int, default=3)
    ap.add_argument("--input", default=None, help="EOWRECOMP_INPUT script, frame:BUTTON:frames,...")
    ap.add_argument("--log", default=None)
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VAL")
    a = ap.parse_args()

    ts = time.strftime("%m%d-%H%M%S")
    label = a.log or f"{ts}"
    log_path = os.path.join(ROOT, "build", f"prueba_{label}.log")
    frames_dir = os.path.join(ROOT, "build", "frames")
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)

# screenshots spread over the run (the base numbers frame_%05llu.png as it takes each N)
    every = max(1, int(60 * a.segundos / max(1, a.fotos)))
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\ucrt64\bin" + os.pathsep + env.get("PATH", "")  # DLLs; ucrt64 first
    env.update({
        "EOWRECOMP_NO_LAUNCHER": "1", "EOWRECOMP_HIDDEN": "1", "EOWRECOMP_NO_AUDIO": "1",
        "EOWRECOMP_LOG_FILES": "1", "EOWRECOMP_FPS_INTERVAL": "1",
        "EOWRECOMP_SCREENSHOT_FROM": "1", "EOWRECOMP_SCREENSHOT_EVERY": str(every),
        "EOWRECOMP_SCALE": "1",  # fix 11: scale 1 always (compute writes in original coordinates)
    })
    if a.input:
        env["EOWRECOMP_INPUT"] = a.input
    for kv in a.env:
        k, _, v = kv.partition("=")
        env[k] = v

    before = game_pids()
    t0 = time.time()
    with open(log_path, "wb") as lf:
        p = subprocess.Popen([os.path.join(ROOT, "build", "pmtok-recomp.exe"), "extracted"],
                             cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT, env=env)

    # follow the real PID: on a re-exec our child dies and a new one with the same name is left
    pid, adopted = p.pid, False
    early_death = False
    deadline = t0 + a.segundos
    while time.time() < deadline:
        time.sleep(1.0)
        if not adopted and p.poll() is not None:
            extra = [x for x in game_pids() if x not in before and x != p.pid]
            if extra:
                pid, adopted = sorted(extra)[0], True  # plat_exec's re-exec
                continue
            early_death = True
            break
        if adopted and pid not in game_pids():
            early_death = True
            break
    else:
        # out of time: close ONLY that PID
        try:
            subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True, timeout=20)
        except Exception:
            pass
    try:
        p.wait(timeout=10)
    except Exception:
        pass
    dur = time.time() - t0

    # ------------------------------------------------------------------ resumen
    lines = []
    log = open(log_path, "rb").read().decode("utf-8", "replace").splitlines()
    fps_rows = []
    for ln in log:
        if ln.startswith("[vk] t="):
            try:
                t = float(ln.split("t=")[1].split()[0])
                fr = int(ln.split("frame ")[1].split()[0])
                f = float(ln.split(" fps")[0].split()[-1])
                mx = float(ln.split("max ")[1].split("ms")[0])
                fps_rows.append((t, fr, f, mx))
            except (ValueError, IndexError):
                pass
    fatals = [ln for ln in log if "FATAL" in ln]
    unim = {}
    for ln in log:
        if "unimplemented" in ln:
            unim[ln.strip()[:100]] = unim.get(ln.strip()[:100], 0) + 1

    lines.append(f"# try_run.py: {dur:.0f}s, pid {pid}{' (re-exec)' if adopted else ''}, "
                 f"muerte temprana: {'SI' if early_death else 'no'}")
    lines.append(f"# log: {log_path}")
    if fps_rows:
        t_first, f_first = fps_rows[0][0], fps_rows[0][1]
        t_last, f_last = fps_rows[-1][0], fps_rows[-1][1]
        mean = (f_last - f_first) / max(1e-6, t_last - t_first)
        vals = sorted(r[2] for r in fps_rows)
        worst_i = max(0, int(len(vals) * 0.01) - 1)
        worst1 = vals[worst_i] if vals else 0.0
        worst_ms = max(r[3] for r in fps_rows)
        over40 = sum(1 for r in fps_rows if r[3] > 40.0)
        lines.append(f"frames presented: {f_last}")
        lines.append(f"FPS medio: {mean:.1f} | peor 1% (peor segundo): {worst1:.1f} "
                     f"({1000.0 / worst1 if worst1 else 0:.0f} ms) | worst frame: {worst_ms:.0f} ms")
        lines.append(f"1 s intervals with a gap > 40 ms: {over40} of {len(fps_rows)}")
        first, last = fps_rows[0], fps_rows[-1]
        lines.append(f"  first sample t={first[0]:.0f}s frame {first[1]} | last t={last[0]:.0f}s frame {last[1]}")
    else:
        lines.append("frames presented: 0 (the log does not reach [vk] fps)")
    lines.append(f"FATAL: {len(fatals)}")
    for ln in fatals[-3:]:
        lines.append("  " + ln[:160])
    if unim:
        total = sum(unim.values())
        lines.append(f"'unimplemented': {total} lines, {len(unim)} unique (3 samples):")
        for k in list(unim)[:3]:
            lines.append(f"  x{unim[k]} {k}")
    else:
        lines.append("'unimplemented': 0")
    if early_death:
        tail = [ln for ln in log[-6:] if ln.strip()]
        lines.append("last log lines:")
        lines += ["  " + ln[:160] for ln in tail]

    shots = []
    if os.path.isdir(frames_dir):
        shots = [os.path.join(frames_dir, f) for f in sorted(os.listdir(frames_dir))
                 if f.endswith(".png") and os.path.getmtime(os.path.join(frames_dir, f)) >= t0 - 2]
        # fix 5: every test keeps its screenshots in build/frames/<name>/ so they do not mix
        # with those of earlier runs (nothing is deleted, only this run's are moved).
        run_dir = os.path.join(frames_dir, label)
        os.makedirs(run_dir, exist_ok=True)
        shots = [shutil.move(p, os.path.join(run_dir, os.path.basename(p))) for p in shots]
    for path in shots[-a.fotos:]:
        s = shot_stats(path)
        if s is None:
            lines.append(f"shot {os.path.basename(path)}: (install pillow in tools/venv for statistics)")
        else:
            lines.append(f"captura {os.path.basename(path)}: no-negros {s[0]}, colores {s[1]}")
    if not shots:
        lines.append("shots: none new in build/frames/")

    print("\n".join(lines[:40]))
    return 2 if early_death else 0


if __name__ == "__main__":
    sys.exit(main())
