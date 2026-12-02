// EoWRecomp entry: load modules, set up the kernel, run nn::init::Start on the main thread.
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <SDL3/SDL_main.h>  // (main() becomes the SDL_main the Java activity calls)
#endif
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "paths.h"
#include "romfs_build.h"
#include "settings.h"
#include "hle.h"
#include "kernel.h"

const char *g_romfs_dir;

// rtld normally passes these to nn::init::Start: run every module's init/fini arrays.
static void run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}

// nn::init::Start (SDK 16.2: Start(ulong, ulong, init_sdk, init, fini)) runs _init_libc0, nnosInitialize, x2,
// _init_libc1, nninitInitializeSdkModule, nninitStartup, _init_libc2, x3, nnMain, x4, nninitFinalizeSdkModule,
// nnosQuickExit: SDK constructors run early, the other modules' once nninitStartup has set up the game's heap.
// rtld runs a module's DT_INIT, which registers it (and its TLS template) with musl via
// __nnmusl_init_dso and then runs its init_array; fall back to the array if there is no DT_INIT.
static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, m->init, m->init_array_sz / 8);
    if (m->init) guest_call(c, m->init);
    else run_array(c, m->init_array, m->init_array_sz);
}

// Early: the SDK's own constructors. Late (its heap is up): the other modules', main last (it uses the others).
static void rtld_init_sdk(Cpu *c) { module_init(c, loader_module("sdk")); }
static void rtld_init_main(Cpu *c) {
    // Fix 30c: the in-game fibre self-test (EOWRECOMP_FIBER_TEST=1), before anything else touches fibres.
    if (getenv("EOWRECOMP_FIBER_TEST")) {
        extern void fiber_autotest(Cpu *c);
        fiber_autotest(c);
    }
    for (int i = g_nmodules - 1; i >= 0; i--)
        if (strcmp(g_modules[i].name, "sdk")) module_init(c, &g_modules[i]);
}
// After nnMain returns: the game is quitting (nnosQuickExit follows); destructors aren't worth running.
static void rtld_fini(Cpu *c) { (void)c; LOG("nnMain returned\n"); }

// Claim the guest address ranges before anything else can map there: the 12.5 GB window AND the alias
// region below it (rt.h: the VA-manager arena must stay under 2^39 to survive IPC buffer descriptors).
// The host allocator places regions at random addresses in the same window; on a collision, re-exec for
// a fresh layout. Android: no re-exec (the app is forked from the zygote, whose layout it keeps): main() reports it.
static bool g_guest_reserved;
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    if ((g_guest_reserved = plat_reserve_guest(GUEST_LO, GUEST_HI) && plat_reserve_guest(ALIAS_BASE, ALIAS_BASE + ALIAS_SIZE)))
        return;
#ifdef __ANDROID__
    return;
#endif
    const char *tries = getenv("EOWRECOMP_REEXEC");
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
    setenv("EOWRECOMP_REEXEC", buf, 1);
    plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

// ------------------------------------------------------------------ boot / in-place reboot
// Going back to the start screen (or booting again) reboots the game inside this process: the window,
// GPU device, settings and shader caches stay. rt_request_reboot (menu, any thread) makes ui_run return on the
// main thread, which then: stops every guest thread (kernel_stop_threads: each unwinds at its next svc / HLE call /
// wait), resets the renderer (textures, address-keyed caches) and all per-boot host state (RT_ON_RESET hooks:
// services, HLE features, audio), empties the kernel, wipes guest memory, and boots again.
static _Atomic int g_reboot;
void rt_request_reboot(int kind) {
    LOG("[reboot] requested (%s)\n", kind == RT_REBOOT_TITLE ? "start screen" : "boot");
    g_reboot = kind;
}
int rt_reboot_requested(void) { return g_reboot; }

// EOWRECOMP_REBOOT_AT=<frame>:<game | title>[,...] (test): at that presented frame, boot the game again in place, or
// go back to the start screen. Frames count on across reboots. Called by the presenter every frame.
void reboot_test_frame(uint64_t frame) {
    static const char *next;
    static int init;
    if (!init) { init = 1; next = getenv("EOWRECOMP_REBOOT_AT"); }
    long at;
    char what[128];
    if (!next || !*next || sscanf(next, "%ld:%127[^,]", &at, what) != 2 || (long)frame < at) return;
    next = strchr(next, ',');
    if (next) next++;
    rt_request_reboot(strcmp(what, "title") ? RT_REBOOT_GAME : RT_REBOOT_TITLE);
}

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];  // (ELF: defined by the linker)
#else
// PE/COFF: .rst$a < .rst$m (entries, hle.h) < .rst$z (the linker sorts by the text after '$')
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

