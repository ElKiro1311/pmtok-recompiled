"""Differential and pacing test for the per-frame patches (tools/patches.py).

Test A (bit-exact, 30 FPS): for every address in PATCHES, the original instruction
(gen.render_single(gen.lift(a), a, None, set())) and the patched code (PATCHES[a](gen, a))
run on the same state: 1000 random states (fixed seed; floats in [-50, 50], zeros and
exact integers, small and large), then again with the object clock slower than the base
one (clock dt = 1.0 and 0.5 with w = 2). Registers, flags and memory must match bit for
bit; every difference is a FAIL with the address, the field and both values.

Test B (pacing): one game second at 30/60/90/120/144/240 FPS and at 120 FPS with +-10%
frame-time jitter. The per-frame counters (the dt_count sites) count 30 +- 1 times; the
step sums (_STEPS, _STEP_CONSTS, _STEP_CONST4S, _RESULTS), the final decay/lerp values
(_DECAYS, _POWS, _LERPS, _LERP_DIVS, starting from 1) and the whole-unit/ms/loop totals
must match the 30 FPS run within 2%. Sites that only make sense inside their surrounding
loop (the gravity loops, the speed curve, the fall decomposition) are listed as excluded.

The dt_count/dt_step helpers are the real ones, copied out of tools/gamelib_entry.c; the
page of 0x700184a020 is reserved with VirtualAlloc and holds a fake sys::Time (+0x44 w,
+0x48 ticks at 320320 per unit, the two clocks at +0x58 and +0x90, the object clock of
0x500a8c at +0).

Usage:
    python tools/test_patches.py [--states N] [--seed S] [--only HEXADDR] [--no-a] [--no-b] [NSO]

    EOWRECOMP_TEST_PATCHES=<file.py> runs against an alternate patches module: a copy of
    patches.py with the 0.11.0 bug (VSF32(0) instead of VSF32(2) in _whole_patch) must
    FAIL at 0x8da640 and 0x8da6bc in test A.

Output: one line per FAIL and a final `patches: N ok, M fail`; exit code 1 on fails.
Takes well under 2 minutes (no game, no emulator: both sides are generated C).
"""
import argparse
import importlib.util
import os
import random
import re
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BASE = 0x7000000000
NSO = os.path.join(ROOT, 'extracted', 'exefs', 'main')
CLANG_DIR = r'C:\msys64\ucrt64\bin'
BUILD = os.path.join(ROOT, 'build', 'test_patches')

B_FPS = ((30, 0), (60, 0), (90, 0), (120, 0), (144, 0), (240, 0), (120, 1))  # (fps, +-10% jitter)

EXCL = {
    1: 'gravity: the patch replaces the whole loop (test A covers the 30 FPS path it keeps)',
    2: 'speed curve: no-op at 30 FPS, it needs the loop around 0x57d580 to pace',
    3: 'fall: needs the /30 and *k of the surrounding code ((2-k) alone is not FPS-invariant)',
    4: 'resolution: sizes of render targets, not time',
}

SITE_STRUCT = '''typedef struct Site {
    void (*o)(Cpu *);
    void (*p)(Cpu *);
    uint64_t addr;
    unsigned char cat;        /* 0: excluded from test B, 1: counter, 2: step sum, 3: decay/lerp, 4: total */
    unsigned char mode;
    int p1, p2, p3, p4;
    float f1;
    unsigned char xpin;       /* x register pinned to the fake time page (255: none) */
    unsigned char npin;
    unsigned char vpin[2];    /* v registers fed with the object-clock dt (255: none) */
    float vpina[2], vpinb[2]; /* pinned value = vpina * dt + vpinb */
    unsigned char nsrc;       /* fp sources of the original to preset in test B (cat 2 mode 1) */
    unsigned char srcs[2];
    unsigned char excl;       /* why a cat == 0 site is not paced (EXCL in test_patches.py) */
} Site;
extern const Site sites[];
extern const int nsites;
'''


