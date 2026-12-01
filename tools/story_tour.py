#!/usr/bin/env python3
"""story_tour.py [row regex] — the story tour with the game's own preparations.

Every STORY row is a story point of Paper Mario: The Origami King, driven by the game's own
mechanisms, never by a recorded script:
  - SETUP <id>: the developers' preparation of data_setup_param.elf (hle/map_jump.c): HP, confetti,
    coins, items and companion of that point of the story;
  - GS <var> <value>: the phase variables of the story (the previous worlds are put at their max;
    LIVE_FASES=<json file> {"row": phase} overrides the phase of a row id, for second passes with
    neighboring phases);
  - MAP <map> <link>: the map and its entry link, to fire the story scene on entry;
  - then one MAP *x,y,z per BShape of the map that looks like a scene or battle, and the debug
    links of the map (build_s/datos_hist/enlaces_debug.txt).
After EVERY map jump (link or *x,y,z) it waits for the load to really end (like map_tour.visit:
"[map] entering" seen, over 4 s, and 2 s in a row without new "[fs] read" lines; top 60 s, over
the top with a black photo = LOAD and on). Only then the first photo. Then it watches the scene
up to 60 s (link) or 40 s (area): A every 1.5 s (movies are watched whole: "[movie] open" in the
log holds A until the video stops), a photo every 3 s, and it ends early once 4 consecutive photos
are nearly equal (mean diff < 1.5 over 255 in 160x90) and the screen is not black. When a battle
starts (reads of btl_map_ / script/wld/btl in the log) it watches it 20 s and leaves with a MAP
jump to the normal link. The black check ignores the HUD (only the central strip of the image).
Results: <LIVE_DIR>/story/results.csv, ONE LINE PER ENTRY (row + enlace/area/debug), state
ok/CRASH/HANG/BLACK/LOAD/NO ENTER, seconds, mean fps, worst frame, skipped draws, failed
translations; the log tail (160 lines) in a txt if it falls; ONE CONTACT SHEET PER STORY ROW with
the area name under each photo. It resumes where it stopped (what is already in results.csv is not
repeated) and opens the game again if it dies.

Uses live.py's variables (LIVE_EXE / LIVE_DIR / LIVE_DATA, EOWRECOMP_FPS): a copy of the game of
its own, with its own saved game. Only its own processes: closes them with live.py stop (by pid,
after checking the command line).
"""
import csv
import json
import os
import re
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get("LIVE_TOOLS") or HERE)
from compression import zstd  # noqa: E402
import live  # noqa: E402
import map_objects  # noqa: E402
import map_tour  # noqa: E402
from PIL import Image, ImageChops, ImageDraw  # noqa: E402

OUT = os.path.join(live.LIVE, "story")
VK = re.compile(r"\[vk\] t=([\d.]+) frame (\d+) ([\d.]+) fps max (\d+)ms.*?\((\d+) draws, (\d+) skipped")
WANT_BS = re.compile(r"Evt|Event|Battle|Boss|Opening|Demo|Party|Susuki|Altar|DigPoint|SunFlavor|NearTower|NearStage|Statue|Find[A-Z]|Meet|Kanoke|Quiz|Kuribo")
SKIP_BS = re.compile(r"BGM|Save|Hide|Invite|Cafe|Manhole|Sign|Lock|Correct|Board|Door|Alarm|Stay|StopArea|Wait|Stand")
MAXF = {"W1": 19, "W2": 22, "W3": 17, "W4": 8, "W5": 8, "W6": 8}  # last phase value used in the tour
# Rows whose SETUP companion overflows the party (partyMemberName has 4 slots and every SETUP
# adds its companion without removing the previous ones; in a real playthrough it never happens):
# visited ALONE, one row per fresh game opening, and marked (a) test artifact in the report.
FINAL_FRESH = {"W1_12", "W4_09"}
DEBUG_FILE = os.environ.get("LIVE_DEBUG_ENLACES") or os.path.join(live.ROOT, "build_s", "datos_hist", "enlaces_debug.txt")
FASES_FILE = os.environ.get("LIVE_FASES")


def S(id, w, p, prep, map, link=""):
    return dict(id=id, world=w, phase=p, prep=prep, map=map, link=link)


