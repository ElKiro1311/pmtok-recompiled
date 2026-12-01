// nn::vi (display/layer) and nv:: (graphics driver init), implemented on the host.
#include <stdlib.h>
#include <time.h>

#include "../hle.h"
#include "../kernel.h"
#include "../settings.h"

static uint32_t vsync_r;
static KEvent *vsync_event;
uint32_t vi_vsync_handle(void) { return vsync_r; }
volatile uint64_t g_vsync_count;  // vsyncs signalled so far (runtime/hle/framepace.c)
volatile uint64_t g_vsync_next_ns;  // when the next one is due (objects.c: presentation pacing)
uint64_t g_native_window;

static void *vsync_thread(void *arg) {
    (void)arg;
    // Phase 1 (60 FPS): the emulated vsync period follows fps_cfg() above 60
    // (120 -> 8.333 ms...), as in smrpg-recomp/runtime/hle/vi.c; below that the real vsync is
    // 60 Hz and the game's interval (2/3/4) does the rest. 0 = no limit (fast clock).
    int fps = fps_cfg();
    if (fps <= 0) fps = 240;
    if (fps < 60) fps = 60;
    const uint64_t period = (uint64_t)(1000000000.0 / (double)fps);
    LOG("[vi] vsync clock at %d Hz (%llu ns)\n", fps, (unsigned long long)period);
    plat_thread_realtime(period);
    uint64_t next = plat_now_ns();
    for (;;) {
        next += period;
        __atomic_store_n(&g_vsync_next_ns, next, __ATOMIC_RELEASE);
        plat_sleep_until_ns(next);
        uint64_t now = plat_now_ns();
        if (now > next + period * 3) {
            static int warned;
            if (warned++ < 20) LOG("[vi] vsync timer late by %llums (host throttling?)\n", (unsigned long long)((now - next) / 1000000));
            next = now;  // don't burst-signal to catch up
        }
        __atomic_add_fetch(&g_vsync_count, 1, __ATOMIC_RELAXED);
        pthread_mutex_lock(&g_klock);
        kernel_signal(vsync_event);
        pthread_mutex_unlock(&g_klock);
    }
    return NULL;
}

// The vsync clock must exist even if the game does not ask for its event (presentation pacing in
// nvnQueuePresentTexture, PMToK never calls GetDisplayVsyncEvent).
static pthread_once_t vi_clock_once = PTHREAD_ONCE_INIT;
static void vi_start_vsync_thread(void) {
    if (!vsync_event) vsync_event = kernel_create_event(&vsync_r, true);  // (the clock signals it: own reference)
    pthread_t t;
    pthread_create(&t, NULL, vsync_thread, NULL);
}
void vi_ensure_vsync_clock(void) { pthread_once(&vi_clock_once, vi_start_vsync_thread); }

HLE_FUNC("_ZN2nn2vi10InitializeEv", vi_initialize) { (void)c; }
HLE_FUNC("_ZN2nn2vi8FinalizeEv", vi_finalize) { (void)c; }

HLE_FUNC("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", vi_open_default_display) {
    *(uint64_t *)(uintptr_t)c->x[0] = (uint64_t)hle_alloc(0x100);
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", vi_close_display) { (void)c; }

HLE_FUNC("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", vi_create_layer) {
    *(uint64_t *)(uintptr_t)c->x[0] = (uint64_t)hle_alloc(0x100);
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", vi_destroy_layer) { (void)c; }
HLE_FUNC("_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii", vi_set_layer_crop) { c->x[0] = 0; }

HLE_FUNC("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", vi_get_native_window) {
    if (!g_native_window) g_native_window = (uint64_t)hle_alloc(0x100);
    *(uint64_t *)(uintptr_t)c->x[0] = g_native_window;
    c->x[0] = 0;
}

// Reboot: the vsync timer and its event live on (the kernel's handle table doesn't): new handles at the next boot.
RT_ON_RESET(vi_reset) {
    vsync_r = 0;
    g_native_window = 0;  // (HLE heap)
}

HLE_FUNC("_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vi_get_vsync_event) {
    vi_ensure_vsync_clock();  // creates the pair + the thread the first time
    if (!vsync_r) vsync_r = kernel_new_handle(vsync_event);
    // nn::os::AttachReadableHandleToSystemEvent(event, handle, managed=false, clear_mode=AutoClear)
    c->x[1] = vsync_r;
    c->x[2] = 0;
    c->x[3] = 1;
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nv18InitializeGraphicsEPvm", nv_initialize_graphics) { (void)c; }
HLE_FUNC("_ZN2nv16FinalizeGraphicsEv", nv_finalize_graphics) { (void)c; }
HLE_FUNC("_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nv_set_allocator) { (void)c; }
HLE_FUNC("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nv_set_dt_allocator) { (void)c; }
