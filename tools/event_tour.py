#!/usr/bin/env python3
"""event_tour.py [map regex] [function regex] [--list] [--sheets] - starts the script events of every map and photographs them.

For each map: jumps to it (live order MAP), lists the functions of its scripts (EVTS) and starts the ones that look like events (EVT),
pressing A through the dialogues, with a screenshot every ~4 s (8 per event); the map is loaded again between events. An event started
out of its place in the story may do nothing, or fail for want of a character: what matters is what it draws. Records crashes, hangs,
black pictures, objects skipped for good and shaders that fail to translate. Output: <LIVE_DIR>/events/results.csv,
<map>_<n>_<k>.png (640x360) and one sheet per map. Uses the variables of live.py (LIVE_EXE / LIVE_DIR / LIVE_DATA) and continues
where it stopped: what is already in results.csv is not done again.
"""
import csv
import os
import re
import sys
import time

sys.path.insert(0, os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402
import map_tour  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

OUT = os.path.join(live.LIVE, "events")
NSHOT = 8
WANT = re.compile(r"(RunEvent|\bRun_?[A-Z]\w*|\brun_\w+|Event\w*$|_[Ee]vent|Evt\w*::(Run|Start|Main|Play|Begin|Event)\w*|Opening|Ending|[Dd]emo|"
                  r"Meet\w*|Appear\w*|Battle\w*|Break\w*|Open\w*$|First\w*$|Goal\w*|Win\w*|Lose\w*)")
# (a character's own callbacks - talk, find, search - need that character: they fail when started from outside)
SKIP = re.compile(r"__inline|\b[Ii]nit|DEBUG|[Dd]bg|helper::|\bexit|Exit|Release|Hide\w*$|Show\w*$|Refresh|Update|\bSet|\bset_|Entry\w*Collision|"
                  r"Disable|Enable|Clear|Reset|Camera\w*$|_talkCamera|Lighting|WaitInit|PlayerRestert|GameOver|StaffCredit|"
                  r"KNP|Knp|[Nn]pc|NPC|[Tt]alk|OnFind|Hariko|[Ff]ind|Enemy::|OnItem|Internal::")


def log_since(pos):
    with open(live.LOG, "rb") as f:
        f.seek(pos)
        return f.read().decode("utf-8", "replace")


def order(text, secs=60):
    """live orders, one after another; False as soon as one has no answer (each in slices, so that a dead game is noticed at once)"""
    for c in [x.strip() for x in text.split(";")]:
        wait = secs if not c.startswith("W ") else min(secs, 8 + int(c[2:]) / 1000.0)
        if live.send_one(c, wait, quiet=True) is None:
            return False
    return True


def start():
    live.do_stop()
    time.sleep(2)
    if live.do_start(0):
        return False
    end = time.time() + 120
    while time.time() < end and "[vk] t=" not in log_since(0)[-4000:]:
        time.sleep(1)
    for _ in range(20):  # (the title and "Continue": A until the saved map loads)
        if not order("B A 250; W 4000", 90):
            return False
        if "read map/field/" in log_since(0):
            return order("W 8000", 60)
    return False


def enter(m):
    pos = os.path.getsize(live.LOG)
    if live.send_one("MAP %s %s" % (m, map_tour.best_link(m)), 40, quiet=True) is None:
        return False
    end = time.time() + 75
    while time.time() < end:
        time.sleep(0.5)
        if not map_tour.alive():
            return False
        if "[map] entering %s" % m in log_since(pos):
            return order("W 9000", 60)
    return False


def functions(m):
    pos = os.path.getsize(live.LOG)
    if not order("EVTS; W 1500"):
        return None
    for _ in range(12):
        t = log_since(pos)
        if "[evts] end" in t:
            break
        if not order("W 1000"):
            return None
    t = log_since(pos)
    return [x for x in re.findall(r"\[evts\] (\S+)\(\)", t)]


def black(p):
    try:
        g = Image.open(p).convert("L").resize((64, 36))
        return sum(g.histogram()[:8]) / (64.0 * 36) > 0.97
    except Exception:
        return True


def setup(f, fs):
    """the function that puts an event's characters in place, if its namespace has one (W1G1::EvtBreakBridge::Init)"""
    ns, _, name = f.rpartition("::")
    for c in ("Init", "init", "InitEvent", "Setup", "init_event"):
        c = ns + "::" + c if ns else c
        if ns and c in fs:
            return c
    c = re.sub(r"(access|talk|run|Run)_", "init_", f)
    return c if c != f and c in fs else None


def event(m, n, f, first=None):
    pos = os.path.getsize(live.LOG)
    r = dict(map=m, n=n, event=f, state="ok", black=0)
    if first and not order("EVT %s; W 2500" % first, 12):
        r["state"] = "CRASH in " + first if not map_tour.alive() else "HANG in " + first
        open(os.path.join(OUT, "%s_%02d.txt" % (m, n)), "w", encoding="utf-8").write(f + "\n" + "\n".join(log_since(pos).splitlines()[-140:]))
        return r
    if not order("EVT %s; W 1500" % f, 12):
        r["state"] = "CRASH" if not map_tour.alive() else "HANG"
        open(os.path.join(OUT, "%s_%02d.txt" % (m, n)), "w", encoding="utf-8").write(f + "\n" + "\n".join(log_since(pos).splitlines()[-140:]))
        return r
    shots = []
    for k in range(NSHOT):
        if not order("W 1800; SHOT ev; B A 120; W 1700", 25):
            r["state"] = "CRASH" if not map_tour.alive() else "HANG"
            break
        src = os.path.join(live.LIVE, "ev.png")
        dst = os.path.join(OUT, "%s_%02d_%d.png" % (m, n, k))
        try:
            Image.open(src).convert("RGB").resize((640, 360), Image.LANCZOS).save(dst)
            os.remove(src)
            shots.append(dst)
        except Exception:
            pass
    t = log_since(pos)
    if "started" not in "".join(x for x in t.splitlines() if "[map] event" in x) and r["state"] == "ok":
        r["state"] = "did not start"
    r["black"] = sum(black(p) for p in shots)
    r["still"] = t.count("[skip] STILL")
    r["translate"] = t.count("translate failed") + t.count("GLSL compile failed")
    fps = [float(x) for x in re.findall(r"\[vk\] t=[\d.]+ frame \d+ ([\d.]+) fps", t)][2:]
    r["fps_min"] = "%.1f" % min(fps) if fps else ""
    if r["state"] in ("CRASH", "HANG"):
        open(os.path.join(OUT, "%s_%02d.txt" % (m, n)), "w", encoding="utf-8").write(f + "\n" + "\n".join(t.splitlines()[-140:]))
    return r


def sheet(m, rows):
    w, h = 320, 180
    rows = [r for r in rows if os.path.exists(os.path.join(OUT, "%s_%02d_0.png" % (m, int(r["n"]))))]
    if not rows:
        return
    im = Image.new("RGB", (w * NSHOT, (h + 14) * len(rows)))
    d = ImageDraw.Draw(im)
    for i, r in enumerate(rows):
        d.text((3, i * (h + 14) + 1), "%s  %s  %s" % (m, r["event"], r["state"]), fill=(255, 255, 0))
        for k in range(NSHOT):
            p = os.path.join(OUT, "%s_%02d_%d.png" % (m, int(r["n"]), k))
            if os.path.exists(p):
                im.paste(Image.open(p).resize((w, h)), (k * w, i * (h + 14) + 14))
    im.save(os.path.join(OUT, "sheet_%s.jpg" % m), quality=80)


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    rx = re.compile(a[0]) if a else None
    frx = re.compile(a[1]) if len(a) > 1 else None
    os.makedirs(OUT, exist_ok=True)
    res = os.path.join(OUT, "results.csv")
    cols = ["map", "n", "event", "state", "black", "still", "translate", "fps_min"]
    old = list(csv.DictReader(open(res, encoding="utf-8"))) if os.path.exists(res) else []
    done = {(r["map"], r["event"]) for r in old}
    maps = [m for m in sorted(os.listdir(map_tour.MAPS_DIR)) if not rx or rx.search(m)]
    if "--sheets" in sys.argv:
        for m in maps:
            sheet(m, [r for r in old if r["map"] == m])
        return 0
    f = open(res, "a", newline="", encoding="utf-8")
    wr = csv.DictWriter(f, cols, extrasaction="ignore")
    if not old:
        wr.writeheader()
    if not map_tour.alive() and not start():
        sys.exit("the game does not start")
    for m in maps:
        if not enter(m):
            print(m, "does not enter", flush=True)
            if not start():
                start()
            continue
        fs = functions(m)
        if fs is None:
            print(m, "no list", flush=True)
            start()
            continue
        sel = []
        for x in fs:
            if x not in sel and (frx.search(x) if frx else (WANT.search(x) and not SKIP.search(x))):
                sel.append(x)
        print("%s: %d functions, %d events" % (m, len(fs), len(sel)), flush=True)
        if "--list" in sys.argv:
            print("   " + " ".join(sel))
            continue
        rows = []
        fresh = True
        for n, x in enumerate(sel):
            if (m, x) in done:
                continue
            if not fresh and not enter(m):
                if not start() or not enter(m):
                    break
            r = event(m, n, x, setup(x, fs))
            fresh = False
            wr.writerow(r)
            f.flush()
            rows.append(r)
            print("   %-52s %s black %s fps %s" % (x, r["state"], r["black"], r.get("fps_min", "")), flush=True)
            if r["state"].startswith(("CRASH", "HANG")):
                if not start() or not enter(m):
                    break
                fresh = True
        sheet(m, rows)
    return 0


if __name__ == "__main__":
    sys.exit(main())
