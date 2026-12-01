#!/usr/bin/env python3
"""battle_tour.py [filter] [--all] [--sheets] — starts battles with the live order "BTL" and photographs them.

No filter: one per battle map of the game, plus all the bosses. For each battle: it enters the base map
(W1G2_Hill, which has enemies), "BTL <id>", waits and presses A, with a screenshot every ~9 s (6 per battle), and records
FPS, worst frame, skipped draws and crashes. Output: <LIVE_DIR>/battles/results.csv, <id>_N.png and contact sheets sheet_NN.png.
"""
import csv
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get("LIVE_TOOLS") or HERE)
import live  # noqa: E402
sys.path.insert(0, HERE)
import battles as tabla  # noqa: E402
import partners  # noqa: E402
from PIL import Image, ImageDraw  # noqa: E402
from compression import zstd  # noqa: E402

OUT_DIR = os.path.join(live.LIVE, "battles")
VK = re.compile(r"\[vk\] t=([\d.]+) frame (\d+) ([\d.]+) fps max (\d+)ms.*?\((\d+) draws, (\d+) skipped")
BOSSES = ["HBE", "HBW", "HBF", "HBI", "PEN", "GOM", "HPC", "TAP", "SCS", "STP", "LastBeast", "LastPicture", "SMOE", "Junken",
         "quiz_top", "force_hammer", "ac_lesson", "HBE_Dead1", "HBW_Tail", "HBF_Dead1", "HBI_Dead1", "PEN_Dead1", "GOM_Panel10",
         "HPC_Pinch", "HPC_Reverse", "TAP_Counter", "SCS_Scissors1", "SCS_Dead1", "STP_rematch", "SMOE_rev"]
BASE = os.environ.get("COMBATES_MAPA", "W1G2_Hill")
NSHOT = 6


def battle_ids(flt, every):
    t = tabla.battles()
    ids = [i for _, i, _ in t]
    if flt:
        return [i for i in ids if re.search(flt, i)]
    if every:
        return [i for g, i, _ in t if g != "Set"]
    seen, out = set(), []
    for g, i, r in t:
        m = next((x for x in r if x.startswith("Btl_")), None)
        if g != "Set" and m and m not in seen:
            seen.add(m)
            out.append(i)
    out += [i for g, i, _ in t if g != "Set" and "_BA_" in i and i not in out]
    return out + [j for j in BOSSES if j in ids]


MAPS_DIR = os.path.join(os.path.dirname(os.path.dirname(tabla.__file__)), "extracted", "romfs", "data", "map")


def battle_maps():
    """""Battle -> the game map where it lives (dispos_Npc): starting it from another area crashes if its objects are missing."""""
    if not os.path.isdir(MAPS_DIR):
        base = os.path.join(tabla.ROOT, "extracted", "romfs", "data", "map")
    else:
        base = MAPS_DIR
    out, by_area, counts = {}, {}, {}
    ids = {i for _, i, _ in TABLE}
    for m in sorted(os.listdir(base)):
        f = os.path.join(base, m, "dispos_Npc.elf.zst")
        if not os.path.exists(f):
            continue
        d = zstd.decompress(open(f, "rb").read())
        names = {s.decode() for s in re.findall(rb"[A-Za-z0-9_]{3,40}", d)}
        for s in names:
            out.setdefault(s, m)
        z, n = m.split("_")[0], len(names & ids)  # per area, the map with the most enemies
        if n > counts.get(z, 0) or z not in by_area:
            by_area[z], counts[z] = m, n
    return out, by_area


# the scripts of these areas expect a party member (without one they crash: not a port bug)
NEEDS_PARTNER = {"W2": ["P_BOME"], "W3C3": ["P_KNPP"], "W3C4": ["P_KNPP"], "W3G2": ["P_KNPP"], "W3G3": ["P_KNPP"], "W3C1": ["P_KNPP"]}


def zone_of(i, t):
    for g, j, r in t:
        if j == i:
            z = [x for x in [g] + r if re.fullmatch(r"W\d[A-Z]\d", x)]
            m = [re.search(r"W\d[A-Z]\d", x) for x in r]
            return (z + [x.group() for x in m if x] + [""])[0]
    return ""


def read_log(pos):
    with open(live.LOG, "rb") as f:
        f.seek(pos)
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
    time.sleep(48)
    for o in ("B A 250", "W 13000"):
        if live.send_one(o, 60, quiet=True) is None:
            return False
    return True


def order(t, secs=40):
    for c in [s.strip() for s in t.split(";")]:
        if live.send_one(c, secs, quiet=True) is None:
            return False
    return True


