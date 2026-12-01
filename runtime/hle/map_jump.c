// Map jumps for testing: the live command «MAP <map> [<link> | *x,y,z,dir]» (tools/map_tour.py tours every map with it).
//
// The game's "Game Play" scene (main+0x2c67a0, its per-frame update) reads two scene parameters in its constructor:
// mapId and linkId (a link of data/map/<map>/maplink.elf, or "*x,y,z,dir"). It leaves the field through its own state
// machine (self+0x64: 1 running, 2 closing, 3 waiting for loads, 5/6 next scene) when the field manager asks for it
// (byte 9 of the object at main+0x184a098). A jump asks for that exit, and when the scene has asked for its transition
// (scene+0x60 = 1, label in +0x88) the scene manager (main+0x5c4498) is told to enter the same scene again instead
// (+0x61 = 1, +0x68 = descriptor; +0x70 is the current one) with the new parameters. Nothing is skipped: the map is torn
// down and loaded exactly like on a return from the title screen.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "../hle.h"
#include "../rt.h"
#include "../settings.h"

#define MAIN_BASE 0x7000000000ull
#define GAMEPLAY_UPDATE (MAIN_BASE + 0x2c67a0)
#define SET_PARAM (MAIN_BASE + 0x5c4710)        // (params, key, format, ...)
#define FIELD_MGR (MAIN_BASE + 0x184a098)       // field manager *

#define SAVE_MGR (MAIN_BASE + 0x184a080)        // save variables manager *
#define SET_GF (MAIN_BASE + 0x2b8b00)           // (manager, name, bool)
#define SET_GS (MAIN_BASE + 0x2b7ce0)           // (manager, name, int)
#define PARTY_ENTRY (MAIN_BASE + 0x9433e0)      // party::Entry(const string& id, bool add): handle in x8 (data_party.elf: P_BOME…)

// «GS <variable> <value>» / «GF <flag> <0|1>»: the game's own save variables (GS_W1_Phase… = story progress), set on its
// thread. With them a tour can visit a late map in the state its scripts expect.
static struct { char name[64]; int value; bool flag; } g_vars[64];  // (value -1 with flag: a companion, «PARTY <id>»)
static int g_nvars;
static pthread_mutex_t g_vars_lock = PTHREAD_MUTEX_INITIALIZER;
void map_set_var(const char *name, int value, bool flag) {
    pthread_mutex_lock(&g_vars_lock);
    if (g_nvars < 64) {
        snprintf(g_vars[g_nvars].name, sizeof g_vars[0].name, "%s", name);
        g_vars[g_nvars].value = value;
        g_vars[g_nvars++].flag = flag;
    }
    pthread_mutex_unlock(&g_vars_lock);
}

static char g_map[64], g_link[96];
static _Atomic int g_state;  // 0 nothing, 1 asked, 2 leaving the current map

void map_jump(const char *map, const char *link) {
    if (atomic_load(&g_state)) { LOG("[map] jump already pending\n"); return; }
    snprintf(g_map, sizeof g_map, "%s", map);
    snprintf(g_link, sizeof g_link, "%s", link);
    atomic_store(&g_state, 1);
}
int map_busy(void) { return atomic_load(&g_state); }

static void set_param(Cpu *c, uint64_t params, const char *key, const char *value) {
    c->x[0] = params;
    c->x[1] = (uint64_t)(uintptr_t)key;
    c->x[2] = (uint64_t)(uintptr_t)value;
    guest_call(c, SET_PARAM);
}

