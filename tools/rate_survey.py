#!/usr/bin/env python3
"""rate_survey.py <map> [options] — how fast does every live object move, against the game's own clock?

Above 30 FPS the port has already fixed the player (gravity, timers, steps). What may still run at
the speed of the FRAME are the rest: vehicles, traps, water, camera, FX. This tool measures them
all at once instead of one by one: it walks the game's handle tables (main+0x18401e0, one pool per
object kind: 0 = the player, 1 = NPCs, 2 = map objects, 5 = script objects...; each entry is
{serial u64, object u64}, as battle_start reads them in runtime/hle/map_jump.c), takes the class of
every object from its vtable's RTTI name, and samples each object's first 0x400 bytes every
~50 ms for 12 s after 4 s of settling.

Two passes per session:
  A. discovery: three snapshots 0.2 s apart find, per object, which float fields ever CHANGE; the
     rest of the window is ignored (an object is kept only if something in it moves).
  B. sampling: every tick it keeps the game units (sys::Time, 1/59.94 s each), position and
     heading of chr-family objects (+0x30 vec3, +0x118) and the changing fields.

Per object: path, mean/max speed, oscillation period, the instant movement starts; aggregated by
RTTI class. Comparing runs of the same map+orders at different FPS: total |change| per game unit
per field (and path). A field that moves per FRAME (not per unit) doubles that rate at 60 FPS: a
whole class out of 0.9-1.1 in several maps, or one deterministic object (platform, gear, trap,
water, camera, projectile), is a real find.

The game must already be open (live.py's variables apply). Usage:
  rate_survey.py <map> [--link L] [--setup S] [--orders "SH 100 0"] [--secs 12] [--wait 4]
                 [--out FILE.json] [--summary FILE.json]
  rate_survey.py --compare runs/*.json      rate ratios by class (60/30, 120/30)
"""
import argparse
import ctypes as C
import ctypes.wintypes as W
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.environ.get("LIVE_TOOLS") or HERE)
import live  # noqa: E402

MAIN = 0x7000000000
POOLS = MAIN + 0x18401E0         # handle tables: one pool pointer per object kind
PLAYER = MAIN + 0x183F300        # wld::fld::player::Player* global
T_PTR = MAIN + 0x184A020         # sys::Time (heap pointer), the runtime's clock table
TICKS = 320320.0                # ticks per unit; a unit is 1/59.94 s
UPP = 59.94
WIN = 0x400                     # bytes sampled per object (chr: position +0x30, heading +0x118)
MAX_POOLS = 8                 # kinds 0-4 are handle pools (player, npc, mobj, ...); the rest is other data
MAX_ENTRIES = 0x4000            # pool capacity battle_start loops over
MAX_OBJ = 600                   # per pool: persistent stuff is what we are after

K = C.WinDLL("kernel32", use_last_error=True)
K.OpenProcess.restype = W.HANDLE
_HP = None


# ------------------------------------------------------------------ memory --------------------
def _abre():
    global _HP
    if _HP is None:
        pid = live.my_pid()
        _HP = K.OpenProcess(0x0410, False, pid) if pid else None
        if not _HP:
            sys.exit("cannot open the game's memory (pid %s): is it open? (live.py start)" % pid)
    return _HP


def lee(a, n):
    buf = C.create_string_buffer(n)
    got = C.c_size_t()
    if K.ReadProcessMemory(_abre(), C.c_void_p(a), buf, n, C.byref(got)) and got.value == n:
        return buf.raw
    return None


def u64(a):
    b = lee(a, 8)
    return struct.unpack("<Q", b)[0] if b else 0


def unidades():
    """game time in units (1/59.94 s): the u64 at [T+0x48]"""
    t = u64(T_PTR)
    if not t:
        return None
    b = lee(t + 0x48, 8)
    return struct.unpack("<Q", b)[0] / TICKS if b else None


def frame_units():
    """units of the frame being built ([T+0x44]: 2.0 at 30, 1.0 at 60, 0.5 at 120)"""
    t = u64(T_PTR)
    if not t:
        return 0.0
    b = lee(t + 0x44, 4)
    return struct.unpack("<f", b)[0] if b else 0.0