void backend_reset(void);             // renderer: GPU idle, game textures and address-keyed caches dropped
void backend_guest_memory_reset(void);  // renderer: guest memory was replaced (re-wrap the heap)
void backend_clear_window(void);      // a black frame while the game is down

static void reboot_idle(void) {  // (main thread, while guest threads stop) keep the window alive
    SDL_Event e;
    while (SDL_PollEvent(&e))
        if (e.type == SDL_EVENT_QUIT) { LOG("window closed\n"); exit(0); }
}

static void teardown(void) {
    uint64_t t0 = plat_now_ns();
    kernel_stop_threads(reboot_idle);
    backend_clear_window();
    backend_reset();
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    int n = 0;
    for (const ResetFn *p = start; p < stop; p++)
        if (*p) { (*p)(); n++; }
    kernel_reset();
    if (!plat_reset_guest(GUEST_LO, GUEST_HI) || !plat_reset_guest(ALIAS_BASE, ALIAS_BASE + ALIAS_SIZE))
        FATAL("cannot reset guest memory\n");
    backend_guest_memory_reset();
    g_nmodules = 0;
    g_reboot = RT_REBOOT_NONE;
    LOG("[reboot] game torn down in %llums (%d reset hooks)\n", (unsigned long long)((plat_now_ns() - t0) / 1000000), n);
}

static void boot(const char *root) {
    char exefs[1024], romfs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);
    if (!g_romfs_dir) g_romfs_dir = strdup(romfs);

    char why[512];
    if (!gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    loader_load(exefs);
    { extern void settings_load(void); settings_load(); }
    { extern void fps60_cfg_init(void); fps60_cfg_init(); }  // single FPS target (setting beats the fps60 adjustment)
    { extern void res_cfg_init(void); res_cfg_init(); }      // the scene's resolution
    kernel_init();
    { extern void fnprof_early_init(void); fnprof_early_init(); }  // (constructor form was GC'd by the linker)
    dispatch_init();
    { extern void map_hook_install(void); map_hook_install(); }
    { extern void fiber_hook_install(void); fiber_hook_install(); }  // 30c: hook by address (HLE_FUNC never wins)
    { extern void fps60_time_install(void); fps60_time_install(); }  // phase 1: divert sys::Time (FPS>30)
    { extern void fps60_scripts_install(void); fps60_scripts_install(); }  // phase 2-B: next_frame at 30 Hz
    { extern void rt_watchdog_start(void); rt_watchdog_start(); }

    uint32_t stack_size = 0x100000;
    int prio = 44;
    FILE *f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
        }
        fclose(f);
    }
    LOG("main thread: prio %d, stack 0x%x\n", prio, stack_size);

    uint64_t start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_S2_");
    uint64_t init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint64_t main_fn = hle_register("<rtld_init_main>", rtld_init_main);
    uint64_t fini_fn = hle_register("<rtld_fini>", rtld_fini);
    if (start) {
        KThread *t = kernel_create_main_thread(start, stack_size, prio);
        kernel_run_main(t, t->handle, 0, init_fn, main_fn, fini_fn);  // nn::init::Start(thread, args, init_sdk, init, fini)
        return;
    }
    // SDK 8.x (PMToK): Start takes 4 args — Start(x0 heap?, x1 args, x2 init_sdk, x3 init_and_main); it calls
    // libc init, then x2 (the SDK's rtld_init_sdk HLE), os/heap setup, then blr x3 (rtld_init_main -> main), and
    // exits through _exit HLE. No fini callback. (Verified by disassembling sdk@0x700a098530, size 0x60.)
    start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_");
    if (!start) FATAL("nn::init::Start not found\n");
    LOG("nn::init::Start: 4-arg (SDK 8.x) variant at 0x%llx\n", (unsigned long long)start);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    // sdk@0x700a098530 keeps x0 through _init_libc0 and calls nnosInitialize(x0, x1) at +0x2c (sdk@0x700a0cc690);
    // nnosInitialize+0x20 stores x0 into the slot pointed to by [0x700ac3a3f8], and
    // ThreadManagerImplByHorizon::Construct (sdk@0x700a0cb0e0) reads it back at +0x38 as the main thread handle for
    // svcGetThreadPriority. So x0 must be the main thread's handle, like the 5-arg SDK 16.2 variant above.
    kernel_run_main(t, t->handle, 0, init_fn, main_fn, 0);
}