// «BTL <set>»: starts any battle of data_btlSet.elf (tools/battles.py lists them: HBE, PEN, LastBeast…) the way the scripts'
// CallBattle(npc, type, option) does (main+0x3fe6d0), without needing a script: an enemy of the current map gets that battle
// set (its libc++ string at +0x1128) and is handed to the field's encounter list (field manager +0x20: list at +0x78, leader
// at +0x60, type / option at +0x9c / +0xa0). Handles are (serial, index, pool) into the tables of main+0x18401e0; NPCs are pool 1.
#define HANDLE_POOLS (MAIN_BASE + 0x18401e0)
#define NPC_VT (MAIN_BASE + 0xc99fb8)
#define NPC_HANDLE_VT (MAIN_BASE + 0xc88498)
#define VECTOR_PUSH_SLOW (MAIN_BASE + 0x54a1e0)  // (vector, element): grows the encounter list
static char g_btl[64];
static _Atomic int g_btl_asked;
void map_battle(const char *set) {
    snprintf(g_btl, sizeof g_btl, "%s", set);
    atomic_store(&g_btl_asked, 1);
}
static int can_read(uint64_t a, uint64_t n);
static void battle_start(Cpu *c, uint64_t mgr) {
    uint64_t pool = *(uint64_t *)(uintptr_t)(HANDLE_POOLS + 1 * 8), npc = 0, fld = *(uint64_t *)(uintptr_t)(mgr + 0x20);
    uint64_t any = 0;
    uint32_t idx = 0, any_idx = 0;
    int live = 0;
    for (uint32_t i = 0; pool && i < 0x4000; i++) {
        if (!can_read(pool + i * 16, 16)) break;
        uint64_t o = *(uint64_t *)(uintptr_t)(pool + i * 16 + 8);
        if (!o || !can_read(o, 0x1140) || *(uint64_t *)(uintptr_t)o != NPC_VT || *(uint32_t *)(uintptr_t)(o + 0xc) != i) continue;
        live++;
        uint8_t b = *(uint8_t *)(uintptr_t)(o + 0x1128);
        uint64_t len = (b & 1) ? *(uint64_t *)(uintptr_t)(o + 0x1130) : (uint64_t)(b >> 1);
        if (!npc && len) { npc = o; idx = i; }
        if (!any) { any = o; any_idx = i; }
    }
    if (!npc) { npc = any; idx = any_idx; }  // nobody to fight here: any character will do
    if (!npc || !fld) { LOG("[map] BTL: no NPC in this map (%d)\n", live); return; }
    size_t n = strlen(g_btl);
    if (n > 22) n = 22;
    uint8_t *str = (uint8_t *)(uintptr_t)(npc + 0x1128);
    memset(str, 0, 24);
    str[0] = (uint8_t)(n * 2);
    memcpy(str + 1, g_btl, n);
    uint64_t key = *(uint64_t *)(uintptr_t)(pool + idx * 16ull);
    uint64_t el[4] = {NPC_HANDLE_VT, key, idx | (1ull << 32), npc};
    *(uint32_t *)(uintptr_t)(fld + 0x9c) = 0;
    *(uint32_t *)(uintptr_t)(fld + 0xa0) = 0;
    uint64_t end = *(uint64_t *)(uintptr_t)(fld + 0x80), cap = *(uint64_t *)(uintptr_t)(fld + 0x88);
    if (end < cap) {
        memcpy((void *)(uintptr_t)end, el, sizeof el);
        *(uint64_t *)(uintptr_t)(fld + 0x80) = end + sizeof el;
    } else {
        c->x[0] = fld + 0x78;
        c->x[1] = (uint64_t)(uintptr_t)el;
        guest_call(c, VECTOR_PUSH_SLOW);
    }
    *(uint64_t *)(uintptr_t)(fld + 0x60) = key;
    *(uint32_t *)(uintptr_t)(fld + 0x68) = idx;
    *(uint32_t *)(uintptr_t)(fld + 0x6c) = 1;
    *(uint64_t *)(uintptr_t)(fld + 0x70) = npc;
    *(uint8_t *)(uintptr_t)(npc + 0xda0) = 1;
    LOG("[map] battle %s with NPC %u of %d\n", g_btl, idx, live);
}