# The story in order: (row, world, phase, preparation, map, link).
# W1/W2 phases are the named ones of the scripts; W3-W6 are numbers (the scripts only compare
# numbers), swept in story order; the photos of the tour tell which ones really fire a scene.
STORY = [
    S("W0_01", "W1", 0, "GAMESTART", "W0C1_MainHall"),
    S("W0_02", "W1", 0, "W0C1_Peachcastle", "W0C1_BasementWay"),
    S("W0_03", "W1", 0, "W0C1_Peachcastle", "W0C1_HelpOlivia"),
    S("W0_04", "W1", 0, "W0C1_Peachcastle_with_KPAO", "W0C1_CastleGate"),
    S("W0_05", "W1", 0, "W0C1_Peachcastle_with_KPAO", "W0C2_VolcanoCastle", "Enter_Debug"),
    S("W0_06", "W1", 0, "W0C1_Peachcastle_with_KPAO", "W0C2_VolcanoCastle", "Enter_Debug1"),
    S("W0_07", "W1", 0, "W0C1_Peachcastle_with_KPAO", "W0C2_VolcanoCastle", "entryEvent_Debug"),
    S("W0_08", "W1", 0, "W0C1_Peachcastle_with_KPAO", "W0C2_VolcanoCastle", "entryEvent_Debug1"),
    S("W1_01", "W1", 1, "W1C1", "W1C1_WakeUp"),
    S("W1_02", "W1", 1, "W1C1_Mountain", "W1C1_WakeUp"),
    S("W1_03", "W1", 2, "W1C1_Mountain", "W1C1_CampSite"),
    S("W1_04", "W1", 3, "W1G1_KinokoTown", "W1G1_KinokoTown"),
    S("W1_05", "W1", 4, "W1G1_KinokoTown", "W1G1_KinokoTown"),
    S("W1_06", "W1", 5, "W1G1_KinokoTown", "W1G1_KinokoTown"),
    S("W1_07", "W1", 6, "W1C2", "W1C2_BasementFirst"),
    S("W1_08", "W1", 6, "W1C2_Waterway", "W1C2_BasementFirst"),
    S("W1_09", "W1", 7, "W1C2_Waterway", "W1C2_TurnValve"),
    S("W1_10", "W1", 8, "W1G1_KinokoTown", "W1G1_KinokoTown"),
    S("W1_11", "W1", 9, "W1G1_KinokoTown", "W1G1_KinokoTown"),
    S("W1_12", "W1", 10, "W1G2_Hill", "W1G2_Hill", "DebugEntry_FromW1C3"),
    S("W1_13", "W1", 11, "W1G3", "W1G3_Observatory", "DebugEntry_Init"),
    S("W1_14", "W1", 11, "W1G3_Observatory", "W1G3_Observatory"),
    S("W1_15", "W1", 12, "W1G3_Observatory", "W1G3_Observatory"),
    S("W1_16", "W1", 13, "W1G3_Observatory_AfterIronBoots", "W1G3_Observatory"),
    S("W1_17", "W1", 14, "W1C3", "W1C3_BigTurtle"),
    S("W1_18", "W1", 14, "W1C3_Cave", "W1C3_BigTurtle"),
    S("W1_19", "W1", 15, "W1C3_Cave", "W1C3_PushRock"),
    S("W1_20", "W1", 16, "W1C3_Cave2", "W1C3_RollingTurtle"),
    S("W1_21", "W1", 17, "W1G3_Observatory_AfterCave", "W1G3_Observatory"),
    S("W1_22", "W1", 17, "W1C3_BossArea", "W1C3_BossArea"),
    S("W1_23", "W1", 18, "W1C4_TenbouTower", "W1C4_FirstFloor"),
    S("W1_24", "W1", 18, "W1C4_TenbouTower_AfterHole", "W1C4_ThirdFloor"),
    S("W1_25", "W1", 19, "W1C4_BossArea", "W1C4_BossArea"),
    S("W1_26", "W1", 19, "W1G3_Observatory_AfterTower", "W1G3_Observatory", "DebugEntry_FromW1C4"),
    S("W2_01", "W2", 1, "W2G1_MomijiMountain", "W2G1_MomijiMountain"),
    S("W2_02", "W2", 2, "W2G1_MomijiMountain", "W2G1_MomijiMountain"),
    S("W2_03", "W2", 3, "W2G1_MomijiMountain", "W2G1_MomijiMountain"),
    S("W2_04", "W2", 4, "W2G1_MomijiMountain", "W2G1_MomijiMountain"),
    S("W2_05", "W2", 5, "W2C1", "W2C1_IgaguriValley"),
    S("W2_06", "W2", 5, "W2C1_IgaguriValley", "W2C1_IgaguriValley"),
    S("W2_07", "W2", 6, "W2C1_IgaguriValley", "W2C1_IgaguriValley"),
    S("W2_08", "W2", 7, "W2C1_IgaguriValley", "W2C1_IgaguriValley"),
    S("W2_09", "W2", 8, "W2C2_WaterCave", "W2C2_EntranceDragon"),
    S("W2_10", "W2", 9, "W2C2_WaterCave", "W2C2_PanelGetA"),
    S("W2_11", "W2", 10, "W2C2_WaterCave", "W2C2_CryDragon"),
    S("W2_12", "W2", 10, "W2C2_BossArea", "W2C2_BossArea"),
    S("W2_13", "W2", 11, "W2C3_DownRiver", "W2C3_DownRiver"),
    S("W2_14", "W2", 12, "W2G2_CastlePark", "W2G2_CastlePark"),
    S("W2_15", "W2", 13, "W2G2_CastlePark", "W2G2_CastlePark"),
    S("W2_16", "W2", 14, "W2G2_CastlePark", "W2G2_CastlePark"),
    S("W2_17", "W2", 17, "W2C4_Ninjyayashiki", "W2C4_EntranceWay"),
    S("W2_18", "W2", 18, "W2C4_Ninjyayashiki", "W2C4_EntranceWay"),
    S("W2_19", "W2", 16, "W2C4_Ninjyayashiki_In", "W2C4_HangingScroll"),
    S("W2_20", "W2", 16, "W2C4_Ninjyayashiki_AfterBomb", "W2C4_TeaHouse"),
    S("W2_21", "W2", 15, "W2C5_Gekijyou", "W2C5_EntranceGate"),
    S("W2_22", "W2", 19, "W2C5_Gekijyou", "W2C5_EntranceGate"),
    S("W2_23", "W2", 20, "W2C5_Gekijyou", "W2C5_FirstTheater", "DebugEnter"),
    S("W2_24", "W2", 21, "W2C5_BossArea", "W2C5_FourthTheater"),
    S("W2_25", "W2", 22, "W2G2_CastlePark_AfterBomb", "W2G2_CastlePark"),
    S("W3_01", "W3", 0, "W3G1_Wilderness", "W3G1_Canyon"),
    S("W3_02", "W3", 1, "W3G1_Wilderness", "W3G1_Canyon"),
    S("W3_03", "W3", 2, "W3G1_Wilderness", "W3G1_Canyon"),
    S("W3_04", "W3", 3, "W3G1_Wilderness", "W3G1_Canyon"),
    S("W3_05", "W3", 4, "W3G1_Ninjyayashiki_NoOrivia", "W3G1_Canyon"),
    S("W3_06", "W3", 5, "W3G1_Wilderness_AfterBomb", "W3G1_Canyon"),
    S("W3_07", "W3", 6, "W3C1_Tunnel", "W3C1_Tunnel"),
    S("W3_08", "W3", 7, "W3C1_Tunnel", "W3C1_TunnelExit"),
    S("W3_09", "W3", 8, "W3C2_Hideaway", "W3C1_FindOlivia"),
    S("W3_10", "W3", 9, "W3C2_Hideaway", "W3C1_RoomA"),
    S("W3_11", "W3", 10, "W3G2_Desert", "W3G2_Desert"),
    S("W3_12", "W3", 11, "W3G2_Desert", "W3G2_Desert"),
    S("W3_13", "W3", 12, "W3G2_Desert", "W3G2_Desert"),
    S("W3_14", "W3", 13, "W3G2_Desert", "W3G2_DesertRuin"),
    S("W3_15", "W3", 14, "W3G3_Oasis", "W3G3_Oasis"),
    S("W3_16", "W3", 15, "W3G3_Oasis", "W3G3_HotelLobby"),
    S("W3_17", "W3", 16, "W3C3", "W3C3_EntranceWay"),
    S("W3_18", "W3", 16, "W3C3_Firecave", "W3C3_EntranceWay"),
    S("W3_19", "W3", 17, "W3C3_Firecave_In", "W3C3_FireJump"),
    S("W3_20", "W3", 17, "W3C3_BossArea", "W3C3_BossArea", "DebugEntryForAfterBossBattle"),
    S("W3_21", "W3", 17, "W3C4_Ruin", "W3C4_EntranceWay", "Debug"),
    S("W3_22", "W3", 17, "W3C4_Ruin", "W3C4_TwoKinopio", "Debug"),
    S("W3_23", "W3", 17, "W3C4_BossArea", "W3C4_DiscoHall", "DebugEntryForAfterBossBattle"),
    S("W3_24", "W3", 17, "W3C4_RuinCleared", "W3C4_Outside"),
    S("W4_01", "W4", 0, "W4G1_Ocean", "W4G1_Ocean"),
    S("W4_02", "W4", 1, "W4G1_Ocean", "W4G1_Ship"),
    S("W4_03", "W4", 2, "W4G1_Ocean", "W4G1_DokuroFirst"),
    S("W4_04", "W4", 3, "W4G1_Ocean_PP", "W4G1_DokuroIsland"),
    S("W4_05", "W4", 4, "W4C1_PeachShip", "W4C1_ShipDeck"),
    S("W4_06", "W4", 5, "W4C2_IceMountain", "W4C2_IceEntrance"),
    S("W4_07", "W4", 6, "W4C2_BossArea", "W4C2_BossArea"),
    S("W4_08", "W4", 7, "W4C3_OrbTower", "W4C3_OrbTower"),
    S("W4_09", "W4", 8, "W4C3_BossArea", "W4C3_BossArea", "Return_ReleaseTape_Debug"),
    S("W4_10", "W4", 8, "W4G2_OrbIsland", "W4G2_OrbIsland"),
    S("W5_01", "W5", 0, "W5G1_SkySpa", "W5G1_SpaEntrance", "Debug_Event_W5C1"),
    S("W5_02", "W5", 1, "W5G1_SkySpa", "W5G1_SkySpa", "Debug_Event_W5C2"),
    S("W5_03", "W5", 2, "W5G1_BossArea", "W5G1_SpaRoom"),
    S("W5_04", "W5", 3, "W5C2_Jungle", "W5C2_BigTreeFirst"),
    S("W5_05", "W5", 4, "W5C1_Quiz", "W5C1_SteamFirst"),
    S("W5_06", "W5", 5, "W5C1_Quiz_KPJ", "W5C1_RaceQuiz"),
    S("W5_07", "W5", 6, "W5C1_Quiz_Clear", "W5C1_SecretSpa"),
    S("W5_08", "W5", 7, "W5C3_KoopaCastle_KMK", "W5C3_MainHall"),
    S("W5_09", "W5", 8, "W5C3_KoopaCastle", "W5C3_ThroneRoom"),
    S("W5_10", "W5", 8, "W5C3_BossArea", "W5C3_ThroneRoom"),
    S("W6_01", "W6", 0, "W6C1_Volcano", "W6C1_Volcano", "Debug"),
    S("W6_02", "W6", 1, "W6C1_Volcano2", "W6C1_Volcano"),
    S("W6_03", "W6", 2, "W6C1_Volcano3", "W6C1_Volcano"),
    S("W6_04", "W6", 3, "W6C1_Volcano4", "W6C1_Volcano"),
    S("W6_05", "W6", 4, "W6C2_OrigamiCastle", "W6C2_CastleGate"),
    S("W6_06", "W6", 5, "W6C2_OrigamiCastle_Lug", "W6C2_MainHall"),
    S("W6_07", "W6", 6, "W6C2_OrigamiCastle_KPAO", "W6C2_GrowRoom", "Debug_Enter_GrowRoom"),
    S("W6_08", "W6", 7, "W6C2_BossArea", "W6C2_LastBossArea"),
    S("W6_09", "W6", 8, "W6C2_BossArea", "W6C2_ThroneRoom", "DebugEnter_BattleAfter"),
    S("W6_10", "W6", 8, "W6C2_BossArea", "W6C2_ThroneRoom", "DebugEnter_HelpPeach"),
    S("END_01", "W6", 8, "W6C2_BossArea", "W1G1_KinokoTownEnding", "EndingDebug"),
    S("END_02", "W6", 8, "W6C2_BossArea", "W1G1_KinokoTownEndingAfterCredits", "EndingDebug"),
    S("END_03", "W6", 8, "W6C2_BossArea", "W1G1_KartRoadEndCredits", "StaffcreditDebug"),
] + [S("LAB_%02d" % (k + 1), "W1", 19, p, "W1G1_BattleLab") for k, p in enumerate(
    ["LAB_EARTHGOD", "LAB_COLORED_PENCIL", "LAB_WATERGOD", "LAB_RUBBER_BAND", "LAB_FIREGOD",
     "LAB_HOLE_PUNCH", "LAB_ICEGOD", "LAB_TAPE_BASE", "LAB_KK", "LAB_JUNKEN", "LAB_SCISSORS",
     "LAB_STAPLER", "LAB_HARIKO_GESSO", "LAB_HARIKO_SAMBO", "LAB_HARIKO_MET", "LAB_HARIKO_KURB",
     "LAB_HARIKO_BUCKET", "LAB_HARIKO_THEATER1F", "LAB_HARIKO_THEATER2F", "LAB_HARIKO_THEATER3F"])]