# ------------------------------------------------------------------ RTTI ----------------------
_DEMANG = {}


def _demangle_simple(s):
    """N3wld3fld9StateIdleE -> wld::fld::StateIdle (the game's names are all this shape)"""
    if not (s.startswith("N") and s.endswith("E")):
        return None
    out, i = [], 1
    while i < len(s) - 1:
        m = re.match(r"(\d+)", s[i:])
        if not m:
            return None
        n = int(m.group(1))
        i += len(m.group(1))
        if i + n > len(s) - 1:
            return None
        out.append(s[i:i + n])
        i += n
    return "::".join(out)


_CXXF = shutil.which("c++filt")


def _cxxfilt(s):
    if not _CXXF:
        return None
    try:
        r = subprocess.run([_CXXF, s], capture_output=True, text=True, timeout=5).stdout.strip()
        return r if r and "?" not in r else None
    except Exception:
        return None


def class_of(vtable):
    """RTTI name of a live object's vtable (cached by vtable; falls back to the vtable's offset)"""
    if vtable in _DEMANG:
        return _DEMANG[vtable]
    name = None
    ti = u64(vtable - 8) if vtable else 0
    if MAIN <= ti < MAIN + 0x1900000:
        p = u64(ti + 8)
        if MAIN <= p < MAIN + 0x1900000:
            b = lee(p, 96)
            if b:
                s = b.split(b"\0", 1)[0].decode("ascii", "replace")
                name = _demangle_simple(s) or _cxxfilt(s) or s
    _DEMANG[vtable] = name or ("vt:%x" % (vtable - MAIN))
    return _DEMANG[vtable]


# ------------------------------------------------------------------ live objects ---------------
# Two sources, merged and deduped by address:
#  - kind managers (wld::fld::npc::Manager, mobj, item, party, player, btl::unit...): a global in
#    MAIN+0x183E000..184A000 points at the manager; the manager holds an arena at +0x30 with its
#    end at +0x10, and the arena is a slab of same-class objects (free slots lose the vtable).
#  - the handle pools at main+0x18401e0 (cases, scripts, map links, resources...).
class Obj:
    __slots__ = ("src", "idx", "serial", "obj", "cls", "pos_off", "pos", "rot", "f")

    def __init__(self, src, idx, serial, obj, cls, pos_off=0x30):
        self.src, self.idx, self.serial, self.obj, self.cls = src, idx, serial, obj, cls
        self.pos_off = pos_off   # +0x30 in the chr family; the player context uses +0x260
        self.pos = []      # [x, y, z] per tick (chr family: field +0x30)
        self.rot = []      # heading per tick (chr family: field +0x118)
        self.f = {}        # offset -> [value per tick]: fields that move (pass A)


_INTERIOR = ("Handle", "as::Variable", "as::Context")   # members embedded in bigger objects


def _host(p):
    return 0x10000000 < p < 0x7fffffffffff


def _class_at(p):
    """RTTI class of the object at p (its first qword must be a module vtable)"""
    if not _host(p):
        return None
    vb = lee(p, 8)
    if not vb:
        return None
    vt = struct.unpack("<Q", vb)[0]
    if not (MAIN <= vt < MAIN + 0x1900000):
        return None
    return class_of(vt)


def find_managers():
    """managers of object kinds: global pointer + arena slab, found by RTTI around the field
    globals (one level of recursion through wld::fld::Manager's member array)"""
    found = {}
    todo = []
    b = lee(MAIN + 0x183E000, 0xC000) or b""
    for off in range(0, len(b) - 8, 8):
        p = struct.unpack_from("<Q", b, off)[0]
        cls = _class_at(p)
        if cls and cls.endswith("::Manager"):
            todo.append((cls, p))
    seen = set()
    while todo:
        cls, p = todo.pop(0)
        if p in seen:
            continue
        seen.add(p)
        # members that are themselves managers (wld::fld::Manager holds the sub-managers)
        body = lee(p, 0x400) or b""
        for off in range(0x10, min(len(body), 0x200), 8):
            q = struct.unpack_from("<Q", body, off)[0]
            c = _class_at(q)
            if c and c.endswith("::Manager") and q not in seen:
                todo.append((c, q))
        slab, end = u64(p + 0x30), u64(p + 0x10)
        if _host(slab) and slab + 0x118 <= end < slab + 0x4000000 and _class_at(slab):
            found[cls] = (p, slab, end)
    return found


