#!/usr/bin/env python3
"""timing.py <out.csv> [scenario ...] — how long does each event take, IN GAME TIME?

Measures against the game's own clock (sys::Time) read from its memory every ~1 ms — never
against the PC clock: T = *(main+0x184a020) is a heap pointer, the u64 at T+0x48 counts ticks
of the base clock, 320320 ticks per unit, 59.94 units per second (2.0 units per frame at 30 FPS,
1.0 at 60). Every scenario runs 3 times and the CSV row is the median in seconds (columns
scenario,seconds); the three runs and any extra values (heights, positions) go to stdout.

Memory scenarios (jump, hammer, turn, transition) are exact to the sample (~1 ms).
Screenshot scenarios (dialog, menu_*, battle_*) sample captures of the game window every
~0.3-0.5 s: their resolution is one capture, fine for events of a second or more.

The game must already be open at the FPS under test, in the field (the scenarios MAP themselves
as setup), using live.py's LIVE_* variables (LIVE_TOOLS / LIVE_DIR / LIVE_DATA). Close it with
live.py stop.

  timing.py --list                 every scenario name and what it measures
  timing.py out.csv jump transition  only those (without names: all of them)

Events are detected from the samples (a change of position/state between two samples happened
at the game time of the newer sample); durations are therefore quantized to the frame grid of
the FPS under test — one frame of 30 (33 ms) of difference between two FPS is normal.
"""
import argparse
import ctypes as C
import ctypes.wintypes as W
import os
import statistics
import struct
import sys
import threading
import time