def visit(i):
    pos = os.path.getsize(live.LOG)
    map = (MAP_BY_ID.get(i) if len(i) > 5 else None) or MAP_BY_ZONE.get(zone_of(i, TABLE)) or BASE
    partners.set_members(next((v for k, v in NEEDS_PARTNER.items() if map.startswith(k)), []))
    if not order("MAP %s; W 9000; BTL %s; W 6000; SHOT q_%s_0" % (map, i, i)):
        return dict(state="CRASH" if not alive() else "HANG"), pos
    for k in range(1, NSHOT):
        if not order("B A 120; W 1500; B A 120; W 1500; B A 120; W 1500; B A 120; W 3500; SHOT q_%s_%d" % (i, k)):
            return dict(state="CRASH" if not alive() else "HANG"), pos
    txt = read_log(pos)
    rows = rows_without_shots(txt)
    r = dict(state="ok" if "battle %s with" % i in txt else "NO START")
    if len(rows) > 12:
        f = rows[10:]
        r["fps"] = "%.1f" % (sum(float(x[2]) for x in f) / len(f))
        r["worst_ms"] = max(int(x[3]) for x in f)
        r["draws"] = max(int(x[4]) for x in f)
        r["skipped"] = sum(int(x[5]) for x in f)
    r["skips"] = txt.count("[skip] STILL")
    r["translation"] = txt.count("translate failed") + txt.count("GLSL compile failed")
    return r, pos


def sheets(ids):
    w, h = 320, 180
    for k in range(0, len(ids), 5):
        sheet = Image.new("RGB", (w * NSHOT, (h + 14) * 5))
        dr = ImageDraw.Draw(sheet)
        for j, i in enumerate(ids[k:k + 5]):
            for n in range(NSHOT):
                p = os.path.join(OUT_DIR, "%s_%d.png" % (i, n))
                if os.path.exists(p):
                    sheet.paste(Image.open(p).convert("RGB").resize((w, h)), (n * w, j * (h + 14) + 14))
            dr.text((3, j * (h + 14) + 1), i, fill=(255, 255, 0))
        sheet.save(os.path.join(OUT_DIR, "hoja_%02d.png" % (k // 5)))


def main():
    flt = next((a for a in sys.argv[1:] if not a.startswith("--")), "")
    os.makedirs(OUT_DIR, exist_ok=True)
    ids = battle_ids(flt, "--all" in sys.argv)
    global MAP_BY_ID, MAP_BY_ZONE, TABLE
    TABLE = tabla.battles()
    MAP_BY_ID, MAP_BY_ZONE = battle_maps()
    if "--maps" in sys.argv:
        for i in ids:
            print(i, (MAP_BY_ID.get(i) if len(i) > 5 else None) or "(%s)" % (MAP_BY_ZONE.get(zone_of(i, TABLE)) or BASE))
        return 0
    if "--list" in sys.argv or "--lista" in sys.argv:
        print(len(ids), " ".join(ids))
        return 0
    if "--sheets" in sys.argv:
        return sheets([i for i in ids if os.path.exists(os.path.join(OUT_DIR, i + "_0.png"))])
    res = os.path.join(OUT_DIR, "results.csv")
    new_file = not os.path.exists(res)
    f = open(res, "a", newline="", encoding="utf-8")
    fields = ["battle", "state", "fps", "worst_ms", "draws", "skipped", "skips", "translation"]
    wr = csv.DictWriter(f, fields, extrasaction="ignore")
    if new_file:
        wr.writeheader()
    if not alive() and not boot():
        sys.exit("does not start")
    for n, i in enumerate(ids):
        try:
            r, pos = visit(i)
        except Exception as e:
            r, pos = dict(state="ERROR %s" % e), 0
        r["battle"] = i
        wr.writerow(r)
        f.flush()
        print("%3d/%d %-22s %s" % (n + 1, len(ids), i, " ".join("%s=%s" % (k, r[k]) for k in fields[1:] if k in r)), flush=True)
        for k in range(NSHOT):
            src = os.path.join(live.LIVE, "q_%s_%d.png" % (i, k))
            if os.path.exists(src):
                os.replace(src, os.path.join(OUT_DIR, "%s_%d.png" % (i, k)))
        if r["state"] not in ("ok",):
            try:
                open(os.path.join(OUT_DIR, "crash_%s.txt" % i), "w", encoding="utf-8").write("\n".join(read_log(pos).splitlines()[-160:]))
            except OSError:
                pass
            if not boot() and not boot():
                break
    sheets([i for i in ids if os.path.exists(os.path.join(OUT_DIR, i + "_0.png"))])
    return 0


if __name__ == "__main__":
    sys.exit(main())