def slab_walk(kind, mgr, slab, end):
    """objects of the arena's own kind: hits whose vtable matches the first object's"""
    out = []
    n = min(end - slab, 0x4000000) if end >= slab + 0x118 else 0x10000
    if n < 8:
        return out
    data = lee(slab, n)
    if not data or len(data) < 8:
        return out
    want = struct.unpack_from("<Q", data, 0)[0]
    stride = 0
    for off in range(0, len(data) - 8, 8):
        if struct.unpack_from("<Q", data, off)[0] == want:
            if not stride and off:
                stride = off                       # distance between arena objects
            out.append(Obj(kind, off // (stride or 0x118), 0, slab + off,
                           _class_at(slab)))
    return out


def pool_walk():
    """objects taken from the handle pools (cases, scripts, links, resources)"""
    out = []
    for p in range(MAX_POOLS):
        pool = u64(POOLS + 8 * p)
        if not (0x100000 < pool < 0x7fffffffffff):   # heap of the host process, not the guest range
            continue
        taken = 0
        for base in range(0, MAX_ENTRIES, 256):
            blk = lee(pool + 16 * base, 16 * 256)
            if not blk:
                break
            live_here = 0
            for i in range(256):
                serial, obj = struct.unpack_from("<QQ", blk, 16 * i)
                if not obj:
                    continue
                live_here += 1
                taken += 1
                if taken <= MAX_OBJ:
                    b = lee(obj, 8)
                    if b:
                        out.append(Obj("pool%d" % p, base + i, serial, obj,
                                       class_of(struct.unpack("<Q", b)[0])))
            if live_here == 0 and base >= 256:   # past the end of the table
                break
    return out


def obj_walk():
    """every live object we know how to see: managers first (npc/mobj/item/player/party/units),
    then the pools; the player's context global goes in explicitly"""
    out, seen = [], set()
    mgrs = find_managers()
    for cls, (mgr, slab, end) in sorted(mgrs.items()):
        kind = cls.split("::")[-2] if "::" in cls else cls    # npc::Manager -> npc
        for o in slab_walk(kind, mgr, slab, end):
            if o.obj not in seen:
                seen.add(o.obj)
                out.append(o)
    for o in pool_walk():
        if o.obj not in seen and not any(k in (o.cls or "") for k in _INTERIOR):
            seen.add(o.obj)
            out.append(o)
    p = u64(PLAYER)
    if _host(p) and p not in seen:
        out.append(Obj("global", 0, 0, p, "wld::fld::player::Player*", pos_off=0x260))
    return out


# ------------------------------------------------------------------ session -------------------
MAXF = {"W1": 19, "W2": 22, "W3": 17, "W4": 8, "W5": 8, "W6": 8}   # last phase of each world


def gs_orders(world, phase):
    """the story phase variables, like the story tour does: earlier worlds at their max"""
    out = []
    for w, mx in sorted(MAXF.items()):
        if int(w[1]) < int(world[1]):
            out.append("GS_%s_Phase %d" % (w, mx))
    out.append("GS_%s_Phase %d" % (world, phase))
    return out