sys.path.insert(0, os.environ.get("LIVE_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import live  # noqa: E402

MAIN = 0x7000000000
T_PTR = MAIN + 0x184A020          # sys::Time (heap pointer), runtime clock table
TICKS = 320320.0                  # ticks per unit; a unit is 1/59.94 s
UPP = 59.94
PLAYER = MAIN + 0x183F300         # pointer to the player object; x,y,z at +0x260

SEND_LOCK = threading.Lock()   # orders and SHOTs share the live counter: never two senders at once

K = C.WinDLL("kernel32", use_last_error=True)
K.OpenProcess.restype = W.HANDLE
_HP = None


def send_order(text, timeout=30):
    with SEND_LOCK:
        return live.send_one(text, timeout, quiet=True)


def _open():
    global _HP
    if _HP is None:
        pid = live.my_pid()
        _HP = K.OpenProcess(0x0410, False, pid) if pid else None
        if not _HP:
            sys.exit("cannot open the game's memory (pid %s): is it open? (live.py start)" % pid)
    return _HP


def read(a, n):
    buf = C.create_string_buffer(n)
    got = C.c_size_t()
    if K.ReadProcessMemory(_open(), C.c_void_p(a), buf, n, C.byref(got)):
        return buf.raw
    return None


def u64(a):
    b = read(a, 8)
    return struct.unpack("<Q", b)[0] if b else 0


def units():
    """game units (1/59.94 s) right now, from the game's clock; None while it is not up"""
    t = u64(T_PTR)
    if not t:
        return None
    return u64(t + 0x48) / TICKS


def _pos_of(pobj):
    b = read(pobj + 0x260, 12) if pobj else None
    return struct.unpack("<3f", b) if b else None


def pos():
    p = u64(PLAYER)
    return _pos_of(p)


# ---------------------------------------------------------------- samples (memory) -----------
class Sampler:
    """polls the game every ~1 ms (PC time) while the scenario plays; rows are
    (pc_t, units, pos, extra). extra = optional callable returning a value per sample."""

    def __init__(self, extra=None):
        self.extra = extra
        self.rows = []
        self.done = False

    def _thread(self):
        while not self.done:
            try:
                u = units()
                p = pos()
                e = self.extra() if self.extra else None
                if u is not None:
                    self.rows.append((time.perf_counter(), u, p, e))
            except Exception:
                pass
            time.sleep(0.001)

    def start(self):
        self.h = threading.Thread(target=self._thread)
        self.h.start()

    def stop(self):
        self.done = True
        self.h.join()


# ---------------------------------------------------------------- samples (shots) ------------
def take_shot(name):
    """one capture: deletes the png first so the file is known-fresh; None if it never came"""
    png = os.path.join(live.LIVE, name + ".png")
    if os.path.exists(png):
        os.remove(png)
    if send_order("SHOT " + name, 8) is None:
        return None
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < 2.0:
        if os.path.exists(png) and os.path.getsize(png) > 0:
            return png
        time.sleep(0.015)
    return None


class PixelSampler:
    """captures screenshots while the scenario plays; rows are (pc_t, units, metrics) with
    metrics = {"lum": mean brightness of the frame} + whatever extra(im, px) returns."""

    def __init__(self, extra=None):
        self.extra = extra
        self.rows = []
        self.done = False

    def _thread(self):
        from PIL import Image
        while not self.done:
            try:
                png = take_shot("sample")
                if not png:
                    continue
                im = Image.open(png).convert("L")
                px = im.load()
                lum = sum(px[x, y] for x in range(0, 640, 16) for y in range(0, 360, 16)) / (40 * 23)
                m = {"lum": lum}
                if self.extra:
                    m.update(self.extra(im, px))
                u = units()
                if u is not None:
                    self.rows.append((time.perf_counter(), u, m))
            except Exception:
                time.sleep(0.05)

    def start(self):
        self.h = threading.Thread(target=self._thread)
        self.h.start()

    def stop(self):
        self.done = True
        self.h.join()


# ---------------------------------------------------------------- scenario helpers -----------
def first_index(rows, cond, from_index=0):
    """first index i >= from_index whose rows[i] satisfies cond; None if there is none"""
    for i in range(from_index, len(rows)):
        try:
            if cond(rows[i]):
                return i
        except Exception:
            pass
    return None


def seg(rows, i, j):
    """seconds between sample i and j, in game time"""
    return (rows[j][1] - rows[i][1]) / UPP


class Aux:
    """what a scenario may use: orders, samples, position, plus whatever it read on its own"""

    def __init__(self):
        self.m = None   # last Sampler / PixelSampler
        self.t0 = None  # pc time when sample() started (the orders go out after seconds in)

    def order(self, text, timeout=60):
        for c in [x.strip() for x in text.split(";") if x.strip()]:
            if send_order(c, timeout) is None:
                raise RuntimeError("no reply to " + c)

    def sample(self, s, orders="", extra=None, after=0.15, tail=1.2, pix=False):
        """samples for at least s seconds; sends orders (split by ;) after seconds in; keeps
        sampling tail seconds after the last order's done; pix=True samples screenshots
        (extra(im, px) -> dict) instead of memory positions"""
        self.m = PixelSampler(extra) if pix else Sampler(extra)
        self.t0 = time.perf_counter()
        self.m.start()
        time.sleep(after)
        for c in [x.strip() for x in orders.split(";") if x.strip()]:
            if send_order(c, max(5, s)) is None:
                self.m.stop()
                raise RuntimeError("no reply to " + c)
        rest = max(self.t0 + s, time.perf_counter() + tail) - time.perf_counter()
        if rest > 0:
            time.sleep(rest)
        self.m.stop()
        return self.m.rows


SCENARIOS = {}


def scenario(name, help_text):
    def put(f):
        SCENARIOS[name] = (help_text, f)
        return f
    return put


def run(name, f, a, reps=3, **kw):
    vals, notes = [], []
    for k in range(reps):
        try:
            r = f(a, **kw)
        except RuntimeError as e:
            print("%s: rep %d failed: %s" % (name, k, e))
            return None
        if r is None:
            print("%s: rep %d: event not found" % (name, k))
            return None
        vals.append(r[0])
        notes.append(r[1])
        time.sleep(0.4)
    med = statistics.median(vals)
    print("%-22s %s  median %.4f s   %s" % (
        name, " ".join("%.4f" % v for v in vals), med, notes[0] or ""))
    return med, notes[0]


# ---------------------------------------------------------------- memory scenarios -----------
@scenario("jump", "a jump (B A 250): air time from the takeoff frame to the landing frame, and its height")
def s_jump(a):
    f = a.sample(2.0, "B A 250")
    y0 = f[0][2][1]
    air_i = first_index(f, lambda r: r[2] and r[2][1] > y0 + 0.05)
    if air_i is None:
        return None
    air_f = first_index(f, lambda r: r[2] and r[2][1] < y0 + 0.05, air_i + 1)
    if air_f is None:
        return None
    height = max(r[2][1] for r in f[air_i:air_f]) - y0
    return seg(f, air_i, air_f), "height %.2f" % height


@scenario("hammer", "hammer swing (B B 150): from B until Mario walks again with the stick held")
def s_hammer(a):
    f = a.sample(3.0, "B B 150; SH 0 100", tail=1.2)
    base = f[0][2]
    mv = first_index(f, lambda r: r[2] and (abs(r[2][0] - base[0]) + abs(r[2][2] - base[2])) > 0.05)
    if mv is None or mv < 2:
        return None
    return seg(f, 0, mv), ""


@scenario("turn", "about-face: walk east 0.8 s to face east, then a west burst; lean = from the x drift until the x settles (1 ms position polling)")
def s_turn(a):
    a.order("SH -100 0; W 800; SH 0 0; W 250")  # face west (east may be blocked)
    thread = Sampler()
    thread.start()
    time.sleep(0.35)
    a.order("S 100 0 400")
    time.sleep(2.0)
    thread.stop()
    f = [r for r in thread.rows if r[2]]
    if len(f) < 400:
        return None
    xmin = min(r[2][0] for r in f[0:300])   # the first 0.35 s: still, facing west
    begin = first_index(f, lambda r: r[2][0] > xmin + 0.02, 300)
    if begin is None:
        return None
    end = None
    for k in range(begin + 2, len(f)):   # the fast walk step (~0.005 units/ms) ends the lean
        if abs(f[k][2][0] - f[k - 1][2][0]) > 0.003:
            end = k
            break
    if end is None:
        end = len(f) - 1
    return seg(f, begin, end), "lean x %+.2f" % (f[end][2][0] - xmin)


@scenario("transition", "map link: MAP to the forest, then walk west into the link; from the position reset (loading) until Mario walks again")
def s_transition(a, mapa="W1C1_CampSite"):
    a.order("MAP %s; W 4000" % mapa)
    p = pos()
    if not p or (abs(p[0]) < 0.01 and abs(p[2]) < 0.01):
        raise RuntimeError("MAP %s did not put Mario in the field" % mapa)
    f = a.sample(5.0, "SH -100 0", tail=1.5)
    zero = first_index(f, lambda r: r[2] and abs(r[2][0]) < 0.01 and abs(r[2][2]) < 0.01)
    if zero is None:
        return None
    mv = first_index(f, lambda r: r[2] and abs(r[2][0]) > 0.01 and abs(r[2][2]) > 0.01, zero + 1)
    if mv is None:
        return None
    arrived = f[mv][2]
    walking = first_index(f, lambda r: r[2] and abs(r[2][0] - arrived[0]) + abs(r[2][2] - arrived[2]) > 0.05, mv + 1)
    if walking is None:
        return None
    time.sleep(2.0)   # he keeps walking; settle before the next rep
    return seg(f, zero, walking), "reset->arrive %.3f, arrive->walk %.3f" % (
        seg(f, zero, mv), seg(f, mv, walking))


# ---------------------------------------------------------------- shot scenarios -------------
def _band(px, x0=60, x1=580, y0=258, y1=330):
    """mean brightness of the bottom band (where dialogs show)"""
    n = t = 0
    for x in range(x0, x1, 12):
        for y in range(y0, y1, 6):
            n += 1
            t += px[x, y]
    return t / n


def _panel(px):
    """mean brightness of the top-left area where the pause menu's panel shows"""
    n = t = 0
    for x in range(250, 390, 8):
        for y in range(80, 270, 8):
            n += 1
            t += px[x, y]
    return t / n


def _btl(im, px):
    """battle.py's detectors over the capture"""
    import battle
    return {"star": 1 if battle.star(im) else 0,
            "rings": 1 if battle.rings_panel(im) else 0,
            "actions": 1 if battle.actions_menu(im) else 0}


def _extra_band(im, px):
    return {"band": _band(px)}


def _extra_panel(im, px):
    return {"panel": _panel(px)}


def _pre_base(a, extra, s=0.5):
    """sample with no orders; returns the mean of the tracked value (the TRUE pre-action base)"""
    m = PixelSampler(extra)
    m.start()
    time.sleep(s)
    m.stop()
    rows = m.rows
    vals = [r[2][list(r[2])[0]] for r in rows if r[2]]
    return (sum(vals) / len(vals)) if vals else None


@scenario("dialog", "dialog: X (Ask Olivia) opens the hint dialog; from the press until the text stops typing")
def s_dialog(a):
    base = _pre_base(a, _extra_band)
    f = a.sample(7.0, "B X 200", tail=2.0, pix=True, extra=_extra_band)
    if len(f) < 3:
        return None
    opened = first_index(f, lambda r: r[2]["band"] < base - 12)   # the dark dialog box appears
    if opened is None:
        return None
    still = first_index(f, lambda r: abs(r[2]["band"] - f[opened][2]["band"]) < 4.0, opened + 1)
    if still is None:
        still = len(f) - 1
    a.order("B A 200; W 400; B A 200; W 400; B A 200")   # close the dialog for the next rep
    return seg(f, opened, still), "band %.0f -> typing -> %.0f" % (base, f[still][2]["band"])


def _menu_open(a):
    """press PLUS until the panel rises; returns (sample, base, up) or None"""
    for _ in range(3):
        base = _pre_base(a, _extra_panel, 0.35)
        if base is None:
            return None
        f = a.sample(2.2, "B PLUS 250", tail=0.6, pix=True, extra=_extra_panel)
        if len(f) < 2:
            return None
        up = first_index(f, lambda r: r[2]["panel"] > base + 10)
        if up is not None:
            return f, base, up
        a.order("B PLUS 250; W 700; W 1200")   # close the menu (it opened) and try again
    return None


@scenario("menu_open", "field menu: from PLUS until the menu panel is up (then closes it again)")
def s_menu_open(a):
    r = _menu_open(a)
    if r is None:
        return None
    f, base, up = r
    a.order("B PLUS 250; W 700; W 2000")   # close it and settle for the next rep
    return seg(f, 1, up), "panel %.0f -> %.0f" % (base, f[up][2]["panel"])


@scenario("menu_page", "field menu: open, R flips the sheet; from R until the panel shows the new sheet")
def s_menu_page(a):
    r = _menu_open(a)
    if r is None:
        return None
    f = i_r = None
    best = biggest = None
    for _try in range(2):   # R may be ignored right after the menu opens
        a.order("W 1500")   # the sheet is settled; now the R flip
        f = a.sample(3.5, "B R 250", tail=1.2, pix=True, extra=_extra_panel)
        if len(f) < 3:
            return None
        i_r = first_index(f, lambda r2: r2[0] - a.t0 >= 0.15)
        if i_r is None:
            return None
        best, biggest = None, 0.0
        for k in range(i_r + 1, len(f)):
            d = abs(f[k][2]["panel"] - f[i_r][2]["panel"])
            if d > biggest:
                best, biggest = k, d
        if biggest >= 8:
            break
        a.order("W 1200")
    a.order("B PLUS 250; W 700; W 2000")
    if best is None or biggest < 8:
        return None
    return seg(f, i_r - 1, best), "panel change %.0f" % biggest


@scenario("menu_close", "field menu: open first, then from PLUS until the panel is gone")
def s_menu_close(a):
    a.order("B PLUS 250; W 2200")
    f = a.sample(3.5, "B PLUS 250", tail=1.0, pix=True, extra=_extra_panel)
    if len(f) < 3:
        return None
    base = f[0][2]["panel"]   # first sample right after the close press: panel still up
    gone = first_index(f, lambda r: r[2]["panel"] < base - 10, 1)
    if gone is None:
        return None
    a.order("W 2000")   # settle for the next rep
    return seg(f, 1, gone), ""


@scenario("battle_entry", "BTL HBE: from the order until the Actions menu is up (intro + rings)")
def s_battle_entry(a):
    a.order("MAP W1C1_CampSite Bero_W01; W 13000")
    # the battle intro talks (Olivia); A advances it until the ring phase shows
    f = a.sample(26.0, "BTL HBE; W 5000; B A 120; W 1500; B A 120; W 1500; B A 120; W 1500; B A 120; W 1500", tail=6.0, pix=True, extra=_btl)
    acc = first_index(f, lambda r: r[2]["actions"] or r[2]["rings"])
    if acc is None:
        return None
    return seg(f, 1, acc), ""


@scenario("battle_attack", "battle: from the A confirm until the Actions menu comes back (jump attack)")
def s_battle_attack(a):
    f = a.sample(12.0, "B A 250; W 800; B A 250", tail=6.0, pix=True, extra=_btl)
    acc0 = first_index(f, lambda r: r[2]["actions"])
    if acc0 is None:
        return None
    acc1 = first_index(f, lambda r: r[2]["actions"], acc0 + 2)
    if acc1 is None:
        return None
    return seg(f, acc0, acc1), ""


@scenario("battle_enemy", "battle: the enemy's turn, from the Actions menu going away until it comes back")
def s_battle_enemy(a):
    f = a.sample(14.0, "", tail=4.0, pix=True, extra=_btl)
    acc0 = first_index(f, lambda r: r[2]["actions"])
    if acc0 is None:
        return None
    gone = first_index(f, lambda r: not r[2]["actions"], acc0 + 1)
    if gone is None:
        return None
    back = first_index(f, lambda r: r[2]["actions"], gone + 1)
    if back is None:
        return None
    return seg(f, gone, back), ""


# ---------------------------------------------------------------- main -----------------------
def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument("output", nargs="?", help="CSV out: scenario,seconds")
    ap.add_argument("scenarios", nargs="*", help="only these (default: all)")
    ap.add_argument("--list", action="store_true", help="list the scenarios and exit")
    ap.add_argument("--reps", type=int, default=3)
    q = ap.parse_args()
    if q.list:
        for n, (h, _) in SCENARIOS.items():
            print("%-16s %s" % (n, h))
        return 0
    if not q.output:
        ap.error("need the CSV path")
    a = Aux()
    names = q.scenarios or list(SCENARIOS)
    # normalize first: the save may land anywhere and the game respawns Mario at
    # the LAST map entry (ours = the manhole, he falls underground and every
    # input is ignored). Walk into Toad Town through the forest link so the
    # W1G1 respawn becomes the plaza.
    try:
        a.order("MAP W1C1_CampSite Bero_W01; W 13000")
    except RuntimeError as e:
        print("normalize:", e)
    rows, ok = [], True
    for n in names:
        if n not in SCENARIOS:
            print("no such scenario: %s (--list)" % n)
            ok = False
            continue
        h, f = SCENARIOS[n]
        r = run(n, f, a, reps=q.reps)
        if r:
            rows.append((n, "%.4f" % r[0]))
        else:
            rows.append((n, ""))
            ok = False
    with open(q.output, "w") as g:
        g.write("scenario,seconds\n")
        for n, v in rows:
            g.write("%s,%s\n" % (n, v))
    print("CSV: " + q.output)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
