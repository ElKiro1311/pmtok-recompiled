// EOWRECOMP_LIVE=<folder>: live control for an outside driver (tools/live.py, docs/LIVE.md).
// A thread polls <folder>/NNNN.txt (0001, 0002, ...) every ~33 ms; the driver writes each command
// atomically (tmp + rename). Commands:
//   B <button> <ms>   hold a button (A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT), blocking
//   BH <button>       PRESS a button and LEAVE it down (release with BU)
//   BU <button>       release a BH button
//   S <x> <y> <ms>    hold the left stick at x,y (-100..100, y>0 = up), blocking
//   SH <x> <y>        leave the left stick at x,y (SH 0 0 releases)
//   S2 <x> <y> <ms>   hold the right stick at x,y, blocking
//   S2H <x> <y>       leave the right stick at x,y (S2H 0 0 releases)
//   G <p> <y> <r> <ms>  tilt the six-axis sensor to p,y,r degrees for ms (blocking, with ramps)
//   GH <p> <y> <r>    tilt and LEAVE it there until another GH/G (GH 0 0 0 releases with its ramp)
//   SK <ms>           shake the controller for ms (6 Hz wave: ±2.5 g in X/Z, ±1.5 turns/s in X; non-blocking)
//   W <ms>            wait
//   SHOT <name>       save the presented frame, scaled to 640x360, as <folder>/<name>.png
//   MARK <text>       log line "[live] <text> (t=... f=...)"
//   SETUP <id>        the developers' preparation of data_setup_param.elf (GAMESTART, W3G2_Desert…): HP, coins,
//                     items and companion of the story at that point (applied on the game thread, hle/map_jump.c)
//   QUIT              release everything and end the process at once (after a flush); the session limit
//                     (EOWRECOMP_LIVE_SEG) releases everything too
// After each command it writes <folder>/done.txt (tmp + rename) with its number. All the file
// work happens on this thread: the main thread only reads the atomics the HID poll already merges
// (input.c script_*; EOWRECOMP_INPUT must be unset — the live thread owns them then).
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "../hle.h"
#include "../platform.h"

extern void sixaxis_inject(double p, double yw, double r);  // input.c -> sixaxis.c (degrees)
extern void sa_shake(uint64_t duration_ns);                 // input.c -> sixaxis.c (live SK)

char g_live_shot_path[300];
volatile int g_live_shot_busy;         // 1 while a SHOT is pending; device.c clears it after saving
volatile int g_live_shot_scale[2] = {0, 0};  // (exec.c: renderer_save_texture_tex downscales to this)

// input.c's scripted pad state (merged into every HID poll)
extern _Atomic uint64_t script_buttons;
extern _Atomic int32_t script_lx, script_ly, script_rx, script_ry;

static const struct { const char *n; int bit; } live_btns[] = {
    {"A", 0}, {"B", 1}, {"X", 2}, {"Y", 3}, {"L", 6}, {"R", 7}, {"ZL", 8}, {"ZR", 9},
    {"PLUS", 10}, {"MINUS", 11}, {"LEFT", 12}, {"UP", 13}, {"RIGHT", 14}, {"DOWN", 15}, {"LSTICK", 4}, {"RSTICK", 5},
};

static char live_dir[300];
static _Atomic long live_next;

static void live_write_done(long n) {
    // Direct write, NO tmp+rename: on Windows the rename dies with EACCES while the driver holds
    // done.txt open (it polls it), and a held rename desyncs the counters. A torn read shows an
    // empty/short value that the driver's reader retries 100 ms later; both sides recover.
    char p[400];
    snprintf(p, sizeof p, "%s/done.txt", live_dir);
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%ld\n", n);
    fclose(f);
}

static void live_hold_button(int bit, long ms) {
    atomic_fetch_or(&script_buttons, 1ull << bit);
    SDL_Delay((Uint32)ms);
    atomic_fetch_and(&script_buttons, ~(1ull << bit));
}

static void live_hold_stick(long x, long y, long ms) {
    atomic_store(&script_lx, (int32_t)(x * 32767 / 100));
    atomic_store(&script_ly, (int32_t)(y * 32767 / 100));
    SDL_Delay((Uint32)ms);
    atomic_store(&script_lx, 0);
    atomic_store(&script_ly, 0);
}

static void live_hold_stick2(long x, long y, long ms) {
    atomic_store(&script_rx, (int32_t)(x * 32767 / 100));
    atomic_store(&script_ry, (int32_t)(y * 32767 / 100));
    SDL_Delay((Uint32)ms);
    atomic_store(&script_rx, 0);
    atomic_store(&script_ry, 0);
}

