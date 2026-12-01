"""find_frame_steps - static hunt for "one step per frame" sites the patch tables still miss.

Why: the game was written for 30 FPS and mixes code that scales by the frame time with code that
does ONE step per frame (a field advanced by a constant, a decay by a fixed factor, a lerp by a
fixed fraction, an integer counting frames). The port runs at 30-240 FPS and every such site runs
fast above 30. tools/patches.py fixes them site by site; this tool searches all of main for the
same shapes, so sites that slipped through (the ship 0x582660 went unnoticed until 25/11) surface
by shape instead of by playtest.

How: Capstone over all of text, per function (starts from .eh_frame, as tools/analyze.py does),
with a forward "time taint" over each function's CFG: which register values derive from the frame
time? Time sources: T = *(main+0x184a020) and its clocks (T+0x44 w, T+0x48 ticks, clocks 1/2 at
T+0x58 and T+0x90 with their dt at T+0x68 and T+0xa0), the per-object clock chain [obj+0x588] ->
[+0x20] -> clock struct (dt at +0x10, tick counters at +0x28/+0x30), and - learned by a fixpoint
over the call graph - the functions whose v0 is a dt. Loads from rodata count as constants; loads
from other memory and call returns are "unknown but not time", which keeps candidates conservative.

A candidate is a store to a field whose new value is built WITHOUT time, in the shapes of the
brief:
  a  field = field +/- y            (y not time-derived: a constant step, or stick * rate)
  b  field = field * c  /  field -= field * c   (fixed decay / fixed pull back)
  c  field += (target - field) * c  (a fixed fraction of the way per frame)
  d  integer field +/- 1            (frame counters; sites already in patches.py are skipped)
  e  vector field (v.4s) += vector  (positions/angles of a node or a matrix)
  f  cmp w, #n over a counter of (d) (the "n frames" thresholds)
Every candidate carries the RTTI class of its function (the game's own RTTI: typeinfo = {vptr,
name} glued to each vtable, names like N3wld3fld6player5state4BoatE -> wld::fld::player::state::
Boat), its vtable slot (state classes step in slot 3: the "states #3" pattern), and up to five
callers with their classes - the evidence of "called every frame". Array/data loops drop out: the
field base must keep its value between the field load and the store, so a walking-index loop never
matches, and a constructor write has no old-field read in the chain at all.

The report groups candidates by player importance (player states, battle, field camera, enemies/
NPCs/objects, effects and sound, the rest) with a first confidence rating from static evidence
only. The final high/medium/low call - and the patches.py entry - stays a human read of the
instruction chain this tool prints (--at 0x... shows the function with its taint).

Usage (from the repository folder; the NSO is opened read-only):
    <venv python> tools/find_frame_steps.py                 # whole main -> JSON + Markdown
    <venv python> tools/find_frame_steps.py --at 0x582660   # one function: disasm with taint
    <venv python> tools/find_frame_steps.py --limit 300     # smoke run
    <venv python> tools/find_frame_steps.py --rebuild       # redo the decode cache

Output: build/rhythm/frame_steps.json (machine-readable) and build/rhythm/candidates.md (the grouped
table for the rhythm work). Both, plus the instruction cache build/rhythm/insns-<buildid>.pkl, are
untracked (build/ is gitignored). The .pkl is this tool's own cache (written here, keyed by build
id) - only files written by this same script are unpickled.
"""
import argparse
import array
import bisect
import collections
import json
import os
import pickle
import re
import struct
import sys
import time

import capstone
import capstone.arm64 as a64
from analyze import discover
from nso import Nso, R_AARCH64_ABS64, R_AARCH64_RELATIVE

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BASE = 0x7000000000
IMAGE = b''                                    # the .text bytes, set by main()/dump_fn (SE_ string scan)
DEF_NSO = os.path.join(ROOT, '..', 'recomp', 'extracted', 'exefs', 'main')
PINNED_BUILD = 'bdd6dc7da7a6'   # docs/STATUS.md: the patched addresses of patches.py are for this build

# --- the clocks (docs/ABOVE_60_FPS.md) -----------------------------------------------------------
TB_PAGE = 0x184A000            # page of the global whose word is the clock-table pointer T
TB_OFF = 0x20                  # T = *(main+0x184a020) = adrp page 0x184a000 + ldr #0x20
TB_FLOAT = {0x40, 0x44, 0x48, 0x68, 0x80, 0x88, 0xA0}   # w, dt and tick fields of clocks 1/2
TB_CLOCK = {0x58, 0x90}        # pointer to clock struct 1 / clock struct 2
CLK_FLOAT = {0x10, 0x28, 0x30, 0x44}   # dt / accumulated ticks / this-frame ticks in a clock struct
OBJ_CLK_FIELD = 0x588          # obj -> +0x588 -> +0x20 -> the object's own clock struct
C0_TO_CLK = 0x20
# the delta-time of the BATTLE, 1/60 s (2.0 at 30 FPS): [obj + 0xc0] is the battle clock struct and its
# +0x10 is the dt. The object is reached as [obj+8] or [obj+0x10] (and probably other offsets), so the
# rule ignores the first hop: a pointer loaded from +0xc0 is a clock pointer, and the float at +0x10
# is time. Proven by wld::btl::ac::Manager (main+0x451860: it walks the button samples in steps of
# 0.01 with it) and wld::btl::ac::Guard (0x45048c: GUARD_TIME / 16.6667 - [+0xc0]->[+0x10]).
CLK2_PTR = 0xC0
CLK2_DT = {0x10}
# machinery that emits a sound or an effect: a function that references one of these (or an SE_/MAR_/
# EMIT string from rodata) is doing an EVENT once, not a step every frame
EMIT_FNS = {BASE + 0x25fe0, BASE + 0x260d0, BASE + 0x25af00, BASE + 0x48a280}
EMIT_STR = ('SE_', 'MAR_', 'EMIT')

NONE, CONST, UNK, TIME = 0, 1, 2, 4   # value taint; TIME is a bit (TIME|CONST is possible)
TNAMES = {0: '-', 1: 'C', 2: 'U', 4: 'T', 5: 'T', 3: 'C'}
P_NONE, P_TB, P_C0, P_CLK, P_RO = 0, 1, 2, 3, 5   # what an x register points at
P_DTCLK = 6                                        # -> the battle clock struct (loaded from +0xc0)

STORE_MN = {'str', 'stur', 'stp', 'stnp', 'stlr', 'sttr', 'strb', 'strh', 'sturh', 'sturb',
            'sturw', 'stursh', 'strsw', 'stlxr', 'stlrb', 'stlrh', 'stxp'}
COND_BR = {'b.eq', 'b.ne', 'b.hs', 'b.lo', 'b.hi', 'b.ls', 'b.ge', 'b.lt', 'b.gt', 'b.le', 'b.mi',
           'b.pl', 'b.vs', 'b.vc', 'b.al', 'cbz', 'cbnz', 'tbz', 'tbnz'}
NO_REG = {'cmp', 'cmn', 'tst', 'ccmp', 'fcmp', 'fcmpe', 'mrs', 'msr'}
ALL_READ = COND_BR | {'b', 'br', 'bl', 'blr', 'ret', 'eret', 'svc', 'brk', 'dmb', 'dsb', 'isb'} | \
    STORE_MN | NO_REG
UNCOND = {'b', 'br', 'ret', 'eret'}
FP_ARITH = {'fadd', 'fsub', 'fmul', 'fdiv', 'fmax', 'fmin', 'fmaxnm', 'fminnm', 'fmadd', 'fmsub',
            'fnmadd', 'fnmsub', 'fabs', 'fneg', 'fsqrt', 'frintn', 'frintp', 'frintm', 'frecpe',
            'frecps', 'frsqrte', 'frsqrts', 'fcsel', 'fsel', 'fmov', 'fcpy', 'fcvt', 'frint32z'}
INT_ARITH = {'add', 'sub', 'adds', 'subs', 'adc', 'sbc', 'and', 'orr', 'eor', 'orn', 'bic', 'lsl',
             'lsr', 'asr', 'ror', 'mul', 'smulh', 'umulh', 'sdiv', 'udiv', 'neg', 'mneg', 'madd',
             'msub', 'ccmp', 'csel', 'cinc', 'csinc', 'cset', 'cneg', 'csneg', 'mov', 'movz',
             'movk', 'movn', 'bfi', 'bfc', 'ubfx', 'sbfx', 'rev'}