def session(mapa, link, setup, orders, secs, wait, tick=0.05, world=None, phase=0):
    """one measurement: jump in, settle, then sample every ~tick seconds; returns the run dict"""
    cmds = (["SETUP " + setup] if setup else [])
    if world:
        cmds.append("W 800")
        cmds += gs_orders(world, phase)
        cmds.append("W 400")
    cmds.append("MAP %s%s" % (mapa, " " + link if link else ""))
    for c in cmds:
        if live.send_one(c, 60, quiet=True) is None:
            sys.exit("no reply to " + c)
    # settle: wait for the map to be in (the log says "[map] entering") and then some
    log = os.path.join(os.environ.get("LIVE_DIR", "."), "game.log")
    needle = ("[map] entering %s" % mapa).encode()
    t0 = time.time()
    while time.time() - t0 < 30:
        txt = b""
        try:
            with open(log, "rb") as fh:
                txt = fh.read()
        except OSError:
            pass
        if needle in txt[-4096:]:
            break
        time.sleep(0.5)
    time.sleep(wait)

    ws = [w for w in (frame_units() for _ in range(8)) if w]
    fps = round(UPP / (sum(ws) / len(ws))) if ws else 0

    objs = obj_walk()
    snaps = []
    for _ in range(3):
        snaps.append([(o, lee(o.obj, WIN)) for o in objs])
        time.sleep(0.2)
    for o in objs:
        a = next((b for oo, b in snaps[0] if oo is o), None)
        b = next((b for oo, b in snaps[2] if oo is o), None)
        if not a or not b:
            continue
        for off in range(0, WIN - 4, 4):
            va = struct.unpack_from("<f", a, off)[0]
            vb = struct.unpack_from("<f", b, off)[0]
            # finite floats that change: movement or animation; the rest of the window is ignored
            if va != vb and abs(va) < 1e7 and abs(vb) < 1e7 and va == va and vb == vb:
                o.f[off] = []

    if orders:
        if live.send_one(orders, 5, quiet=True) is None:
            sys.exit("no reply to " + orders)
    units = []
    for _ in range(int(secs / tick)):
        u = unidades()
        if u is None:
            time.sleep(tick)
            continue
        units.append(u)
        for o in objs:
            b = lee(o.obj, WIN)
            if b is None:
                o.pos.append(None)
                o.rot.append(None)
                for v in o.f.values():
                    v.append(None)
                continue
            p = struct.unpack_from("<3f", b, o.pos_off)
            o.pos.append(p if max(map(abs, p)) < 1e6 else None)
            o.rot.append(struct.unpack_from("<f", b, 0x118)[0] if o.pos_off == 0x30 else None)
            for off in o.f:
                o.f[off].append(struct.unpack_from("<f", b, off)[0])
        time.sleep(tick)
    return {"map": mapa, "orders": orders, "fps": fps, "units": units,
            "objs": [{"cls": o.cls, "src": o.src, "idx": o.idx, "serial": o.serial,
                      "pos": o.pos, "rot": o.rot,
                      "fields": {("%x" % k): v for k, v in o.f.items()}}
                     for o in objs if o.f or any(o.pos)]}