// G <pitch> <yaw> <roll> <ms> (degrees): tilts the six-axis sensor; with gyro = stick it is
// equivalent to tilting the right stick, but explicit and adjustable per axis (docs/LIVE.md).
static void live_hold_gyro(double p, double yw, double r, long ms) {
    sixaxis_inject(p, yw, r);
    SDL_Delay((Uint32)ms);
    sixaxis_inject(0, 0, 0);
}

// persistent variants (they stay until another command releases them): buttons BH/BU, sticks
// SH/S2H, tilt GH (sixaxis.c ramps and releases on its own deadline)
static int live_btn_bit(const char *name) {
    for (size_t i = 0; i < sizeof live_btns / sizeof live_btns[0]; i++)
        if (!strcmp(name, live_btns[i].n)) return live_btns[i].bit;
    return -1;
}

// QUIT and the session limit must not leave the scripted pad frozen: drop everything
static void live_release_all(void) {
    atomic_store(&script_buttons, 0);
    atomic_store(&script_lx, 0);
    atomic_store(&script_ly, 0);
    atomic_store(&script_rx, 0);
    atomic_store(&script_ry, 0);
    sixaxis_inject(0, 0, 0);
}

static void live_exec(char *cmd) {
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    size_t n = strlen(cmd);
    while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == '\r' || cmd[n - 1] == ' ')) cmd[--n] = 0;
    char name[64];
    long a = 0, b = 0, c = 0;
    // NB: every prefix with a shared first letter must be checked before the blocking sscanf of
    // that letter — "S2 60 0 500" used to match "S %ld %ld %ld" as S 2 60 0 (the %ld grabbed the 2).
    if (!strncmp(cmd, "BH ", 3)) {
        if (sscanf(cmd + 3, "%63s", name) == 1) {
            int bit = live_btn_bit(name);
            if (bit >= 0) { atomic_fetch_or(&script_buttons, 1ull << bit); return; }
            LOG("[live] unknown button %s\n", name);
        }
    } else if (!strncmp(cmd, "BU ", 3)) {
        if (sscanf(cmd + 3, "%63s", name) == 1) {
            int bit = live_btn_bit(name);
            if (bit >= 0) { atomic_fetch_and(&script_buttons, ~(1ull << bit)); return; }
            LOG("[live] unknown button %s\n", name);
        }
    } else if (!strncmp(cmd, "GH ", 3)) {
        double p = 0, yw = 0, r = 0;
        if (sscanf(cmd, "GH %lf %lf %lf", &p, &yw, &r) == 3) { sixaxis_inject(p, yw, r); return; }
    } else if (!strncmp(cmd, "SK ", 3)) {
        long ms = 0;
        if (sscanf(cmd, "SK %ld", &ms) == 1 && ms > 0) { sa_shake((uint64_t)ms * 1000000ull); return; }
    } else if (!strncmp(cmd, "S2H ", 4)) {
        double x = 0, y = 0;
        if (sscanf(cmd, "S2H %lf %lf", &x, &y) == 2) {
            atomic_store(&script_rx, (int32_t)(x * 32767 / 100));
            atomic_store(&script_ry, (int32_t)(y * 32767 / 100));
            return;
        }
    } else if (!strncmp(cmd, "SH ", 3)) {
        double x = 0, y = 0;
        if (sscanf(cmd, "SH %lf %lf", &x, &y) == 2) {
            atomic_store(&script_lx, (int32_t)(x * 32767 / 100));
            atomic_store(&script_ly, (int32_t)(y * 32767 / 100));
            return;
        }
    } else if (!strncmp(cmd, "SETUP ", 6)) {  // the developers' preparation (hle/map_jump.c)
        extern void map_setup(const char *id);
        if (sscanf(cmd + 6, "%63s", name) == 1) map_setup(name);
    } else if (!strcmp(cmd, "DBG")) {  // the next frame: its passes as images and its draws in the log, as F9 (nvn/vulkan/device.c)
        extern volatile int g_debug_frame_request;
        g_debug_frame_request = 1;
    } else if (sscanf(cmd, "B %63s %ld", name, &b) == 2) {
        int bit = live_btn_bit(name);
        if (bit >= 0) { live_hold_button(bit, b); return; }
        LOG("[live] unknown button %s\n", name);
    } else if (!strncmp(cmd, "S2 ", 3)) {
        double x = 0, y = 0;
        long ms = 0;
        if (sscanf(cmd, "S2 %lf %lf %ld", &x, &y, &ms) == 3) live_hold_stick2((long)x, (long)y, ms);
    } else if (sscanf(cmd, "S %ld %ld %ld", &a, &b, &c) == 3) {
        live_hold_stick(a, b, c);
    } else if (!strncmp(cmd, "G ", 2)) {
        double p = 0, yw = 0, r = 0;
        long ms = 0;
        if (sscanf(cmd, "G %lf %lf %lf %ld", &p, &yw, &r, &ms) == 4) live_hold_gyro(p, yw, r, ms);
    } else if (sscanf(cmd, "W %ld", &a) == 1) {
        SDL_Delay((Uint32)a);
    } else if (sscanf(cmd, "SHOT %63s", name) == 1) {
        snprintf(g_live_shot_path, sizeof g_live_shot_path, "%s/%s.png", live_dir, name);
        g_live_shot_busy = 1;
        for (int i = 0; i < 1600 && g_live_shot_busy; i++) SDL_Delay(5);  // <= 8 s
        g_live_shot_path[0] = 0;
    } else if (!strncmp(cmd, "GS ", 3) || !strncmp(cmd, "GF ", 3)) {  // save variable / flag (hle/map_jump.c)
        extern void map_set_var(const char *name, int value, bool flag);
        int v = 0;
        if (sscanf(cmd + 3, "%63s %d", name, &v) == 2) map_set_var(name, v, cmd[1] == 'F');
    } else if (sscanf(cmd, "PARTY %63s", name) == 1) {  // companion joins (hle/map_jump.c)
        extern void map_set_var(const char *name, int value, bool flag);
        map_set_var(name, -1, true);
    } else if (sscanf(cmd, "BTL %63s", name) == 1) {  // start a battle by its set id (hle/map_jump.c)
        extern void map_battle(const char *set);
        map_battle(name);
    } else if (!strcmp(cmd, "EVTS") || sscanf(cmd, "EVT %63s", name) == 1) {  // script functions of the map (hle/map_jump.c)
        extern void map_event(const char *func);
        map_event(!strcmp(cmd, "EVTS") ? "" : name);
    } else if (!strncmp(cmd, "MAP ", 4)) {  // MAP <map> [<link> | *x,y,z,dir]: hle/map_jump.c
        extern void map_jump(const char *map, const char *link);
        char link[96] = "";
        if (sscanf(cmd + 4, "%63s %95s", name, link) >= 1) map_jump(name, link);
    } else if (!strncmp(cmd, "MARK ", 5)) {
        extern uint64_t renderer_present_count(void);
        LOG("[live] %s (t=%.1f f=%llu)\n", cmd + 5, SDL_GetTicks() / 1000.0,
            (unsigned long long)renderer_present_count());
    } else if (!strcmp(cmd, "QUIT")) {
        LOG("[live] QUIT\n");
        fflush(stderr);
        live_release_all();
        plat_terminate();  // (not _exit: the teardown of a DLL - the validation layer's - could wait for ever, and the process stayed)
    } else {
        LOG("[live] bad command: %.60s\n", cmd);
    }
}