F2I = {'fcvtzs', 'fcvtas', 'fcvtzu', 'fcvtau', 'fmov'}    # fmov only for wD, sN forms
I2F = {'scvtf', 'ucvtf', 'ucvtas'}


def reg_of(name):
    """a capstone register name -> ('x'|'v', n); opaque names (sp/zr/flags) get n=-2."""
    if name[:1] in 'wx':
        try:
            return ('x', int(name[1:]))
        except ValueError:
            return ('x', -2)
    try:
        return ('v', int(name[1:]))
    except ValueError:
        return ('v', -2)


# --- decode ---------------------------------------------------------------------------------------

V_RE = re.compile(r'^(v|b|h|s|d)(\d+)$')
X_RE = re.compile(r'^([xw])(\d+)$')


def what_reg(rn2):
    """capstone register name -> ('x'|'v', n) exactly as the state arrays are indexed (the v
    number of q/d/s/b/h aliases is the same register); opaque names get n=-2."""
    m2 = V_RE.match(rn2)
    if m2:
        return ('v', int(m2.group(2)))
    m2 = X_RE.match(rn2)
    if m2:
        return ('x', int(m2.group(2)))
    return ('x', -2)


def decode_all(nso, cache_dir, rebuild):
    lo, size = nso.text
    os.makedirs(cache_dir, exist_ok=True)
    cache = os.path.join(cache_dir, f'insns-{nso.build_id[:16]}.pkl')   # own cache, see docstring
    if os.path.exists(cache) and not rebuild:
        with open(cache, 'rb') as fh:
            return pickle.load(fh)
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    md.detail = True
    code = bytes(nso.image[lo:lo + size])
    out = []
    off = 0
    t0 = time.time()
    while off < size:
        try:
            for ins in md.disasm(code[off:off + size], BASE + lo + off):
                ops = ins.operands
                mem = None
                target = -1
                rd, wr = set(), set()
                mn0 = ins.mnemonic
                for i, o in enumerate(ops):
                    if o.type == a64.ARM64_OP_MEM and mem is None:
                        m = o.mem
                        b = reg_of(md.reg_name(m.base)) if m.base else ('x', -2)
                        idxr = reg_of(md.reg_name(m.index)) if m.index else ('x', -2)
                        st = mn0 in STORE_MN
                        mem = (1 if st else 0, b[1] if b[0] == 'x' and b[1] >= 0 else -2, m.disp,
                               idxr[1] if m.index and idxr[0] == 'x' and idxr[1] >= 0 else -2)
                    elif o.type == a64.ARM64_OP_IMM and mn0 in COND_BR | {'b', 'bl'}:
                        target = o.imm
                    if o.type == a64.ARM64_OP_REG:
                        rn2 = md.reg_name(o.reg)
                        if not rn2:
                            continue
                        item = what_reg(rn2)
                        acc = o.access
                        if mn0 in ALL_READ:
                            if item[1] >= 0:
                                rd.add(item)
                        elif acc:
                            if acc & 1 and item[1] >= 0:
                                rd.add(item)
                            if acc & 2 and item[1] >= 0:
                                wr.add(item)
                        elif i == 0 and item[1] >= 0:      # capstone left access unset: positional
                            wr.add(item)
                        elif item[1] >= 0:
                            rd.add(item)
                if mem is not None and mem[1] >= 0 and mn0 in STORE_MN \
                        and re.search(r'\]!$|\], ', ins.op_str):
                    wr.add(('x', mem[1]))                   # pre/post-index base writeback
                out.append((ins.address, struct.unpack_from('<I', code, ins.address - BASE - lo)[0],
                            ins.mnemonic, ins.op_str, rd, wr, mem, target))
                off = ins.address - BASE - lo + 4
        except (capstone.CsError, RuntimeError, StopIteration):
            pass
        if off >= size:
            break
        out.append((BASE + lo + off, struct.unpack_from('<I', code, off)[0], '?', '', (), (), None,
                    -1))
        off += 4
    with open(cache, 'wb') as fh:
        pickle.dump(out, fh, protocol=pickle.HIGHEST_PROTOCOL)
    print(f'decoded {len(out):,} instructions in {time.time() - t0:.0f} s -> {cache}', flush=True)
    return out


# --- RTTI -----------------------------------------------------------------------------------------

NAME_RE = re.compile(rb'N[0-9][A-Za-z0-9_]{1,}E(?=\x00)')


def readable(mangled):
    """'N3wld3fld6player5state4BoatE' -> 'wld::fld::player::state::Boat' (template args cut)."""
    s = mangled[1:-1]
    parts, i = [], 0
    while i < len(s):
        m = re.match(r'(\d+)', s[i:])
        if not m:
            break
        ln = int(m.group(1))
        parts.append(s[i + len(m.group(1)):i + len(m.group(1)) + ln])
        i += len(m.group(1)) + ln
    return '::'.join(parts) if parts else mangled


def rtti(nso):
    """fn -> (class, vtable slot). typeinfo = {vptr ABS64, name RELATIVE}; a vtable is [adj word]
    [typeinfo word][function pointers...]. Checked against wld::fld::player::state::Boat: slot 3
    of its vtable is main+0x94dc20, the state's per-frame step (the "states #3" pattern)."""
    img = nso.image
    lo, hi = nso.rodata[0], nso.rodata[0] + nso.rodata[1]
    names = {lo + m.start(): m.group().decode() for m in NAME_RE.finditer(bytes(img[lo:hi]))}
    rel, abs64 = {}, set()
    for off, typ, sym, add in nso.relocs:
        if typ == R_AARCH64_RELATIVE:
            rel[off] = add
        elif typ == R_AARCH64_ABS64:
            abs64.add(off)
    ti = {off - 8 for off, add in rel.items() if add in names and off - 8 in abs64}
    tl, th = nso.text[0], nso.text[0] + nso.text[1]
    fn_class = {}
    for v, target in rel.items():
        if target not in ti or v - 8 in rel or rel.get(target + 8) not in names:
            continue
        cls = readable(names[rel[target + 8]])
        k = 0
        while True:
            f = rel.get(v + 8 + 8 * k)
            if f is None or not tl <= f < th:
                break
            fn_class.setdefault(BASE + f, (cls, k))
            k += 1
    return fn_class


# --- node helpers (def chains for the patterns) ----------------------------------------------------

def node_t(n):
    """value taint stored in a node."""
    if n is None:
        return NONE
    k = n[0]
    if k in ('leaf', 'leafx'):
        return n[1]
    if k == 'imm':
        return CONST
    if k == 'load':
        return n[5]
    if k == 'op':
        return n[3]
    if k == 'call':
        return UNK
    if k == 'dtcall':
        return TIME
    return UNK


def node_time(n, depth=0):
    if n is None or depth > 10:
        return False
    k = n[0]
    if k in ('leaf', 'leafx', 'load', 'op'):
        return bool(node_t(n) & TIME)
    if k == 'call':
        return False
    if k == 'dtcall':
        return True
    return False


def node_desc(n, depth=0):
    if n is None or depth > 4:
        return 'unknown'
    k = n[0]
    if k == 'imm':
        return f'const {n[1]}'
    if k == 'load':
        return f'[x{n[1]}+0x{n[2]:x}]'
    if k == 'op':
        kids = ' '.join(node_desc(c, depth + 1) for c in n[2])
        return f'{n[1]}({kids})'
    if k == 'call':
        return 'call result'
    if k == 'dtcall':
        return 'dt from call'
    if k in ('leaf', 'leafx'):
        return 'value from before this block'
    return 'unknown'


def node_addrs(n, out, depth=0):
    if n is None or depth > 10:
        return
    if n[0] == 'load':
        out.add(n[4])
    elif n[0] == 'op':
        for c in n[2]:
            node_addrs(c, out, depth + 1)


# --- taint pass over one function -------------------------------------------------------------------