def classify(body, mn, op, want):
    """Category, harness parameters and pins of one site, from the generated patch body
    and the original instruction word (kind detection follows the body, not a duplicate
    list, so future patches either classify or fail generation loudly)."""
    def rx(p):
        r = re.search(p, body)
        assert r, 'patch body does not match ' + p
        return r
    if 'res_scale(' in body or 'res_out(' in body:
        return dict(cat=0, excl=4, kind='resolution')
    if 'dtstep_verlet' in body:
        return dict(cat=0, excl=1, kind='gravity loop', vpins=[(2, 1.0, 0.0)])
    if 'goto L_700057d8f4' in body:
        return dict(cat=1, mode=5, p1=23, p2=0x120, kind='boots counter')
    if 'd = VSF32(8) / VSF32(10)' in body:
        return dict(cat=0, excl=2, kind='speed curve')
    if 'dt_fld(t_w' in body:
        wd = int(rx(r'c->x\[(\d+)\] = dtstep_whole\(t_w').group(1))
        return dict(cat=4, mode=0, p1=wd, p2=2, p3=1, kind='watch', vpins=[(2, 0.0, 2.0)])
    if 'dt_fld(t_tr' in body:
        reg = int(rx(r'VSF32\((\d+)\) = dtstep_loop\(t_tr').group(1))
        return dict(cat=4, mode=2, p1=reg, kind='trail', xpin=8)
    if 'dtstep_loop(c->x[9]' in body:
        return dict(cat=4, mode=3, p1=8, kind='objstep', xpin=9)
    if 't_c2' in body:
        return dict(cat=4, mode=4, p1=11, kind='clock2step', xpin=8)
    if 'dtstep_ms' in body:
        return dict(cat=4, mode=1, kind='ms', vpins=[(8, 16.6833, 0.0)])
    if 'float dt_b' in body:
        src = int(rx(r'float dt_b = VSF32\((\d+)\)').group(1))
        out = int(rx(r'c->x\[(\d+)\] = dtstep_whole').group(1))
        return dict(cat=4, mode=6, p1=out, p2=src, kind='boots samples', vpins=[(src, 1.0, 0.0)])
    if 'dt_units()' in body:
        dst, dtreg, onereg = (int(g) for g in rx(r'fp_op_s\(c, FOP_MAXNM, (\d+), (\d+), (\d+)\)').groups())
        return dict(cat=4, mode=5, p1=dst, p2=dtreg, p3=onereg, kind='fmax step', vpins=[(dtreg, 1.0, 0.0)])
    if 'dtstep_whole(' in body:
        wd = int(rx(r'c->x\[(\d+)\] = dtstep_whole\(').group(1))
        src = int(rx(r'dtstep_whole\([^,]+, VSF32\((\d+)\)\)').group(1))
        return dict(cat=4, mode=0, p1=wd, p2=src, p3=0, kind='whole units', vpins=[(src, 1.0, 0.0)])
    m = re.search(r'float k = dt_step\(\d+\); if \(k < 1\.0f\) VSF32\((\d+)\) = 1\.0f - powf\(1\.0f - VSF32\(\1\), k\); \}', body)
    if m:
        base = int(re.search(r'\[x(\d+), ', op).group(1))
        off = int(re.search(r'#(0x[0-9a-f]+)', op).group(1), 16)
        return dict(cat=3, mode=3, p1=int(m.group(1)), p2=base, p3=off, kind='lerp load')
    m = re.search(r'float k = dt_step\(\d+\); if \(k < 1\.0f\) VSF32\((\d+)\) = powf\(VSF32\(\1\), k\); \}', body)
    if m:
        return dict(cat=3, mode=1, p1=int(m.group(1)), p2=8, p3=0x1d0, kind='pow')
    m = re.search(r'VSF32\((\d+)\) \*= dt_step', body)
    if m:
        reg = int(m.group(1))
        return dict(cat=2, mode=1, p1=reg, kind='const', srcs=True)
    m = re.search(r'\(&VSF32\((\d+)\)\)\[i\] \*= k', body)
    if m:
        base = int(re.search(r'\[x(\d+), ', op).group(1))
        off = int(re.search(r'#(0x[0-9a-f]+)', op).group(1), 16)
        return dict(cat=2, mode=2, p1=int(m.group(1)), p2=base, p3=off, kind='const4')
    if '(2.0f - k)' in body:
        return dict(cat=0, excl=3, kind='fall')
    if 'dt_count(' in body:
        # the dt_count family
        if 'float n = VSF32(0);' in body:
            return dict(cat=1, mode=3, kind='float countdown')
        if 'VSF32(10) = 0.0f;' in body:
            return dict(cat=1, mode=4, kind='lean spring')
        if '|= 1;' in body:
            return dict(cat=1, mode=2, p1=19, p2=0x580, kind='dust')
        if 'c->x[8] = 0;' in body:
            return dict(cat=1, mode=1, kind='cmp counter')
        rn = int(rx(r'uint32_t n = \(uint32_t\)c->x\[(\d+)\]').group(1))
        down = 'int held' in body
        return dict(cat=1, mode=0, p1=want & 31, p2=rn, p3=(-1 if down else 1), kind='counter')
    if 'fp_op_s(c, FOP_' in body:
        # the scaled kinds: the patch scales reg by k, the original combines it
        if '1.0f / (1.0f - powf(1.0f - 1.0f / ' in body:
            kind = 'div'
        elif '1.0f - powf(1.0f - ' in body:
            kind = 'lerp'
        elif 'powf(VSF32' in body:
            kind = 'mul'
        else:
            kind = 'add'
        reg = int(rx(r'float k = dt_step\(\d+\), s = VSF32\((\d+)\);').group(1))
        regs = [int(t[1:]) for t in re.split(r',\s*', op) if re.fullmatch(r's\d+', t.strip())]
        assert mn in ('fadd', 'fsub', 'fmul', 'fdiv') and len(regs) == 3, f'{mn} {op}'
        d, n, m2 = regs
        assert reg in (n, m2), f'register {reg} is not a source of {mn} {op}'
        other = n if m2 == reg else m2
        if kind == 'mul':
            return dict(cat=3, mode=0, p1=d, p2=reg, p3=other, kind=kind)
        if kind in ('lerp', 'div'):
            return dict(cat=3, mode=2, p1=d, p2=reg, p3=other, f1=(0.5 if kind == 'lerp' else 11.0), kind=kind)
        # 'add': the scaled register feeds the sum (or the product of an fmul orig)
        ratio = mn == 'fmul'  # an fmul under the 'add' kind contributes a factor, not a summand
        if ratio:
            assert d == other, f'fmul under the add kind needs the value in the destination: {mn} {op}'
        assert not (n == m2 == reg), f'both sources are the scaled register: {mn} {op}'
        return dict(cat=2, mode=0, p1=d, p2=reg, p3=other, p4=(1 if ratio else 0), kind=kind)
    raise AssertionError('unclassified patch body at the end of classify()')


