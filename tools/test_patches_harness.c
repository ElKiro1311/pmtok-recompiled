/* Driver for tools/test_patches.py (generated tests.c + test_patches_sites.h).
   Mode A: differential — the original instruction and the patch of every site run on
   identical random states at 30 FPS (w = 2; the object clock slow in passes 2 and 3);
   registers, flags and memory must match bit for bit.
   Mode B: pacing — one game second per site at 30/60/90/120/144/240 FPS (+ 120 with
   +-10% jitter) against the real dt_count/dt_step and a fake sys::Time page. */
#include "cpu.h"
#include "test_patches_sites.h"

float rt_res_scale(void) { return 1.0f; }  // (the console's own resolution: the app exports it)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define TIME_PTR  0x700184a020ull   /* runtime heap pointer -> the clock table */
#define TIME_STR  0x700184a100ull   /* the fake sys::Time it points at */
#define TICK_UNIT 320320ull         /* ticks of one 60 FPS frame */
#define TICK_SEC  (TICK_UNIT * 60)  /* one game second: 19219200 */

#define WIN_LO 0x400                /* guest memory window: [W-0x400, W+0x1800) */
#define WIN_HI 0x1800
#define WIN_BYTES (WIN_LO + WIN_HI)
#define TPAGE_LO 0xe0                /* fake time page: [T-0xe0, T+0x100) */
#define TPAGE_BYTES 0x1e0
#define FAIL_CAP 120

static unsigned char *blk;
static unsigned char *snap;         /* guest memory + time page as the original left them */
static uint64_t W;                  /* host base of the guest memory window */
static uint64_t rng;
static int fail_lines;

static uint64_t rnd(void) { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return rng; }

static void fill(uint64_t at, size_t bytes, uint64_t seed) {
    uint64_t *p = (uint64_t *)at;
    rng = seed;
    for (size_t i = 0; i < bytes / 8; i++) p[i] = rnd();
}