class Func:
    def __init__(self, fn_addr, ins_list, ro_lo, ro_hi, dt_set):
        self.fn = fn_addr
        self.ins = ins_list
        self.n = len(ins_list)
        self.base = ins_list[0][0] if ins_list else 0
        self.ro_lo, self.ro_hi = ro_lo, ro_hi
        self.dt = dt_set
        self.event, self.transition = self._event_scan()
        self.load_cnt = self._load_map()
        self.blocks = self._blocks()
        self.init_state = ([NONE] * 31, [NONE] * 32, [P_NONE] * 31)
        self.exits = [None] * len(self.blocks)
        self.succ = collections.defaultdict(list)
        for bi, (s, body) in enumerate(self.blocks):
            a, w, mn, op, rd, wr, mem, target = self.ins[body[-1]]
            if mn == 'bl':
                if bi + 1 < len(self.blocks):
                    self.succ[bi].append(bi + 1)
            elif mn in COND_BR:
                if bi + 1 < len(self.blocks):
                    self.succ[bi].append(bi + 1)
                j = self._idx_of(target)
                if j >= 0:
                    self.succ[bi].append(j)
            elif mn == 'b':
                j = self._idx_of(target)
                if j >= 0:
                    self.succ[bi].append(j)
        self.returns_time = False

    def _idx_of(self, target):
        if target < self.base or target >= self.base + 4 * self.n:
            return -1
        k = (target - self.base) // 4
        bl = [b[0] for b in self.blocks]
        i = bisect.bisect_right(bl, k) - 1
        return i if i >= 0 else -1

    LOAD_MN = {'ldr', 'ldur', 'ldp', 'ldpsw', 'ldnp', 'ldar', 'ldxr', 'ldaxr', 'ldrsw', 'ldrsb',
               'ldrsh', 'ldrh', 'ldrb', 'ldtr', 'ldurb'}

    def _event_scan(self):
        """(is_event, transition addresses). The sound/effect machinery or an SE_/MAR_/EMIT string
        inside the function means it is doing an EVENT once (a bounce, a line of dialogue), not a
        step every frame; a `str w` right before a `ret` is a state change and a return."""
        emit, trans, page = False, set(), {}
        for idx in range(self.n):
            a, w, mn, op, rd, wr, mem, target = self.ins[idx]
            if mn == 'bl' and target in EMIT_FNS:
                emit = True
            if mn == 'adrp' and target >= 0:
                for kind, r in wr:
                    if kind == 'x' and 0 <= r < 31:
                        page[r] = target
            elif mn == 'add' and page and IMAGE:
                m = re.match(r'x(\d+), x\d+, #0x([0-9a-f]+)$', op)
                if m:
                    pg = page.get(int(m.group(1)))
                    if pg is not None and self.ro_lo <= pg + int(m.group(2), 16) < self.ro_hi:
                        s = IMAGE[pg + int(m.group(2), 16) - BASE:][:8].decode('latin1', 'replace')
                        if s.startswith(EMIT_STR):
                            emit = True
            if mn == 'str' and re.match(r'w\d+, \[x\d+', op):
                for k in range(idx + 1, min(idx + 3, self.n)):
                    if self.ins[k][2] == 'ret':
                        trans.add(a)
                        break
        return emit, trans

    def _load_map(self):
        """how many times each [xN, #off] is loaded in this function (an accumulator that nobody
        re-reads does nothing: rule from the Hammer counter 0x561664 review)."""
        cnt = collections.Counter()
        for a, w, mn, op, rd, wr, mem, target in self.ins:
            if mn in self.LOAD_MN:
                m = re.search(r'\[x(\d+), #0x([0-9a-f]+)\]', op)
                if m:
                    cnt[(int(m.group(1)), int(m.group(2), 16))] += 1
        return cnt

    def _blocks(self):
        n = self.n
        leaders = {0}
        for k, (a, w, mn, op, rd, wr, mem, target) in enumerate(self.ins):
            if mn in COND_BR:
                if target >= 0:
                    j = (target - self.base) // 4
                    if 0 <= j < n:
                        leaders.add(j)
                if k + 1 < n:
                    leaders.add(k + 1)
            elif mn in ('b', 'br', 'ret', 'eret'):
                if mn == 'b' and target >= 0:
                    j = (target - self.base) // 4
                    if 0 <= j < n:
                        leaders.add(j)
                if k + 1 < n:
                    leaders.add(k + 1)
        ls = sorted(x for x in leaders if 0 <= x < n)
        return [(s, list(range(s, ls[i + 1] if i + 1 < len(ls) else n))) for i, s in enumerate(ls)]

    # ---- per-instruction taint (and defs/candidates while collecting)
    def _step(self, idx, st, dv, dx, cands, cmps):
        a, w, mn, op, rd, wr, mem, target = self.ins[idx]
        xt, vt, xp = st
        toks = [t.strip() for t in op.split(',')] if op else []
        toks = [t for t in toks if not t.startswith(('[', '{'))]

        # ---- stores: pattern scan (no register writes except writeback)
        if mn in STORE_MN:
            if dv is not None and mem is not None and mem[1] >= 0 and mem[3] == -2:
                self._scan_store(idx, a, w, mn, op, mem, dv, dx, cands, cmps)
                if mn in ('stp', 'stnp'):                    # the second stored field too:
                    t2 = op.split(',')                       # stp s,s stores [off] and [off + 4]
                    if len(t2) > 1:
                        m1 = re.match(r'\s*([a-z0-9.]+)', op)
                        m2 = re.match(r'\s*([a-z0-9.]+)', t2[1])
                        if m1 and m2:
                            sz = {'s': 4, 'w': 4, 'd': 8, 'x': 8, 'q': 16, 'v': 16}.get(
                                m1.group(1)[0], 8)
                            self._scan_store(idx, a, w, mn, t2[1].strip() + ', [x#]',
                                             (0, mem[1], mem[2] + sz, -2), dv, dx, cands, cmps)
            for kind, n in wr:
                if kind == 'x' and 0 <= n < 31:
                    xt[n] = UNK
                    xp[n] = P_NONE
            return

        # ---- adrp: the clock-table global and rodata pages
        if mn == 'adrp':
            m = re.match(r'(x\d+), #(0x[0-9a-f]+)', op)
            if m:
                n = int(m.group(1)[1:])
                if n < 31:
                    page = int(m.group(2), 16)
                    xt[n] = NONE
                    if page == BASE + TB_PAGE:
                        xp[n] = P_TB
                    elif self.ro_lo <= page < self.ro_hi:
                        xp[n] = P_RO
                    else:
                        xp[n] = P_NONE
                    if dx is not None:
                        dx[n] = (idx, 'adrp')
            return

        # ---- calls
        if mn in ('bl', 'blr'):
            for n in range(18):
                xt[n] = UNK
                xp[n] = P_NONE
                if dx is not None:
                    dx[n] = (idx, ('op', 'call', [], UNK))
            for n in range(8):
                if mn == 'bl' and target in self.dt:
                    vt[n] = TIME if n == 0 else UNK
                else:
                    vt[n] = UNK
                if dv is not None:
                    dv[n] = (idx, ('dtcall', target) if (n == 0 and mn == 'bl' and target in self.dt)
                             else ('call', target))
            xt[30] = UNK
            return
        if mn == 'ret':
            if vt[0] & TIME:
                self.returns_time = True
            return

        # ---- loads
        if mem is not None and mem[0] == 0:
            base, off, idxr = mem[1], mem[2], mem[3]
            pair = mn in ('ldp', 'ldpsw', 'ldnp')
            pstride = 8                      # ldp distance between the two destinations
            if pair and toks:
                m0 = re.match(r'([sdqwvx])\d+', toks[0])
                if m0:
                    pstride = {'s': 4, 'd': 8, 'q': 16, 'v': 16, 'w': 4, 'x': 8}[m0.group(1)]
            val = [UNK, UNK]
            if idxr == -2 and 0 <= base < 31:
                p = xp[base]
                for j in range(2 if pair else 1):
                    o = off + (pstride * j if pair else 0)
                    if ((p == P_TB and o in TB_FLOAT) or (p == P_CLK and o in CLK_FLOAT)
                            or (p == P_DTCLK and o in CLK2_DT)):
                        val[j] = TIME
                    elif p == P_RO:
                        val[j] = CONST
            # wr is a set: its iteration order is randomized per process (tuple hashing), and
            # for ldp s,s that decides WHICH destination gets off and which off+4. Recover the
            # textual operand order instead; fall back to sorted wr.
            dsts = []
            for t in toks[:2 if pair else 1]:
                mt = re.fullmatch(r'([sdqwvx])(\d+)', t)
                if mt:
                    kk = 'v' if mt.group(1) in 'sdqv' else 'x'
                    nn = int(mt.group(2))
                    if 0 <= nn < (32 if kk == 'v' else 31) and (kk, nn) in wr:
                        dsts.append((kk, nn))
            if not dsts:
                dsts = sorted((k, n) for k, n in wr if 0 <= n < (32 if k == 'v' else 31))
            if not pair:
                dsts = dsts[:1]
            rec = idxr == -2 and 0 <= base < 31          # [xN, #imm] only: the def-chain form
            for j, (kind, n) in enumerate(dsts[:2]):
                v = val[j] if j < 2 else UNK
                if kind == 'v':
                    vt[n] = v
                    if dv is not None and rec:
                        dv[n] = (idx, ('load', base, off + pstride * j, 'v', idx, v))
                else:
                    xt[n] = v
                    p = xp[base] if rec else P_NONE
                    o = off + pstride * j
                    pnew = P_NONE
                    if p == P_TB:
                        if o == TB_OFF:
                            pnew = P_TB
                        elif o in TB_CLOCK:
                            pnew = P_CLK
                    elif p == P_C0 and o == C0_TO_CLK:
                        pnew = P_CLK
                    elif p == P_NONE and o == OBJ_CLK_FIELD:
                        pnew = P_C0
                    if o == CLK2_PTR and p not in (P_TB, P_RO):
                        pnew = P_DTCLK                   # [+0xc0] -> the battle clock
                    xp[n] = pnew
                    if dx is not None and rec:
                        dx[n] = (idx, ('load', base, o, 'x', idx, v))
            # writeback forms update the base register: treat as unknown pointer
            if re.search(r'\]!$|\],$|\], x', op) and mem[1] >= 0:
                xt[mem[1]] = UNK
                xp[mem[1]] = P_NONE
            return

        if mn in NO_REG:
            if mn == 'cmp' and dv is not None and cmps is not None:
                m = re.match(r'([wx])(\d+), #(\S+)$', op)
                if m and m.group(1) == 'w' and int(m.group(2)) < 31:
                    wn = int(m.group(2))
                    node = dx.get(wn, (None, ('leafx', xt[wn])))[1] if dx is not None else None
                    cmps.append((idx, m.group(3), node))
            return

        # ---- fp scalar/vector ops (token order = textual operand order)
        if mn in FP_ARITH or mn in I2F:
            dst_tok = toks[0] if toks else ''
            dsts = [(k, n) for k, n in wr if 0 <= n < 32]
            if mn == 'fmov' and re.match(r'[wx]\d+, ', op):     # fmov wD, sN / xD, dN: opaque bits
                for kind, n in wr:
                    if kind == 'x' and 0 <= n < 31:
                        xt[n] = UNK
                        xp[n] = P_NONE
                return
            if mn in I2F:
                srcs = [node_t(dx.get(n, (None, ('leafx', xt[n])))[1]) if dx is not None
                        else xt[n] for m in re.finditer(r'\bw(\d+)\b', op) if (n := int(m.group(1))) < 31]
                t = taint_op(srcs)
                for kind, n in dsts:
                    vt[n] = t
                    if dv is not None:
                        dv[n] = (idx, ('op', mn, [], t))
                return
            if '#' in (dst_tok or '') or (len(toks) > 1 and toks[1].startswith('#') and mn == 'fmov'):
                for kind, n in dsts:
                    vt[n] = CONST
                    if dv is not None:
                        dv[n] = (idx, ('imm', toks[1] if mn == 'fmov' else toks[0]))
                return
            kids, sregs = [], []
            for t in toks[1:]:
                m = re.fullmatch(r'([sd])(\d+)', t)
                mv = re.fullmatch(r'([vq])(\d+)(\.\w+)?', t)
                if m:
                    n = int(m.group(2))
                    kids.append(dv.get(n, (None, ('leaf', vt[n])))[1] if dv is not None
                                else ('leaf', vt[n]))
                    sregs.append(n)
                elif mv:
                    n = int(mv.group(2))
                    kids.append(dv.get(n, (None, ('leaf', vt[n])))[1] if dv is not None
                                else ('leaf', vt[n]))
                    sregs.append(None)
                elif t.startswith('#'):
                    kids.append(('imm', t[1:]))
                    sregs.append(None)
                # a condition token (fcsel: "gt") carries no operand: no kid, no sreg
            t = taint_op([node_t(k) for k in kids if k[0] != 'leaf' or k[1]])
            for kind, n in dsts:
                vt[n] = t
                if dv is not None:
                    dv[n] = (idx, ('op', mn, kids, t, idx, sregs))
            # vector forms writing d/q aliases still land in the same v register number
            return

        if mn in F2I:
            m = re.match(r'([wx])(\d+), ([sd])(\d+)', op)
            if m and m.group(1) in 'wx':
                n = int(m.group(2))
                src = int(m.group(4))
                t = vt[src]
                xt[n] = t if n < 31 else t
                xp[n] = P_NONE
                if dx is not None and n < 31:
                    kid = dv.get(src, (None, ('leaf', vt[src])))[1] if dv is not None \
                        else ('leaf', vt[src])
                    dx[n] = (idx, ('op', mn, [kid], t))
            return

        # ---- integer ops (incl. mov: pointer property copy)
        dsts = [(k, n) for k, n in wr if 0 <= n < 31]
        vdsts = [(k, n) for k, n in wr if k == 'v' and 0 <= n < 32]
        kids_x = []
        for t in toks[1:]:
            m = re.fullmatch(r'([wx])(\d+)', t)
            if m:
                n = int(m.group(2))
                kids_x.append(dx.get(n, (None, ('leafx', xt[n] if n < 31 else NONE)))[1]
                              if dx is not None else ('leafx', xt[n] if n < 31 else NONE))
            elif t.startswith('#'):
                kids_x.append(('imm', t[1:]))
        t = taint_op([node_t(k) for k in kids_x]) if mn in INT_ARITH else UNK
        if mn == 'mov' and len(toks) == 2 and re.fullmatch(r'x(\d+), x(\d+)', op):
            src = int(toks[1][1:])
            for kind, n in dsts:
                xp[n] = xp[src] if src < 31 else P_NONE
        if not dsts and not vdsts:
            return
        if mn == 'fmov':
            for kind, n in vdsts:
                vt[n] = UNK
            return
        for kind, n in dsts:
            if mn not in INT_ARITH:
                t = UNK
            xt[n] = t
            if mn != 'mov':
                xp[n] = P_NONE
            if dx is not None:
                dx[n] = (idx, ('op', mn, kids_x, t))
        for kind, n in vdsts:
            vt[n] = t
            if dv is not None:
                dv[n] = (idx, ('op', mn, [], t))

    # ---- candidate scan at a store
    def _scan_store(self, idx, a, w, mn, op, mem, dv, dx, cands, cmps):
        base, off = mem[1], mem[2]
        m = re.match(r'([a-z0-9.]+),', op)
        if not m:
            return
        tok = m.group(1)
        ms = re.fullmatch(r'([sd])(\d+)', tok)
        mv = re.fullmatch(r'([vq])(\d+)(\.\w+)?', tok)
        mi = re.fullmatch(r'([wx])(\d+)', tok)

        def F(n, kind):
            return (n is not None and n[0] == 'load' and n[1] == base and n[2] == off
                    and n[3] == kind and n[4] < idx
                    and (base not in dx or dx[base][0] <= n[4]))

        def push(rec, opidx, sreg=None):
            oa, ow, om, oo = self.ins[opidx][0], self.ins[opidx][1], self.ins[opidx][2], \
                self.ins[opidx][3]
            yl = []
            n = rec.get('ynode')
            if n is not None and n[0] == 'load':
                li = n[4]
                if 0 <= li < self.n:
                    yl.append((self.ins[li][0], self.ins[li][1]))
                    for kind, rn in self.ins[li][5]:        # the register that load feeds
                        if kind == 'v' and 0 <= rn < 32:
                            rec['yreg'] = rn
            rec['yload'] = yl
            rec.update(fn=self.fn, addr=a, word=w, op=f'{mn} {op}', base=base, off=off,
                       vdst=int((ms or mv or mi).group(2)),
                       site_addr=oa, site_word=ow, site_op=f'{om} {oo}', sreg=sreg)
            cands.append(rec)

        def sreg_of(node, side):
            return node[5][side] if len(node) > 5 and side < len(node[5]) else None

        def opidx_of(node):
            return node[4] if len(node) > 4 else None

        if ms:    # scalar float: patterns a, b, c
            n = int(ms.group(2))
            entry = dv.get(n)
            if entry is None:
                return
            node = entry[1]
            if node[0] != 'op' or len(node[2]) != 2:
                return
            mn2, kids = node[1], node[2]
            p, q = kids
            if mn2 == 'fadd':
                # lerp first: field + (T - field)*c, or T + (field - T)*c  (patched at the fmul)
                for xf, other in ((p, q), (q, p)):
                    if F(xf, 'v') and other[0] == 'op' and other[1] == 'fmul' and len(other[2]) == 2:
                        k2 = other[2]
                        fs = 0 if k2[0][0] == 'op' and k2[0][1] == 'fsub' else 1
                        s2, c2 = k2[fs], k2[1 - fs]
                        if not node_time(c2) and s2[0] == 'op' and s2[1] == 'fsub' \
                                and len(s2[2]) == 2 and (F(s2[2][0], 'v') or F(s2[2][1], 'v')):
                            push(dict(kind='c', ynode=c2, ydesc=node_desc(c2),
                                      load=node_addrs_list(xf)), opidx_of(other),
                                 sreg_of(other, 1 - fs))
                            break
                else:
                    if F(p, 'v') and not node_time(q):
                        push(dict(kind='a', ynode=q, ydesc=node_desc(q), sign='+',
                                  load=node_addrs_list(p)), entry[0], sreg_of(node, 1))
                    elif F(q, 'v') and not node_time(p):
                        push(dict(kind='a', ynode=p, ydesc=node_desc(p), sign='+',
                                  load=node_addrs_list(q)), entry[0], sreg_of(node, 0))
                    else:
                        # accumulation through a chain of additions: field = field + a + b (the
                        # ship's 4 degrees a frame land three additions down). Descend only
                        # through fadd nodes; the rest of the chain must be time-free.
                        def acc(n, depth):
                            if depth > 6 or n is None or n[0] != 'op' or n[1] != 'fadd' \
                                    or len(n[2]) != 2:
                                return None
                            l, r = n[2]
                            if F(l, 'v') and not node_time(r):
                                return l, r
                            if F(r, 'v') and not node_time(l):
                                return r, l
                            return acc(l, depth + 1) or acc(r, depth + 1)
                        got = acc(p, 0) if not node_time(p) else None
                        if got is None and not node_time(q):
                            got = acc(q, 0)
                        # the field enters inside an op the tool does not decode (fmul, fcsel,
                        # fmadd...): the ship's heading += (target - heading) * [x20 + 0x14] chain. If the
                        # other side is time-free we cannot prove it is not a step: report it.
                        def deep(n, depth):
                            if depth > 8 or n is None:
                                return False
                            if F(n, 'v'):
                                return True
                            if n[0] == 'op':
                                return any(deep(k, depth + 1) for k in n[2])
                            return False
                        if got is None:
                            for xf, oy in ((p, q), (q, p)):
                                if deep(xf, 0) and not node_time(oy):
                                    got = (xf, oy)
                                    break
                        if got is not None:
                            fld, y = got
                            push(dict(kind='a', ynode=y, ydesc=node_desc(y), sign='+',
                                      load=node_addrs_list(fld), chain=True), entry[0], None)
            elif mn2 == 'fsub':
                if F(p, 'v') and not node_time(q):
                    if q[0] == 'op' and q[1] == 'fmul' and len(q[2]) == 2 and \
                            (F(q[2][0], 'v') or F(q[2][1], 'v')) and not node_time(q):
                        side = 1 if F(q[2][0], 'v') else 0
                        push(dict(kind='b', ynode=q[2][side], ydesc=node_desc(q[2][side]), pull=True,
                                  load=node_addrs_list(p)), opidx_of(q), sreg_of(q, side))
                    else:
                        push(dict(kind='a', ynode=q, ydesc=node_desc(q), sign='-',
                                  load=node_addrs_list(p)), entry[0], sreg_of(node, 1))
            elif mn2 == 'fmul':
                if F(p, 'v') and not node_time(q):
                    push(dict(kind='b', ynode=q, ydesc=node_desc(q), load=node_addrs_list(p)),
                         entry[0], sreg_of(node, 1))
                elif F(q, 'v') and not node_time(p):
                    push(dict(kind='b', ynode=p, ydesc=node_desc(p), load=node_addrs_list(q)),
                         entry[0], sreg_of(node, 0))
        elif mv:   # vector: pattern e
            n = int(mv.group(2))
            entry = dv.get(n)
            if entry is None or entry[1][0] != 'op' or entry[1][1] not in ('fadd', 'fsub'):
                return
            kids = entry[1][2]
            if len(kids) != 2:
                return
            p, q = kids
            if F(p, 'v') and not node_time(q):
                push(dict(kind='e', ynode=q, ydesc=node_desc(q), load=node_addrs_list(p)),
                     entry[0])
            elif F(q, 'v') and not node_time(p):
                push(dict(kind='e', ynode=p, ydesc=node_desc(p), load=node_addrs_list(q)),
                     entry[0])
        elif mi and mi.group(1) == 'w':   # int: pattern d
            n = int(mi.group(2))
            entry = dx.get(n)
            if entry is None or entry[1][0] != 'op' or entry[1][1] not in ('add', 'sub', 'adds',
                                                                           'subs'):
                return
            kids = entry[1][2]
            if len(kids) != 2 or kids[1][0] != 'imm' or kids[1][1].rstrip('l') not in ('1', '0x1'):
                return
            if F(kids[0], 'x') and not node_time(kids[0]):
                push(dict(kind='d', ynode=kids[1], ydesc='1', sign=entry[1][1],
                          load=node_addrs_list(kids[0])), entry[0])

    # ---- solve (taint fixpoint) and collect (one deterministic candidate sweep)
    def solve(self):
        nb = len(self.blocks)
        self.init_state = ([NONE] * 31, [NONE] * 32, [P_NONE] * 31)
        self.exits = [None] * nb
        for rnd in range(8):
            changed = False
            for bi in range(nb):
                entry = self._entry(bi)
                st = (list(entry[0]), list(entry[1]), list(entry[2]))
                self._run(bi, st, None, None, None, None)
                out = (st[0], st[1], st[2])
                if self.exits[bi] is None or not eq(self.exits[bi], out):
                    changed = True
                    self.exits[bi] = out
            if not changed:
                break
        return self.returns_time

    def _entry(self, bi):
        es = [self.exits[p] for p in range(len(self.blocks))
              if bi in self.succ[p] and self.exits[p] is not None]
        return join(es or [self.init_state])

    def collect(self):
        cands, cmps = [], []
        if 0 < self.n < 30000:                      # huge functions: taint yes, patterns no
            # the def chains must cross basic blocks too: the ship accumulates its heading in a
            # fadd LOOP (s9 = s9 + c repeated) and stores it one block later, so dv/dx get their
            # own fixpoint over the blocks. Where two predecessors disagree we keep the OLDEST
            # definition: the chain it carries really happened; later steps only add to it.
            nb = len(self.blocks)

            def merge_entries(dicts):
                out = {}
                if not dicts:
                    return out
                for key in dicts[0]:
                    vals = [d[key] for d in dicts if key in d]
                    if len(vals) == len(dicts):
                        out[key] = min(vals, key=lambda e: e[0])
                return out

            ex_dv, ex_dx = {}, {}
            for rnd in range(3):                   # converges in 2 for real functions
                cands, cmps = [], []
                for bi in range(nb):
                    pv = [ex_dv[p] for p in range(nb) if bi in self.succ[p] and p in ex_dv]
                    px = [ex_dx[p] for p in range(nb) if bi in self.succ[p] and p in ex_dx]
                    dv, dx = merge_entries(pv), merge_entries(px)
                    e = self._entry(bi)
                    st = (list(e[0]), list(e[1]), list(e[2]))
                    self._run(bi, st, dv, dx, cands, cmps)
                    ex_dv[bi], ex_dx[bi] = dv, dx
        thr_fields = set()
        for _, _, node in cmps:                     # fields a threshold (cmp/tbnz) judges
            thr_fields |= cmp_loads(node)
        for rec in cands:
            rec['event'] = self.event or rec['site_addr'] in self.transition
            if rec['kind'] == 'd':                  # an accumulator nobody reads does nothing
                rec['readers'] = (self.load_cnt.get((rec['base'], rec['off']), 0) >= 2
                                  or (rec['base'], rec['off']) in thr_fields)
        return cands, cmps

    def _run(self, bi, st, dv, dx, cands, cmps):
        for idx in self.blocks[bi][1]:
            self._step(idx, st, dv, dx, cands, cmps)