def vars_for(row):
    """the phase variables: the previous worlds at their max, this world at its phase."""
    vs = []
    for x, mx in sorted(MAXF.items()):
        if int(x[1]) < int(row["world"][1]):
            vs.append(("GS_%s_Phase" % x, mx))
    vs.append(("GS_%s_Phase" % row["world"], row["phase"]))
    return vs


def log_since(pos):
    with open(live.LOG, "rb") as f:
        f.seek(pos)
        return f.read().decode("utf-8", "replace")


def order(text, secs=60):
    """live orders, one after another; False as soon as one has no answer."""
    for c in [x.strip() for x in text.split(";")]:
        if not c:
            continue
        wait = secs if not c.startswith("W ") else min(secs, 8 + int(c[2:]) / 1000.0)
        if live.send_one(c, wait, quiet=True) is None:
            return False
    return True


def alive():
    return live.my_pid() in live.game_pids()


def start():
    """open the game and load the saved map (A until it is running); 3 tries."""
    for _ in range(3):
        live.do_stop()
        time.sleep(3)
        if live.do_start(0) != 0:
            continue  # the exe died on launch (dll mismatch, gpu...): try again
        end = time.time() + 120
        while time.time() < end and "[vk] t=" not in log_since(0)[-4000:]:
            time.sleep(1)
        bien = False
        for _ in range(20):
            if not order("B A 250; W 4000", 90):
                break
            if "read map/field/" in log_since(0):
                bien = True
                break
        if bien and order("W 8000", 60):
            return True
    return False