// «SETUP <id>»: the developers' preparations of data_setup_param.elf (wld::fld::data::s_setupParamData, 0x150-byte entries:
// +0 name, +8 HP, +0xc max HP, +0x10/+0x14 confetti, +0x18 coins, +0x28 items, +0x130 companion «P_…»; GAMESTART, W1C1_Mountain,
// W3G2_Desert…). What the scripts' native SetupEquipment does: empty the equipment and call main+0x6a18c0 with the entry of the
// same name. The native (main+0x7aa6d0) starts by touching the running script's context, so the emptying it does first is
// replicated here (7aa794-7aa844) and the real function is called directly. It is applied on the game thread when the current
// map has been running for a while — just before a jump leaves it, so the new map's scripts see the new state when entering.
#define SETUP_EQUIP (MAIN_BASE + 0x6a18c0)      // (player state mgr+0x14f8, const char *id, bool ignoreParty)
#define SETUP_MGR (MAIN_BASE + 0x184a078)       // field state manager *
#define SND_STATE (MAIN_BASE + 0x6a34e0)        // (state, "PSV_Sub_MarioSound"): recalculates Mario's sound state, like the native
static char g_setup[64];
static _Atomic int g_setup_asked;
void map_setup(const char *id) {
    snprintf(g_setup, sizeof g_setup, "%s", id);
    atomic_store(&g_setup_asked, 1);
}
static void setup_apply(Cpu *c) {
    uint64_t mgr = *(uint64_t *)(uintptr_t)SETUP_MGR;
    if (!mgr || !can_read(mgr + 0x2150, 0x10)) { LOG("[map] SETUP %s: no field state manager\n", g_setup); return; }
    uint8_t *s = (uint8_t *)(uintptr_t)(mgr + 0x14f8);
    for (int i = 0; i < 7; i++) *(uint64_t *)(s + 8 * i) = ~0ull;   // 0x14f8..0x1528
    for (int i = 0; i < 151; i++) {                                 // 0x1530..0x20fc (0xbcc bytes, 0x14-byte slots)
        uint8_t *e = s + 0x38 + i * 0x14;
        *(uint64_t *)e = 0xFFFFFFFFull;
        *(uint64_t *)(e + 8) = 0xFFFFFFFF00000000ull;
        *(uint32_t *)(e + 0x10) = 0;
    }
    *(uint32_t *)(s + 0xc04) = 0xFFFFFFFFu;             // 0x20fc
    *(uint64_t *)(s + 0xc0c) = 0xFFFFFFFF00000000ull;   // 0x2104
    *(uint64_t *)(s + 0xc14) = 0xFFFFFFFF00000000ull;   // 0x210c
    *(uint64_t *)(s + 0xc1c) = 0;                       // 0x2114
    *(uint32_t *)(s + 0xc24) = 0xFFFFFFFFu;             // 0x211c
    *(uint32_t *)(s + 0xc2c) = 0xFFFFFFFFu;             // 0x2124
    *(uint64_t *)(s + 0xc34) = 0xFFFFFFFF00000000ull;   // 0x212c
    *(uint64_t *)(s + 0xc3c) = 0xFFFFFFFF00000000ull;   // 0x2134
    *(uint64_t *)(s + 0xc44) = 0;                       // 0x213c
    *(uint32_t *)(s + 0xc4c) = 0xFFFFFFFFu;             // 0x2144
    c->x[0] = mgr + 0x14f8;
    c->x[1] = (uint64_t)(uintptr_t)g_setup;
    c->x[2] = 0;  // 0 = with the entry's companion (SetupEquipmentIgnoreParty sends 1)
    guest_call(c, SETUP_EQUIP);
    c->x[0] = mgr + 0x14f8;
    c->x[1] = (uint64_t)(uintptr_t)"PSV_Sub_MarioSound";
    guest_call(c, SND_STATE);
    LOG("[map] SETUP %s applied\n", g_setup);
}

static void gameplay_update(Cpu *c) {
    uint64_t self = c->x[0], lr = c->x[30];
    GuestFn orig = dispatch_lookup(GAMEPLAY_UPDATE);
    int st = *(int *)(uintptr_t)(self + 0x64);
    uint64_t mgr = *(uint64_t *)(uintptr_t)FIELD_MGR, vm = *(uint64_t *)(uintptr_t)SAVE_MGR;
    pthread_mutex_lock(&g_vars_lock);
    for (int i = 0; vm && i < g_nvars; i++) {
        if (g_vars[i].flag && g_vars[i].value < 0) continue;  // companions: from inside a script (script_point)
        c->x[0] = vm;
        c->x[1] = (uint64_t)(uintptr_t)g_vars[i].name;
        c->x[2] = (uint64_t)(uint32_t)g_vars[i].value;
        guest_call(c, g_vars[i].flag ? SET_GF : SET_GS);
        LOG("[map] %s = %d\n", g_vars[i].name, g_vars[i].value);
    }
    int k = 0;
    for (int i = 0; i < g_nvars; i++)
        if (g_vars[i].flag && g_vars[i].value < 0) g_vars[k++] = g_vars[i];
    g_nvars = k;
    pthread_mutex_unlock(&g_vars_lock);
    c->x[0] = self;
    c->x[30] = lr;
    if (st == 1 && mgr && atomic_exchange(&g_btl_asked, 0)) {
        Cpu saved = *c;
        battle_start(c, mgr);
        *c = saved;
    }
    // (a map that has just been entered is still loading characters in the background, and the game never leaves one then: a jump
    // waits until this map has been running for a while)
    static int running;
    running = st == 1 ? running + 1 : 0;
    if (st == 1 && mgr && running > 120 && atomic_exchange(&g_setup_asked, 0)) {
        Cpu saved = *c;
        setup_apply(c);  // (also without a jump: it is applied while standing in a map)
        *c = saved;
    }
    if (atomic_load(&g_state) == 1 && st == 1 && mgr && running > 120) {
        LOG("[map] leaving the current map for %s (%s)\n", g_map, g_link);
        *(uint8_t *)(uintptr_t)(mgr + 9) = 1;
        atomic_store(&g_state, 2);
    }
    orig(c);
    if (atomic_load(&g_state) == 2) {
        uint64_t scene = *(uint64_t *)(uintptr_t)(self + 0x58);
        if (scene && *(uint8_t *)(uintptr_t)(scene + 0x60) == 1) {
            uint64_t ret = c->x[0], params = *(uint64_t *)(uintptr_t)(scene + 0xa0);
            set_param(c, params, "mapId", g_map);
            set_param(c, params, "linkId", g_link);
            *(uint64_t *)(uintptr_t)(scene + 0x68) = *(uint64_t *)(uintptr_t)(scene + 0x70);  // next = this same scene
            *(uint8_t *)(uintptr_t)(scene + 0x61) = 1;
            c->x[0] = ret;
            c->x[30] = lr;
            LOG("[map] entering %s (%s)\n", g_map, g_link);
            atomic_store(&g_state, 0);
        }
    }
}