def node_addrs_list(n):
    s = set()
    node_addrs(n, s)
    return sorted(s)


def join(states):
    out = ([NONE] * 31, [NONE] * 32, [P_NONE] * 31)
    for st in states:
        for n in range(31):
            out[0][n] = taint_merge(out[0][n], st[0][n])
            out[2][n] = st[2][n] if out[2][n] == st[2][n] else (P_NONE if out[2][n] == 0 else out[2][n])
        for n in range(32):
            out[1][n] = taint_merge(out[1][n], st[1][n])
    return out


def eq(a, b):
    return a[0] == b[0] and a[1] == b[1] and a[2] == b[2]


def taint_merge(a, b):
    if (a | b) & TIME:
        return TIME
    if a and b:
        return CONST if (a == CONST and b == CONST) else UNK
    return a or b


def taint_op(operands):
    ts = [t for t in operands if t]
    if not ts:
        return UNK
    if any(t & TIME for t in ts):
        return TIME
    if all(t == CONST for t in ts):
        return CONST
    return UNK


def nearest_start(starts, addr):
    i = bisect.bisect_right(starts, addr) - 1
    return starts[i] if i >= 0 else None


# --- judging the candidates ------------------------------------------------------------------------

# functions that run once per frame but whose vtable is not in the image (dynamic dispatch):
# documented in docs/ABOVE_60_FPS.md and tools/patches.py, so the tool does not discard them
# just because the RTTI scan cannot resolve them.
DOC_PER_FRAME = {BASE + 0x582660: 'wld::fld::player::state::Ship (the ship; '
                                  'see docs/ABOVE_60_FPS.md and the tools/patches.py comments)'}