static int live_thread(void *arg) {
    (void)arg;
    char p[400];
    long seg = -1;
    for (;;) {
        if (seg < 0) {
            const char *e = getenv("EOWRECOMP_LIVE_SEG");
            seg = e && *e ? atol(e) : 0;
        }
        if (seg && SDL_GetTicks() / 1000.0 > (double)seg) {  // session limit (live.py --seg)
            LOG("[live] session time out (%ld s)\n", seg);
            fflush(stderr);
            live_release_all();
            plat_terminate();
        }
        long n = atomic_load(&live_next);
        snprintf(p, sizeof p, "%s/%04ld.txt", live_dir, n);
        FILE *f = fopen(p, "rb");
        if (!f) { SDL_Delay(33); continue; }
        char buf[512];
        size_t got = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[got] = 0;
        remove(p);
        live_exec(buf);  // (one command per file: no ';' here, live.py splits)
        live_write_done(n);
        atomic_store(&live_next, n + 1);
    }
    return 0;
}

__attribute__((constructor)) static void live_init(void) {
    const char *d = getenv("EOWRECOMP_LIVE");
    if (!d || !d[0]) return;
    snprintf(live_dir, sizeof live_dir, "%s", d);
    atomic_store(&live_next, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, (void *(*)(void *))live_thread, NULL) == 0)
        pthread_detach(t);
    else
        LOG("[live] thread failed\n");
    LOG("[live] ready: %s\n", live_dir);
}