// «EVTS» lists every function without parameters of the current map's scripts; «EVT <function>» (with its namespace) starts one the
// way a script does: the native «as::ContextHandle run(const string& func)» (main+0x5cd180), which looks for "void <func>(void)" in
// the module of the running unit. Each script file is a module (W1C1_CampSite, W1C1_CampSite_SwingKUR...): the running unit keeps the
// handle of its script resource at +0x40 (serial, index +0x48, pool +0x4c), the resource its module at +0x28. The modules of the map
// are found in that pool, and the unit borrows the handle of the one that has the function. Virtuals (AngelScript): of a module, 0x10
// GetName, 0x58 GetFunctionCount, 0x60 GetFunctionByIndex, 0x68 GetFunctionByDecl; of a function, 0x70 GetDeclaration. All of it needs
// a running script, so it waits for one to call wait_msec or next_frame.
#define SCRIPT_RUN (MAIN_BASE + 0x5cd180)
#define SCRIPT_MGR (MAIN_BASE + 0x1841ba0)
#define MAP_NAME (MAIN_BASE + 0x17f0c18)
static char g_evt[96];
static _Atomic int g_evt_state;  // 0 nothing, 1 list, 2 start one
void map_event(const char *func) {
    snprintf(g_evt, sizeof g_evt, "%s", func);
    atomic_store(&g_evt_state, *func ? 2 : 1);
}
static uint64_t vcall(Cpu *c, uint64_t obj, uint32_t off, uint64_t a1, uint64_t a2, uint64_t a3) {
    c->x[0] = obj;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    guest_call(c, *(uint64_t *)(uintptr_t)(*(uint64_t *)(uintptr_t)obj + off));
    return c->x[0];
}
static void event_point(Cpu *c) {
    uint64_t mgr = *(uint64_t *)(uintptr_t)SCRIPT_MGR, unit = mgr ? *(uint64_t *)(uintptr_t)(mgr + 0x220) : 0;
    if (!unit || !can_read(unit + 0x40, 16)) return;
    uint64_t own = *(uint64_t *)(uintptr_t)(unit + 0x40), own2 = *(uint64_t *)(uintptr_t)(unit + 0x48);
    uint32_t pool = (uint32_t)(own2 >> 32);
    if ((uint32_t)own2 == 0x4000 || pool > 7) return;
    uint64_t tab = *(uint64_t *)(uintptr_t)(HANDLE_POOLS + pool * 8ull);
    const char *map = (const char *)(uintptr_t)MAP_NAME;
    if (!tab || !*map) return;
    uint64_t own_res = *(uint64_t *)(uintptr_t)(tab + (uint32_t)own2 * 16ull + 8), own_mod = own_res ? *(uint64_t *)(uintptr_t)(own_res + 0x28) : 0;
    if (!own_mod) return;
    uint64_t vt = *(uint64_t *)(uintptr_t)own_mod;  // (the pool holds other kinds of resources too: a module has this class)
    int what = atomic_exchange(&g_evt_state, 0), nmod = 0;
    bool done = false;
    Cpu saved = *c;
    char decl[128];
    snprintf(decl, sizeof decl, "void %s(void)", g_evt);
    for (uint32_t k = 0; k < 0x4000 && !done; k++) {
        if (!can_read(tab + k * 16ull, 16)) break;
        uint64_t serial = *(uint64_t *)(uintptr_t)(tab + k * 16ull), res = *(uint64_t *)(uintptr_t)(tab + k * 16ull + 8);
        if (!res || !can_read(res, 0x30) || *(uint32_t *)(uintptr_t)(res + 0xc) != k) continue;
        uint64_t mod = *(uint64_t *)(uintptr_t)(res + 0x28);
        if (!mod || !can_read(mod, 8) || *(uint64_t *)(uintptr_t)mod != vt) continue;
        const char *name = (const char *)(uintptr_t)vcall(c, mod, 0x10, 0, 0, 0);
        if (!name || !strstr(name, map)) continue;
        nmod++;
        if (what == 1) {
            uint32_t n = (uint32_t)vcall(c, mod, 0x58, 0, 0, 0);
            LOG("[evts] module %s: %u functions\n", name, n);
            for (uint32_t i = 0; i < n; i++) {
                uint64_t f = vcall(c, mod, 0x60, i, 0, 0);
                const char *d = f ? (const char *)(uintptr_t)vcall(c, f, 0x70, 1, 1, 0) : NULL;
                if (d && !strncmp(d, "void ", 5) && strstr(d, "()")) LOG("[evts] %s\n", d + 5);
            }
        } else if (vcall(c, mod, 0x68, (uint64_t)(uintptr_t)decl, 0, 0)) {
            size_t n = strlen(g_evt);
            uint64_t handle[8] = {0};
            struct { uint64_t cap, len; const char *p; } big = {sizeof g_evt | 1, n, g_evt};  // libc++ string: long, or short (2 * length, text)
            uint8_t small[24] = {0};
            small[0] = (uint8_t)(n * 2);
            if (n <= 22) memcpy(small + 1, g_evt, n);
            *(uint64_t *)(uintptr_t)(unit + 0x40) = serial;
            *(uint64_t *)(uintptr_t)(unit + 0x48) = k | (uint64_t)pool << 32;
            c->x[0] = n <= 22 ? (uint64_t)(uintptr_t)small : (uint64_t)(uintptr_t)&big;
            c->x[8] = (uint64_t)(uintptr_t)handle;
            guest_call(c, SCRIPT_RUN);
            *(uint64_t *)(uintptr_t)(unit + 0x40) = own;
            *(uint64_t *)(uintptr_t)(unit + 0x48) = own2;
            LOG("[map] event %s in %s: %s\n", g_evt, name, (uint32_t)handle[2] == 0x4000 ? "did not start" : "started");
            done = true;
        }
    }
    if (what == 2 && !done) LOG("[map] event %s: not in the %d modules of %s\n", g_evt, nmod, map);
    if (what == 1) LOG("[evts] end: %d modules\n", nmod);
    *c = saved;
}