DRIVER_RE = re.compile(r'(?i)(state|manager|update|calc|ctrl|controller|logic|camera|seq|btl|'
                       r'battle|field|player|npc|chr|party|navigator|trail|gobj|mobj|effect|'
                       r'sound|hud|menu|message|flow|driv|timer|counter)')

GROUPS = (
    (1, re.compile(r'wld::fld::player')),
    (2, re.compile(r'wld::btl')),
    (3, re.compile(r'(?i)camera')),
    (4, re.compile(r'(?i)npc|::chr|hariko|mobj|gobj|projectil|::proj|enemy|toad|kinopio')),
    (5, re.compile(r'(?i)effect|sound|::sfx|::efx|::se::|trail|gfx|::fx|vibration|shake')),
)
GROUP_NAMES = {1: '1. the player and their states (wld::fld::player)',
               2: '2. battles (wld::btl)', 3: '3. the field camera',
               4: '4. enemies, NPCs, hariko, mobj/gobj, projectiles',
               5: '5. effects and sound', 6: '6. the rest'}
KIND_ORDER = {'a': 0, 'c': 1, 'b': 2, 'd': 3, 'e': 4, 'f': 5}
KIND_NAME = {'a': 'fixed step (a)', 'c': 'constant lerp (c)', 'b': 'decay (b)',
             'd': 'frame counter (d)', 'e': '4s vector (e)',
             'f': 'n-frame threshold (f)'}