def dark(p):
    """black screen ignoring the HUD: only the central strip of the image (x 10-90%, y 20-80%)."""
    try:
        im = Image.open(p).convert("L")
        w, h = im.size
        g = im.crop((w // 10, h // 5, w - w // 10, h - h // 5)).resize((64, 36))
        return sum(g.histogram()[:8]) / (64.0 * 36) > 0.97
    except Exception:
        return True


def parecidos(a, b):
    """mean difference of two photos (0-255) in 160x90; < 1.5 = nearly equal."""
    try:
        x = Image.open(a).convert("L").resize((160, 90))
        y = Image.open(b).convert("L").resize((160, 90))
        h = ImageChops.difference(x, y).histogram()
        return sum(v * n for v, n in enumerate(h)) / (160.0 * 90.0)
    except Exception:
        return 255.0


def shapes(map):
    """BShapes of the map that look like a scene or battle (name, x, y, z)."""
    folder = os.path.join(map_objects.MAPS, map)
    if not os.path.isdir(folder):
        return []
    seen, out = set(), []
    for f in sorted(os.listdir(folder)):
        if not f.startswith("dispos_") or "Sobj" in f or "Aobj" in f or "Effect" in f:
            continue
        _, dat, rel = map_objects.open_zst(os.path.join(folder, f))
        for o in sorted(rel):
            if rel[o] != map:
                continue
            q, names = o + 8, []
            while q in rel and len(names) < 3 and rel[q] != map:
                names.append(rel[q])
                q += 8
            if not names:
                continue
            name = names[0]
            if name in seen or SKIP_BS.search(name) or not WANT_BS.search(name):
                continue
            v = map_objects.struct.unpack_from("<9f", dat, q) if map_objects.struct and q + 36 <= len(dat) else ()
            if len(v) < 3 or any(abs(x) > 1e5 for x in v[:3]):
                continue
            seen.add(name)
            out.append((name, v[0], v[1], v[2]))
    return out


def debug_links(map):
    if not os.path.exists(DEBUG_FILE):
        return []
    for ln in open(DEBUG_FILE, encoding="utf-8", errors="replace"):
        p = ln.split()
        if p and p[0] == map:
            return p[1].split("|")
    return []


def shot(row, eidx, k):
    order("SHOT st", 12)
    src = os.path.join(live.LIVE, "st.png")
    dst = os.path.join(OUT, "%s_%02d_%d.png" % (row, eidx, k))
    try:
        Image.open(src).convert("RGB").resize((640, 360), Image.LANCZOS).save(dst)
        os.remove(src)
        return dst
    except Exception:
        return None


def movie_on(pos, past):
    """a movie opened since pos without the video stopping after it? (movies are watched whole)"""
    t = log_since(pos)
    opens = [m.start() for m in re.finditer(r"\[movie\] open ", t)]
    if len(opens) <= past:
        return False
    return "[movie] decoder video stopped" not in t[opens[-1]:]


def wait_load(m, pos):
    """after a jump: entering seen, over 4 s, and 2 s in a row without new [fs] reads (top 60 s)."""
    end = time.time() + 60
    entered, n_last, last = None, -1, 0.0
    while time.time() < end:
        time.sleep(0.5)
        txt = log_since(pos)
        if "FATAL" in txt or not alive():
            return "CRASH"
        if entered is None:
            if "[map] entering %s" % m in txt:
                entered, n_last, last = time.time(), txt.count("[fs] read"), time.time()
            continue
        if time.time() - entered < 4:
            continue
        n = txt.count("[fs] read")
        if n != n_last:
            n_last, last = n, time.time()
        elif time.time() - last > 2:
            return "ok"
    return "LOAD"


def watch(row, eidx, pos, tmax, m0):
    """watch the scene: A every 1.5 s, photo every 3 s; ends early when 4 consecutive photos are
    nearly equal and the screen is not black; a battle (btl_map_/script/wld/btl reads) is watched
    20 s and then left with a MAP jump by the caller. Returns (state, photos, battle)."""
    shots, btl_at = [], None
    end = time.time() + tmax
    k = 0
    while time.time() < end:
        if movie_on(pos, m0):
            if not order("W 3000", 20):
                return ("HANG" if alive() else "CRASH"), shots, btl_at is not None
            continue
        if not order("B A 150; W 1350; B A 150; W 1350", 25):
            return ("HANG" if alive() else "CRASH"), shots, btl_at is not None
        p = shot(row, eidx, k)
        if p:
            shots.append(p)
            k += 1
        txt = log_since(pos)
        if "FATAL" in txt or not alive():
            return "CRASH", shots, btl_at is not None
        if btl_at is None and ("btl_map_" in txt or "script/wld/btl" in txt):
            btl_at = time.time()  # a battle started: watch it 20 s and then leave
            end = min(end, btl_at + 20)
        if btl_at is not None and time.time() - btl_at >= 20:
            break
        if len(shots) >= 4 and btl_at is None and not dark(shots[-1]):
            if all(parecidos(shots[-i], shots[-i - 1]) < 1.5 for i in (1, 2, 3)):
                break
    return "ok", shots, btl_at is not None


def enter_map(m, link, pos):
    """MAP + the load wait; returns the state."""
    if link is None:
        link = map_tour.best_link(m)
    if not order("MAP %s %s" % (m, link), 40):
        return "CRASH" if not alive() else "HANG"
    return wait_load(m, pos)


def metrics(pos, shots):
    """fps/worst/skipped/translations of the entry's log window."""
    txt = log_since(pos)
    r = dict(fps="", worst_ms="", skipped="", failed_translations="")
    rows = [VK.search(ln).groups() for ln in txt.splitlines() if VK.search(ln)]
    if rows:
        r["fps"] = "%.1f" % (sum(float(g[2]) for g in rows) / len(rows))
        r["worst_ms"] = max(int(g[3]) for g in rows)
        r["skipped"] = sum(int(g[5]) for g in rows)
    r["failed_translations"] = txt.count("translate failed") + txt.count("GLSL compile failed")
    return r


def enlaces_evento(map):
    """Event_ links of the map that are alive: their function (+0x90 of maplink) exists in the map's scripts."""
    corto = map.split("_")[0]
    d = zstd.decompress(open(os.path.join(map_tour.MAPS_DIR, map, "maplink.elf.zst"), "rb").read())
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

    ev = []
    for o in range(0, sec[data][5] - 0xAF, 0xB0):
        if cad(o) == map and cad(o + 8).startswith("Event_"):
            ev.append((cad(o + 8), cad(o + 0x90)))
    texto = b""
    base = os.path.join(live.ROOT, "extracted", "romfs", "script", "wld", "fld", "map", corto)
    if os.path.isdir(base):
        for raiz, _dirs, fichs in os.walk(base):
            for fich in fichs:
                if fich.endswith(".bin.zst"):
                    texto += zstd.decompress(open(os.path.join(raiz, fich), "rb").read())
    alive = []
    for lid, fn in ev:
        pelado = fn.rsplit("::", 1)[1] if "::" in fn else fn
        if not fn or fn.encode() in texto or (len(pelado) > 6 and pelado.encode() in texto):
            alive.append(lid)
    dead = [lid for lid, fn in ev if lid not in alive]
    if dead:
        print("Event_ links without a script (skipped): %s" % dead, flush=True)
    return alive


def row_visit(r, wr, retry=False):
    """all the entries of a row; one csv line per entry (row + enlace/area/debug)."""
    t0 = time.time()

    def fila(eidx, entry, state, shots, pos, area=""):
        e = dict(row=r["id"], prep=r["prep"], phase=r["phase"], map=r["map"], eidx=eidx, entry=entry,
                 area=area, state=state, secs="%.0f" % (time.time() - t0), **metrics(pos, shots))
        wr.writerow(e)
        print("  %s" % json_fila(e), flush=True)
        return e

    # 0) the preparation and the phases
    pos = os.path.getsize(live.LOG)
    if not order("SETUP %s; W 800; %s; W 400" % (r["prep"], "; ".join("GS %s %d" % v for v in vars_for(r))), 30):
        fila(0, "enlace", "CRASH" if not alive() else "HANG", [], pos)
        crash(r, pos)
        return "CRASH"
    # 1) the story entry link
    eidx = 0
    state_row = "ok"
    enlace = r["link"] or map_tour.best_link(r["map"])
    st = enter_map(r["map"], r["link"] or None, pos)
    if st != "ok":
        fila(eidx, "enlace " + enlace, st, [], pos)
        crash(r, pos)
        if st not in ("CRASH", "HANG") or not start():
            return st  # the row's other entries (areas, debug, Event_) still deserve a visit
    pe = os.path.getsize(live.LOG)
    st, shots, battle = watch(r["id"], eidx, pe, 60, log_since(pos).count("[movie] open "))
    fila(eidx, "enlace " + enlace, st, shots, pe)
    if st in ("CRASH", "HANG"):
        crash(r, pe)
        if not start():  # the row's other entries (areas, debug, Event_) still deserve a visit
            return st
    elif st == "LOAD" or (shots and dark(shots[-1])):
        state_row = "BLACK"
    else:
        state_row = "ok"
    # 2) one entry per scene/battle BShape
    for name, x, y, z in shapes(r["map"]):
        eidx += 1
        st = enter_map(r["map"], "*%.1f,%.1f,%.1f,0" % (x, y, z), pos)
        if st != "ok":
            fila(eidx, "area " + name, st, [], pos)
            if st in ("CRASH", "HANG"):
                crash(r, pos)
                return st
            continue
        pa = os.path.getsize(live.LOG)
        st, shots, battle = watch(r["id"], eidx, pa, 40, log_since(pos).count("[movie] open "))
        fila(eidx, "area " + name, st, shots, pa, area=name)
        if st in ("CRASH", "HANG"):
            crash(r, pa)
            return st
        if battle:
            st = enter_map(r["map"], None, pa)  # leave the battle with a jump to the normal link
            fila(eidx, "area %s SALIR" % name, st, [], pa, area=name)
            if st in ("CRASH", "HANG"):
                crash(r, pa)
                return st
    # 3) the map's debug links
    for d in debug_links(r["map"]):
        eidx += 1
        st = enter_map(r["map"], d, pos)
        if st != "ok":
            fila(eidx, "debug " + d, st, [], pos)
            if st in ("CRASH", "HANG"):
                crash(r, pos)
                return st
            continue
        pd = os.path.getsize(live.LOG)
        st, shots, battle = watch(r["id"], eidx, pd, 40, log_since(pos).count("[movie] open "))
        fila(eidx, "debug " + d, st, shots, pd, area=d)
        if st in ("CRASH", "HANG"):
            crash(r, pd)
            return st
    # 4) the map's story-arrival links (Event_*): the story entries of this map, only if alive
    for lid in enlaces_evento(r["map"]):
        if lid == enlace:
            continue
        eidx += 1
        st = enter_map(r["map"], lid, pos)
        if st != "ok":
            fila(eidx, "event " + lid, st, [], pos)
            if st in ("CRASH", "HANG"):
                crash(r, pos)
                return st
            continue
        pv = os.path.getsize(live.LOG)
        st, shots, battle = watch(r["id"], eidx, pv, 40, log_since(pos).count("[movie] open "))
        fila(eidx, "event " + lid, st, shots, pv, area=lid)
        if st in ("CRASH", "HANG"):
            crash(r, pv)
            return st
        if battle:
            st = enter_map(r["map"], None, pv)  # leave the battle with a jump to the normal link
            fila(eidx, "event %s SALIR" % lid, st, [], pv, area=lid)
            if st in ("CRASH", "HANG"):
                crash(r, pv)
                return st
    # one retry with a fresh game if the row's own scene never showed anything
    if state_row == "BLACK":
        if retry:
            return "BLACK"
        if start():
            fila(eidx + 1, "reinicio", "NO RESTART", [], pos)
            crash(r, pos)
            return "NO RESTART"
        return row_visit(r, wr, retry=True)
    return "ok"


def json_fila(e):
    return " ".join("%s=%s" % (k, v) for k, v in e.items())


def crash(r, pos):
    open(os.path.join(OUT, "caida_%s.txt" % r["id"]), "w", encoding="utf-8").write(
        json_fila(r) + "\n\n" + "\n".join(log_since(pos).splitlines()[-160:]))


def sheet(row, entradas):
    """contact sheet of ONE story row: the entries' photos with the area name under each."""
    w, h, cols = 320, 180, 4
    cells = []
    for e in entradas:  # up to 3 photos per entry: first, middle, last
        fotos = [int(f.rsplit("_", 1)[1].split(".")[0]) for f in os.listdir(OUT)
                 if f.startswith("%s_%02d_" % (row, int(e["eidx"]))) and f.endswith(".png")]
        if fotos:
            pick = fotos if len(fotos) <= 3 else [fotos[0], fotos[len(fotos) // 2], fotos[-1]]
            cells += [(e, k) for k in pick]
    if not cells:
        return
    rows = (len(cells) + cols - 1) // cols
    im = Image.new("RGB", (w * cols, (h + 16) * rows))
    d = ImageDraw.Draw(im)
    for i, (e, k) in enumerate(cells):
        x, y = (i % cols) * w, (i // cols) * (h + 16)
        p = os.path.join(OUT, "%s_%02d_%d.png" % (row, int(e["eidx"]), k))
        if os.path.exists(p):
            im.paste(Image.open(p).resize((w, h)), (x, y))
        d.text((x + 3, y + h + 2), "%s %s%s" % (e["entry"][:52], e["state"], " fps " + e["fps"] if e["fps"] else ""), fill=(255, 255, 0))
    im.save(os.path.join(OUT, "sheet_%s.jpg" % row), quality=80)


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    rx = re.compile(a[0]) if a else None
    os.makedirs(OUT, exist_ok=True)
    res = os.path.join(OUT, "results.csv")
    cols = ["row", "prep", "phase", "map", "eidx", "entry", "area", "state", "secs", "fps", "worst_ms", "skipped", "failed_translations"]
    hecho = set()
    fin = os.path.join(OUT, "done.txt")  # one "row state" line per row visited, by this and past runs
    if os.path.exists(fin):
        ultimo = {}
        for ln in open(fin, encoding="utf-8"):
            p = ln.split()
            if len(p) == 2:
                ultimo[p[0]] = p[1]
        hecho = {k for k, v in ultimo.items() if v == "ok"}  # only clean rows are skipped
    elif os.path.exists(res):
        # no done.txt (old run): a row counts as done only if every entry line was ok
        todas = list(csv.DictReader(open(res, encoding="utf-8")))
        hecho = {r["row"] for r in todas if r["state"] == "ok"} - \
                {r["row"] for r in todas if r["state"] != "ok"}
    fases = {}
    if FASES_FILE and os.path.exists(FASES_FILE):
        fases = json.load(open(FASES_FILE, encoding="utf-8"))
    todo = []
    for r in STORY:
        if rx and not rx.search(r["id"]):
            continue
        if r["id"] in hecho:
            continue
        if r["id"] in fases:  # second pass with a neighboring phase: a new row id, new csv lines
            r = dict(r, phase=int(fases[r["id"]]), id="%s_f%d" % (r["id"], fases[r["id"]]))
        todo.append(r)
    print("story_tour: %d rows pending of %d" % (len(todo), len(STORY)), flush=True)
    f = open(res, "a", newline="", encoding="utf-8")
    wr = csv.DictWriter(f, cols, extrasaction="ignore")
    if f.tell() == 0:
        wr.writeheader()
    if not start():
        print("the game does not open; nothing done", flush=True)
        return 1
    desde = 0  # ok rows since the last fresh opening
    for k, r in enumerate(todo):
        if r["id"] in FINAL_FRESH:  # one row per fresh opening: the companions of the rows before
            if not start():         # it fill the party and partyMemberName has 4 slots
                print("the game does not reopen; stopped at %s" % r["id"], flush=True)
                break
        try:
            st = row_visit(r, wr)
        except Exception as e:
            st = "HANG %s" % e
        print("%d/%d %s %s" % (k + 1, len(todo), r["id"], st), flush=True)
        f.flush()
        with open(fin, "a", encoding="utf-8") as fd:
            fd.write("%s %s\n" % (r["id"], st.split()[0] if st else "ok"))
        desde = desde + 1 if st == "ok" else 0
        if desde >= 3 and k + 1 < len(todo):  # reopen every 3 ok rows: each SETUP adds a companion
            desde = 0                          # and partyMemberName has 4 slots
            if not start():
                print("the game does not reopen; stopped at %s" % r["id"], flush=True)
                break
        if "CRASH" in st or "HANG" in st or "RESTART" in st:
            desde = 0
            if not start():
                print("the game does not reopen; stopped at %s" % r["id"], flush=True)
                break
    f.close()
    live.do_stop()
    # one contact sheet per story row: the last csv line per entry, with the entry's photos
    entradas = {}
    for e in csv.DictReader(open(res, encoding="utf-8")):
        entradas.setdefault(e["row"], {})[e["entry"]] = e
    for row, by_name in entradas.items():
        try:
            sheet(row, sorted(by_name.values(), key=lambda e: int(e["eidx"])))
        except Exception:
            pass
    print("done: %s" % res, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
