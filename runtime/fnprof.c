// Function-entry profiler. EOWRECOMP_FNPROF=<from>:<to> counts guest function entries (every generated
// function calls FN_ENTER) between those presented frames, then writes build/fnprof.txt (addr count, most
// called first). Diffing two runs shows which game functions a change brings in; counts also show hot code.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>  // RtlCaptureStackBackTrace for the BT dump
#endif

#include "hle.h"
#include "platform.h"

volatile int g_fnprof;
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // (defined in dispatch.c)

#define NSLOT (1 << 18)
static struct { _Atomic uint64_t addr; _Atomic uint64_t count; } slots[NSLOT];

// EOWRECOMP_FNPROF_BT=<hex addr>[,...]: also print the host backtrace (guest functions are f_<addr>) the first time
// each listed function is entered inside the window - who calls it
static uint64_t bt_addrs[256];
static int bt_n = -1;
static _Atomic uint8_t bt_done[256];

uint64_t g_bt_first_x0;

static void bt_check(uint64_t a, uint64_t lr, uint64_t x0) {
    uint64_t off = 0;
    if (bt_n < 0) {
        bt_n = 0;
        const char *e = getenv("EOWRECOMP_FNPROF_BT");
        for (const char *p = e; p && *p && bt_n < 256;) {
            bt_addrs[bt_n++] = strtoull(p, (char **)&p, 16);
            while (*p == ',' || *p == ' ') p++;
        }
    }
    for (int i = 0; i < bt_n; i++)
        if (bt_addrs[i] == a && !atomic_exchange(&bt_done[i], 1)) {
            if (i == 0) g_bt_first_x0 = x0;
            uint64_t vt = x0 >= GUEST_LO && x0 < GUEST(0x7800000000ull) ? *(uint64_t *)(uintptr_t)x0 : 0;
            uint64_t v100 = vt >= GUEST_LO && vt < GUEST(0x7800000000ull) ? *(uint64_t *)(uintptr_t)(vt + 0x100) : 0;
            uint64_t p8 = x0 >= GUEST_LO && x0 < GUEST(0x7800000000ull) ? *(uint64_t *)(uintptr_t)(x0 + 8) : 0;
            fprintf(stderr, "[fnprof-bt] %llx entered from guest lr %llx x0 %llx (vtable %llx, +0x100 %llx, [x0+8] %llx):\n",
                    (unsigned long long)a, (unsigned long long)lr, (unsigned long long)x0, (unsigned long long)vt,
                    (unsigned long long)v100, (unsigned long long)p8);
            // Guest chain: lr plus every host return address that maps to a generated function.
            if (lr) fprintf(stderr, "  guest lr -> %llx %s\n", (unsigned long long)lr,
                            loader_symbol_at(lr, &vt) ? : "");
            {
                void *stk[64];
                USHORT n = RtlCaptureStackBackTrace(0, 64, stk, NULL);
                for (USHORT j = 0; j < n; j++) {
                    uint64_t ra = (uint64_t)(uintptr_t)stk[j];
                    const char *hn = rt_host_fn_name(ra, &vt);
                    if (!hn) continue;
                    uint64_t gaddr = strtoull(hn + 2, (char **)0, 16);   // "f_<hex guest addr>"
                    const char *gs = loader_symbol_at(gaddr, &off);
                    fprintf(stderr, "    %s %s\n", hn, gs ? gs : "");
                    if (gs) fprintf(stderr, "      ^ %llx %s +0x%llx\n", (unsigned long long)gaddr, gs, (unsigned long long)off);
                }
            }
        }
}

void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) {
    if (bt_n) bt_check(a, lr, x0);
    uint32_t h = (uint32_t)((a >> 2) * 0x9E3779B1u) & (NSLOT - 1);
    for (int n = 0; n < NSLOT; n++, h = (h + 1) & (NSLOT - 1)) {
        uint64_t cur = atomic_load_explicit(&slots[h].addr, memory_order_relaxed);
        if (cur == a || (cur == 0 && atomic_compare_exchange_strong(&slots[h].addr, &cur, a)) || cur == a) {
            atomic_fetch_add_explicit(&slots[h].count, 1, memory_order_relaxed);
            return;
        }
    }
}