# candidates rejected in the static triage (2026-11-25, checked with --at one by one): they
# stay in the table with confidence low and the reason, so a rerun keeps the verdict.
REJECTED = {
    0x70006c68b8: 'the fraction it adds is already scaled: the fdiv at 0x6c68b4 is in _LERP_DIVS',
    0x7000953df4: 'object pickup: s2 is a computed velocity anchored to 0, not a field',
    0x70006d9bc4: 'bounce: the velocity flips sign once on touching the ground, not a decay',
}


def group_of(text):
    for g, rx in GROUPS:
        if rx.search(text):
            return g
    return 6


def evidence_of(f, fn_class, callers, depth=0):
    """(rank, text): how sure we are that f runs once per frame. State classes step in vtable
    slot 3 (the "states #3" pattern the patched sites follow: Boat slot 3 = main+0x94dc20);
    managers/sequences/updates drive the world per frame; what those call is frame-driven too."""
    ent = fn_class.get(f)
    if ent:
        cls, slot = ent
        if '::state::' in cls and slot == 3:
            return 5, f'slot 3 of the {cls} vtable (the state step, the "states #3" pattern)'
        if '::state::' in cls:
            return 4, f'slot {slot} of the {cls} vtable (state)'
        if DRIVER_RE.search(cls):
            return 3, f'slot {slot} of the {cls} vtable (per-frame manager)'
        return 2, f'slot {slot} of the {cls} vtable'
    best = (0, '')
    if f in DOC_PER_FRAME:
        best = (3, 'documented per-frame update: ' + DOC_PER_FRAME[f])
    for c in sorted(callers.get(f, ())):
        ce = fn_class.get(c)
        if not ce:
            continue
        if '::state::' in ce[0] and ce[1] == 3:
            return 3, f'called from the step (slot 3) of {ce[0]}'
        if DRIVER_RE.search(ce[0]):
            best = max(best, (2, f'called from {ce[0]} (vtable, per-frame manager)'))
        elif depth == 0:
            deeper, _ = evidence_of(c, fn_class, callers, depth + 1)
            best = max(best, (min(deeper, 2), f'called from {ce[0]}'))
    if best[0]:
        return best
    return 0, 'no per-frame evidence (check the callers below)'


def prop_a(r):
    if r.get('yreg') is not None and r.get('yload'):
        la, lw = r['yload'][0]
        return f'_STEP_CONSTS ({la - BASE:#x}, 0x{lw:08x}, {r["yreg"]})'
    if r.get('sreg') is not None:
        return f'_STEPS ({r["site_addr"] - BASE:#x}, 0x{r["site_word"]:08x}, {r["sreg"]})'
    return (f'a new "_STEP_IMM" helper ({r["site_addr"] - BASE:#x}, 0x{r["site_word"]:08x}, '
            f's{r["vdst"]}) or register the step in an s and use _STEPS')


PROPOSAL = {
    'a': prop_a,
    'b': lambda r: f'_DECAYS ({r["site_addr"] - BASE:#x}, 0x{r["site_word"]:08x}, '
                   f'{r["sreg"] if r["sreg"] is not None else "?"})',
    'c': lambda r: f'_LERPS ({r["site_addr"] - BASE:#x}, 0x{r["site_word"]:08x}, '
                   f'{r["sreg"] if r["sreg"] is not None else "?"})',
    'd': lambda r: f'_COUNTERS ({r["site_addr"] - BASE:#x}, 0x{r["site_word"]:08x})',
    'e': lambda r: f'a new vector helper (the _STEP_CONST4 family) at '
                   f'{r["site_addr"] - BASE:#x} ({r["site_op"]})',
    'f': lambda r: f'tied to the (d) counter of x{r["base"]}+0x{r["off"]:x} ({r["cmp_table"]})',
}

DESCR = {
    'a': lambda r: f'adds {r.get("sign", "+")}{r["ydesc"]} to the field on every call, no dt '
                   '(a step per frame)',
    'b': lambda r: ('the field loses a fixed fraction (' + r['ydesc'] + ') of itself on every '
                    'call, no dt') if r.get('pull') else
                   f'the field is multiplied on every call by {r["ydesc"]} (fixed decay, no dt)',
    'c': lambda r: f'the field covers a fixed fraction ({r["ydesc"]}) of the way to its target '
                   'on every call, no dt (a per-frame lerp)',
    'd': lambda r: f'the field counter {r.get("sign", "+")} 1 per call, no dt '
                   '(counts frames)',
    'e': lambda r: f'the field 4s vector advances by {r["ydesc"]} per call, no dt',
    'f': lambda r: f'threshold "{r["thr"]}" over the field counter (n frames)',
}


def looks_const(node):
    """the factor/step is built only from immediates (the shape of the obvious _STEPS/_LERPS
    entries); factors loaded from fields stay medium (_LERP_LOADS/_POWS shape)."""
    if node is None:
        return False
    k = node[0]
    if k == 'imm':
        return True
    if k == 'op':
        return bool(node[2]) and all(looks_const(c) for c in node[2])
    return False


def confidence(r):
    ev = r['ev_rank']
    if r.get('chain') and r['kind'] in ('a', 'b', 'c'):
        # found through a chain of opaque fcsel/fmul: proven accumulation of a field, but the
        # step sits inside a tree the tool cannot decode; the review table measured it, medium.
        return 'medium' if ev >= 3 else 'low'
    if r['kind'] in ('a', 'b', 'c', 'd') and ev >= 4 and r['group'] <= 2:
        return 'high'
    if r['kind'] in ('a', 'b', 'c', 'd') and ev >= 3:
        return 'medium'
    if ev >= 2:
        return 'medium' if r['kind'] in ('a', 'b', 'c', 'd') else 'low'
    return 'low'


