#!/usr/bin/env python3
"""map_tour.py [filter] [from] — visits EVERY map of the game with the live order "MAP" (runtime/hle/map_jump.c).

For each map in extracted/romfs/data/map it enters through its first link (maplink.elf), waits for it to load, lets 6 s pass,
takes a screenshot and records: load time (s), FPS, worst frame, skipped draws, shaders that fail, memory and crashes.
If the game crashes or does not answer, it saves the log tail, opens it again and goes on with the next map.
Output: <LIVE_DIR>/tour/results.csv, <map>.png and contact sheets sheet_NN.png (4x4, each map's name).
Uses live.py's variables (LIVE_EXE / LIVE_DIR / LIVE_DATA): a copy of the game of its own, with a saved game.
"""
import csv
import os
import re
import struct
import sys
import time
from compression import zstd

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get("LIVE_TOOLS") or HERE)
import live  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402

MAPS_DIR = os.path.join(live.ROOT, "extracted", "romfs", "data", "map")
TOUR_DIR = os.path.join(live.LIVE, "tour")
VK = re.compile(r"\[vk\] t=([\d.]+) frame (\d+) ([\d.]+) fps max (\d+)ms.*?\((\d+) draws, (\d+) skipped")


def links(map):
    """Link ids of a map (0xB0 records: map, id, target map, target id, type...)."""
    d = zstd.decompress(open(os.path.join(MAPS_DIR, map, "maplink.elf.zst"), "rb").read())
    shoff, = struct.unpack_from("<Q", d, 0x28)
    esz, num, stri = struct.unpack_from("<HHH", d, 0x3A)
    sec = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * esz) for i in range(num)]
    name_of = lambda o: d[sec[stri][4] + o:d.index(b"\0", sec[stri][4] + o)].decode()
    data = next(i for i, s in enumerate(sec) if name_of(s[0]) == ".data")
    simb = next(s for s in sec if s[1] == 2)
    sym = [struct.unpack_from("<IBBHQQ", d, simb[4] + k * 24) for k in range(simb[5] // 24)]
    rel = {}
    for s in sec:
        if s[1] == 4 and s[7] == data:
            for k in range(s[5] // 24):
                off, info, add = struct.unpack_from("<QQq", d, s[4] + k * 24)
                y = sym[info >> 32]
                rel[off] = sec[y[3]][4] + y[4] + add if y[3] < len(sec) else 0

    def cad(o):
        p = rel.get(o)
        if not p:
            return ""
        return d[p:d.index(b"\0", p)].decode("utf-8", "replace")

    out = []
    for o in range(0, sec[data][5] - 0xAF, 0xB0):
        if cad(o) == map and cad(o + 8):
            out.append((cad(o + 8), cad(o + 0x20), cad(o + 0x10)))  # id, type, target
    return out


def best_link(map):
    e = links(map)
    bero = [x for x in e if x[0].startswith("Bero")] or [x for x in e if x[2]] or e
    return bero[0][0] if bero else ""


def read_log(since):
    with open(live.LOG, "rb") as f:
        f.seek(since)
        return f.read().decode("utf-8", "replace")


def rows_without_shots(txt):
    """[vk] rows (one per second) minus the ones with a screenshot beside them: saving the PNG costs the game up to 0.7 s."""
    out, shots = [], []
    for ln in txt.splitlines():
        m = VK.search(ln)
        if m:
            out.append(m.groups())
        elif ln.startswith("[vk] saved"):
            shots.append(len(out))
    bad = {k for n in shots for k in (n - 1, n)}
    return [g for k, g in enumerate(out) if k not in bad]


def alive():
    return live.my_pid() in live.game_pids()


def boot():
    live.do_stop()
    time.sleep(3)
    if live.do_start(0):
        return False
    time.sleep(24)
    for o in ("W 4000", "B A 250", "W 12000"):
        if live.send_one(o, 60, quiet=True) is None:
            return False
    return True


def visit(map):
    link = best_link(map)
    pos = os.path.getsize(live.LOG)
    t0 = time.time()
    if live.send_one("MAP %s %s" % (map, link), 30, quiet=True) is None:
        return dict(state="NO REPLY", link=link), pos
    entered = load = None
    while time.time() - t0 < 75:
        time.sleep(0.5)
        txt = read_log(pos)
        if "FATAL" in txt or not alive():
            return dict(state="CRASH", link=link), pos
        if entered is None:
            if "[map] entering %s" % map in txt:
                entered, last, n_last = time.time(), time.time(), 0
            continue
        n = txt.count("[fs] read")
        if n != n_last:
            n_last, last = n, time.time()
        if time.time() - last > 3 and time.time() - entered > 4:
            load = last - entered
            break
    if entered is None:
        return dict(state="NO ENTER", link=link), pos
    for o in ("W 6000", "SHOT r_" + map):
        if live.send_one(o, 40, quiet=True) is None:
            return dict(state="CRASH" if not alive() else "HANG", link=link), pos
    txt = read_log(pos)
    rows = rows_without_shots(txt)[-5:]
    r = dict(state="ok" if load is not None else "endless load", link=link, load="%.1f" % (load or -1))
    if rows:
        r["fps"] = "%.1f" % (sum(float(f[2]) for f in rows) / len(rows))
        r["worst_ms"] = max(int(f[3]) for f in rows)
        r["draws"] = sum(int(f[4]) for f in rows) // len(rows)
        r["skipped"] = sum(int(f[5]) for f in rows)
    r["skips"] = txt.count("[skip] STILL")
    r["translation"] = txt.count("translate failed") + txt.count("GLSL compile failed")
    r["loaded"] = "yes" if "read map/field/%s" % map in txt or "read map/%s" % map in txt else "no"
    m = re.findall(r"\[mem\].*?rss ([\d.]+)", txt)
    r["rss"] = m[-1] if m else ""
    return r, pos


def sheets(lista):
    w, h, cols, rows = 320, 180, 4, 4
    for k in range(0, len(lista), cols * rows):
        sheet = Image.new("RGB", (w * cols, (h + 14) * rows))
        dr = ImageDraw.Draw(sheet)
        for i, m in enumerate(lista[k:k + cols * rows]):
            p = os.path.join(TOUR_DIR, m + ".png")
            x, y = (i % cols) * w, (i // cols) * (h + 14)
            if os.path.exists(p):
                sheet.paste(Image.open(p).convert("RGB").resize((w, h)), (x, y + 14))
            dr.text((x + 3, y + 1), m, fill=(255, 255, 0))
        sheet.save(os.path.join(TOUR_DIR, "hoja_%02d.png" % (k // (cols * rows))))


def main():
    flt = re.compile(sys.argv[1]) if len(sys.argv) > 1 else None
    since = sys.argv[2] if len(sys.argv) > 2 else ""
    os.makedirs(TOUR_DIR, exist_ok=True)
    maps = [m for m in sorted(os.listdir(MAPS_DIR)) if (not flt or flt.search(m)) and m >= since]
    if "--sheets" in sys.argv:
        return sheets([m for m in sorted(os.listdir(MAPS_DIR)) if os.path.exists(os.path.join(TOUR_DIR, m + ".png"))])
    fields = ["map", "state", "link", "loaded", "load", "fps", "worst_ms", "draws", "skipped", "skips", "translation", "rss"]
    res = os.path.join(TOUR_DIR, "results.csv")
    nuevo = not os.path.exists(res)
    f = open(res, "a", newline="", encoding="utf-8")
    wr = csv.DictWriter(f, fields, extrasaction="ignore")
    if nuevo:
        wr.writeheader()
    if not alive() and not boot():
        sys.exit("does not start")
    for i, m in enumerate(maps):
        try:
            r, pos = visit(m)
        except Exception as e:
            r, pos = dict(state="ERROR %s" % e), 0
        r["map"] = m
        wr.writerow(r)
        f.flush()
        print("%3d/%d %-26s %s" % (i + 1, len(maps), m, " ".join("%s=%s" % (k, r[k]) for k in fields[1:] if k in r)), flush=True)
        src = os.path.join(live.LIVE, "r_%s.png" % m)
        if os.path.exists(src):
            os.replace(src, os.path.join(TOUR_DIR, m + ".png"))
        if r["state"] in ("CRASH", "NO REPLY", "HANG", "NO ENTER") or r["state"].startswith("ERROR"):
            try:
                open(os.path.join(TOUR_DIR, "caida_%s.txt" % m), "w", encoding="utf-8").write("\n".join(read_log(pos).splitlines()[-160:]))
            except OSError:
                pass
            if not boot():
                print("does not start again", flush=True)
                if not boot():
                    break
    sheets([m for m in maps if os.path.exists(os.path.join(TOUR_DIR, m + ".png"))])
    return 0


if __name__ == "__main__":
    sys.exit(main())