static uint64_t hashr(uint64_t at, size_t bytes) {
    uint64_t *p = (uint64_t *)at, h = 1469598103934665603ull;
    for (size_t i = 0; i < bytes / 8; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static uint32_t u32(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

static float g_cdt = 2.0f;          /* dt of the object clocks (w stays 2.0 in mode A) */

static void set_time(void) {
    uint64_t t = TIME_STR;
    *(uint64_t *)TIME_PTR = t;
    *(float *)(t + 0x44) = 2.0f;                 /* w: units of the base clock */
    *(uint64_t *)(t + 0x48) = TICK_UNIT * 2;     /* base ticks (unused at 30 FPS) */
    *(float *)(t + 0x10) = g_cdt;                /* the object clock of 0x500a8c: dt +0x10, acc +0x28, frame +0x30 */
    *(uint64_t *)(t + 0x28) = TICK_UNIT * 3;
    *(uint64_t *)(t + 0x30) = TICK_UNIT;
    *(float *)(t + 0x68) = g_cdt;                /* clock 1: dt +0x68, acc +0x80, frame +0x88 */
    *(uint64_t *)(t + 0x80) = TICK_UNIT * 3;
    *(uint64_t *)(t + 0x88) = TICK_UNIT;
    *(float *)(t + 0xa0) = g_cdt;                /* clock 2: dt +0xa0, acc +0xb8, frame +0xc0 */
    *(uint64_t *)(t + 0xb8) = TICK_UNIT * 3;
    *(uint64_t *)(t + 0xc0) = TICK_UNIT;
}

static void set_time_b(float w, uint64_t tf) {
    uint64_t t = TIME_STR;
    *(uint64_t *)TIME_PTR = t;
    *(float *)(t + 0x44) = w;
    *(float *)(t + 0x10) = w;  *(uint64_t *)(t + 0x28) += tf;  *(uint64_t *)(t + 0x30) = tf;
    *(float *)(t + 0x68) = w;  *(uint64_t *)(t + 0x80) += tf;  *(uint64_t *)(t + 0x88) = tf;
    *(float *)(t + 0xa0) = w;  *(uint64_t *)(t + 0xb8) += tf;  *(uint64_t *)(t + 0xc0) = tf;
}

static void build_cpu(Cpu *c, const uint64_t *cs, const Site *s) {
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 31; i++) c->x[i] = W + cs[i];   /* all x inside the window, 8-aligned */
    if (s->xpin < 32) c->x[s->xpin] = TIME_STR;
    c->nzcv = cs[31];
    for (int i = 0; i < 32; i++) c->v[i] = (__uint128_t)cs[32 + i];
    for (int k = 0; k < 2 && k < s->npin; k++)          /* the dt inputs of the clocked patches */
        c->v[s->vpin[k]] = (__uint128_t)u32(s->vpina[k] * g_cdt + s->vpinb[k]);
}

static void fail_line(const Site *s, int j, int pass, const char *what, const char *vals) {
    if (fail_lines < FAIL_CAP)
        printf("FAIL A 0x%010llx case %d pass %d %s %s\n",
               (unsigned long long)s->addr, j, pass, what, vals);
    fail_lines++;
}

static int note_lines;

/* NaN payload is not game-visible state: a scaled fp op quiets a signaling NaN
   (the quiet bit is set) where the original instruction would pass the bits through.
   Everything else must match bit for bit. */
static void quiet_nans(Cpu *c) {
    uint32_t *lanes = (uint32_t *)c->v;
    for (int i = 0; i < 128; i++) {
        uint32_t x = lanes[i];
        if ((x & 0x7f800000u) == 0x7f800000u && (x & 0x007fffffu)) lanes[i] = 0x7fc00000u;
    }
}

static const char *cpu_field(size_t off, unsigned long long *ov, unsigned long long *pv,
                             const Cpu *o, const Cpu *p) {
    static char b[16];
    if (off < 256) sprintf(b, "x%d", (int)(off / 8));
    else if (off == 256) sprintf(b, "sp");
    else if (off == 264) sprintf(b, "pc");
    else if (off == 272) sprintf(b, "nzcv");
    else if (off == 320) sprintf(b, "fpcr");
    else if (off == 328) sprintf(b, "fpsr");
    else if (off >= 512) sprintf(b, "v%d", (int)((off - 512) / 16));
    else sprintf(b, "off%d", (int)off);
    const uint64_t *a = (const uint64_t *)o, *q = (const uint64_t *)p;
    *ov = a[off / 8]; *pv = q[off / 8];
    return b;
}

static int cmp_state(const Site *s, int j, int pass, const Cpu *o, const Cpu *p,
                     uint64_t hbo, uint64_t hto, uint64_t hbp, uint64_t htp) {
    if (memcmp(o, p, sizeof(Cpu)) == 0 && hbo == hbp && hto == htp) return 0;
    Cpu no = *o, np = *p;   /* the NaN-tolerant copies, only built on the slow path */
    quiet_nans(&no);
    quiet_nans(&np);
    if (memcmp(&no, &np, sizeof(Cpu)) == 0 && hbo == hbp && hto == htp) {
        if (note_lines < 40)
            printf("NOTE A 0x%010llx case %d pass %d: only NaN payloads differ (sNaN quieted by the scaled fp op)\n",
                   (unsigned long long)s->addr, j, pass);
        note_lines++;
        return 0;
    }
    if (memcmp(&no, &np, sizeof(Cpu)) != 0) {
        const unsigned char *a = (const unsigned char *)o, *b = (const unsigned char *)p;
        size_t d = 0;
        while (a[d] == b[d]) d++;
        unsigned long long ov, pv;
        const char *name = cpu_field(d, &ov, &pv, o, p);
        char vals[80];
        sprintf(vals, "o=%016llx p=%016llx", ov, pv);
        fail_line(s, j, pass, name, vals);
        return 1;
    }
    struct { uint64_t lo; size_t bytes; size_t off0; const char *n; } rg[2] = {
        { W - WIN_LO, WIN_BYTES, WIN_LO, "mem" },
        { TIME_STR - TPAGE_LO, TPAGE_BYTES, TPAGE_LO, "time" },
    };
    for (int r = 0; r < 2; r++) {
        uint64_t ho = r ? hto : hbo, hp = r ? htp : hbp;
        if (ho == hp) continue;
        const unsigned char *live = (const unsigned char *)rg[r].lo;
        const unsigned char *was = snap + (r ? WIN_BYTES : 0);
        size_t d = 0;
        while (d < rg[r].bytes && was[d] == live[d]) d++;
        unsigned long long ov, pv;
        memcpy(&ov, was + (d & ~7), 8);
        memcpy(&pv, live + (d & ~7), 8);
        char name[24], vals[80];
        sprintf(name, "%s+0x%llx", rg[r].n, (unsigned long long)((d & ~7) - rg[r].off0));
        sprintf(vals, "o=%016llx p=%016llx", ov, pv);
        fail_line(s, j, pass, name, vals);
        return 1;
    }
    return 0;
}

static int run_a(const char *cases_path, uint64_t only) {
    FILE *f = fopen(cases_path, "rb");
    if (!f) { printf("FATAL: cannot open %s\n", cases_path); return 2; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint64_t *cases = malloc((size_t)sz);
    if (!cases || fread(cases, 1, (size_t)sz, f) != (size_t)sz) { printf("FATAL: short read\n"); return 2; }
    fclose(f);
    int ncases = (int)(sz / 512), sites_run = 0, fails = 0;
    for (int si = 0; si < nsites; si++) {
        const Site *s = &sites[si];
        if (only && s->addr != only) continue;
        sites_run++;
        for (int pass = 0; pass < 3; pass++) {
            g_cdt = pass == 0 ? 2.0f : pass == 1 ? 1.0f : 0.5f;  /* object clock: equal, then 2x and 4x slower */
            for (int j = 0; j < ncases; j++) {
                const uint64_t *cs = cases + (size_t)j * 64;
                uint64_t seed = (uint64_t)j * 0x9E3779B97F4A7C15ull + (uint64_t)si * 0x2545F4914F6CDD1Dull
                              + (uint64_t)pass * 0x100000001b3ull;
                Cpu o, p;
                fill(W - WIN_LO, WIN_BYTES, seed);
                fill(TIME_STR - TPAGE_LO, TPAGE_BYTES, seed ^ 0xA5A5A5A5A5A5A5A5ull);
                set_time();
                build_cpu(&o, cs, s);
                s->o(&o);
                memcpy(snap, (void *)(W - WIN_LO), WIN_BYTES);
                memcpy(snap + WIN_BYTES, (void *)(TIME_STR - TPAGE_LO), TPAGE_BYTES);
                uint64_t hbo = hashr(W - WIN_LO, WIN_BYTES), hto = hashr(TIME_STR - TPAGE_LO, TPAGE_BYTES);
                fill(W - WIN_LO, WIN_BYTES, seed);
                fill(TIME_STR - TPAGE_LO, TPAGE_BYTES, seed ^ 0xA5A5A5A5A5A5A5A5ull);
                set_time();
                build_cpu(&p, cs, s);
                s->p(&p);
                uint64_t hbp = hashr(W - WIN_LO, WIN_BYTES), htp = hashr(TIME_STR - TPAGE_LO, TPAGE_BYTES);
                fails += cmp_state(s, j, pass, &o, &p, hbo, hto, hbp, htp);
            }
        }
    }
    free(cases);
    printf("A: ran %d sites x %d cases x 3 passes, fails=%d%s\n", sites_run, ncases, fails,
           fail_lines >= FAIL_CAP ? " (more suppressed)" : "");
    return fails ? 1 : 0;
}

static const int BFPS[7] = {30, 60, 90, 120, 144, 240, 0};

static double measure_b(const Site *s, int fps, int jitter) {
    Cpu cv;
    Cpu *c = &cv;                    /* VSF32 and the patch bodies address the Cpu through a pointer */
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 31; i++) c->x[i] = W + 0x400 + 8 * i;  /* stable addresses: the dt_count/dt_step keys */
    if (s->xpin < 32) c->x[s->xpin] = TIME_STR;
    *(uint64_t *)(TIME_STR + 0x28) = 0;   /* the run's clock accumulators restart */
    *(uint64_t *)(TIME_STR + 0x80) = 0;
    *(uint64_t *)(TIME_STR + 0xb8) = 0;
    double cum = 0;
    uint64_t prev = 0;
    long long count = 0;
    double sum = 0, acc = 1.0, total = 0;
    for (int i = 0; i < fps; i++) {
        double dur = jitter ? ((i & 1) ? 1.1 : 0.9) / fps : 1.0 / fps;  /* jitter pairs average to real time */
        cum += dur;
        uint64_t tot = (uint64_t)(TICK_SEC * cum + 0.5), tf = tot - prev;
        prev = tot;
        float w = (float)((double)tf / TICK_UNIT);
        *(uint64_t *)(TIME_STR + 0x48) += tf;   /* base clock: monotonic across all runs */
        set_time_b(w, tf);
        float before = 0.0f;
        switch (s->cat * 16 + s->mode) {
        case 16 + 0: c->x[s->p2] = 5000; break;                       /* int counter: n every frame */
        case 16 + 1: c->x[8] = 0x59; break;
        case 16 + 2: *(unsigned char *)(c->x[s->p1] + s->p2) = 0; break;
        case 16 + 3: VSF32(0) = 1000.0f; VSF32(1) = -1.0f; break;
        case 16 + 4: VSF32(10) = 1.0f; break;
        case 16 + 5: *(uint32_t *)(c->x[s->p1] + s->p2) = 0xFFFFFFFF; VSF32(0) = 7.0f; break;
        case 32 + 0:                                                 /* step: delta (or ratio for an fmul orig) */
            VSF32(s->p2) = 1.0f;
            if (s->p3 < 32 && s->p3 != s->p2)
                VSF32(s->p3) = (s->p4 || s->p1 == s->p2) ? 1.0f : 0.0f;
            if (s->p1 != s->p2 && s->p1 != s->p3) VSF32(s->p1) = 0.0f;
            before = (s->p4 || s->p1 == s->p2) ? 1.0f : 0.0f;
            break;
        case 32 + 1:
            VSF32(s->p1) = 1.0f;
            for (int k = 0; k < 2 && k < s->nsrc; k++)
                if (s->srcs[k] < 32 && s->srcs[k] != s->p1) VSF32(s->srcs[k]) = 1.0f;
            break;
        case 32 + 2:
            for (int k = 0; k < 4; k++) (&VSF32(s->p1))[k] = 1.0f;
            break;
        case 48 + 0:
            VSF32(s->p2) = 0.5f;
            if (s->p3 < 32 && s->p3 != s->p2) VSF32(s->p3) = 1.0f;
            break;
        case 48 + 1: case 48 + 3: *(float *)(c->x[s->p2] + s->p3) = 0.5f; break;
        case 48 + 2:
            VSF32(s->p2) = s->f1;
            if (s->p3 < 32 && s->p3 != s->p2) VSF32(s->p3) = 1.0f;
            break;
        case 64 + 0:
            if (s->p3) VSF32(s->p2) = w > 2.0f ? w : 2.0f;   /* watch: the original fmax(dt, 2.0) */
            else VSF32(s->p2) = w;
            break;
        case 64 + 1: VSF32(8) = w * 16.6833f; break;
        case 64 + 5: VSF32(s->p2) = w; VSF32(s->p3) = 1.0f; break;
        case 64 + 6: VSF32(s->p2) = w; break;
        default: break;                                      /* trail/objstep/clock2step load the register themselves */
        }
        s->p(c);
        switch (s->cat * 16 + s->mode) {
        case 16 + 0: if ((uint32_t)c->x[s->p1] == 5000u + s->p3) count++; break;
        case 16 + 1: if ((c->nzcv >> 30) & 1) count++; break;
        case 16 + 2: if (!(c->x[8] & 1)) count++; break;   /* dust: the |= 1 marks the NOT-counted frames */
        case 16 + 3: if (VSF32(0) == 999.0f) count++; break;
        case 16 + 4: if (!((c->nzcv >> 30) & 1)) count++; break;
        case 16 + 5: if (*(uint32_t *)(c->x[s->p1] + s->p2) == 0x40E00000) count++; break;
        case 32 + 0: sum += s->p4 ? VSF32(s->p1) / before : VSF32(s->p1) - before; break;
        case 32 + 1: sum += VSF32(s->p1); break;
        case 32 + 2: sum += ((&VSF32(s->p1))[0] + (&VSF32(s->p1))[1] + (&VSF32(s->p1))[2] + (&VSF32(s->p1))[3]) / 4.0f; break;
        case 48 + 0: acc *= VSF32(s->p1); break;
        case 48 + 1: acc *= VSF32(s->p1); break;
        case 48 + 2: case 48 + 3: acc *= 1.0f - VSF32(s->p1); break;
        case 64 + 0: total += (int32_t)c->x[s->p1]; break;
        case 64 + 1: total += (int32_t)c->x[8]; break;
        case 64 + 2: total += VSF32(s->p1); break;
        case 64 + 3: total += VSF32(8); break;
        case 64 + 4: total += VSF32(11); break;
        case 64 + 5: total += VSF32(s->p1); break;
        case 64 + 6: total += (int32_t)c->x[s->p1]; break;
        }
    }
    if (s->cat == 1) return (double)count;
    if (s->cat == 3) return acc;
    return s->cat == 4 ? total : sum;
}

static int run_b(uint64_t only) {
    int sites_run = 0, fails = 0;
    for (int si = 0; si < nsites; si++) {
        const Site *s = &sites[si];
        if (only && s->addr != only) continue;
        if (s->cat == 0) continue;
        sites_run++;
        double val[7], ref;
        for (int fi = 0; fi < 7; fi++) {
            int fps = BFPS[fi] ? BFPS[fi] : 120;
            val[fi] = measure_b(s, fps, BFPS[fi] == 0);
        }
        ref = val[0];
        for (int fi = 0; fi < 7; fi++) {
            int bad = s->cat == 1 ? (val[fi] < 29.0 || val[fi] > 31.0)
                                  : fabs(val[fi] - ref) > 0.02 * (fabs(ref) > 1e-9 ? fabs(ref) : 1.0);
            if (bad) {
                if (fail_lines < FAIL_CAP)
                    printf("FAIL B 0x%010llx %s %d%s: got=%.9g ref=%.9g\n",
                           (unsigned long long)s->addr, s->cat == 1 ? "count" : "pace",
                           BFPS[fi] ? BFPS[fi] : 120, BFPS[fi] ? "" : "j", val[fi], ref);
                fail_lines++;
                fails++;
            }
        }
    }
    printf("B: ran %d sites at 30/60/90/120/144/240+jitter, fails=%d%s\n", sites_run, fails,
           fail_lines >= FAIL_CAP ? " (more suppressed)" : "");
    return fails ? 1 : 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    if (!VirtualAlloc((void *)0x7001840000ull, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
        printf("FATAL: cannot reserve the fake time page at 0x7001840000 (error %lu)\n", GetLastError());
        return 2;
    }
#endif
    blk = malloc(1 << 20);
    if (!blk) { printf("FATAL: no memory\n"); return 2; }
    W = (uint64_t)(blk + 0x80000);
    snap = malloc(WIN_BYTES + TPAGE_BYTES);
    if (!snap) { printf("FATAL: no memory\n"); return 2; }
    *(uint64_t *)TIME_PTR = TIME_STR;
    *(uint64_t *)(TIME_STR + 0x48) = TICK_UNIT * 100;  /* base ticks: shared, always moving forward */
    const char *only = (argc > 3 ? argv[3] : argc > 2 ? argv[2] : "");
    uint64_t onlyv = only[0] ? strtoull(only, 0, 16) : 0;
    int rc;
    if (argv[1][0] == 'A') rc = run_a(argv[2], onlyv);
    else rc = run_b(onlyv);
    return rc;
}