def cmp_loads(node):
    """fields [xN, #off] a compared value derives from: directly, or through `add/sub reg, reg, #1`
    (the counters compared `n frames later` keep their base and offset through the increment)."""
    if node is None:
        return set()
    if node[0] == 'load' and node[3] == 'x':
        return {(node[1], node[2])}
    if node[0] == 'op' and node[1] in ('add', 'sub') and len(node[2]) == 2:
        out = set()
        for k in node[2]:
            out |= cmp_loads(k)
        return out
    return set()


def enrich(cands, cmps, fn_class, callers, patched):
    """class/slot/evidence/group/confidence per candidate; drop sites patches.py already owns."""
    out, excluded = [], 0
    counters = {}
    pats = sorted(patched)

    def near_patch(a):
        """a patched site within 0x40 (same mechanism, already scaled there)."""
        i = bisect.bisect_left(pats, a)
        for j in (i - 1, i):
            if 0 <= j < len(pats) and 0 < abs(pats[j] - a) <= 0x40:
                return pats[j]
        return None

    for r in cands:
        if r['addr'] in patched or r['site_addr'] in patched:
            excluded += 1
            continue
        ent = fn_class.get(r['fn'])
        if not ent and r['fn'] in DOC_PER_FRAME:
            ent = (DOC_PER_FRAME[r['fn']].split(' (')[0], None)
        cls, slot = ent if ent else ('no RTTI', None)
        r['cls'], r['slot'] = cls, slot
        rank, ev = evidence_of(r['fn'], fn_class, callers)
        r['ev_rank'], r['evidence'] = rank, ev
        call_txt = '; '.join(fn_class.get(c, (f'fn {c - BASE:#x}', None))[0]
                             for c in sorted(callers.get(r['fn'], ()))[:5]) or 'none known'
        r['callers'] = call_txt
        r['group'] = group_of(cls if ent else call_txt)
        r['const'] = looks_const(r['ynode'])
        if r['kind'] == 'd':
            counters[(r['fn'], r['base'], r['off'])] = r
        r['conf'] = confidence(r)
        if r['site_addr'] in REJECTED:
            r['conf'] = 'low'
            r['evidence'] += '; REJECTED in the static triage: ' + REJECTED[r['site_addr']]
        else:
            np_ = near_patch(r['site_addr'])
            if np_ is not None:
                r['conf'] = 'low'
                r['evidence'] += (f'; dropped: {abs(np_ - r["site_addr"]):#x} from the '
                                  f'already-patched site {np_ - BASE:#x}')
        if r.get('event'):
            r['conf'] = 'low'
            r['evidence'] += ('; event: the function touches the sound/effect machinery (SE_/MAR_/EMIT) '
                              'or changes state and returns; it runs once per event, not per frame')
        if r['kind'] == 'd' and r.get('readers') is False:
            r['conf'] = 'low'
            r['evidence'] += '; no reader: nobody reloads the field or compares it'
        out.append(r)
    for f, caddr, thr, node in cmps:               # (f): thresholds over the (d) counters
        for base_, off_ in sorted(cmp_loads(node)):
            rec = counters.get((f, base_, off_))
            if rec is None or rec.get('readers') is False:
                continue
            r = dict(rec)
            r.update(kind='f', addr=caddr, word=None, op='cmp', site_addr=caddr,
                     site_word=None, site_op=f'cmp w?, #{thr}', thr=thr, ynode=None,
                     conf='low', ydesc=thr)
            base_rec = counters[(f, base_, off_)]
            r['cmp_table'] = PROPOSAL['d'](base_rec)
            r['conf'] = {'high': 'medium', 'medium': 'medium'}.get(base_rec['conf'], 'low')
            out.append(r)
    return out, excluded


MAX_ROWS = 80                                    # the report stays small enough to review by hand


def see_60(r):
    """What the player would notice at 60 FPS if this site is left as it is."""
    y = str(r.get('ydesc') or '').strip()
    k = r['kind']
    if k == 'd':
        t = ('the counter advances twice per second of real time: everything that counts '
             'frames with it (animations, windows, rates) runs at double speed')
    elif k == 'f':
        t = f'the {y}-"frame" window lasts half as much real time'
    elif k == 'b':
        t = ('the field decays or is multiplied once per real-clock frame: it fades or grows '
             f'twice as fast{f" (factor {y})" if y else ""}')
    elif k == 'c':
        t = ('the lerp toward its target covers twice the distance per second: turns and '
             f'follow-cams look twitchy or cut short{f" (fraction {y})" if y else ""}')
    elif k == 'e':
        t = ('the node position or angle advances twice per second: the path or the animation '
             'runs ahead and can overshoot the end')
    else:
        t = ('the field adds its step once per real-clock frame: at 60 FPS it goes twice as '
             f'fast per second{f" (step {y})" if y else ""}')
    return t


def fmt_cands_md(cands, out_path, stats, patched_excluded, insns=None):
    """the review table: at most MAX_ROWS rows, only sites that hang off a per-frame update
    (RTTI + vtable slot or caller), with no time in their chain, with a reader and not an event;
    each row carries the 8-12 disassembly lines that prove it and the 60 FPS consequence."""
    order = [r for r in cands if r['ev_rank'] >= 2 and r['conf'] != 'low']
    order.sort(key=lambda r: (r['group'], -r['ev_rank'], KIND_ORDER.get(r['kind'], 9), r['addr']))
    sel = order[:MAX_ROWS]
    addr_arr = [i[0] for i in insns] if insns else []

    def snippet(a, back=5, fwd=7):
        """the instructions around the site: that is the proof the row claims."""
        if not addr_arr:
            return []
        p = bisect.bisect_left(addr_arr, a)
        lo, hi = max(0, p - back), min(len(addr_arr), p + fwd)
        out = []
        for j in range(lo, hi):
            ia, _w, imn, iop = insns[j][:4]
            out.append(f'{ia - BASE:#09x}  {imn:<9} {iop}' + ('   <==' if j == p else ''))
        return out

    lines = ['# per-frame step candidates',
             '',
             f'Generated by `tools/find_frame_steps.py` on {time.strftime("%Y-%m-%d %H:%M")}: '
             f'main build {stats["build"]}, {stats["fns_scanned"]:,} functions scanned, '
             f'{len(cands)} candidates ({patched_excluded} already-patched sites excluded); '
             f'{len(order)} pass the filters and the first {len(sel)} are listed '
             '(order: player importance, evidence, kind).',
             '',
             'Filters applied (after the manual review of 2026-11-25): only what hangs off a '
             'per-frame update (RTTI name + vtable slot or callers), no time in the step chain '
             '(including the battle clock [+0xc0]->[+0x10], the object clock '
             '[+0x588]->[+0x20]->[+0x10] and the TB clocks), with a reader of the field (a reload '
             'or a comparison), and what is an event dropped (the function touches the sound/effect '
             'machinery SE_/MAR_/EMIT or changes state and returns). Each row carries the '
             'disassembly that proves it and what a player would see at 60 FPS. The final call is '
             'made with `<venv python> tools/find_frame_steps.py --at 0x...` and measured playing; '
             'no new entry goes into `tools/patches.py` from here without measuring.',
             'The (d)->(f) links share a field; the listed instruction is where the patch would go '
             '(the instruction word goes into the proposal).']
    lines += ['', '## index', '',
              '| # | group | class (RTTI) / slot | addr | field | kind | confidence |',
              '|---|---|---|---|---|---|---|']
    for i, r in enumerate(sel, 1):
        cls = r['cls'] + (f' / slot {r["slot"]}' if r['slot'] is not None else '')
        lines.append('| ' + ' | '.join([
            str(i), GROUP_NAMES[r['group']].split('.')[0], str(cls).replace('|', '/'),
            f'main+{r["site_addr"] - BASE:#x}', f'[x{r["base"]} + 0x{r["off"]:x}]',
            str(KIND_NAME.get(r['kind'], r['kind'])), r['conf']]) + ' |')
    for i, r in enumerate(sel, 1):
        cls = r['cls'] + (f' / slot {r["slot"]}' if r['slot'] is not None else '')
        word = f' word {r["site_word"]:08x},' if r.get('site_word') else ''
        lines += ['', f'### {i}. {cls} — main+{r["site_addr"] - BASE:#x}',
                  '',
                  f'- instruction: `{r["site_op"]}`{word} — kind '
                  f'{KIND_NAME.get(r["kind"], r["kind"])} — field [x{r["base"]} + 0x{r["off"]:x}] '
                  f'— confidence {r["conf"]}',
                  f'- why every frame: {r["evidence"]}',
                  f'- callers: {r["callers"]}',
                  f'- what it looks like: {DESCR.get(r["kind"], lambda x: "?")(r)}',
                  f'- at 60 FPS unpatched: {see_60(r)}',
                  f'- proposed patch: {PROPOSAL.get(r["kind"], lambda x: "?")(r)}']
        sn = snippet(r['site_addr'])
        if sn:
            lines += ['- prueba:', '```asm', *sn, '```']
    with open(out_path, 'w', encoding='utf-8') as fh:
        fh.write('\n'.join(lines) + '\n')