#define WAIT_MSEC (MAIN_BASE + 0x5c5f50)        // native of the scripts' «void wait_msec(as_f32)»: a point inside a running script

#define NEXT_FRAME (MAIN_BASE + 0x5c5db0)       // native «void next_frame()»: what an idle script calls
static void map_script_point(Cpu *c) {
    if (atomic_load(&g_evt_state)) event_point(c);
}
static void frame_point(Cpu *c) {
    map_script_point(c);
    dispatch_lookup(NEXT_FRAME)(c);
}

// party::Entry needs a running script (it reads the current script context), so it is called from the scripts' own wait.
static void script_point(Cpu *c) {
    if (g_nvars) {
        Cpu saved = *c;
        pthread_mutex_lock(&g_vars_lock);
        int k = 0;
        for (int i = 0; i < g_nvars; i++) {
            if (!(g_vars[i].flag && g_vars[i].value < 0)) { g_vars[k++] = g_vars[i]; continue; }
            uint8_t str[24] = {0}, handle[128] = {0};  // libc++ short string: 2 * length, then the characters
            size_t n = strlen(g_vars[i].name);
            if (n > 22) continue;
            str[0] = (uint8_t)(n * 2);
            memcpy(str + 1, g_vars[i].name, n);
            c->x[0] = (uint64_t)(uintptr_t)str;
            c->x[1] = 1;
            c->x[8] = (uint64_t)(uintptr_t)handle;
            guest_call(c, PARTY_ENTRY);
            LOG("[map] joining group %s\n", g_vars[i].name);
        }
        g_nvars = k;
        pthread_mutex_unlock(&g_vars_lock);
        *c = saved;
    }
    if (atomic_load(&g_evt_state)) event_point(c);
    dispatch_lookup(WAIT_MSEC)(c);
}