static int cmp(const void *x, const void *y) {
    uint64_t a = ((const uint64_t *)x)[1], b = ((const uint64_t *)y)[1];
    return a < b ? 1 : a > b ? -1 : 0;
}

static uint64_t (*g_rows)[2];
static int g_nrows;

void fnprof_dump(void) {  // write the collected counts; callable from the watchdog when no frame is ever presented
    static int done;
    char pathbuf[512];
    const char *out = getenv("EOWRECOMP_FNPROF_OUT") ? getenv("EOWRECOMP_FNPROF_OUT") : "build/fnprof.txt";  // (parallel runs)
    if (done++) {  // repeated watchdog dumps must not clobber the first one
        snprintf(pathbuf, sizeof pathbuf, "%s.%d", out, done);
        out = pathbuf;
    }
    g_rows = malloc(sizeof(uint64_t[2]) * NSLOT);
    g_nrows = 0;
    for (int i = 0; i < NSLOT; i++)
        if (slots[i].addr) { g_rows[g_nrows][0] = slots[i].addr; g_rows[g_nrows][1] = slots[i].count; g_nrows++; }
    qsort(g_rows, g_nrows, sizeof g_rows[0], cmp);
    FILE *f = fopen(out, "w");
    for (int i = 0; f && i < g_nrows; i++) fprintf(f, "%llx %llu\n", (unsigned long long)g_rows[i][0], (unsigned long long)g_rows[i][1]);
    if (f) fclose(f);
    LOG("[fnprof] %d functions, written %s\n", g_nrows, out);
}

void fnprof_frame(uint64_t frame) {
    static long from = -2, to;
    if (from == -2) {
        from = -1;
        const char *e = getenv("EOWRECOMP_FNPROF");
        if (e && sscanf(e, "%ld:%ld", &from, &to) != 2) from = -1;
    }
    if (from < 0) return;
    if ((long)frame == from) { g_fnprof = 1; LOG("[fnprof] on at frame %llu\n", (unsigned long long)frame); }
    if ((long)frame != to) return;
    g_fnprof = 0;
    fnprof_dump();
    from = -1;
}

// ---- guest store watchpoint (EOWRECOMP_WP=<guest addr hex>[,...]): generated stores go through WST*, which calls
// eow_check() when the build defines EOW_WP (runtime/cpu.h); we log the first hits with the guest pc and tid.
// Catches who wrote a bogus field value. eow_wp itself is parsed from the environment in every build, so a
// watchpoint on a DLL built with -DEOW_WP needs no further setup.
#include "cpu.h"
#include "rt.h"  // kernel_current_thread_handle
RT_API uint64_t eow_wp[4];
RT_API void eow_check(uint64_t a, int sz, uint64_t v, uint64_t pc) {
    int hit = -1;
    for (int i = 0; i < 4; i++)
        if (eow_wp[i] && a < eow_wp[i] + 8 && a + (uint64_t)sz > eow_wp[i]) { hit = i; break; }
    if (hit < 0) return;
    static int hits;
    if (++hits <= 48) LOG("[wp] store %09llx sz%d wp%d val %016llx pc %09llx tid %u\n", (unsigned long long)a, sz,
                          hit, (unsigned long long)v, (unsigned long long)pc,
                          (unsigned)kernel_current_thread_handle());
}

// EOWRECOMP_FNPROF=0:<to>: profile from process start (threads the game starts before the first frame).
// Called explicitly from main(): a .init_array constructor gets garbage-collected by the linker here.
void fnprof_early_init(void) {
    const char *e = getenv("EOWRECOMP_FNPROF");
    if (e && e[0] == '0' && e[1] == ':') g_fnprof = 1;
    const char *w = getenv("EOWRECOMP_WP");
    if (w && w[0]) {
        // EOWRECOMP_WP accepts up to 4 comma-separated guest addresses.
        for (int i = 0; i < 4 && w && w[0]; i++) {
            eow_wp[i] = strtoull(w, NULL, 16);
            LOG("[wp] watch %d %09llx\n", i, (unsigned long long)eow_wp[i]);
            w = strchr(w, ',');
            if (w) w++;
        }
    }
}