def dump_fn(args):
    """--at: one function, disassembled with the taint annotation (the human-review lens)."""
    global IMAGE
    nso = Nso(args.nso)
    IMAGE = bytes(nso.image)
    out_dir = os.path.join(ROOT, 'build', 'rhythm')
    insns = decode_all(nso, out_dir, args.rebuild)
    funcs, _ = discover(nso)
    starts = [BASE + f for f in sorted(funcs)]
    target = args.at if args.at >= BASE else BASE + args.at
    f = nearest_start(starts, target)
    end = starts[bisect.bisect_right(starts, f)] if bisect.bisect_right(starts, f) < len(starts) \
        else nso.text[0] + nso.text[1] + BASE
    idxs = [i for i, ins in enumerate(insns) if f <= ins[0] < end]
    learned = set()
    jpath = os.path.join(out_dir, 'frame_steps.json')
    if os.path.exists(jpath):
        with open(jpath, encoding='utf-8') as fh:
            learned = {BASE + int(x, 16) for x in json.load(fh).get('dt_returners', [])}
    fn_class = rtti(nso)
    ro_lo, ro_hi = BASE + nso.rodata[0], BASE + nso.rodata[0] + nso.rodata[1]
    r = Func(f, [insns[i] for i in idxs], ro_lo, ro_hi, learned)
    r.solve()
    c, _ = r.collect()
    print(f'# {f:#x} (main+{f - BASE:#x})  {fn_class.get(f, ("no RTTI", ""))[0]} '
          f'slot {fn_class.get(f, ("", None))[1]}  dt-returner: {r.returns_time}')
    sites = {x['site_addr']: x['kind'] for x in c}
    for bi in range(len(r.blocks)):
        st = [list(x) for x in r._entry(bi)]
        print(f'\n## block at main+{(r.blocks[bi][0] * 4 + r.base - BASE):#x}')
        for idx in r.blocks[bi][1]:
            a, w, mn, op, rd, wr, mem, target_i = r.ins[idx]
            before = {('v', n): st[1][n] for k, n in wr if k == 'v' and 0 <= n < 32}
            before.update({('x', n): (st[0][n], st[2][n]) for k, n in wr if k == 'x' and 0 <= n < 31})
            r._step(idx, st, None, None, None, None)
            marks = []
            for key in before:
                if key[0] == 'v':
                    if st[1][key[1]] != before[key]:
                        marks.append(f's{key[1]}={TNAMES[st[1][key[1]]]}')
                else:
                    if (st[0][key[1]], st[2][key[1]]) != before[key]:
                        p = st[2][key[1]]
                        pt = {P_TB: 'TB', P_C0: 'C0', P_CLK: 'CLK', P_RO: 'RO',
                              P_DTCLK: 'DTC'}.get(p, '')
                        marks.append(f'x{key[1]}={TNAMES[st[0][key[1]]]}{("/" + pt) if pt else ""}')
            star = f'   <== candidate {sites[a]}' if a in sites else ''
            print(f'  {a - BASE:#09x}: {mn:9} {op:38} {" ".join(marks)}{star}')


def main():
    ap = argparse.ArgumentParser(description='hunt per-frame step sites in main (see docstring)')
    ap.add_argument('nso', nargs='?', default=DEF_NSO)
    ap.add_argument('--limit', type=int, default=0, help='only the first N functions (smoke run)')
    ap.add_argument('--rebuild', action='store_true', help='redo the decode cache')
    ap.add_argument('--at', type=lambda s: int(s, 0), default=0,
                    help='dump one function with its taint (main-relative or absolute)')
    ap.add_argument('--json', default='')
    ap.add_argument('--md', default='')
    ap.add_argument('--keep-patched', action='store_true',
                    help='do not drop sites tools/patches.py already owns (used to check the '
                         'tool against known cases, e.g. the boat)')
    args = ap.parse_args()
    if args.at:
        dump_fn(args)
        return 0
    out_dir = os.path.join(ROOT, 'build', 'rhythm')
    os.makedirs(out_dir, exist_ok=True)
    json_path = args.json or os.path.join(out_dir, 'frame_steps.json')
    md_path = args.md or os.path.join(out_dir, 'candidates.md')

    global IMAGE
    nso = Nso(args.nso)
    IMAGE = bytes(nso.image)
    if not nso.build_id.startswith(PINNED_BUILD):
        print(f'WARNING: build id {nso.build_id[:16]} != pinned {PINNED_BUILD}: addresses may '
              'mean something else on this build')
    insns = decode_all(nso, out_dir, args.rebuild)
    funcs, _ = discover(nso)
    starts = [BASE + f for f in sorted(funcs)]
    fn_class = rtti(nso)
    ro_lo, ro_hi = BASE + nso.rodata[0], BASE + nso.rodata[0] + nso.rodata[1]

    callers = collections.defaultdict(set)
    by_func = collections.defaultdict(list)
    for i, ins in enumerate(insns):
        f = nearest_start(starts, ins[0])
        by_func[f].append(i)
        if ins[2] == 'bl' and ins[7] >= 0:
            t = nearest_start(starts, ins[7])
            if t is not None:
                callers[t].add(f)

    sys.path.insert(0, HERE)
    import patches as patches_mod
    patched = ({a for a in patches_mod.PATCHES if BASE <= a < BASE + nso.size}
               if not args.keep_patched else set())

    def run(learned):
        ret_time, all_cands, all_cmps = set(), [], []
        fs = starts[:args.limit] if args.limit else starts
        for k, f in enumerate(fs):
            idxs = by_func.get(f)
            if not idxs:
                continue
            r = Func(f, [insns[i] for i in idxs], ro_lo, ro_hi, learned)
            r.solve()
            if r.returns_time:
                ret_time.add(f)
            c, cm = r.collect()
            for i, thr, node in cm:
                all_cmps.append((f, r.ins[i][0], thr, node))
            all_cands += c
            if k and k % 3000 == 0:
                print(f'  {k}/{len(fs)} functions, {len(all_cands)} raw candidates '
                      f'({time.time() - t0:.0f} s)', flush=True)
        return ret_time, all_cands, all_cmps

    t0 = time.time()
    learned, prev = set(), None
    cands, cmps = [], []
    for it in range(3):                       # fixpoint: functions whose v0 is a dt
        learned, cands, cmps = run(learned)
        print(f'pass {it}: {len(learned)} dt-returners, {len(cands)} raw candidates '
              f'({time.time() - t0:.0f} s)', flush=True)
        if learned == prev:
            break
        prev = set(learned)

    cands, excluded = enrich(cands, cmps, fn_class, callers, patched)
    fmt_cands_md(cands, md_path, {'build': nso.build_id[:16], 'fns': len(starts),
                                  'fns_scanned': len(by_func), 'dt': len(learned)}, excluded,
                 insns)
    counts = collections.Counter((r['group'], r['conf']) for r in cands)
    kinds = collections.Counter(r['kind'] for r in cands)
    stats = {'build': nso.build_id, 'fns_scanned': len(by_func),
             'dt_returners': [f'{f - BASE:x}' for f in sorted(learned)],
             'excluded_patched': excluded, 'by_group_conf': {f'{g}/{c}': n for (g, c), n in
                                                             sorted(counts.items())},
             'by_kind': dict(kinds),
             'candidates': [{k: (v if k != 'ynode' else str(v)) for k, v in r.items()}
                            for r in sorted(cands, key=lambda r: (r['group'], -r['ev_rank'],
                                                                  KIND_ORDER.get(r['kind'], 9),
                                                                  r['addr']))]}
    with open(json_path, 'w', encoding='utf-8') as fh:
        json.dump(stats, fh, ensure_ascii=False, indent=1)
    for key, n in sorted(counts.items()):
        print(f'  group {key[0]} {key[1]}: {n}')
    print('kinds:', dict(kinds))
    print(f'report: {md_path}\njson:   {json_path}\ntotal {time.time() - t0:.0f} s')
    return 0


if __name__ == '__main__':
    sys.exit(main())