void map_hook_install(void) {  // (only with the live control: the normal game never pays for it)
    const char *e = getenv("EOWRECOMP_LIVE");
    if (!e || !*e) return;
    hle_override(GAMEPLAY_UPDATE, gameplay_update, "GamePlayUpdate");
    hle_override(WAIT_MSEC, script_point, "wait_msec");
    extern void (*g_script_point)(Cpu *c);  // (next_frame: the gate of fps60_scripts.c calls it above 30 fps)
    if (fps_cfg() <= 30) hle_override(NEXT_FRAME, frame_point, "next_frame");
    else g_script_point = map_script_point;
}

// Crash dumps (dispatch.c): which script functions were running. The script manager (main+0x1841ba0) keeps the running unit
// in +0x220 and its asIScriptContext in +0x18; GetCallstackSize / GetFunction / GetLineNumber are its virtuals 0x140 / 0x148 /
// 0x150 (GetExceptionLineNumber is 0x108, seen at main+0x5a7a00). The names are read from the function objects.
#ifdef _WIN32
#include <windows.h>
static int can_read(uint64_t a, uint64_t n) { return a > 0x10000 && !IsBadReadPtr((const void *)(uintptr_t)a, (UINT_PTR)n); }
static int readable(uint64_t a, uint64_t n) { return a > 0x10000 && !IsBadReadPtr((const void *)(uintptr_t)a, (UINT_PTR)n); }
static void print_strings(uint64_t f) {
    for (uint64_t o = 0; o < 0x300; o += 8) {  // asCString: length, then 12 bytes of text (or a pointer, when longer)
        if (!readable(f + o, 24)) return;
        uint32_t len = *(uint32_t *)(uintptr_t)(f + o);
        if (len < 3 || len > 120) continue;
        const char *t = (const char *)(uintptr_t)(f + o + 8);
        if (len > 11) { uint64_t q = *(uint64_t *)(uintptr_t)(f + o + 8); if (!readable(q, len)) continue; t = (const char *)(uintptr_t)q; }
        uint32_t k = 0;
        while (k < len && t[k] >= 32 && t[k] < 127) k++;
        if (k == len) fprintf(stderr, " \"%.*s\"", (int)len, t);
    }
}
void as_trace(Cpu *c) {
    static int once;
    if (once++) return;
    if (!readable(MAIN_BASE + 0x1841ba0, 8)) return;
    uint64_t mgr = *(uint64_t *)(uintptr_t)(MAIN_BASE + 0x1841ba0);
    if (!readable(mgr + 0x220, 8)) return;
    uint64_t unit = *(uint64_t *)(uintptr_t)(mgr + 0x220);
    if (!readable(unit + 0x18, 8)) { fprintf(stderr, "[script] no script running\n"); return; }
    uint64_t ctx = *(uint64_t *)(uintptr_t)(unit + 0x18);
    if (!readable(ctx, 8) || !readable(*(uint64_t *)(uintptr_t)ctx + 0x158, 8)) return;
    uint64_t vt = *(uint64_t *)(uintptr_t)ctx;
    Cpu t = *c;
    t.sp -= 0x2000;
    t.x[0] = ctx;
    guest_call(&t, *(uint64_t *)(uintptr_t)(vt + 0x140));
    uint32_t n = (uint32_t)t.x[0];
    fprintf(stderr, "[script] %u levels\n", n);
    for (uint32_t i = 0; i < n && i < 12; i++) {
        t = *c; t.sp -= 0x2000; t.x[0] = ctx; t.x[1] = i;
        guest_call(&t, *(uint64_t *)(uintptr_t)(vt + 0x148));
        uint64_t f = t.x[0];
        t = *c; t.sp -= 0x2000; t.x[0] = ctx; t.x[1] = i; t.x[2] = 0; t.x[3] = 0;
        guest_call(&t, *(uint64_t *)(uintptr_t)(vt + 0x150));
        fprintf(stderr, "[script]  #%u function %llx line %d:", i, (unsigned long long)f, (int)t.x[0]);
        if (readable(f, 0x100)) print_strings(f);
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}
#else
static int can_read(uint64_t a, uint64_t n) { (void)n; return a > 0x10000; }
void as_trace(Cpu *c) { (void)c; }
#endif