def f2b(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


def build_cases(states, seed, path):
    """1000 states: floats in [-50, 50], zeros and exact integers (small and large);
    31 x-window offsets (8-aligned) + nzcv + 32 v-lo words = 512 bytes per case."""
    r = random.Random(seed)
    out = bytearray()
    for _ in range(states):
        for _ in range(31):
            out += struct.pack('<Q', r.randrange(0, 0x800) & ~7)
        out += struct.pack('<Q', r.getrandbits(4) << 28)
        for _ in range(32):
            k = r.random()
            if k < 0.40:
                f = r.uniform(-50.0, 50.0)
            elif k < 0.55:
                f = float(r.randint(-50, 50))
            elif k < 0.65:
                f = r.choice((0.0, -0.0, 1.0, -1.0, 0.5, 2.0))
            elif k < 0.75:
                f = float(r.randint(-10, 10))
            elif k < 0.85:
                f = float(r.choice((1000, -1000, 1 << 24, -(1 << 24), 1 << 30)))
            else:
                f = r.uniform(-50.0, 50.0) * r.choice((1.0, 1.0, 0.001))
            out += struct.pack('<Q', f2b(f))   # one u64 per register: float in the low half, upper lanes 0
    with open(path, 'wb') as fh:
        fh.write(out)


def main():
    ap = argparse.ArgumentParser(description='differential + pacing test of tools/patches.py')
    ap.add_argument('--states', type=int, default=1000)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--only', type=str, default='', help='test only this address (hex, with or without 0x)')
    ap.add_argument('--no-a', action='store_true')
    ap.add_argument('--no-b', action='store_true')
    ap.add_argument('nso', nargs='?', default=NSO)
    args = ap.parse_args()
    only = int(args.only, 0) if args.only else 0
    t0 = time.time()

    mod_path = os.environ.get('EOWRECOMP_TEST_PATCHES')
    if mod_path:
        spec = importlib.util.spec_from_file_location('patches_under_test', mod_path)
        patches = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(patches)
    else:
        sys.path.insert(0, HERE)
        import patches
    sys.path.insert(0, HERE)
    import gen

    m = gen.Module('main', args.nso, BASE, simd='c')

    os.makedirs(BUILD, exist_ok=True)
    cases = os.path.join(BUILD, 'cases.bin')
    if not args.no_a:
        build_cases(args.states, args.seed, cases)

    # generate o_/p_ pairs and the site table
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    funcs, rows, excluded = [], [], []
    for a in sorted(patches.PATCHES):
        if a >= 0x7008000000:  # (another module: setjmp / longjmp, not a matter of time)
            continue
        want = m.word(a)
        d = next(md.disasm(struct.pack('<I', want), 0), None)
        mn, op = (d.mnemonic, d.op_str) if d else ('?', '')
        orig = '\n    '.join(m.render_single(m.lift(a), a, None, set()))
        body = patches.PATCHES[a](m, a)  # also validates expect() on every site
        s = classify(body, mn, op, want)
        on, pn = f'o_{a:x}', f'p_{a:x}'
        funcs.append(f'static void {on}(Cpu *c) {{\n    {orig}\n}}')
        labels = sorted(set(re.findall(r'goto (L_[0-9a-fA-F]+)', body)))
        label_lines = '\n'.join(f'    {lb}: ;' for lb in labels)
        funcs.append(f'static void {pn}(Cpu *c) {{\n    {body}\n{label_lines}\n}}')
        pins = s.get('vpins', [])
        srcs = s.get('srcs') if s.get('srcs') is True else s.get('srcs', [])
        if srcs is True:  # the fp sources of the original, without the patched register
            regs = [int(t[1:]) for t in re.split(r',\s*', op) if re.fullmatch(r's\d+', t.strip())]
            srcs = sorted({r for r in regs if r != s['p1']})
        srcs = (srcs + [255, 255])[:2]
        pins2 = (pins + [(255, 0.0, 0.0), (255, 0.0, 0.0)])[:2]
        f1 = s.get('f1', 0.0)
        rows.append('{%s, %s, 0x%010xull, %d, %d, %d, %d, %d, %d, %.9g, %d, %d, {%d, %d}, {%.9g, %.9g}, {%.9g, %.9g}, %d, {%d, %d}, %d},' % (
            on, pn, a, s['cat'], s.get('mode', 0), s.get('p1', 0), s.get('p2', 0), s.get('p3', 0), s.get('p4', 0), f1,
            s.get('xpin', 255), len(pins), pins2[0][0], pins2[1][0],
            pins2[0][1], pins2[1][1], pins2[0][2], pins2[1][2], len(srcs), srcs[0], srcs[1], s.get('excl', 0)))
        if s['cat'] == 0:
            excluded.append((a, EXCL[s['excl']]))

    # dt_count / dt_step, verbatim from tools/gamelib_entry.c
    with open(os.path.join(HERE, 'gamelib_entry.c')) as fh:
        gl = fh.read()
    start = gl.index('int dt_count(uint64_t key) {')
    end = gl.index('GAMELIB_EXPORT const GameLibTables')
    dt_helpers = gl[start:end]
    assert 'float dt_step(int site) {' in dt_helpers and dt_helpers.rstrip().endswith('}')

    header = '/* generated by tools/test_patches.py — do not edit (see that file) */\n#include "cpu.h"\n\n' + SITE_STRUCT
    with open(os.path.join(BUILD, 'test_patches_sites.h'), 'w') as fh:
        fh.write(header)
    tests_c = os.path.join(BUILD, 'tests.c')
    with open(tests_c, 'w') as fh:
        fh.write('/* generated by tools/test_patches.py — do not edit (see that file) */\n')
        fh.write('#include "cpu.h"\n\n/* dt_count / dt_step, verbatim from tools/gamelib_entry.c */\n')
        fh.write(dt_helpers + '\n\n')
        fh.write('\n\n'.join(funcs) + '\n\n#include "test_patches_sites.h"\n\nconst Site sites[] = {\n    ')
        fh.write('\n    '.join(rows))
        fh.write(f'\n}};\nconst int nsites = {len(rows)};\n')

    # compile: clang from C:/msys64/ucrt64/bin, its PATH inside this subprocess (like the other tests)
    clang = os.path.join(CLANG_DIR, 'clang.exe')
    if not os.path.exists(clang):
        sys.exit(f'clang not found at {clang}')
    exe = os.path.join(BUILD, 'test_patches.exe')
    env = dict(os.environ)
    env['PATH'] = CLANG_DIR + os.pathsep + env.get('PATH', '')
    cmd = [clang, '-O1', '-fno-strict-aliasing', '-Wno-unused-label', '-DEOW_RUNTIME', f'-I{ROOT}/runtime', f'-I{BUILD}',
           '-o', exe, tests_c, os.path.join(HERE, 'test_patches_harness.c')]
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[-6000:])
        sys.exit(f'compile failed ({r.returncode})')

    fails = {}

    def run(mode, argv):
        r = subprocess.run([exe, mode] + argv, env=env, capture_output=True, text=True)
        out = r.stdout
        if r.stderr:
            print(r.stderr, end='')
        for ln in out.splitlines():
            mm = re.match(r'FAIL ([AB]) 0x([0-9a-f]+)', ln)
            if mm:
                fails.setdefault(int(mm.group(2), 16), []).append(ln)
        print(out, end='')
        return r.returncode

    print(f'test A: {len(rows)} sites x {args.states} states x 3 passes '
          f'(w = 2; object-clock dt = 2.0, 1.0, 0.5)')
    if not args.no_a:
        run('A', [cases, f'{only:x}' if only else ''])
    print(f'test B: one game second at {"/".join(str(f) for f, _ in B_FPS[:-1])} FPS '
          f'+ 120 with +-10% jitter')
    if not args.no_b:
        run('B', [f'{only:x}' if only else ''])
    if excluded:
        print(f'not paced in test B ({len(excluded)}):')
        for a, why in excluded:
            print(f'  0x{a:010x}  {why}')
    ok = len(rows) - len(fails)
    print(f'patches: {ok} ok, {len(fails)} fail  ({time.time() - t0:.1f} s)')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
