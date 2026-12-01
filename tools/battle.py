#!/usr/bin/env python3
"""battle.py [from] — plays alone, without vision, from the basement save block to the forest (M6 test).

Needs the game open with live.py and the save from build/partida_m6 (save/save_0). Steps (from = 0..2):
  0  title -> Continue -> spiral staircase -> door -> wall -> encounter with Peach (fixed orders)
  1  dialogues (press A only when it sees the star), first ring battle (2 waves) and more dialogues
  2  streamer movie and forest load (W1C1_LostForest): wait 60 more s and end OK
It looks at the 640x360 screenshot by colours: yellow star of the dialogue, "Ring Moves" panel, "Actions" menu.
Exits with 0 if it reaches the forest with the game alive; with 1 if it crashes or gets stuck (saves build/live/auto.png).
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402
from PIL import Image  # noqa: E402

P0 = [
    "W 6000; B A 250; W 9000",
    "S -100 0 1200; SH -100 30; W 2800; SH 0 0; W 2500; S -100 0 1700; W 200; SH -100 40; W 1200; SH -30 100; W 900; SH 0 0; W 300",
    "SH 100 20; W 6500; SH 60 -80; W 1300; SH -100 -30; W 2500; SH 30 95; W 1800; SH 100 30; W 4500; SH 60 -80; W 1400; "
    "SH -100 -30; W 2500; SH 30 95; W 1800; SH 100 30; W 4500; SH 100 10; W 1500; SH 60 -80; W 1600; SH -100 -20; W 3000; "
    "SH -100 30; W 2500; SH 0 0; W 400; S 0 100 420; W 200; S -100 0 400; W 400",
    "B A 250; W 9000; SH 80 -70; W 1500; SH 100 -20; W 2500; SH 0 0; W 300; S 0 -100 450; W 200; S 100 0 750; W 200; S 0 100 700; W 6000",
]


def order(txt):
    for c in [x.strip() for x in txt.split(";") if x.strip()]:
        if live.send_one(c, 90, quiet=True) is None:
            print(f"no reply to '{c}': the game died or does not answer")
            sys.exit(1)


def screenshot():
    p = os.path.join(live.LIVE, "auto.png")
    order("SHOT auto")
    for _ in range(20):
        try:
            return Image.open(p).convert("RGB")
        except Exception:
            time.sleep(0.1)
    sys.exit("no screenshot")


def star(im):
    """Is the yellow "press A" star of a speech bubble there? (a ~18x18 very yellow box)"""
    px, best = im.load(), 0
    for y in range(90, 342, 4):
        for x in range(120, 622, 4):
            k = 0
            for yy in range(y, y + 18, 3):
                for xx in range(x, x + 18, 3):
                    if yy < 360 and xx < 640:
                        r, g, b = px[xx, yy]
                        if r > 240 and 165 < g < 225 and b < 100:
                            k += 1
            if k > best:
                best = k
                if best >= 11 and light_background(px, x, y):
                    return True
    return False


def light_background(px, x, y):
    """The star sits in the corner of a speech bubble: above-left of it there is light and grey paper (folded ones too)."""
    n = t = 0
    for dx in range(16, 72, 4):
        for dy in (-34, -26, -18, -10, -4):
            if x - dx >= 0 and y + dy >= 0:
                t += 1
                r, g, b = px[x - dx, y + dy]
                if min(r, g, b) > 165 and max(r, g, b) - min(r, g, b) < 32:
                    n += 1
    return t and n >= 0.55 * t


def rings_panel(im):
    px = im.load()
    blanco = sum(1 for x in range(512, 632, 6) for y in range(66, 74, 2) if min(px[x, y]) > 215)
    naranja = sum(1 for y in range(68, 112, 4) if px[500, y][0] > 220 and 150 < px[500, y][1] < 215 and px[500, y][2] < 120)
    return blanco > 50 and naranja > 6


def actions_menu(im):
    """White "Actions" panel with the blue "!" icon and the green-blue "Weapons | Items" bar."""
    px = im.load()
    blanco = sum(1 for x in range(16, 160, 8) for y in (42, 60, 85) if min(px[x, y]) > 205)
    barra = sum(1 for x in range(14, 166, 4) for y in (98, 109)
                if px[x, y][0] < 90 and 95 < px[x, y][1] < 165 and 100 < px[x, y][2] < 175)
    return blanco > 25 and barra > 25


def enemy_labels(im):
    """How many red enemy labels are there on the right (the ones the attack is going to hit)."""
    px = im.load()
    n, dentro = 0, False
    for y in range(140, 246):
        rojo = sum(1 for x in range(540, 600, 4) if px[x, y][0] > 130 and px[x, y][1] < 70 and px[x, y][2] < 90) >= 8
        if rojo and not dentro:
            n += 1
        dentro = rojo
    return n


def log():
    try:
        return open(live.LOG, errors="replace").read()
    except OSError:
        return ""


def alive():
    return live.my_pid() in live.game_pids()


def main():
    start_step = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    if start_step == 0:
        for p in P0:
            order(p)
        print("step 0 done (encounter)", flush=True)
    reached = False
    stage, t0, idle_since, nudge_since = 0, time.time(), time.time(), 0.0
    while time.time() - t0 < 1500:
        if "read map/field/W1C1_LostForest" in log() or "read data/map/W1C1_LostForest" in log():
            reached = True
            break
        im = screenshot()
        if star(im):
            order("B A 150; W 900")
            idle_since = time.time()
        elif rings_panel(im):
            idle_since = time.time()
            if stage in (0, 2):      # pick the 3rd ring (stage 2 + panel = the row failed: retry)
                order("W 400; S 100 0 120; W 300; S 100 0 120; W 300; B A 120; W 1500")
                stage = 1
            elif stage == 1:         # turn 3 to the left and confirm
                order("W 300; S -100 0 150; W 450; S -100 0 150; W 450; S -100 0 150; W 450; B A 150; W 3000")
                stage = 2
            else:                    # 2nd wave: inner ring, 3 to the left
                order("B A 120; W 600; S -100 0 150; W 450; S -100 0 150; W 450; S -100 0 150; W 450; B A 150; W 3000")
                stage = 4
            print("rings, stage", stage, flush=True)
        elif actions_menu(im):
            idle_since = time.time()
            if stage <= 2:           # boots
                order("B A 200; W 2000; B A 200; W 3000; B A 120; W 600; B A 120; W 600; B A 120; W 600; B A 120; W 5000")
                stage = 3
            else:                    # hammer: back to the menu, pick it and look for the turn that marks all four
                order("B B 200; W 900; S 0 -100 150; W 700")
                for _ in range(6):
                    if enemy_labels(screenshot()) >= 4:
                        break
                    order("S 100 0 150; W 800")
                order("B A 200; W 1500; B A 200; W 2600; BH A; W 700; BU A; W 5000")
                stage = 5
            print("attack, stage", stage, flush=True)
        else:
            time.sleep(0.6)
            if time.time() - max(idle_since, nudge_since) > 10:  # Yes/No question or odd speech bubble: an A now and then
                order("B A 150; W 600")
                nudge_since = time.time()
            if time.time() - idle_since > 280:
                print("almost 5 minutes without dialogue or turn: check build/live/auto.png")
                return 1
        if not alive():
            print("the game crashed; check the end of", live.LOG)
            return 1
    if not reached:
        print("25 minutes and not in the forest yet: check build/live/auto.png")
        return 1
    for _ in range(12):
        time.sleep(5)
        if not alive():
            print("the game crashed while loading the forest; check the end of", live.LOG)
            return 1
    order("SHOT auto_forest")
    print("OK: forest loaded and the game is still alive; check build/live/auto_forest.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