# ------------------------------------------------------------------ per-object report ----------
def report(run):
    """path/speed/period per object (chr family), plus |change| per unit per moving field"""
    u = run["units"]
    rows = []
    if len(u) < 10:
        return rows
    du = (u[-1] - u[0]) / UPP
    for o in run["objs"]:
        rec = {"cls": o["cls"], "src": o["src"], "idx": o["idx"]}
        pos = [p for p in o["pos"] if p]
        if len(pos) > 10 and du > 0:
            def dist(i):
                a, b = pos[i - 1], pos[i]
                return ((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2 + (a[2] - b[2]) ** 2) ** 0.5

            path = sum(dist(i) for i in range(1, len(pos)))
            step = [dist(i) for i in range(1, len(pos))]
            rec["path"] = round(path, 2)
            rec["v_mean"] = round(path / du, 3)
            rec["v_max"] = round(max(step) * len(step) / du, 3)
            # oscillation: sign changes of (y - mean y) -> period in seconds
            ys = [p[1] for p in pos]
            m = sum(ys) / len(ys)
            sg = [1 if y > m else -1 for y in ys]
            cr = sum(1 for i in range(1, len(sg)) if sg[i] != sg[i - 1])
            if cr >= 4:
                rec["period_s"] = round(2 * du / cr, 3)
            # the instant the movement starts (still -> moving)
            vth = (path / du) * 0.25 + 0.05
            mv = [s > vth for s in step]
            if any(mv) and not mv[0]:
                rec["starts_s"] = round(mv.index(True) * du / len(step), 2)
        tv = {}
        for off, v in o["fields"].items():
            vv = [x for x in v if x is not None]
            if len(vv) < 10:
                continue
            tot = sum(abs(vv[i] - vv[i - 1]) for i in range(1, len(vv)))
            if tot > 1e-4 and du > 0:
                tv[off] = round(tot / du, 6)   # |change| per game unit
        if tv:
            rec["field_rates"] = tv
        if "path" in rec or "field_rates" in rec:
            rows.append(rec)
    return rows


# ------------------------------------------------------------------ compare -------------------
def _med(vals):
    v = [x for x in vals if x is not None]
    return sorted(v)[len(v) // 2] if v else None


def compare(paths):
    runs = [json.load(open(p, encoding="utf-8")) for p in paths]
    by = {}
    for r in runs:
        for row in report(r):
            by.setdefault((row["cls"], r["map"]), {}).setdefault(r["fps"], []).append(row)
    print("%-44s %-4s | %s" % ("class @ map", "n", "rate vs 30 (path or field offset)"))
    for (cls, mapa), per in sorted(by.items()):
        base_fps = min(per)
        base = per[base_fps]
        bpath = _med([x.get("path") for x in base])
        offs = sorted({o for x in base for o in x.get("field_rates", {})}, key=lambda s: int(s, 16))
        cell = []
        for fps in sorted(per):
            if fps == base_fps:
                continue
            row = per[fps]
            bits = []
            if bpath and _med([x.get("path") for x in row]):
                bits.append("path %.2f" % (_med([x.get("path") for x in row]) / bpath))
            for off in offs:
                b = _med([x.get("field_rates", {}).get(off) for x in base])
                v = _med([x.get("field_rates", {}).get(off) for x in row])
                if b and v:
                    bits.append("%s %.2f" % (off, v / b))
            if bits:
                cell.append("[%d] %s" % (fps, " ".join(bits)))
        if cell:
            n = sum(len(x) for x in per.values())
            print("%-44s %-4d | %s" % ("%s @ %s" % (cls, mapa), n, "  ".join(cell)))


# ------------------------------------------------------------------ main ----------------------
def principal():
    ap = argparse.ArgumentParser(description=(__doc__ or "").strip().splitlines()[0])
    ap.add_argument("mapa", nargs="?", help="map to enter (with --compare: run files instead)")
    ap.add_argument("--link", default="", help="entry link (default: the map's own)")
    ap.add_argument("--setup", default="", help="SETUP id applied before the jump")
    ap.add_argument("--orders", default="", help="live orders for the sampling window (SH 100 0)")
    ap.add_argument("--secs", type=float, default=12.0)
    ap.add_argument("--wait", type=float, default=4.0)
    ap.add_argument("--out", default="", help="write the raw run to this JSON")
    ap.add_argument("--summary", default="", help="write the per-object report to this JSON")
    ap.add_argument("--compare", nargs="*", help="compare runs and print the rate table")
    ap.add_argument("--world", default="", help="story world for the phases (W4); adds GS_*_Phase orders")
    ap.add_argument("--phase", type=int, default=0, help="phase of --world (6)")
    q = ap.parse_args()
    if q.compare is not None and (q.compare or not q.mapa):
        compare(q.compare or [])
        return 0
    if not q.mapa:
        ap.error("need a map (or --compare runs...)")
    run = session(q.mapa, q.link, q.setup, q.orders, q.secs, q.wait,
                  world=q.world or None, phase=q.phase)
    if q.out:
        json.dump(run, open(q.out, "w", encoding="utf-8"))
    rows = report(run)
    for r in rows:
        pos = " path=%s v=%s" % (r.get("path"), r.get("v_mean")) if "path" in r else ""
        per = " T=%ss" % r["period_s"] if "period_s" in r else ""
        st = " starts=%s" % r["starts_s"] if "starts_s" in r else ""
        fr = " fields=%s" % r["field_rates"] if "field_rates" in r else ""
        print("%-40s %-6s idx %d%s%s%s%s" % (r["cls"], r["src"], r["idx"], pos, per, st, fr))
    print("map=%s orders=%r fps=%d objs=%d ticks=%d" % (
        run["map"], run["orders"], run["fps"], len(run["objs"]), len(run["units"])))
    if q.summary:
        json.dump(rows, open(q.summary, "w", encoding="utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(principal())