#ifdef __ANDROID__
// Test and debug hooks (getenv("EOWRECOMP_...")): KEY=VALUE lines of env.txt in the data folder, there being no
// shell to start the app from.
static void android_env_file(void) {
    FILE *f = fopen("env.txt", "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        LOG("[env] %s=%s\n", line, eq + 1);
    }
    fclose(f);
}
#endif

// The windowless setup step (runtime/ui/launcher.mm): the same work the start screen's button does, without a window,
// printing "progress <0..1> <text>" lines on stdout. true = the game files are ready (or were already built); false =
// why says, in words a player can act on, what stopped it.
extern bool launcher_prepare(const char *game_dir, char *why, size_t why_size);
// 3: told to play a folder that isn't set up (the Launcher's start, or --play by hand); declared in recomplauncher.json
#define EXIT_NO_GAME_FILES 3

int main(int argc, char **argv) {
    plat_init();
    plat_thread_name("eow-main");
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // the Windows CRT treats _IOLBF as full buffering
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    const char *root = getenv("EOWRECOMP_GAME_DIR");  // game files folder (play.cmd sets it when there's no local extracted/)
    if (!root || !*root) root = "extracted";  // (in the data root)
    bool skip_launcher = getenv("EOWRECOMP_NO_LAUNCHER") || getenv("EOWRECOMP_INPUT");  // tests boot straight in
    bool play_now = false;            // --play: play the game files now (RecompLauncher's start)
    bool prepare = false;             // --prepare: set the game files up without a window (RecompLauncher's setup step)
    const char *prepare_src = NULL;   // --game=<folder>: the player's own copy for that step
    static char arg_root[4096];  // (realpath: PATH_MAX)
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--play")) skip_launcher = true, play_now = true;
        else if (!strcmp(argv[i], "--prepare")) prepare = true;
        else if (!strncmp(argv[i], "--game=", 7)) prepare_src = argv[i] + 7;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) prepare_src = argv[++i];
        else if (argv[i][0] != '-' && realpath(argv[i], arg_root)) root = arg_root;  // (only real folders: play.cmd always passes one)
    }
    rt_paths_init();  // the data root becomes the working directory (runtime/paths.h)
    // First line of the log: what this is and which build wrote it (the whole log goes to pmtok-recomp.log next to the
    // exe in a release build)
#ifndef EOWRECOMP_VERSION
#define EOWRECOMP_VERSION "dev"
#endif
    LOG("PMTOK Recomp %s: a static recompilation of Paper Mario: The Origami King (v1.0.0) for PC\n", EOWRECOMP_VERSION);
    if (prepare) {  // no window, nothing asked, everything from the arguments: stdout is the step's progress
        char why[1024] = "";
        if (launcher_prepare(prepare_src, why, sizeof why)) return 0;
        fprintf(stdout, "%s\n", why);  // (the last line: what the player is shown when the step fails)
        fflush(stdout);
        return 1;
    }
    if (play_now) {  // the game's own files and code, before any window: say what is missing instead of vanishing
        char p[1100];
        snprintf(p, sizeof p, "%s/exefs/main", root);
        FILE *f = fopen(p, "rb");
        bool have_exefs = f != NULL;
        if (f) fclose(f);
        snprintf(p, sizeof p, "%s/romfs.bin", root);
        bool have_data = romfs_image_complete(p);  // (a whole image: one a cut left half written is not one)
        if (!have_exefs) {
            fprintf(stderr, "PMTOK Recomp: no game files in %s: set the game files up again.\n", root);
            return EXIT_NO_GAME_FILES;
        }
        if (!have_data || !gamelib_present(root)) {
            fprintf(stderr, "PMTOK Recomp: the game code or its data is missing from %s: set the game files up again.\n", root);
            return EXIT_NO_GAME_FILES;
        }
    }
#ifdef __ANDROID__
    android_env_file();
    if (!g_guest_reserved && !plat_reserve_guest(GUEST_LO, GUEST_HI)) {
        LOG("FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "PMTOK Recomp", "The game's memory range is taken on this device. "
                                 "Restart the phone and try again.", NULL);
        return 1;
    }
    if (getenv("EOWRECOMP_NO_LAUNCHER") || getenv("EOWRECOMP_INPUT")) skip_launcher = true;
#endif
    for (bool title = !skip_launcher;;) {
        if (title) {  // start screen (runtime/ui/launcher.mm): game files setup, settings
            extern void launcher_run(const char *root);
            launcher_run(root);
        }
        extern void ui_window_init(void);
        ui_window_init();  // the GPU device first: guest memory is imported as it is mapped (backend_guest_map)
        boot(root);
        int kind = ui_run();  // window and input on the main thread; returns when a reboot is requested
        teardown();
        title = kind == RT_REBOOT_TITLE;
    }
}
