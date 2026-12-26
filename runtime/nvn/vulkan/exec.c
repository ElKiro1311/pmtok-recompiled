// Executes recorded NVN command lists with Vulkan (port of renderer.m; same structure, same behaviour).
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_thread.h>
#include <SDL3/SDL_timer.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>  // usleep (pipe watcher)
#define PSAPI_VERSION 1  // EX: PrivateUsage (mingw does not give it in the base one with 2)
#include <windows.h>
#include <psapi.h>  // GetProcessMemoryInfo ([mem] line, fix 22.3)

#include "../../kernel.h"
#include "../../paths.h"
#include "shaders.h"
#include "vk.h"
#include "../renderer.h"
#include "../../settings.h"

static uint64_t stat_draws, stat_skipped, stat_passes, stat_dispatches, stat_wait_ns, stat_flushes, stat_feedback_copies;
// why draws / dispatches were skipped (the fps log line: "skipped N (why...)")
enum { SKIP_NO_PROGRAM, SKIP_PROG_PENDING, SKIP_PROG_FAILED, SKIP_PIPE_PENDING, SKIP_PIPE_FAILED, SKIP_TOPOLOGY,
       SKIP_COMPUTE_PROG, SKIP_LIST, SKIP_NREASONS };
static const char *const skip_names[SKIP_NREASONS] = {"no program", "program compiling", "program failed",
    "pipeline compiling", "pipeline failed", "topology", "compute program", "skip list"};
static uint64_t stat_skip_why[SKIP_NREASONS];
// 33: "compiling" skips accumulated over the whole session (60 s [vk] line in vk_prewarm_pump)
static uint64_t skip_prog_comp_total, skip_pipe_comp_total;
// fix 31: the wait of "fix 18" becomes a PER-FRAME budget: 6 ms in all
// (the counter is restored when presenting, vk_pipe_budget_reset in device.c backend_present); once spent,
// the draw is skipped without waiting.
static _Atomic int64_t pipe_wait_budget;
void vk_pipe_budget_reset(void) { atomic_store(&pipe_wait_budget, 6000000); }
// skipped programs ("compiling/failed") that show up for the first time: the [vk] line lists up to 4
typedef struct { uint64_t vs, fs; int estado, pend, inflight; } SkipRep;
static SkipRep skip_new[4];
static int nskip_new;
static void skip_report_flush(void);  // renderer_stats (below): 1 [skip] line per program
static _Atomic uint32_t stat_links;   // 31: GPL fast links per interval ("enlaces" in the [vk] line)
static _Atomic uint64_t stat_link_ns;
#define SKIP(why) (stat_skipped++, stat_skip_why[why]++)
static uint64_t stat_upload_bytes;
// EOWRECOMP_VK_PROF=1: render-thread time per category in the fps log (exec = whole command lists, draw = draw(),
// sets = descriptor sets incl. cbuf copies, vtx = index scan + vertex copies, submit = vkQueueSubmit2)
static int prof = -1;
static uint64_t prof_exec, prof_draw, prof_sets, prof_vtx, prof_submit, prof_pre, prof_key, prof_dyn, prof_tex, prof_up, prof_gpu, prof_cs;
static uint64_t prof_fs_reads, prof_fs_ns, prof_fs_bytes;  // (fs.c counters, printed below)
static VkQueryPool prof_qp;
static uint64_t cum_exec, cum_wait, cum_draws, cum_submits;  // (profiling) never reset: hitch log
static uint32_t prof_end_line[4096];  // passes ended, by the exec.c line that ended them (0: submit / present)
uint64_t prof_views_created;  // textures.c vk_image_view cache misses
uint64_t prof_up_ns = ~0ull;  // textures.c upload checks (~0: profiling off)
uint64_t hb_ns[6];  // [hitch] breakdown of the frame: 0 image creation, 1 uploads, 2 ring chunks, 3 pipeline waits, 4 vertex copies, 5 submits
#define PROF_T0() uint64_t prof_t0_ = prof ? SDL_GetTicksNS() : 0
#define PROF_ADD(v) do { if (prof) v += SDL_GetTicksNS() - prof_t0_; } while (0)
static _Atomic int stat_compiles;
// (fix 7) counter only for cache saving: renderer_stats (HUD) exchanges
// stat_compiles every second and carried it away, so pipe_watch never saw new
// compilations and never saved cache/vk_pipelines.bin (measured: 0 saves).
static _Atomic int stat_compiles_total;
static uint64_t op_counts[CMD_COUNT];
static uint64_t hb_op_ns[CMD_COUNT], hb_max_ns;  // [hitch]: time per command, and the slowest single one
static int hb_max_op;
bool g_debug_frame;
static char stats_text[2048];
void vk_collect_dead(void);
static void pipe_dead_collect(void);  // 31: replaced temporary pipelines, once their submissions end

// ================================================================== submissions
// A submission = optional upload command buffer + the main one, signalling the timeline with its number.
#define SUBS 8
typedef struct {
    VkCommandBuffer main, upload;
    bool main_begun, upload_begun, ts;  // ts: GPU timestamps written (profiling)
    uint64_t seq;
    VkDescriptorPool pools[16];
    int npools, cur_pool;
} Sub;
static Sub subs[SUBS];
static int cur_sub;
static void ss_forget(void);
static uint64_t submit_seq;  // last submitted
static pthread_mutex_t seq_lock = PTHREAD_MUTEX_INITIALIZER;
static bool in_pass;

uint64_t vk_completed_seq(void) {
    uint64_t v = 0;
    vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v);
    return v;
}

// (EOWRECOMP_VK_PROF) waits on the GPU by cause: the caller names it in wait_why just before waiting
static __thread const char *wait_why;
static struct { const char *why; uint64_t ns, n; } wait_tab[12];
static pthread_mutex_t wait_tab_lock = PTHREAD_MUTEX_INITIALIZER;
static void wait_account(uint64_t ns) {
    const char *why = wait_why ? wait_why : "other";
    wait_why = NULL;
    pthread_mutex_lock(&wait_tab_lock);
    for (int i = 0; i < 12; i++)
        if (!wait_tab[i].why || wait_tab[i].why == why) { wait_tab[i].why = why; wait_tab[i].ns += ns; wait_tab[i].n++; break; }
    pthread_mutex_unlock(&wait_tab_lock);
}

static void cq_resolve_done(uint64_t done);

void vk_wait_seq(uint64_t seq) {
    if (!seq) { wait_why = NULL; return; }
    VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &g_vk.timeline,
                              .pValues = &seq};
    uint64_t t0 = SDL_GetTicksNS();
    VkResult r = vkWaitSemaphores(g_vk.dev, &wi, 10ull * 1000000000ull);
    stat_wait_ns += SDL_GetTicksNS() - t0;
    cum_wait += SDL_GetTicksNS() - t0;
    wait_account(SDL_GetTicksNS() - t0);
    if (r == VK_TIMEOUT) LOG("[vk] GPU did not finish submission %llu within 10 s (device lost?)\n", (unsigned long long)seq);
    else if (r == VK_SUCCESS) cq_resolve_done(seq);  // (the game reads its timing counters after waiting)
    else {
        extern void vk_devlost_dump(void);
        vk_devlost_dump();
        vk_device_fault_report();
        FATAL("vkWaitSemaphores: %d (device lost)\n", r);
    }
}

uint64_t vk_pending_seq(void) { return submit_seq + 1; }

// ---- the game's GPU timing counters (nvnCommandBufferReportCounter, two per frame)
// The game times its GPU work with these and drops to 30 fps when frames look slow. They used to get the host clock
// at translation time, so our command translation counted as GPU time: busy scenes (outdoors, ~400 draws) looked slow
// and the game locked itself at 30 even on fast GPUs, at any resolution. Now each counter also records a GPU
// timestamp at its place in the command stream; once that submission is done (the game waits on its fence before
// reading - on the Switch the GPU writes them too) the GPU time replaces the provisional host value, in the host
// clock's terms (offset calibrated at each resolve: a timestamp can't be later than the moment its submission is seen
// done). EOWRECOMP_VK_COUNTER=cpu: host clock only; =frozen: one value per presented frame (test); =legacy: the host
// clock in ns instead of GPU ticks, as before (test: reproduces the locked 30).
#define CQ_MAX 64
typedef struct { VkQueryPool pool; uint32_t n; uint64_t seq; uint64_t *out[CQ_MAX]; } CounterQ;
static CounterQ cq[SUBS];
static pthread_mutex_t cq_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t cq_offset;  // host ns - GPU ns (the smallest seen)
// Counter timestamps are in the Switch GPU's ticks (614.4 MHz): the game converts the difference to ns itself
// (x 625 / 384). Writing ns made every GPU time look 1.63x as long.
static uint64_t ns_to_gpu_ticks(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * 384 / 625); }
static bool cq_calibrated;
static int counter_mode = -1;  // 0 cpu, 1 frozen, 2 gpu
static uint64_t stat_counters_gpu;

static int vk_counter_mode(void) {
    if (counter_mode < 0) {
        const char *e = getenv("EOWRECOMP_VK_COUNTER");
        counter_mode = e && !strcmp(e, "cpu") ? 0 : e && !strcmp(e, "frozen") ? 1 : e && !strcmp(e, "legacy") ? 3 : 2;
        if (counter_mode == 2 && !g_vk.props.limits.timestampComputeAndGraphics) counter_mode = 0;
    }
    return counter_mode;
}

// ---- frame pacing: the game's own 30 fps mode when we can't hold 60
// The game advances its world one fixed step per frame in its 60 fps mode, and two steps per frame in its 30 fps mode
// (measured: Link walks twice as far per frame there) - so a 60-mode frame that takes 20 ms plays in slow motion, while
// the 30 mode plays at full speed. The game picks its mode from these counters (GPU time per frame), as on the Switch;
// but our frames can be slow for reasons its GPU time doesn't show (command translation, a slower CPU). So each
// presented frame's busy time is measured (present to present, minus the time the presenting thread was blocked in
// kernel waits and sleeps: idle - the game waits for vsync through its own threads); when
// frames don't fit 60 (12 of the last 60 over 16.2 ms), the counters report a frame of at least PACE_SLOW_NS: the game
// takes its 30 fps mode, at full speed. Back to the real times after 2 s with headroom (busy under 13 ms on average,
// at most 2 of the last 60 frames over). The game itself also tries 60 again now and then.
// EOWRECOMP_PACE=0: off.
#define PACE_SLOW_NS 20000000ull
extern __thread uint64_t g_blocked_ns;  // kernel.c: this thread's time blocked in waits / sleeps
static bool pace_slow;
static uint64_t stat_pace_over;

void vk_pace_frame(void) {
    static int on = -1;
    if (on < 0) {
        // This trick comes from the sibling port (Echoes of Wisdom chose its 30/60 mode from the frame time
        // those counters gave it). PMToK asks NVN for the presentation interval (2 = 30 fps, measured
        // in objects.c), so faking 20 ms times for it can only mislead it: OFF by default
        // (fix 4). EOWRECOMP_PACE=1 to turn it back on.
        const char *e = getenv("EOWRECOMP_PACE");
        on = e && atoi(e) != 0;
    }
    static uint64_t last, last_wait;
    static uint8_t over[60];
    static int idx, nover, calm;
    static double avg;  // busy ms, moving average (~20 frames)
    uint64_t now = plat_now_ns(), w = g_blocked_ns;
    uint64_t p = now - last, wt = w - last_wait;
    bool first = !last;
    last = now, last_wait = w;
    if (first || p > 100000000ull) return;  // (loading, a hitch: not a pace)
    double busy = (p > wt ? p - wt : 0) / 1e6;
    avg = avg ? avg + (busy - avg) * 0.05 : busy;
    static int log = -1;  // EOWRECOMP_LOG_PACE=1: each frame's period, vsync wait and busy time
    if (log < 0) log = getenv("EOWRECOMP_LOG_PACE") != NULL;
    if (log) LOG("[pace] period %.2f blocked %.2f busy %.2f ms\n", p / 1e6, wt / 1e6, busy);
    int o = busy > 16.2;
    stat_pace_over += o;
    nover += o - over[idx];
    over[idx] = (uint8_t)o;
    idx = (idx + 1) % 60;
    if (!on) return;  // (measured and counted all the same: EOWRECOMP_LOG_PACE, the stats)
    if (!pace_slow && nover >= 12) {
        pace_slow = true, calm = 0;
        LOG("[pace] frames don't fit 60 fps (%d of the last 60 over 16.2 ms busy): the game's 30 fps mode\n", nover);
    } else if (pace_slow) {
        // headroom: busy well under a 60 fps frame on average, hardly a frame over (single spikes are normal play)
        calm = avg < 13.0 && nover <= 2 ? calm + 1 : 0;
        if (calm >= 120) {
            pace_slow = false, nover = 0;
            memset(over, 0, sizeof over);
            LOG("[pace] 2 s with headroom: back to the game's own choice\n");
        }
    }
}

// a pair's end counter (the 16 bytes after its start) is at least PACE_SLOW_NS after it while pace_slow
static uint64_t pace_end_counter(const uint64_t *start_entry, const uint64_t *entry, uint64_t value) {
    if (!pace_slow || !start_entry || (const uint8_t *)entry - (const uint8_t *)start_entry != 16) return value;
    uint64_t min = start_entry[1] + ns_to_gpu_ticks(PACE_SLOW_NS);
    return value < min ? min : value;
}

// ---- samples-passed counters (ResetCounter(1) ... draws ... ReportCounter(1, address))
// The game asks how much of a character is visible (gfx::filters::Silhouette: the samples that passed over the total) and
// fades the silhouette of a hidden Mario with it. Each pair is an occlusion query around its draws; a pass that ends in the
// middle splits it in several, whose sum is written when the last of their submissions is done (like the console's GPU: the
// previous value stays there until then).
#define OQ_MAX 256
#define OG_MAX 1024
typedef struct { VkQueryPool pool; uint32_t n; uint64_t seq; uint16_t group[OQ_MAX]; } OcclQ;
static OcclQ oq[SUBS];
static struct { uint64_t *out; uint64_t sum; int pending; bool closed; } og[OG_MAX];
static int og_cur = -1, og_next;       // the group being recorded (-1: none) / next to use
static int oq_active_slot = -1;        // slot of the query running in the current pass (-1: none)
static uint32_t oq_active_index;
static uint64_t stat_occl;

static void occl_end(void) {           // (inside the pass that began it)
    if (oq_active_slot < 0) return;
    vkCmdEndQuery(vk_cmd(), oq[oq_active_slot].pool, oq_active_index);
    oq_active_slot = -1;
}
static void occl_draw(VkCommandBuffer cb) {  // before a draw: the query of the group being recorded must be running
    if (og_cur < 0 || oq_active_slot >= 0) return;
    OcclQ *q = &oq[cur_sub];
    if (!q->pool || q->n >= OQ_MAX) return;
    pthread_mutex_lock(&cq_lock);
    oq_active_slot = cur_sub;
    oq_active_index = q->n;
    q->group[q->n++] = (uint16_t)og_cur;
    og[og_cur].pending++;
    pthread_mutex_unlock(&cq_lock);
    vkCmdBeginQuery(cb, q->pool, oq_active_index, g_vk.occl_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}
static void occl_reset(void) {
    occl_end();
    pthread_mutex_lock(&cq_lock);
    og_cur = og_next;
    og_next = (og_next + 1) % OG_MAX;
    og[og_cur].out = NULL;
    og[og_cur].sum = 0;
    og[og_cur].pending = 0;
    og[og_cur].closed = false;
    pthread_mutex_unlock(&cq_lock);
}
static void occl_report(uint64_t *out) {
    occl_end();
    if (og_cur < 0) { out[0] = 0; return; }
    pthread_mutex_lock(&cq_lock);
    og[og_cur].out = out;
    og[og_cur].closed = true;
    if (!og[og_cur].pending) out[0] = og[og_cur].sum;  // (nothing drawn, or already done)
    og_cur = -1;
    stat_occl++;
    pthread_mutex_unlock(&cq_lock);
}
static void oq_resolve(int i) {        // (cq_lock held) submission slot i is done
    OcclQ *q = &oq[i];
    if (!q->n) return;
    uint64_t r[OQ_MAX];
    bool ok = vkGetQueryPoolResults(g_vk.dev, q->pool, 0, q->n, sizeof r, r, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    for (uint32_t k = 0; k < q->n; k++) {
        int g = q->group[k];
        if (ok) og[g].sum += r[k];
        if (--og[g].pending == 0 && og[g].closed && og[g].out) {
            og[g].out[0] = og[g].sum;
            static int log = -1;  // EOWRECOMP_LOG_OCCL=1: every result
            if (log < 0) log = getenv("EOWRECOMP_LOG_OCCL") != NULL;
            if (log) LOG("[occl] %llx = %llu\n", (unsigned long long)(uintptr_t)og[g].out, (unsigned long long)og[g].sum);
        }
    }
    q->n = 0;
}

static void cq_resolve(int i) {  // (cq_lock held) submission slot i is done: its counters get their GPU times
    CounterQ *q = &cq[i];
    if (!q->n) return;
    uint64_t t[CQ_MAX];
    if (vkGetQueryPoolResults(g_vk.dev, q->pool, 0, q->n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod;
        int64_t cand = (int64_t)plat_now_ns() - (int64_t)((double)t[q->n - 1] * per);
        if (!cq_calibrated || cand < cq_offset) cq_offset = cand, cq_calibrated = true;
        static int log = -1;  // EOWRECOMP_LOG_COUNTER=1: the host (provisional) and GPU times of each counter
        if (log < 0) log = getenv("EOWRECOMP_LOG_COUNTER") != NULL;
        for (uint32_t k = 0; k < q->n; k++) {
            uint64_t gpu = ns_to_gpu_ticks((uint64_t)((int64_t)((double)t[k] * per) + cq_offset));
            if (log) LOG("[counter] seq %llu #%u at %llx host %.3f gpu %.3f ms\n", (unsigned long long)q->seq, k,
                         (unsigned long long)(uintptr_t)q->out[k], q->out[k][1] * 625.0 / 384 / 1e6, gpu * 625.0 / 384 / 1e6);
            q->out[k][1] = pace_end_counter(k ? q->out[k - 1] : NULL, q->out[k], gpu);
        }
        stat_counters_gpu += q->n;
    }
    q->n = 0;
}

// ---- small texture -> buffer copies
// Every frame the game reads one texel of its 1600x900 picture, into two places in turn (it uses the previous frame's, after its
// fence). Waiting for the GPU on the spot cost 3.3 ms a frame in Toad Town: now, like on the console, the value lands in guest
// memory when that submission is done. Larger copies (a saved game's thumbnail) are rare and still wait.
#define RB_ITEMS 64
#define RB_BYTES 65536
#define RB_LARGEST 1024
typedef struct {
    VkBuffer buf;
    VmaAllocation mem;
    uint8_t *ptr;
    uint32_t n, used;
    uint64_t seq;
    struct { uint64_t dst; uint32_t off, size; } it[RB_ITEMS];
} ReadbackQ;
static ReadbackQ rbq[SUBS];

static VkSpan rb_span(uint64_t dst, uint64_t size) {  // (the slot being recorded: vk_cmd() called before)
    ReadbackQ *q = &rbq[cur_sub];
    VkSpan none = {VK_NULL_HANDLE, 0, NULL};
    if (size > RB_LARGEST) return none;
    if (!q->buf) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = RB_BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &q->buf, &q->mem, &info) != VK_SUCCESS) { q->buf = VK_NULL_HANDLE; return none; }
        q->ptr = info.pMappedData;
    }
    pthread_mutex_lock(&cq_lock);
    uint32_t off = (q->used + 63) & ~63u;
    if (q->n >= RB_ITEMS || off + size > RB_BYTES) { pthread_mutex_unlock(&cq_lock); return none; }
    q->seq = subs[cur_sub].seq;
    q->it[q->n].dst = dst;
    q->it[q->n].off = off;
    q->it[q->n++].size = (uint32_t)size;
    q->used = off + (uint32_t)size;
    pthread_mutex_unlock(&cq_lock);
    return (VkSpan){q->buf, off, q->ptr + off};
}

static void rb_resolve_done(uint64_t done) {  // (cq_lock held) oldest submission first: the last copy to a place is the one that stays
    for (;;) {
        int k = -1;
        for (int i = 0; i < SUBS; i++)
            if (rbq[i].n && rbq[i].seq <= done && (k < 0 || rbq[i].seq < rbq[k].seq)) k = i;
        if (k < 0) return;
        ReadbackQ *q = &rbq[k];
        vmaInvalidateAllocation(g_vk.vma, q->mem, 0, VK_WHOLE_SIZE);
        for (uint32_t j = 0; j < q->n; j++) {
            memcpy((void *)(uintptr_t)q->it[j].dst, q->ptr + q->it[j].off, q->it[j].size);
            static int log = -1, nl;  // EOWRECOMP_LOG_READBACK=1: one in 30 of them, with its first word
            if (log < 0) log = getenv("EOWRECOMP_LOG_READBACK") != NULL;
            if (log && nl++ % 30 == 0) LOG("[readback] %llx <- %08x (%u bytes)\n", (unsigned long long)q->it[j].dst, *(uint32_t *)(q->ptr + q->it[j].off), q->it[j].size);
        }
        q->n = q->used = 0;
    }
}

static void cq_resolve_done(uint64_t done) {  // every slot whose submission is done
    pthread_mutex_lock(&cq_lock);
    for (int i = 0; i < SUBS; i++) {
        if (cq[i].n && cq[i].seq <= done) cq_resolve(i);
        if (oq[i].n && oq[i].seq <= done) oq_resolve(i);
    }
    rb_resolve_done(done);
    pthread_mutex_unlock(&cq_lock);
}

static Sub *sub(void) {
    Sub *s = &subs[cur_sub];
    if (s->seq != submit_seq + 1) {  // slot reused: its previous submission must be done
        wait_why = "ring slot";
        vk_wait_seq(s->seq);
        cq_resolve_done(s->seq);
        if (s->ts) {  // (profiling) GPU time of that submission
            uint64_t t[2];
            if (vkGetQueryPoolResults(g_vk.dev, prof_qp, (uint32_t)cur_sub * 2, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0])
                prof_gpu += (uint64_t)((double)(t[1] - t[0]) * g_vk.props.limits.timestampPeriod);
            s->ts = false;
        }
        for (int i = 0; i < s->npools; i++) vkResetDescriptorPool(g_vk.dev, s->pools[i], 0);
        s->cur_pool = 0;
        s->seq = submit_seq + 1;
        s->main_begun = s->upload_begun = false;
    }
    return s;
}

static void begin_cb(VkCommandBuffer *cb, bool *begun) {
    if (*begun) return;
    if (!*cb) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_vk.pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, cb));
    }
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(*cb, &bi));
    *begun = true;
}

static void gp_mark(VkCommandBuffer cb, const char *fmt, ...);
VkCommandBuffer vk_cmd(void) {
    Sub *s = sub();
    if (!s->main_begun) {
        begin_cb(&s->main, &s->main_begun);
        ss_forget();  // (a new command buffer starts with no state)
        if (vk_counter_mode() == 2) {  // this slot's timing counter queries (reset outside any render pass)
            CounterQ *q = &cq[cur_sub];
            if (!q->pool) {
                VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                            .queryCount = CQ_MAX};
                if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &q->pool) != VK_SUCCESS) q->pool = VK_NULL_HANDLE;
            }
            pthread_mutex_lock(&cq_lock);
            q->n = 0;  // (resolved when the slot was freed: sub())
            q->seq = s->seq;
            pthread_mutex_unlock(&cq_lock);
            if (q->pool) vkCmdResetQueryPool(s->main, q->pool, 0, CQ_MAX);
            OcclQ *o = &oq[cur_sub];  // (the occlusion queries of this submission: same life as the timing counters)
            if (!o->pool) {
                VkQueryPoolCreateInfo oi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = OQ_MAX};
                vkCreateQueryPool(g_vk.dev, &oi, NULL, &o->pool);
            }
            pthread_mutex_lock(&cq_lock);
            o->n = 0;
            o->seq = s->seq;
            pthread_mutex_unlock(&cq_lock);
            if (o->pool) vkCmdResetQueryPool(s->main, o->pool, 0, OQ_MAX);
        }
        gp_mark(s->main, "(submission start; includes GPU idle before it)");
        if (prof && prof_qp) {
            vkCmdResetQueryPool(s->main, prof_qp, (uint32_t)cur_sub * 2, 2);
            vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_NONE, prof_qp, (uint32_t)cur_sub * 2);
            s->ts = true;
        }
    }
    return s->main;
}

VkCommandBuffer vk_upload_cmd(void) {
    Sub *s = sub();
    if (!s->upload_begun) {
        begin_cb(&s->upload, &s->upload_begun);
        // after everything submitted before it: a submission's commands may start while the previous one's still run,
        // and these copies overwrite what those may read (textures being replaced, vertex cache pages)
        vk_full_barrier(s->upload);
    }
    return s->upload;
}

void vk_full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void ring_retire(void);
void vc_flush(void);

// ---- EOWRECOMP_GPUPROF_AT=<frame>: GPU time per pass / dispatch / copy of that frame, logged as "[gpuprof]".
// A timestamp (ALL_COMMANDS: after everything before it) at each mark; a row = the work since the previous mark.
bool g_gpuprof_frame;
static VkQueryPool gp_qp;
static int gp_n;
static char gp_label[512][112];
static uint32_t gp_draws[512];
// EOWRECOMP_VK_DEVLOST_TRACE=1: the last 64 GPU operations, dumped on device loss (with EOWRECOMP_SYNC_SUBMIT=1 the
// dump ends with the command list that faulted).
static char dl_ring[64][128];
static unsigned dl_n;
static int dl_on = -1;
static void dl_note(const char *fmt, ...) {
    if (dl_on < 0) dl_on = getenv("EOWRECOMP_VK_DEVLOST_TRACE") ? atoi(getenv("EOWRECOMP_VK_DEVLOST_TRACE")) : 0;
    if (!dl_on) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dl_ring[dl_n++ & 63], sizeof dl_ring[0], fmt, ap);
    va_end(ap);
}
void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv) { dl_note("  upload %p %ux%u lv%u", img, w, h, lv); }
void vk_devlost_dump(void) {
    if (!dl_on) return;
    LOG("[vk] last GPU operations before the device loss (oldest first):\n");
    for (unsigned i = dl_n > 64 ? dl_n - 64 : 0; i < dl_n; i++) LOG("[vk]   %s\n", dl_ring[i & 63]);
}
static void gp_mark(VkCommandBuffer cb, const char *fmt, ...) {
    if (!g_gpuprof_frame || gp_n >= 511) return;
    if (!gp_qp) {
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 512};
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &gp_qp) != VK_SUCCESS) { g_gpuprof_frame = false; return; }
    }
    if (!gp_n) vkCmdResetQueryPool(cb, gp_qp, 0, 512);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gp_qp, (uint32_t)gp_n);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(gp_label[gp_n], sizeof gp_label[0], fmt, ap);
    va_end(ap);
    gp_draws[gp_n] = 0;
    gp_n++;
}
void renderer_flush(void);
void vk_gpuprof_report(void) {
    if (!gp_n) return;
    renderer_flush();
    uint64_t t[512];
    if (vkGetQueryPoolResults(g_vk.dev, gp_qp, 0, (uint32_t)gp_n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod / 1e6, total = (t[gp_n - 1] - t[0]) * per;
        LOG("[gpuprof] %d marks, %.2f ms first to last (rows: the work after each mark, until the next)\n", gp_n, total);
        for (int i = 0; i + 1 < gp_n; i++) {
            double ms = (t[i + 1] - t[i]) * per;
            LOG("[gpuprof] %6.3f ms %5.1f%%  %s%s", ms, 100 * ms / (total > 0 ? total : 1), gp_label[i], gp_draws[i] ? "" : "\n");
            if (gp_draws[i]) LOG(", %u draws\n", gp_draws[i]);
        }
    }
    gp_n = 0;
}

// Submit the pending work (if any). wait/signal: binary semaphores for presentation (may be null).
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra) {
    (void)extra;
    vk_end_pass();
    Sub *s = sub();
    if (!s->main_begun && !s->upload_begun && !wait && !signal) return;
    VkCommandBufferSubmitInfo cbs[2];
    int n = 0;
    vc_flush();
    if (s->upload_begun) {
        vk_full_barrier(s->upload);  // uploads complete before anything in the main buffer reads them
        VK_CHECK(vkEndCommandBuffer(s->upload));
        cbs[n++] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = s->upload};
    }
    vk_cmd();  // (an empty main buffer still carries the semaphores)
    if (s->ts) vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, prof_qp, (uint32_t)cur_sub * 2 + 1);
    VK_CHECK(vkEndCommandBuffer(s->main));
    cbs[n++] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = s->main};
    VkSemaphoreSubmitInfo sig[2] = {{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_vk.timeline,
                                     .value = submit_seq + 1, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
                                    {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = signal,
                                     .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
    VkSemaphoreSubmitInfo wt = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = wait,
                                .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT};
    VkSubmitInfo2 si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = (uint32_t)n, .pCommandBufferInfos = cbs,
                        .signalSemaphoreInfoCount = signal ? 2 : 1, .pSignalSemaphoreInfos = sig,
                        .waitSemaphoreInfoCount = wait ? 1 : 0, .pWaitSemaphoreInfos = &wt};
    {
        PROF_T0();
        dl_note("submit %llu", (unsigned long long)submit_seq + 1);
        VkResult sr = vkQueueSubmit2(g_vk.queue, 1, &si, VK_NULL_HANDLE);
        if (sr == VK_ERROR_DEVICE_LOST) vk_devlost_dump();
        VK_CHECK(sr);
        PROF_ADD(prof_submit);
    }
    pthread_mutex_lock(&seq_lock);
    submit_seq++;
    pthread_mutex_unlock(&seq_lock);
    cur_sub = (cur_sub + 1) % SUBS;
    stat_flushes++;
    cum_submits++;
    ring_retire();
    vk_collect_dead();
    pipe_dead_collect();  // 31: replaced temporary pipelines (GPL) once their submissions ended
}

void renderer_submit(void) { vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE); }

void renderer_flush(void) {
    renderer_submit();
    if (!wait_why) wait_why = "flush";
    vk_wait_seq(submit_seq);
}

void renderer_sync(void) {
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = "QueueFinish / sync all";
    vk_wait_seq(s);
}

uint64_t renderer_fence_seq(void) {
    pthread_mutex_lock(&seq_lock);
    uint64_t q = submit_seq + (subs[cur_sub].main_begun || subs[cur_sub].upload_begun ? 1 : 0);
    pthread_mutex_unlock(&seq_lock);
    return q;
}

void renderer_wait_seq(uint64_t seq) {
    if (!seq) return;
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = seq > s ? "SyncWait (fence not submitted yet)" : "SyncWait";
    vk_wait_seq(seq > s ? s : seq);  // not submitted yet (other thread): everything submitted so far
}

VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout) {
    Sub *s = sub();
    for (;;) {
        if (s->cur_pool == s->npools) {
            if (s->npools == 16) FATAL("descriptor pools exhausted\n");
            VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
                                            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768},
                                            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024}};  // SUST/SULD images (bindings 96+)
            VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 8192,
                                             .poolSizeCount = 6, .pPoolSizes = sizes};
            VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &s->pools[s->npools++]));
        }
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorPool = s->pools[s->cur_pool], .descriptorSetCount = 1, .pSetLayouts = &layout};
        VkDescriptorSet set;
        VkResult r = vkAllocateDescriptorSets(g_vk.dev, &ai, &set);
        if (r == VK_SUCCESS) return set;
        s->cur_pool++;
    }
}

// Out of memory everywhere: the images and views whose last submission has ended are destroyed and, a little later, the caller tries again
// (5 s in all). Seen with five games at once: the allocation that failed would have succeeded a moment later, and the game ended.
bool vk_mem_wait(VkResult r, int *tries) {
    if ((r != VK_ERROR_OUT_OF_DEVICE_MEMORY && r != VK_ERROR_OUT_OF_HOST_MEMORY) || *tries >= 100) return false;
    if (!(*tries)++) LOG("[vk] out of memory (%d): freeing what is idle and trying again\n", r);
    vk_collect_dead();
    SDL_Delay(50);
    return true;
}

// ================================================================== transient memory ring
// 64 MB host-visible chunks (device-local when the GPU exposes resizable BAR); a chunk is reused once every
// submission that allocated from it has completed.
#define CHUNK_SIZE (64ull << 20)
typedef struct { VkBuffer buf; VmaAllocation mem; uint8_t *ptr; uint64_t size, used, seq; } Chunk;
static Chunk *chunks;
static int nchunks, active = -1;
static uint64_t ring_peak;  // [mem]: the most bytes the ring has held at once

static int new_chunk(uint64_t size) {
    chunks = realloc(chunks, (nchunks + 1) * sizeof *chunks);
    Chunk *c = &chunks[nchunks];
    memset(c, 0, sizeof *c);
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    if (getenv("EOWRECOMP_VK_RING_SYSMEM")) ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;  // (test: a GPU without resizable BAR)
    VmaAllocationInfo info;
    uint64_t hb0 = SDL_GetTicksNS();
    VkResult r = vmaCreateBuffer(g_vk.vma, &bi, &ai, &c->buf, &c->mem, &info);
    hb_ns[2] += SDL_GetTicksNS() - hb0;
    if (r != VK_SUCCESS) {  // video memory full (a small card, other programs): system memory across PCIe beats giving up
        LOG("[vk] transient ring: no device memory (%d), using system memory\n", r);
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        VK_CHECK_MEM(vmaCreateBuffer(g_vk.vma, &bi, &ai, &c->buf, &c->mem, &info));
    }
    c->ptr = info.pMappedData;
    c->size = size;
    if (!nchunks) {  // where the ring lives: device-local (resizable BAR) or system memory read across PCIe
        VkMemoryPropertyFlags f;
        vmaGetMemoryTypeProperties(g_vk.vma, info.memoryType, &f);
        LOG("[vk] transient ring: memory type %u (%s%s%s)\n", info.memoryType, f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "system memory ",
            f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "host-visible " : "", f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "cached" : "");
    }
    uint64_t total = 0;  // [mem]: (the new chunk included)
    for (int i = 0; i <= nchunks; i++) total += chunks[i].size;
    if (total > ring_peak) ring_peak = total;
    return nchunks++;
}

// Trims idle chunks: a load spike (scene change, big uploads) grows the ring to gigabytes that a
// steady frame never needs again (it showed as ~2.8 GB of host memory). Once per submission: free
// chunks idle for more than RING_TRIM_FRAMES submissions while the ring holds more than
// RING_TRIM_KEEP bytes, at most RING_TRIM_PER_FRAME per call. Each free is safe: its last
// submission already completed (seq <= done) — the same condition vk_transient reuses chunks on.
#define RING_TRIM_FRAMES 300
#define RING_TRIM_KEEP (256ull << 20)  // steady state keeps up to 4 chunks of 64 MB
#define RING_TRIM_PER_FRAME 2
static void ring_retire(void) {
    uint64_t done = vk_completed_seq(), now = vk_pending_seq();
    uint64_t total = 0;
    for (int i = 0; i < nchunks; i++) total += chunks[i].size;
    for (int freed = 0; freed < RING_TRIM_PER_FRAME && total > RING_TRIM_KEEP; freed++) {
        int old = -1;
        for (int i = 0; i < nchunks; i++)
            if (i != active && chunks[i].seq <= done && now - chunks[i].seq > RING_TRIM_FRAMES &&
                (old < 0 || chunks[old].seq > chunks[i].seq))
                old = i;  // the least recently used one first
        if (old < 0) break;
        total -= chunks[old].size;
        LOG("[vk] ring trim: freed a %.0f MB chunk idle %llu submissions (ring: %d chunks, %.0f MB left)\n",
            chunks[old].size / 1048576.0, (unsigned long long)(now - chunks[old].seq), nchunks - 1,
            total / 1048576.0);
        vmaDestroyBuffer(g_vk.vma, chunks[old].buf, chunks[old].mem);
        chunks[old] = chunks[nchunks - 1];
        if (active == nchunks - 1) active = old;  // (the swapped chunk took the freed slot)
        nchunks--;
    }
}

VkSpan vk_transient(uint64_t size, uint64_t align) {
    if (align < 16) align = 16;
    uint64_t pending = vk_pending_seq();
    if (active >= 0) {
        Chunk *c = &chunks[active];
        uint64_t off = (c->used + align - 1) & ~(align - 1);
        if (off + size <= c->size) {
            c->used = off + size;
            c->seq = pending;
            stat_upload_bytes += size;
            return (VkSpan){c->buf, off, c->ptr + off};
        }
    }
    uint64_t done = vk_completed_seq();
    int pick = -1;
    for (int i = 0; i < nchunks; i++)
        if (i != active && chunks[i].seq <= done && chunks[i].size >= size) { pick = i; break; }
    if (pick < 0) pick = new_chunk(size > CHUNK_SIZE ? size : CHUNK_SIZE);
    active = pick;
    chunks[pick].used = size;
    chunks[pick].seq = pending;
    stat_upload_bytes += size;
    return (VkSpan){chunks[pick].buf, 0, chunks[pick].ptr};
}

// GPU -> CPU copies: the ring is write-combined (often device-local over the BAR), where CPU reads crawl (a
// 1280x720 screenshot took 7 s). Readbacks use one host-cached buffer instead. Every user waits for the GPU and
// reads the data before the next readback (render thread), so a single grow-only buffer suffices.
VkSpan vk_readback(uint64_t size) {
    static VkBuffer buf;
    static VmaAllocation mem;
    static uint8_t *ptr;
    static uint64_t cap;
    if (size > cap) {
        if (buf) { vk_wait_seq(submit_seq); vmaDestroyBuffer(g_vk.vma, buf, mem); }
        cap = (size + (16 << 20) - 1) & ~((16ull << 20) - 1);
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = cap, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK_MEM(vmaCreateBuffer(g_vk.vma, &bi, &ai, &buf, &mem, &info));
        ptr = info.pMappedData;
    }
    return (VkSpan){buf, 0, ptr};
}

VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align) {
    VkSpan s = vk_transient(size ? size : 16, align);
    if (size) memcpy(s.ptr, data, size);
    return s;
}

// Per-draw constants that usually repeat the previous draw's (scale table, tint, driver constants): reuse that copy
// while it's identical, within one submission. slot: one per kind of data.
enum { DEDUPE_RSCALE_V, DEDUPE_RSCALE_F, DEDUPE_TINT, DEDUPE_DRV_V, DEDUPE_DRV_F, DEDUPE_DRV_C, DEDUPE_SLOTS };
static VkSpan copy_dedupe(int slot, const void *data, uint64_t size, uint64_t align) {
    static struct { uint64_t seq, size; uint8_t data[0x800]; VkSpan span; } last[DEDUPE_SLOTS];
    uint64_t seq = vk_pending_seq();
    if (size > sizeof last[0].data) return vk_transient_copy(data, size, align);
    if (last[slot].seq == seq && last[slot].size == size && !memcmp(last[slot].data, data, size)) return last[slot].span;
    VkSpan s = vk_transient_copy(data, size, align);
    last[slot].seq = seq; last[slot].size = size; memcpy(last[slot].data, data, size); last[slot].span = s;
    return s;
}

// Guest memory copied once per submission: draws binding the same range share the copy.
#define GCOPY_TAB 4096
static struct { uint64_t addr, size, seq; VkSpan span; } gcopy[GCOPY_TAB];
static uint64_t gcopy_gen;  // bumped to drop every shared copy (guest memory written mid-list)
static void guest_copy_flush(void) { gcopy_gen++; }
static VkSpan guest_copy(uint64_t addr, uint64_t size) {
    uint64_t seq = vk_pending_seq() + (gcopy_gen << 40), h = (addr * 0x9E3779B97F4A7C15ull) ^ (size * 0xC2B2AE3D27D4EB4Full);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (GCOPY_TAB - 1);
    if (gcopy[slot].seq == seq && gcopy[slot].addr == addr && gcopy[slot].size == size) return gcopy[slot].span;
    VkSpan s = vk_transient_copy((const void *)(uintptr_t)addr, size, 256);
    gcopy[slot].addr = addr; gcopy[slot].size = size; gcopy[slot].seq = seq; gcopy[slot].span = s;
    return s;
}

// ================================================================== worker threads (shader / pipeline builds)
// First-use compiles run off the render thread; draws needing them are skipped until ready (as on Metal).
// EOWRECOMP_SYNC_SHADERS=1 builds on first use, blocking (deterministic tests).
// 33: two queues (draw / prewarm) - a new draw must not wait behind hundreds of
// prewarmed jobs: the workers and the translator take from the HIGH queue first.
// 33b: third queue, PIPELINES above everything: a pipeline build takes 1-2 ms and the draw
// waiting for it has only 6 ms of budget; behind the ~30 compiles (10-50 ms) of a load it
// ended 100-300 ms late and the draw was skipped 8 times in a row. fn==build_pipeline -> queue 2.
// 33b-measured: the build of a pipeline created BY THE DRAW (new key, not in the table) stays
// behind the ~180 prewarmed builds of the same queue -> repeated skips. Fourth level: the
// build a draw is waiting for (hi==3) goes above the prewarmed ones (hi==2).
typedef struct Job { void (*fn)(void *); void *arg; struct Job *next; } Job;
static Job *jobs_head, *jobs_tail;        // high (the draw)
static Job *jobs_lo_head, *jobs_lo_tail;  // low (prewarm)
static Job *jobs_pipe_head, *jobs_pipe_tail;  // 33b: prewarmed pipelines
static Job *jobs_gpipe_head, *jobs_gpipe_tail;  // 33b: the pipeline a draw is waiting for (above everything)
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jobs_cond = PTHREAD_COND_INITIALIZER;

static void *worker(void *a) {
    (void)a;
    // compiles must not steal the game thread's CPU (fix 18; LOW = below normal on Windows)
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    for (;;) {
        pthread_mutex_lock(&jobs_lock);
        while (!jobs_head && !jobs_lo_head && !jobs_pipe_head && !jobs_gpipe_head) pthread_cond_wait(&jobs_cond, &jobs_lock);
        Job **head = jobs_gpipe_head ? &jobs_gpipe_head : jobs_pipe_head ? &jobs_pipe_head : jobs_head ? &jobs_head : &jobs_lo_head;
        Job **tail = jobs_gpipe_head ? &jobs_gpipe_tail : jobs_pipe_head ? &jobs_pipe_tail : jobs_head ? &jobs_tail : &jobs_lo_tail;
        Job *j = *head;
        *head = j->next;
        if (!*head) *tail = NULL;
        pthread_mutex_unlock(&jobs_lock);
        // Measurement (fix 7): which job starts and on which thread, to see whether a job
        // (e.g. vkCreateComputePipelines) stays for ever and drains the pool. fn is
        // classified later offline with pmtok-recomp's symbol map (fixed offsets).
        static int njobs;
        if (njobs++ < 200)
            LOG("[job] ini n=%d fn=%llx arg=%llx thr=%llx\n", njobs - 1, (unsigned long long)(uintptr_t)j->fn,
                (unsigned long long)(uintptr_t)j->arg, (unsigned long long)(uintptr_t)pthread_self());
        j->fn(j->arg);
        free(j);
    }
    return NULL;
}

static bool sync_shaders(void) {
    static int v = -1;
    if (v < 0) v = getenv("EOWRECOMP_SYNC_SHADERS") != NULL;
    return v;
}

// Shader translation: one dedicated thread (the translator isn't re-entrant - translate.c's RSC2 string ring - and
// translating on the game thread cost up to ~90 ms per frame on entering an area). Compiles go on to the workers.
static pthread_mutex_t translate_lock = PTHREAD_MUTEX_INITIALIZER;  // (compute shaders translate on the game thread)
static Job *tjobs_head, *tjobs_tail;        // high (the draw)
static Job *tjobs_lo_head, *tjobs_lo_tail;  // baja (precalentado, 33)
static pthread_mutex_t tjobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tjobs_cond = PTHREAD_COND_INITIALIZER;
static void *translator(void *a) {
    (void)a;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);  // serial translator: below normal like the workers
    for (;;) {
        pthread_mutex_lock(&tjobs_lock);
        while (!tjobs_head && !tjobs_lo_head) pthread_cond_wait(&tjobs_cond, &tjobs_lock);
        Job **head = tjobs_head ? &tjobs_head : &tjobs_lo_head;
        Job **tail = tjobs_head ? &tjobs_tail : &tjobs_lo_tail;
        Job *j = *head;
        *head = j->next;
        if (!*head) *tail = NULL;
        pthread_mutex_unlock(&tjobs_lock);
        j->fn(j->arg);
        free(j);
    }
    return NULL;
}
static bool sync_shaders(void);
static void run_translatep(void (*fn)(void *), void *arg, int hi) {
    if (sync_shaders()) { fn(arg); return; }
    static bool started;
    if (!started) { started = true; pthread_t t; pthread_create(&t, NULL, translator, NULL); }
    Job *j = malloc(sizeof *j);
    j->fn = fn; j->arg = arg; j->next = NULL;
    pthread_mutex_lock(&tjobs_lock);
    Job **tail = hi ? &tjobs_tail : &tjobs_lo_tail;
    if (*tail) (*tail)->next = j; else *(hi ? &tjobs_head : &tjobs_lo_head) = j;
    *tail = j;
    pthread_cond_signal(&tjobs_cond);
    pthread_mutex_unlock(&tjobs_lock);
}

static void run_jobp(void (*fn)(void *), void *arg, int hi) {
    if (sync_shaders()) { fn(arg); return; }
    static bool started;
    if (!started) {
        started = true;
        // first entry into an area builds dozens of pipelines at once: use most of the CPU (draws wait for them)
        int n = SDL_GetNumLogicalCPUCores() - 4;
        if (n < 4) n = 4;
        if (n > 16) n = 16;
        for (int i = 0; i < n; i++) { pthread_t t; pthread_create(&t, NULL, worker, NULL); }
    }
    Job *j = malloc(sizeof *j);
    j->fn = fn; j->arg = arg; j->next = NULL;
    pthread_mutex_lock(&jobs_lock);
    Job **tail = hi == 3 ? &jobs_gpipe_tail : hi == 2 ? &jobs_pipe_tail : hi ? &jobs_tail : &jobs_lo_tail;
    if (*tail) (*tail)->next = j; else *(hi == 3 ? &jobs_gpipe_head : hi == 2 ? &jobs_pipe_head : hi ? &jobs_head : &jobs_lo_head) = j;
    *tail = j;
    pthread_cond_signal(&jobs_cond);
    pthread_mutex_unlock(&jobs_lock);
}

// ================================================================== state
typedef struct {
    NvnTexture *color[8];
    NvnTextureView cview[8];
    uint8_t has_cview[8];
    int ncolor;
    NvnTexture *depth;
    NvnTextureView dview;
    uint8_t has_dview;
} RtState;

typedef struct { uint64_t addr, size; } Range;

static struct {
    RtState rt;
    bool rt_dirty;
    NvnProgram *program;
    uint8_t blend[8][8];
    uint32_t channel_mask;
    uint8_t color_state[4], ds[8], ms[0x18], poly[4];
    float poly_offset[3];
    uint32_t attrib[16];
    int nattrib;
    uint32_t stream[16][2];
    int nstream;
    Range vbuf[16], ubuf[6][18], sbuf[6][16];
    uint64_t tex[6][32], img[6][8];
    NvnDescPool *tpool, *spool;
    float viewport[16][4];
    int32_t scissor[16][4];
    float depth_range[16][2];
    float blend_color[4];
    uint32_t stencil_ref[2], stencil_mask[2], stencil_vmask[2];
    bool prim_restart, depth_clamp;
    uint32_t restart_index;
    uint64_t copy_row_stride, copy_image_stride;
} st;

uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
bool renderer_origin_lower_left(void) { return nvn_window_origin() == 0; }

// (EOWRECOMP_VK_PROF) called once per presented frame: frames over 50 ms are logged with where their time went.
// present_ns: time in backend_present's acquire/blit/present.
void vk_prof_frame(uint64_t frame, uint64_t present_ns) {
    if (!prof) return;
    static uint64_t last_t, l_exec, l_wait, l_draws, l_subs;
    static uint64_t hb_last[6];
#define HB(i, v) ((v >= hb_last[i] ? v - hb_last[i] : v) / 1e6)
    uint64_t now = SDL_GetTicksNS();
    if (last_t && now - last_t > 50000000) {
        uint64_t dt = now - last_t, ex = cum_exec - l_exec, wt = cum_wait - l_wait;
        LOG("[hitch] frame %llu: %.0f ms = backend exec %.1f (of which GPU waits %.1f) + present %.1f + other %.1f; %llu draws, "
            "%llu submits, compiles %d pending | images %.1f uploads %.1f chunks %.1f pipe waits %.1f vertex %.1f submit %.1f\n", (unsigned long long)frame, dt / 1e6, ex / 1e6, wt / 1e6, present_ns / 1e6,
            ((double)dt - ex - present_ns) / 1e6, (unsigned long long)(cum_draws - l_draws), (unsigned long long)(cum_submits - l_subs),
            atomic_load(&stat_compiles), hb_ns[0] / 1e6, hb_ns[1] / 1e6, hb_ns[2] / 1e6, hb_ns[3] / 1e6, hb_ns[4] / 1e6, hb_ns[5] / 1e6);
        LOG("[hitch]   draws: pre %.1f key %.1f dyn %.1f tex %.1f sets %.1f vtx %.1f\n", HB(0, prof_pre), HB(1, prof_key), HB(2, prof_dyn),
            HB(3, prof_tex), HB(4, prof_sets), HB(5, prof_vtx));
        int a = 0, b = 0;
        for (int i = 0; i < CMD_COUNT; i++) if (hb_op_ns[i] > hb_op_ns[a]) a = i;
        for (int i = 0; i < CMD_COUNT; i++) if (i != a && hb_op_ns[i] > hb_op_ns[b]) b = i;
        LOG("[hitch]   op %d %.1f ms, op %d %.1f ms, slowest single: op %d %.1f ms (draw arrays %d elements %d, clear %d, bind textures %d, dispatch %d, barrier %d)\n",
            a, hb_op_ns[a] / 1e6, b, hb_op_ns[b] / 1e6, hb_max_op, hb_max_ns / 1e6, CMD_DRAW_ARRAYS, CMD_DRAW_ELEMENTS, CMD_CLEAR_COLOR,
            CMD_BIND_TEXTURES, CMD_DISPATCH, CMD_BARRIER);
    }
    hb_last[0] = prof_pre, hb_last[1] = prof_key, hb_last[2] = prof_dyn, hb_last[3] = prof_tex, hb_last[4] = prof_sets, hb_last[5] = prof_vtx;
    memset(hb_op_ns, 0, sizeof hb_op_ns);
    hb_max_ns = 0;
    memset(hb_ns, 0, sizeof hb_ns);
    last_t = now; l_exec = cum_exec; l_wait = cum_wait; l_draws = cum_draws; l_subs = cum_submits;
}

// dump (and clear) the skipped programs that show up for the first time: 1 [skip] line each
static void skip_report_flush(void) {
    for (int i = 0; i < nskip_new; i++)
        LOG("[skip] program compiling vs=%llx fs=%llx estado=%d pend=%d inflight=%d\n",
            (unsigned long long)skip_new[i].vs, (unsigned long long)skip_new[i].fs, skip_new[i].estado,
            skip_new[i].pend, skip_new[i].inflight);
    nskip_new = 0;
}

const char *renderer_stats(void) {
    static int dumps;
    if (dumps++ < 3) {
        LOG("[vk] command counts:");
        for (int i = 0; i < CMD_COUNT; i++) if (op_counts[i]) LOG(" %d:%llu", i, (unsigned long long)op_counts[i]);
        LOG("\n");
    }
    skip_report_flush();
    if (atomic_load(&stat_links))  // 31: GPL fast links (should be <1 ms)
        LOG("[vk] links %llu, max %.2f ms\n", (unsigned long long)atomic_exchange(&stat_links, 0),
            atomic_exchange(&stat_link_ns, 0) / 1e6);
    snprintf(stats_text, sizeof stats_text,
             "%llu draws, %llu skipped, %llu passes, %llu dispatches, %llu flushes, wait %.0fms, compile %d, fbcopy %llu, upload %.1fMB",
             (unsigned long long)stat_draws, (unsigned long long)stat_skipped, (unsigned long long)stat_passes,
             (unsigned long long)stat_dispatches, (unsigned long long)stat_flushes, (double)stat_wait_ns / 1e6,
             atomic_exchange(&stat_compiles, 0), (unsigned long long)stat_feedback_copies, (double)stat_upload_bytes / 1048576.0);
    stat_feedback_copies = stat_upload_bytes = 0;
    if (stat_skipped) {
        size_t n = strlen(stats_text);
        n += snprintf(stats_text + n, sizeof stats_text - n, " | skipped:");
        for (int i = 0; i < SKIP_NREASONS && n < sizeof stats_text; i++)
            if (stat_skip_why[i]) n += snprintf(stats_text + n, sizeof stats_text - n, " %s %llu", skip_names[i], (unsigned long long)stat_skip_why[i]);
    }
    memset(stat_skip_why, 0, sizeof stat_skip_why);
    {
        extern void vk_alias_stats(void);
        vk_alias_stats();
    }
    if (prof) {
        prof_up = prof_up_ns;
        prof_up_ns = 0;
        size_t n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | gpu %.0f cpu exec %.0f draw %.0f (pre %.0f key %.0f dyn %.0f sets %.0f tex %.0f (upload %.0f) vtx %.0f) submit %.0f ms",
                 prof_gpu / 1e6, prof_exec / 1e6, prof_draw / 1e6, prof_pre / 1e6, prof_key / 1e6, prof_dyn / 1e6, prof_sets / 1e6,
                 prof_tex / 1e6, prof_up / 1e6, prof_vtx / 1e6, prof_submit / 1e6);
        extern uint64_t prof_tex_checks, prof_tex_samples, prof_tex_full, prof_tex_full_bytes, prof_tex_dyn;
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | tex checks %llu samples %llu full %llu (%.1f MB, dynamic %llu)",
                 (unsigned long long)prof_tex_checks, (unsigned long long)prof_tex_samples, (unsigned long long)prof_tex_full,
                 prof_tex_full_bytes / 1048576.0, (unsigned long long)prof_tex_dyn);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | game-thread other: fs %llu reads %.1f ms (%.1f MB), cs-translate %.1f ms",
                 (unsigned long long)prof_fs_reads, prof_fs_ns / 1e6, prof_fs_bytes / 1048576.0, prof_cs / 1e6);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | pass ends:");
        for (int l = 0; l < 4096; l++)
            if (prof_end_line[l] > 20) { n = strlen(stats_text); snprintf(stats_text + n, sizeof stats_text - n, " %d:%u", l, prof_end_line[l]); }
        memset(prof_end_line, 0, sizeof prof_end_line);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | views created %llu | counters gpu %llu | pace %s, %llu frames over", (unsigned long long)prof_views_created,
                 (unsigned long long)stat_counters_gpu, pace_slow ? "30" : "60", (unsigned long long)stat_pace_over);
        stat_counters_gpu = stat_pace_over = 0;
        {
            extern uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n,  " | vcache %llu hit %llu in place %.1f MB copied, %llu queries %.2f ms, %llu pages written",
                     (unsigned long long)prof_vc_hits, (unsigned long long)prof_vc_bypass, prof_vc_copied / 1048576.0,
                     (unsigned long long)prof_vc_queries, prof_vc_scan_ns / 1e6, (unsigned long long)prof_vc_scan_pages);
            prof_vc_hits = prof_vc_bypass = prof_vc_copied = prof_vc_queries = prof_vc_scan_pages = prof_vc_scan_ns = 0;
            extern uint64_t prof_tex_watch_skips;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | tex unwritten %llu", (unsigned long long)prof_tex_watch_skips);
            prof_tex_watch_skips = 0;
        }
        pthread_mutex_lock(&wait_tab_lock);
        for (int i = 0; i < 12 && wait_tab[i].why; i++) {
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, "%s%s %llux %.0f ms", i ? "," : " | waits:", wait_tab[i].why,
                     (unsigned long long)wait_tab[i].n, wait_tab[i].ns / 1e6);
        }
        memset(wait_tab, 0, sizeof wait_tab);
        pthread_mutex_unlock(&wait_tab_lock);
        prof_views_created = 0;
        prof_tex_checks = prof_tex_samples = prof_tex_full = prof_tex_full_bytes = prof_tex_dyn = 0;
        // game-thread "other" attribution (measured): romfs reads (fs.c) and compute-shader translation
        {
            extern _Atomic uint64_t fs_prof_reads, fs_prof_ns, fs_prof_bytes;
            uint64_t fr = atomic_exchange(&fs_prof_reads, 0), fn = atomic_exchange(&fs_prof_ns, 0), fb = atomic_exchange(&fs_prof_bytes, 0);
            prof_fs_reads = fr, prof_fs_ns = fn, prof_fs_bytes = fb;
        }
        prof_exec = prof_draw = prof_sets = prof_vtx = prof_submit = prof_pre = prof_key = prof_dyn = prof_tex = prof_up = prof_gpu = prof_cs = 0;
    }
    stat_draws = stat_skipped = stat_passes = stat_dispatches = stat_flushes = stat_wait_ns = 0;
    return stats_text;
}

static void st_defaults(void) {
    memset(&st, 0, sizeof st);
    for (int i = 0; i < 16; i++) {
        st.viewport[i][2] = 1280; st.viewport[i][3] = 720;
        st.scissor[i][2] = 16384; st.scissor[i][3] = 16384;
        st.depth_range[i][1] = 1.0f;
    }
    st.channel_mask = 0xFFFFFFFF;
    st.stencil_mask[0] = st.stencil_mask[1] = 0xFF;
    st.stencil_vmask[0] = st.stencil_vmask[1] = 0xFF;
    st.ds[1] = 1; st.ds[2] = 2;
    st.poly[1] = 1; st.poly[2] = 2;
    for (int i = 0; i < 8; i++) { st.blend[i][1] = 2; st.blend[i][2] = 1; st.blend[i][3] = 2; st.blend[i][4] = 1; st.blend[i][5] = 1; st.blend[i][6] = 1; }
}

static bool key_rec_on, prewarm_on;  // defined here: vk_exec_init (below) sets them from the env
static void keys3_boot_load(void);   // loads data/ + cache/ pipe_keys3.bin (PMP3, fix 33)
void vk_program_set(NvnProgram *np); // content prewarm hook (pipe keys section)
void vk_exec_init(void) {
    prof = getenv("EOWRECOMP_VK_PROF") != NULL;
    if (prof) {
        prof_up_ns = 0;
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = SUBS * 2};
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &prof_qp) != VK_SUCCESS) prof_qp = VK_NULL_HANDLE;
    }
    // pipeline key record + boot prewarm (both default on; see the pipe keys section)
    key_rec_on = getenv("EOWRECOMP_RECORD_KEYS") == NULL || atoi(getenv("EOWRECOMP_RECORD_KEYS")) != 0;
    prewarm_on = getenv("EOWRECOMP_PIPE_PREWARM") == NULL || atoi(getenv("EOWRECOMP_PIPE_PREWARM")) != 0;
    // load the list HERE (once, before anything can compile): if it were loaded on the
    // first presented frame (vk_prewarm_pump), the title's first compiles would already have
    // opened cache/pipe_keys3.bin in append and the "wb" for an old magic would no longer apply - and the
    // file would keep the previous format's header. key3_load only fills memory.
    if (prewarm_on || key_rec_on) keys3_boot_load();
    // 33: the content trigger comes out of set_shaders (objects.c) through the hook
    nvn_program_set_hook = vk_program_set;
    st_defaults();
}

void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
bool renderer_texture_presented(NvnTexture *t);
bool renderer_texture_first_write(NvnTexture *t);
bool renderer_texture_level_fresh(NvnTexture *t);
bool renderer_texture_frame_fresh(NvnTexture *t);
void renderer_texture_mark_presented(NvnTexture *t);
uint64_t renderer_present_count(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);
static float pass_sx = 1, pass_sy = 1;
static float vp_sx = 1, vp_sy = 1, vp_ox = 0, vp_oy = 0;
static float tex_sc[2][64][2];
static uint32_t tex_wh[2][64][2];

// ================================================================== render passes
static VkFormat pass_color[8], pass_depth, pass_stencil;
static uint32_t pass_ncolor, pass_samples = 1, pass_w, pass_h;
static uint32_t pass_draws;
static int debug_pass_no;

// Redundant-state filter: what draw() last set in the current command buffer, so unchanged pipeline binds, dynamic
// state and vertex / index buffer binds are not recorded again (a draw used to issue ~20 vkCmd* calls; most repeat the
// previous draw's). Forgotten (ss_forget) whenever something else may have recorded state: a new command buffer, a new
// render pass (present, ImGui, post-processing and copies all run between game passes) and the clear pipeline.
// Descriptor sets are not filtered: every draw writes new ones (sharing identical sets within a submission was tried:
// a third matched, but comparing them cost more than allocating and writing them on NVIDIA).
// EOWRECOMP_VK_STATE_FILTER=0: every draw sets everything, as before.
enum { SS_PIPE = 1 << 0, SS_DT = 1 << 1, SS_DW = 1 << 2, SS_DOP = 1 << 3, SS_STEN = 1 << 4, SS_SFACE0 = 1 << 5, SS_SFACE1 = 1 << 6,
       SS_BC = 1 << 7, SS_CULL = 1 << 8, SS_FF = 1 << 9, SS_TOPO = 1 << 10, SS_PRE = 1 << 11, SS_DBE = 1 << 12, SS_DB = 1 << 13,
       SS_VP = 1 << 14, SS_SC = 1 << 15, SS_IB = 1 << 16 };
static struct {
    uint32_t known;  // SS_* bits: the value below is what the command buffer has
    uint32_t vb_known;  // per vertex binding
    VkPipeline pipe;
    VkBool32 dt, dw, sten, pre, dbe;
    VkCompareOp dop;
    uint32_t sface[2][7];  // fail, pass, depth fail, compare, compare mask, write mask, reference
    float bc[4], db[3];
    VkCullModeFlags cull;
    VkFrontFace ff;
    VkPrimitiveTopology topo;
    VkViewport vp;
    VkRect2D sc;
    VkBuffer ib; VkDeviceSize io; VkIndexType it;
    VkBuffer vb[17]; VkDeviceSize vo[17];
} ss;
static int ss_on = -1;
static void ss_forget(void) { ss.known = 0; ss.vb_known = 0; }
static bool ss_enabled(void) {
    if (ss_on < 0) { const char *e = getenv("EOWRECOMP_VK_STATE_FILTER"); ss_on = !e || atoi(e) != 0; }
    return ss_on;
}
// true: the state must be recorded (and is remembered as known)
static inline bool ss_need(uint32_t bit, bool same) {
    if (ss_on && (ss.known & bit) && same) return false;
    ss.known |= bit;
    return true;
}

static void vk_end_pass_at(int line);
void vk_end_pass(void) { vk_end_pass_at(0); }
#define vk_end_pass() vk_end_pass_at(__LINE__)
// depth dump in grey (fix 10): copies the DEPTH aspect to a buffer and turns it into a PNG
static void save_depth_gray(TexBackend *b, const char *path) {
    if (!b || !b->image || !(b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) return;
    uint32_t w = b->width, h = b->height;
    if (!w || !h) return;
    VkSpan out = vk_readback((uint64_t)w * h * 4);
    VkCommandBuffer cb = vk_cmd();
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vk_full_barrier(cb);
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    uint8_t *rgba = malloc((size_t)w * h * 4);
    const uint32_t *src = (const uint32_t *)out.ptr;
    for (uint32_t i = 0; i < w * h; i++) {
        // D32: the float's little-endian bytes; D16/D24S8: the raw integer. I normalise per pass:
        // most engines write 0..1 as float (the whole range) or 0..16777215 in D24
        uint32_t v = src[i];
        float f = *(const float *)&v;
        int g = f > 0.0f && f <= 1.0f ? (int)(f * 255.0f + 0.5f) : (int)(255.0f * ((double)(v & 0xffffff) / 16777215.0));
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = (uint8_t)g;
        rgba[i * 4 + 3] = 255;
    }
    vk_save_png(path, rgba, w, h);
    free(rgba);
}

// fix 10/11: raw dump (grey, stretched min..max) of a compute storage image:
// R32F/R32UI as floats, R16F as half; it shows whether the per-tile lights get there.
static void save_raw_gray(TexBackend *b, const char *path) {
    if (!b || !b->image) return;
    uint32_t w = b->width, h = b->height;
    if (!w || !h) return;
    uint64_t n = (uint64_t)w * h;
    VkSpan out = vk_readback(n * 4);
    VkCommandBuffer cb = vk_cmd();
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vk_full_barrier(cb);
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    const uint32_t *src = (const uint32_t *)out.ptr;
    float *v = malloc((size_t)n * 4);
    uint64_t nanc = 0;  // (B10G11R11) B channel other than 0
    uint64_t nz = 0;  // words other than 0 (the raw data, without interpreting the format)
    bool f16 = b->format == VK_FORMAT_R16_SFLOAT || b->format == VK_FORMAT_R16G16_SFLOAT || b->format == VK_FORMAT_R16G16B16A16_SFLOAT;
    for (uint64_t i = 0; i < n; i++) {
        if (f16) {  // half -> float (bit a bit: mantisa 10 bits + bias 15)
            uint32_t h16 = src[i] & 0xffff, s = h16 >> 15, e = (h16 >> 10) & 31, m = h16 & 1023;
            float f;
            if (e == 0) f = ldexpf((float)m, -24) * (s ? -1.0f : 1.0f);
            else if (e < 31) f = ldexpf((float)(m | 1024), e - 25) * (s ? -1.0f : 1.0f);
            else f = m ? 0.0f / 0.0f : (s ? -1.0f / 0.0f : 1.0f / 0.0f);
            v[i] = f;
        } else if (b->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {  // canal R (11 bits: 5 exp + 6 mant)
            // R - G (EOWRECOMP_CS_DBG keeps the negative part in G); B != 0 counts as nan/inf
            uint32_t r11 = src[i] & 0x7ff, er = r11 >> 6, mr = r11 & 63, g11 = (src[i] >> 11) & 0x7ff, eg = g11 >> 6, mg = g11 & 63;
            float rv = er == 0 ? ldexpf((float)mr, -20) : er < 31 ? ldexpf((float)(mr | 64), (int)er - 21) : 0.0f;
            float gv = eg == 0 ? ldexpf((float)mg, -20) : eg < 31 ? ldexpf((float)(mg | 64), (int)eg - 21) : 0.0f;
            v[i] = rv - gv;
            if (src[i] >> 22) nanc++;
        } else if (b->format == VK_FORMAT_R8G8B8A8_UNORM || b->format == VK_FORMAT_B8G8R8A8_UNORM) {
            v[i] = (float)(src[i] & 0xff) / 255.0f;
        } else {
            v[i] = *(const float *)&src[i];  // R32F and R32UI too (diagnostic: the pattern shows)
        }
        if (src[i]) nz++;
    }
    if (b->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {  // (fix 16: tint) real colour, x/(1+x), + means
        uint8_t *c3 = malloc((size_t)n * 4);
        double sr = 0, sg = 0, sb = 0;
        for (uint64_t i = 0; i < n; i++) {
            uint32_t q = src[i];
            uint32_t f[3] = {q & 0x7ff, (q >> 11) & 0x7ff, (q >> 22) & 0x3ff};
            int mb[3] = {6, 6, 5};
            float o[3];
            for (int k = 0; k < 3; k++) {
                uint32_t e = f[k] >> mb[k], m = f[k] & ((1u << mb[k]) - 1);
                o[k] = e == 0 ? ldexpf((float)m, -14 - mb[k]) : e < 31 ? ldexpf((float)(m | (1u << mb[k])), (int)e - 15 - mb[k]) : 0.0f;
                c3[i * 4 + k] = (uint8_t)(255.0f * o[k] / (1.0f + o[k]));
            }
            c3[i * 4 + 3] = 255;
            sr += o[0]; sg += o[1]; sb += o[2];
        }
        char p3[300];
        snprintf(p3, sizeof p3, "%s_rgb.png", path);
        vk_save_png(p3, c3, w, h);
        LOG("[vk] %s: media R %.4f G %.4f B %.4f\n", p3, sr / n, sg / n, sb / n);
        free(c3);
    }
    float lo = 1e30f, hi = -1e30f;
    for (uint64_t i = 0; i < n; i++) { if (v[i] < lo) lo = v[i]; if (v[i] > hi) hi = v[i]; }
    uint8_t *rgba = malloc((size_t)n * 4);
    for (uint64_t i = 0; i < n; i++) {
        int g = hi > lo ? (int)((v[i] - lo) / (hi - lo) * 255.0f + 0.5f) : 0;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = (uint8_t)g;
        rgba[i * 4 + 3] = 255;
    }
    vk_save_png(path, rgba, w, h);
    LOG("[vk] saved %s (%ux%u raw %.6f..%.6f fmt %d, non-zero %llu of %llu, B %llu)\n", path, w, h, lo, hi, b->format,
        (unsigned long long)nz, (unsigned long long)n, (unsigned long long)nanc);
    free(v);
    free(rgba);
}

// fix 11: RT the current pass started with (for the pass dump: st.rt may already
// point at the next one's when it ends)
static NvnTexture *pass_rt0, *pass_rt_depth;

static void vk_end_pass_at(int line) {
    if (!in_pass) return;
    if (prof && line < 4096) prof_end_line[line]++;
    occl_end();
    vkCmdEndRendering(vk_cmd());
    in_pass = false;
    // fix 11: dump the RT the pass STARTED with, not st.rt (when pass N ends the game
    // has already bound N+1's RTs: the PNGs were one pass ahead of the metadata).
    if (g_debug_frame && pass_rt0 && pass_rt0->backend) {
        char path[256];
        static uint64_t debug_pass_frame = ~0ull;
        static int multi = -1;
        if (multi < 0) multi = getenv("EOWRECOMP_DEBUG_FRAMES") != NULL;
        if (multi && renderer_present_count() != debug_pass_frame) { debug_pass_frame = renderer_present_count(); debug_pass_no = 0; }
        if (multi) snprintf(path, sizeof path, "build/pass_%llu_%03d.png", (unsigned long long)debug_pass_frame, debug_pass_no++);
        else snprintf(path, sizeof path, "build/pass_%03d.png", debug_pass_no++);
        renderer_save_texture_tex(pass_rt0->backend, path);
        // pass metadata (contact_sheet.py --pases): number, RT, NVN/Vulkan formats and draw count
        char tpath[272];
        snprintf(tpath, sizeof tpath, "%.252s.txt", path);
        FILE *f = fopen(tpath, "w");
        if (f) {
            NvnTexture *t0 = pass_rt0;
            fprintf(f, "pass %d | RT %ux%u | color nvn %#x vk %d x%d | depth %s | draws %u\n",
                    debug_pass_no - 1, pass_w ? pass_w : t0->width, pass_h ? pass_h : t0->height,
                    t0->format, pass_color[0], pass_ncolor, pass_rt_depth ? "si" : "no", pass_draws);
            fclose(f);
        }
        snprintf(tpath, sizeof tpath, "%.252s_depth.png", path);
        if (pass_rt_depth) save_depth_gray(pass_rt_depth->backend, tpath);
    }
}

static uint32_t level_extent(uint32_t v, uint32_t lv) { v >>= lv; return v ? v : 1; }

static void begin_pass(void) {
    if (in_pass && !st.rt_dirty) return;
    vk_end_pass();
    if (dl_on == 2) renderer_flush();  // (EOWRECOMP_VK_DEVLOST_TRACE=2: each pass its own submission)
    st.rt_dirty = false;
    pass_draws = 0;
    pass_rt0 = st.rt.ncolor ? st.rt.color[0] : NULL;
    pass_rt_depth = st.rt.depth;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);  // passes, copies and dispatches see each other's results
    {
        NvnTexture *t0n = st.rt.ncolor ? st.rt.color[0] : NULL;
        dl_note("pass %d color %ux%u fmt %#x depth %p", st.rt.ncolor, t0n ? t0n->width : 0, t0n ? t0n->height : 0, t0n ? t0n->format : 0,
                (void *)st.rt.depth);
    }
    if (g_gpuprof_frame) {
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        gp_mark(cb, "pass: %d color %ux%u fmt %#x, depth %s", st.rt.ncolor, t0 ? t0->width : 0, t0 ? t0->height : 0,
                t0 ? t0->format : 0, st.rt.depth ? "yes" : "no");
    }
    VkRenderingAttachmentInfo ca[8], da = {0}, sa = {0};
    uint32_t w = 0, minw = UINT32_MAX, minh = UINT32_MAX;  // w: first attachment seen
    pass_ncolor = (uint32_t)st.rt.ncolor;
    pass_samples = 1;
    for (int i = 0; i < st.rt.ncolor; i++) {
        NvnTexture *t = st.rt.color[i];
        ca[i] = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        pass_color[i] = VK_FORMAT_UNDEFINED;
        if (!t) continue;
        renderer_mark_gpu_owned(t);
        VkImageView v = vk_view(t, &st.rt.cview[i], st.rt.has_cview[i], true, TEXTYPE_2D);
        TexBackend *b = t->backend;
        if (!v) continue;
        ca[i].imageView = v;
        ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        bool fresh = (int)renderer_texture_level_fresh(t) | (int)renderer_texture_frame_fresh(t);  // both: each marks its state
        if (renderer_texture_first_write(t) || fresh) {
            ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca[i].clearValue.color.float32[3] = fresh ? 0.0f : 1.0f;
        }
        pass_color[i] = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4) && vk_format(t->format) == b->format
                      ? vk_format(st.rt.cview[i].format) : b->format;
        uint32_t lv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
        uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        if (!w) { renderer_texture_scale(t, &pass_sx, &pass_sy); w = ew; }
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
        pass_samples = b->samples;
    }
    pass_depth = pass_stencil = VK_FORMAT_UNDEFINED;
    bool has_d = false, has_s = false;
    if (st.rt.depth) {
        renderer_mark_gpu_owned(st.rt.depth);
        VkImageView v = vk_view(st.rt.depth, &st.rt.dview, st.rt.has_dview, true, TEXTYPE_2D);
        TexBackend *b = st.rt.depth->backend;
        if (v && renderer_format_is_depth(st.rt.depth->format)) {
            VkRenderingAttachmentInfo a = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v,
                                           .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                           .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
            if (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { da = a; has_d = true; pass_depth = b->format; }
            if (b->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sa = a; has_s = true; pass_stencil = b->format; }
            uint32_t lv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
            uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
            if (!w) { renderer_texture_scale(st.rt.depth, &pass_sx, &pass_sy); w = ew; }
            if (ew < minw) minw = ew;
            if (eh < minh) minh = eh;
            if (!pass_ncolor) pass_samples = b->samples;
        }
    }
    if (!w) { pass_sx = pass_sy = 1; minw = minh = 16; }
    pass_w = minw; pass_h = minh;
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {minw, minh}}, .layerCount = 1,
                          .colorAttachmentCount = pass_ncolor, .pColorAttachments = ca,
                          .pDepthAttachment = has_d ? &da : NULL, .pStencilAttachment = has_s ? &sa : NULL};
    vkCmdBeginRendering(cb, &ri);
    ss_forget();  // (whatever ran between the passes may have set its own state)
    in_pass = true;
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    stat_passes++;
}

static void pass_size(int *w, int *h) {
    *w = *h = 0;
    for (int i = 0; i < st.rt.ncolor && !*w; i++)
        if (st.rt.color[i]) { *w = (int)st.rt.color[i]->width; *h = (int)st.rt.color[i]->height; }
    if (!*w && st.rt.depth) { *w = (int)st.rt.depth->width; *h = (int)st.rt.depth->height; }
    *w = (int)lroundf(*w * pass_sx);
    *h = (int)lroundf(*h * pass_sy);
}

static VkRect2D scissor_rect(void) {
    int w, h;
    pass_size(&w, &h);
    if (!w) return (VkRect2D){{0, 0}, {pass_w, pass_h}};
    int x = st.scissor[0][0], y = st.scissor[0][1], sw = st.scissor[0][2], sh = st.scissor[0][3];
    if (vp_sx != 1 || vp_sy != 1 || vp_ox != 0 || vp_oy != 0) {
        double x0 = floor(x * (double)vp_sx + vp_ox), y0 = floor(y * (double)vp_sy + vp_oy);
        double x1 = ceil(((double)x + sw) * vp_sx + vp_ox), y1 = ceil(((double)y + sh) * vp_sy + vp_oy);
        if (sw >= 16384) x1 = 1e9;
        if (sh >= 16384) y1 = 1e9;
        if (x1 > 1e9) x1 = 1e9;
        if (y1 > 1e9) y1 = 1e9;
        x = (int)x0; y = (int)y0; sw = (int)(x1 - x0); sh = (int)(y1 - y0);
    }
    if (x < 0) { sw += x; x = 0; }
    if (y < 0) { sh += y; y = 0; }
    if (w > (int)pass_w) w = (int)pass_w;
    if (h > (int)pass_h) h = (int)pass_h;
    if (x >= w || y >= h) { x = y = 0; sw = sh = 0; }
    if (x + sw > w) sw = w - x;
    if (y + sh > h) sh = h - y;
    if (sw < 0) sw = 0;
    if (sh < 0) sh = 0;
    return (VkRect2D){{x, y}, {(uint32_t)sw, (uint32_t)sh}};
}

static void apply_scissor(void) {
    VkRect2D r = scissor_rect();
    if (!ss_need(SS_SC, !memcmp(&r, &ss.sc, sizeof r))) return;
    ss.sc = r;
    vkCmdSetScissor(vk_cmd(), 0, 1, &r);
}

// Metal convention (y up in NDC, origin top-left) through a negative-height viewport.
static void set_viewport(float x, float y, float w, float h, float zn, float zf) {
    if (w <= 0) w = 1;
    if (h == 0) h = 1;
    VkViewport vp = {x, y + h, w, -h, fminf(fmaxf(zn, 0), 1), fminf(fmaxf(zf, 0), 1)};
    if (!ss_need(SS_VP, !memcmp(&vp, &ss.vp, sizeof vp))) return;
    ss.vp = vp;
    vkCmdSetViewport(vk_cmd(), 0, 1, &vp);
}

// ================================================================== clears
static VkPipelineLayout pc_layout(void) {  // push constants only (clears)
    static VkPipelineLayout l;
    if (!l) {
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    }
    return l;
}

static const VkDynamicState DYN[] = {
    VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
#define NDYN (sizeof DYN / sizeof DYN[0])

// Fixed-function state that isn't part of a pipeline is set explicitly on every bind (it persists across pipelines).
static void dyn_defaults(VkCommandBuffer cb) {
    vkCmdSetDepthBias(cb, 0, 0, 0);
    vkCmdSetDepthBiasEnable(cb, VK_FALSE);
    float bc[4] = {0, 0, 0, 0};
    vkCmdSetBlendConstants(cb, bc);
    vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(cb, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetDepthTestEnable(cb, VK_FALSE);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    vkCmdSetStencilTestEnable(cb, VK_FALSE);
    vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP,
                      VK_COMPARE_OP_ALWAYS);
    vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
}

typedef struct { uint64_t key; VkPipeline pipe; } PipeEnt;
#define CLEAR_TAB 256
static PipeEnt clear_tab[CLEAR_TAB];

static VkPipeline clear_pipeline(int index, int kind, uint32_t mask, bool depth, bool stencil) {
    uint64_t key = 0xcbf29ce484222325ull;
#define MIX(v) do { uint64_t v_ = (uint64_t)(v); for (int b_ = 0; b_ < 8; b_++) { key ^= (v_ >> (b_ * 8)) & 0xFF; key *= 0x100000001B3ull; } } while (0)
    MIX(index); MIX(kind); MIX(mask); MIX(depth); MIX(stencil); MIX(pass_ncolor); MIX(pass_depth); MIX(pass_stencil); MIX(pass_samples);
    for (uint32_t i = 0; i < pass_ncolor; i++) MIX(pass_color[i]);
    uint32_t slot = (uint32_t)key & (CLEAR_TAB - 1);
    for (int p = 0; p < CLEAR_TAB; p++, slot = (slot + 1) & (CLEAR_TAB - 1)) {
        if (clear_tab[slot].key == key) return clear_tab[slot].pipe;
        if (!clear_tab[slot].key) break;
    }
    char fsname[32];
    if (index >= 0) snprintf(fsname, sizeof fsname, "clear.frag.%c%d", kind == 1 ? 'i' : kind == 2 ? 'u' : 'f', index);
    else snprintf(fsname, sizeof fsname, "clear.frag.none");
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("clear.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fsname), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = (VkSampleCountFlagBits)pass_samples};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < pass_ncolor; i++)
        if ((int)i == index) cba[i].colorWriteMask = mask & 0xF;
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = pass_ncolor, .pAttachments = cba};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = NDYN, .pDynamicStates = DYN};
    VkPipelineRenderingCreateInfo rinfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = pass_ncolor,
                                           .pColorAttachmentFormats = pass_color, .depthAttachmentFormat = pass_depth,
                                           .stencilAttachmentFormat = pass_stencil};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rinfo, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = pc_layout()};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p) != VK_SUCCESS) LOG("[vk] clear pipeline failed\n");
    clear_tab[slot].key = key;
    clear_tab[slot].pipe = p;
    return p;
}

static void clear(int index, int kind, const void *color, uint32_t mask, bool depth, float dval, bool stencil, uint32_t sval,
                  uint32_t smask) {
    begin_pass();
    VkCommandBuffer cb = vk_cmd();
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    VkRect2D rect = scissor_rect();
    if (!rect.extent.width || !rect.extent.height) return;
    if (index >= 0 && (index >= (int)pass_ncolor || pass_color[index] == VK_FORMAT_UNDEFINED)) return;
    bool simple = (index < 0 || (mask & 0xF) == 0xF) && (!stencil || (smask & 0xFF) == 0xFF);
    if (simple) {
        VkClearAttachment a[2];
        uint32_t n = 0;
        if (index >= 0) {
            a[n] = (VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = (uint32_t)index};
            memcpy(a[n].clearValue.color.float32, color, 16);
            n++;
        }
        VkImageAspectFlags dsa = (depth && pass_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil && pass_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (dsa) a[n++] = (VkClearAttachment){.aspectMask = dsa, .clearValue.depthStencil = {dval, sval}};
        VkClearRect cr = {rect, 0, 1};
        if (n) vkCmdClearAttachments(cb, n, a, 1, &cr);
        return;
    }
    VkPipeline p = clear_pipeline(index, kind, mask, depth, stencil);
    if (!p) return;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    ss_forget();  // (its own pipeline and state: the next draw sets everything again)
    dyn_defaults(cb);
    if (depth) { vkCmdSetDepthTestEnable(cb, VK_TRUE); vkCmdSetDepthWriteEnable(cb, VK_TRUE); }
    if (stencil) {
        vkCmdSetStencilTestEnable(cb, VK_TRUE);
        vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                          VK_COMPARE_OP_ALWAYS);
        vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, smask);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, sval);
    }
    int w, h;
    pass_size(&w, &h);
    VkViewport vp = {0, 0, (float)(w ? w : (int)pass_w), (float)(h ? h : (int)pass_h), 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &rect);
    float pc[8] = {0};
    if (color) memcpy(pc, color, 16);
    pc[4] = dval;
    vkCmdPushConstants(cb, pc_layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
}

// ================================================================== programs
#define MAX_BIND 96
typedef struct {
    ShaderInfo *vi, *fi;
    uint64_t code[2], cmax[2];  // translation inputs (copied: translated on the translator thread)
    const uint8_t *c1[2];       // constant data (c[1]) of each stage, for the BRX tables
    uint32_t c1sz[2];
    uint64_t h[2];              // the content SetShaders saw there (NvnShaderStage.h64): who the program is, wherever it is loaded
    _Atomic int same;           // 1: what was translated is that content; 2: it was not (the program serves its address only)
    ShaderKey vkey, fkey;
    ShaderKey vkey0, fkey0;  // the keys just as the game passed them (before translating): get_program
                             // looks up by THESE (prog_hash over the input), the record must store them
    VkShaderModule vs, fs;
    VkBindingInfo binds[MAX_BIND];
    int nbinds;
    VkDescriptorSetLayout set_layout[2];
    VkPipelineLayout layout;
    VkPipeline lib_pr, lib_fs;  // 31: GPL libraries (pre-rasterisation / fragment) of the program
    bool vs_uses_vid;
    uint32_t *spv[2];  // SPIR-V kept for the hung-pipeline dump (build/hung_pipes/; 33: only while pipelines are built)
    size_t spvn[2];
    char spv_path[2][64];  // 33: cache/spirv paths (recoverable once spv[] is freed)
    _Atomic int state;  // 0 building, 1 ready, 2 failed
    bool pend;          // code NOT resident (zeros or garbage): not a failure, it is retried
    bool pend_logged;   // pending/failure record: 1 line per program at most
    uint64_t fail_hash;        // fingerprint (16 KB per stage) of the code in the last failed attempt
    uint64_t last_pend_retry;  // pump/draw: next retry (exponential backoff, see below)
    int fail_tries;            // consecutive failed attempts: 250 ms << min(fail_tries,5) = 0.25..8 s
    bool fail_dumped;          // dump of the guest code to build/shader_fail/: once per program
    char fail_err[96];         // text of the last logged error: 1 log per program and per text
    bool pend_zero;            // left pending because of zeroed code (the draw watches it per frame)
    uint64_t last_draw_look;   // draw: last fingerprint comparison (100 ms, see fix 26-B)
    uint64_t fail_first_ns;    // 27-A: when it failed the 1st time (the draw's 2nd attempt goes at +200 ms)
    bool sigue_reported;       // 27-A: the [skip] STILL line (2 s being skipped) already emitted
    _Atomic bool inflight;     // there is a translation queued: the draw must not requeue it
    _Atomic int tq, cq;        // its translation / compile in a queue: 1 among the others, 2 ahead of them (prog_hurry); 0: no
    _Atomic bool wanted;       // a draw needed it and it was not ready
    bool skip_reported;        // the [vk]'s [skip] line lists it only the first time
} Prog;

static VkPipelineLayout make_layout(Prog *p, int nsets, VkShaderStageFlags s0, VkShaderStageFlags s1) {
    p->set_layout[0] = vk_set_layout(p->binds, p->nbinds, 0, s0);
    if (nsets > 1) p->set_layout[1] = vk_set_layout(p->binds, p->nbinds, 1, s1);
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = (uint32_t)nsets,
                                     .pSetLayouts = p->set_layout};
    VkPipelineLayout l;
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    return l;
}

static void save_glsl(const char *src, uint64_t addr, const char *suffix) {
    if (!getenv("EOWRECOMP_SAVE_MSL")) return;
    mkdir("build/glsl", 0755);
    char path[256];
    snprintf(path, sizeof path, "build/glsl/%llx_%s.glsl", (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "w");
    if (f) { fputs(src, f); fclose(f); }
}

// EOWRECOMP_GLSL_DIR=<folder>: the stage <code addr>_<vs|fs>.glsl of that folder instead of the translated one (an edited copy of
// what EOWRECOMP_SAVE_MSL writes: to look at what a shader has in a register, or to try a change).
static void edited_glsl(ShaderInfo *si, uint64_t addr, const char *suffix) {
    static const char *dir = (const char *)1;
    if (dir == (const char *)1) dir = getenv("EOWRECOMP_GLSL_DIR");
    if (!dir || !*dir || !si->msl) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%llx_%s.glsl", dir, (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *t = n > 0 ? malloc((size_t)n + 1) : NULL;
    if (t) {
        t[fread(t, 1, (size_t)n, f)] = 0;
        free(si->msl);
        si->msl = t;
        LOG("[prog] %s instead of the translated shader\n", path);
    }
    fclose(f);
}

typedef struct Pipe Pipe;
static void key3_record_prog(Prog *p);
static void key3_record_pipe(Pipe *pp);
static void key3_pipes_for(Prog *p);  // 33b: the Prog's recorded pipelines, created on the worker (keys section)

static void prog_gpl_libs(Prog *p);
static void compile_program(void *arg) {
    Prog *p = arg;
    uint64_t t0 = SDL_GetTicksNS();
    size_t nv = 0, nf = 0;
    edited_glsl(p->vi, p->code[0], "vs");
    edited_glsl(p->fi, p->code[1], "fs");
    uint32_t *sv = vk_glsl_to_spirv(p->vi->msl, STAGE_VERTEX, "vs", &nv);
    uint32_t *sf = sv ? vk_glsl_to_spirv(p->fi->msl, STAGE_FRAGMENT, "fs", &nf) : NULL;
    if (!sv || !sf) { free(sv); free(sf); atomic_store(&p->state, 2); return; }
    p->nbinds = vk_reflect(sv, nv, p->binds, MAX_BIND);
    p->nbinds += vk_reflect(sf, nf, p->binds + p->nbinds, MAX_BIND - p->nbinds);
    p->vs = vk_module(sv, nv);
    p->fs = vk_module(sf, nf);
    // WARNING: vk_glsl_to_spirv returns WORDS; the dump save works in BYTES
    // (with a bare nv the .spv in build/hung_pipes/ came out a quarter the size and vkCreateShaderModule
    // rejected it with VK_ERROR_INITIALIZATION_FAILED when measured with tools/try_pipe.c alone).
    p->spv[0] = malloc(nv * 4); memcpy(p->spv[0], sv, nv * 4); p->spvn[0] = nv * 4;
    p->spv[1] = malloc(nf * 4); memcpy(p->spv[1], sf, nf * 4); p->spvn[1] = nf * 4;
    // 33: cache/spirv paths computed with the LIVE source (freed further down)
    vk_spv_cache_path(p->vi->msl, STAGE_VERTEX, p->spv_path[0]);
    vk_spv_cache_path(p->fi->msl, STAGE_FRAGMENT, p->spv_path[1]);
    free(sv);
    free(sf);
    p->layout = make_layout(p, 2, VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (g_vk.gpl) prog_gpl_libs(p);  // fix 31: GPL libraries before marking the program ready
    atomic_fetch_add(&stat_compiles, 1);
    atomic_fetch_add(&stat_compiles_total, 1);
    atomic_store(&p->state, p->vs && p->fs ? 1 : 2);
    LOG("[prog] end vs=%llx fs=%llx %llums %s\n", (unsigned long long)p->code[0], (unsigned long long)p->code[1],
        (unsigned long long)((SDL_GetTicksNS() - t0) / 1000000ull), (p->vs && p->fs) ? "ok" : "FAILED");
    if (p->vs && p->fs) key3_record_prog(p);
    if (p->vs && p->fs) key3_pipes_for(p);  // 33b: its recorded pipelines, already queued (the pump registers them in pipe_tab)
    if (p->vs && p->fs) {
        // 33: the compiled program no longer needs the GLSL text or the SPIR-V (~190 KB/stage + SPIR-V:
        // 8,890 records was RAM wasted for nothing). The text becomes the empty string (the
        // "if (msl)" checks still hold) and the hung-pipeline dump recovers the SPIR-V from
        // cache/spirv with spv_path (computed before freeing). If the program fails and is retranslated
        // (state 2), the msl stays alive and maxwell_free frees it normally.
        free(p->vi->msl); p->vi->msl = calloc(1, 1);  // (an empty string of its own: maxwell_free frees it)
        free(p->fi->msl); p->fi->msl = calloc(1, 1);
        free(p->spv[0]); p->spv[0] = NULL; p->spvn[0] = 0;
        free(p->spv[1]); p->spv[1] = NULL; p->spvn[1] = 0;
    }
}

// guest code fingerprint (up to 16 KB of VS and FS, not only the first 64 B: an old address
// may keep the start and change afterwards): if it does not change between attempts, the failure is real
static uint64_t prog_code_hash(const Prog *p) {
    uint64_t h = 1469598103934665603ull;
    for (int k = 0; k < 2; k++) {
        size_t n = p->cmax[k] < 16384 ? p->cmax[k] : 16384;
        const uint8_t *w = (const uint8_t *)(uintptr_t)p->code[k];
        for (size_t i = 0; i < n; i++) h = (h ^ w[i]) * 1099511628211ull;
    }
    return h;
}

// Dump of the real failure: guest code (up to 16 KB) and c1 of the stage that failed, to
// build/shader_fail/ (git-ignored). Once per program.
static void shader_fail_dump(Prog *p, int dir) {
    if (p->fail_dumped) return;
    p->fail_dumped = true;
    mkdir("build/shader_fail", 0755);
    char path[160];
    snprintf(path, sizeof path, "build/shader_fail/%llx_%s.bin", (unsigned long long)p->code[dir],
             dir ? "fs" : "vs");
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite((const void *)(uintptr_t)p->code[dir], 1, p->cmax[dir] < 16384 ? p->cmax[dir] : 16384, f);
        fclose(f);
    }
    if (p->c1[dir] && p->c1sz[dir]) {
        snprintf(path, sizeof path, "build/shader_fail/%llx_c1.bin", (unsigned long long)p->code[dir]);
        f = fopen(path, "wb");
        if (f) { fwrite(p->c1[dir], 1, p->c1sz[dir], f); fclose(f); }
    }
}

// Programs skipped by "program compiling/failed": the [vk] line lists (max. 4) the ones that show up
// for the first time. The stats thread is the draw one: no race.
static void skip_report_add(Prog *p) {
    if (p->skip_reported) return;
    p->skip_reported = true;
    if (nskip_new < 4) {
        skip_new[nskip_new].vs = p->code[0];
        skip_new[nskip_new].fs = p->code[1];
        skip_new[nskip_new].estado = atomic_load(&p->state);
        skip_new[nskip_new].pend = p->pend ? 1 : 0;
        skip_new[nskip_new].inflight = atomic_load(&p->inflight) ? 1 : 0;
        nskip_new++;
    }
}

// Exponential backoff of retries: 250 ms, 0.5, 1, 2, 4, 8, 8… s (cap of 5 shifts).
// (33: the PMP2 pump used it too; only the draw's one is left.)

// A program's two jobs (translate, compile), each done once although it may be in two queues. An area that loads queues its programs by
// the hundred (the boot, 700): the ones a draw is already waiting for go ahead of the rest, or the title screen of the very first run
// would come up 10 s late, in the order the game happened to register them.
static void compile_among(void *arg) { Prog *p = arg; int q = 1; if (atomic_compare_exchange_strong(&p->cq, &q, 0)) compile_program(p); }
static void compile_ahead(void *arg) { Prog *p = arg; int q = 2; if (atomic_compare_exchange_strong(&p->cq, &q, 0)) compile_program(p); }
static void queue_compile(Prog *p) {
    bool ahead = atomic_load(&p->wanted);
    atomic_store(&p->cq, ahead ? 2 : 1);
    run_jobp(ahead ? compile_ahead : compile_among, p, ahead ? 3 : 1);
}

static void translate_program(void *arg);
static void translate_among(void *arg) { Prog *p = arg; int q = 1; if (atomic_compare_exchange_strong(&p->tq, &q, 0)) translate_program(p); }
static void translate_ahead(void *arg) { Prog *p = arg; int q = 2; if (atomic_compare_exchange_strong(&p->tq, &q, 0)) translate_program(p); }
static void queue_translate(Prog *p, bool ahead) {
    atomic_store(&p->tq, ahead ? 2 : 1);
    run_translatep(ahead ? translate_ahead : translate_among, p, ahead);
}

static void prog_hurry(Prog *p) {
    if (atomic_load(&p->wanted) || atomic_exchange(&p->wanted, true)) return;
    int q = 1;
    if (atomic_compare_exchange_strong(&p->tq, &q, 2)) run_translatep(translate_ahead, p, 1);
    q = 1;
    if (atomic_compare_exchange_strong(&p->cq, &q, 2)) run_jobp(compile_ahead, p, 3);
}

// Is the code at the program's address still what SetShaders saw? Only then can the program stand for that content anywhere else.
static void prog_check_same(Prog *p) {
    if (atomic_load(&p->same) == 2) return;
    bool ok = p->h[0] && p->h[1];
    for (int s = 0; s < 2 && ok; s++)
        ok = nvn_stage_h64_now(p->code[s], p->c1[s] ? (uint32_t)p->cmax[s] : 0, p->c1sz[s]) == p->h[s];
    atomic_store(&p->same, ok ? 1 : 2);
}

static void translate_program(void *arg) {
    Prog *p = arg;
    atomic_store(&p->inflight, false);
    // retry: free the previous translation (~190 KB per stage between msl and ShaderInfo): the
    // buffers the reallocation leaves behind leak otherwise - the pump alone retranslates over
    // 160 programs a minute, which adds up to tens of MB per minute of play (fix 26-A)
    maxwell_free(p->vi);
    maxwell_free(p->fi);
    p->vi = p->fi = NULL;
    bool era_pend = p->pend;  // BEFORE touching it: two attempts in a row with pend = real failure
    // The prewarm/pump may translate BEFORE the game loads the program's blob: if the
    // first words of VS or FS are zero, the code is not resident and maxwell_translate would say
    // "unknown instruction 0000…" and mark it FAILED for ever (~330,000 lines per session,
    // 320 "program failed" draws per frame). It is not a failure: it stays PENDING (state 2 + pend,
    // which the draw treats as "compiling") and is retried on the draw; the pump, with exponential
    // backoff. Record: 1 line per program.
    prog_check_same(p);
    const uint64_t *cw = (const uint64_t *)(uintptr_t)p->code[0];
    if (!cw[0] && !cw[1]) { p->pend = true; p->pend_zero = true; goto pendiente; }
    cw = (const uint64_t *)(uintptr_t)p->code[1];
    if (!cw[0] && !cw[1]) { p->pend = true; p->pend_zero = true; goto pendiente; }
    p->pend_zero = false;
    { static int g = -1; if (g < 0) { const char *e = getenv("EOWRECOMP_SHADER_GUARD"); g = e ? atoi(e) : 0; if (g > 0) maxwell_loop_guard = (uint32_t)g; } }
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
    // retries of the same program (garbage code from an old address): translate in silence,
    // without re-printing per-instruction warnings (BRX without a table) - the first time already warned
    maxwell_quiet = era_pend || p->fail_tries > 0;
    pthread_mutex_lock(&translate_lock);
    p->vi = maxwell_translate((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0], STAGE_VERTEX, &p->vkey, p->c1[0], p->c1sz[0]);
    if (p->vi->msl) {
        p->fkey.vs_out_mask = p->vi->out_mask;
        p->fi = maxwell_translate((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], STAGE_FRAGMENT, &p->fkey, p->c1[1], p->c1sz[1]);
    }
    pthread_mutex_unlock(&translate_lock);
    maxwell_quiet = 0;
    prog_check_same(p);  // (nothing else was loaded over it meanwhile?)
    if (!p->vi->msl || !p->fi->msl) {
        // Translation failure: with the prewarm it is usually code HALF LOADED (zeros or garbage
        // from free memory, e.g. "unknown instruction fedccba997645311 at 0x8" in the first
        // seconds: test 151). We do not mark FAILURE yet: it stays PENDING (retried on the draw
        // and in the pump, with exponential backoff). Only if the code has not changed between two
        // attempts (16 KB fingerprint) do we take it as a real failure, with ONE line per program and an error
        // text, and the dump of the code and its c1 to build/shader_fail/.
        const char *err = p->vi->msl ? p->fi->error : p->vi->error;
        int dir = p->vi->msl ? 1 : 0;  // 0 = VS, 1 = FS: the stage that failed
        uint64_t h = prog_code_hash(p);
        if (era_pend && h == p->fail_hash) {  // two attempts, same code: real failure
            p->pend = false;
            p->pend_logged = true;
            atomic_store(&p->state, 2);
            if (strncmp(p->fail_err, err, sizeof p->fail_err - 1)) {  // 1 log per error text
                snprintf(p->fail_err, sizeof p->fail_err, "%s", err);
                LOG("[shader] %s translate failed: %s (code %llx, cmax %llx, c1 %llx/%u)\n", dir ? "FS" : "VS", err,
                    (unsigned long long)p->code[dir], (unsigned long long)p->cmax[dir],
                    (unsigned long long)p->c1[dir], p->c1sz[dir]);
                shader_fail_dump(p, dir);
            }
            return;
        }
        p->fail_hash = h;
        p->pend = true;
        p->fail_tries++;
        if (p->fail_tries == 1) p->fail_first_ns = SDL_GetTicksNS();  // 27-A: the draw's 2nd attempt goes at +200 ms
        atomic_store(&p->state, 2);
        return;
    }
    p->pend = false;
    p->fail_tries = 0;
    p->fail_err[0] = 0;
    p->vs_uses_vid = strstr(p->vi->msl, "gl_VertexIndex") != NULL;
    save_glsl(p->vi->msl, p->code[0], "vs");
    save_glsl(p->fi->msl, p->code[1], "fs");
    queue_compile(p);
    return;
pendiente:
    atomic_store(&p->state, 2);   // retryable namespace; the draw skips it as "compiling"
    p->last_pend_retry = SDL_GetTicksNS();
    if (!p->pend_logged) {
        p->pend_logged = true;
        LOG("[shader] %llx/%llx: code not resident (zeros), retry pending\n",
            (unsigned long long)p->code[0], (unsigned long long)p->code[1]);
    }
}

#define PROG_TAB 32768   // 31: a long session filled 4096 and the search while loop never ended
static struct { uint64_t key; Prog *prog; } prog_tab[PROG_TAB];
static pthread_mutex_t prog_tab_lock = PTHREAD_MUTEX_INITIALIZER;  // (insertions; lookups go without)

// 20 h: open addressing with no tombstones has no end when the table has no empty slot left - the search walks
// the whole table for ever (the 4096 and 8192 tables of 31 did). Every probe is bounded now, and an insert with
// no room takes the slot the cursor points at, the oldest part of the table, and says so once. The Prog or Pipe
// that loses its slot is NOT freed (draws, pipe keys and the prewarm may still point at it): it just stops being
// found by key, and the next draw makes another one - a slow table, never a hang and never a silent leak.
typedef struct { uint32_t slot; bool found, full; } Probe;
static uint32_t tab_evict;             // the cursor: which slot of a full table is reused next
static uint32_t tab_evict_slot(void);  // (that slot, once a boot logged it)
static int tab_full_logged;

// Find `h` in prog_tab: its slot (found), the first empty slot (room for the insert), or nothing at all (full:
// the caller takes tab_evict_slot()). At most PROG_TAB key reads, never more.
static Probe prog_probe(uint64_t h) {
    Probe r = {(uint32_t)(h ^ (h >> 31)) & (PROG_TAB - 1), false, true};
    for (uint32_t n = 0; n < PROG_TAB; n++, r.slot = (r.slot + 1) & (PROG_TAB - 1)) {
        uint64_t k = __atomic_load_n(&prog_tab[r.slot].key, __ATOMIC_ACQUIRE);
        if (k == h) { r.found = true; r.full = false; return r; }
        if (!k) { r.full = false; return r; }
    }
    return r;
}

// get_program's identity: code pair + vkey bytes + fkey rt kinds + fingerprints of the code (27-B: the
// game reloads shaders per area and the same address may carry other code) (the pump uses it
// too, vk_prewarm_pump)
static uint64_t prog_hash(uint64_t code0, uint64_t fp0, uint64_t code1, uint64_t fp1,
                          const ShaderKey *vkey, const ShaderKey *fkey) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint64_t codes[4] = {code0, fp0, code1, fp1};
    for (int i = 0; i < 4; i++) { uint64_t a = codes[i]; for (int k = 0; k < 8; k++) { h ^= (a >> (k * 8)) & 0xFF; h *= 0x100000001B3ull; } }
    const uint8_t *vb = (const uint8_t *)vkey;
    for (size_t i = 0; i < sizeof *vkey; i++) { h ^= vb[i]; h *= 0x100000001B3ull; }
    for (int i = 0; i < 8; i++) { h ^= fkey->rt_kind[i]; h *= 0x100000001B3ull; }
    return h ? h : 1;
}

// The same programs by what they are made of: the content of the two stages and the keys, wherever the game loaded them. It loads
// a map's shaders again every time it enters it, nearly always somewhere else, and each time the whole program was made again
// (translation, modules, libraries, pipelines: about 1 MB; the same 16 maps five times over, 1250 programs and 1.3 GB more).
static struct { uint64_t key; Prog *_Atomic prog; } same_tab[PROG_TAB];

static uint64_t same_hash(const uint64_t *h, const ShaderKey *vkey, const ShaderKey *fkey) {
    return h[0] && h[1] ? prog_hash(h[0], 0, h[1], 0, vkey, fkey) : 0;
}

// (same thing in same_tab: the keys of the second table that answer "what is this made of")
static Probe same_probe(uint64_t k) {
    Probe r = {(uint32_t)(k ^ (k >> 31)) & (PROG_TAB - 1), false, true};
    for (uint32_t n = 0; n < PROG_TAB; n++, r.slot = (r.slot + 1) & (PROG_TAB - 1)) {
        uint64_t key = __atomic_load_n(&same_tab[r.slot].key, __ATOMIC_ACQUIRE);
        if (key == k) { r.found = true; r.full = false; return r; }
        if (!key) { r.full = false; return r; }
    }
    return r;
}

static Prog *same_find(uint64_t k) {
    if (!k) return NULL;
    Probe pr = same_probe(k);
    Prog *q = pr.found ? atomic_load(&same_tab[pr.slot].prog) : NULL;
    return q && atomic_load(&q->same) != 2 ? q : NULL;
}

static void same_add(uint64_t k, Prog *p) {  // caller holds prog_tab_lock
    if (!k) return;
    Probe pr = same_probe(k);
    if (pr.found) {
        Prog *q = atomic_load(&same_tab[pr.slot].prog);
        if (q && atomic_load(&q->same) != 2) return;
    } else if (pr.full) {
        pr.slot = tab_evict_slot();
    }
    atomic_store(&same_tab[pr.slot].prog, p);  // (none, or one that turned out not to be it)
    __atomic_store_n(&same_tab[pr.slot].key, k, __ATOMIC_RELEASE);
}

static Prog *get_program(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey) {
    if (!(np->stage_mask & 1) || !(np->stage_mask & 2)) return NULL;
    uint64_t sk = same_hash((uint64_t[2]){np->stages[0].h64, np->stages[1].h64}, vkey, fkey);
    Prog *same = same_find(sk);
    if (same) return same;
    uint64_t h = prog_hash(np->stages[0].code_addr, np->stages[0].code_fp,
                           np->stages[1].code_addr, np->stages[1].code_fp, vkey, fkey);
    Probe pr = prog_probe(h);
    if (pr.found) return prog_tab[pr.slot].prog;
    // (not there: look again under the lock, the thread that loads shaders may be adding it - var_materialize)
    pthread_mutex_lock(&prog_tab_lock);
    pr = prog_probe(h);
    if (pr.found) {
        Prog *q = prog_tab[pr.slot].prog;
        pthread_mutex_unlock(&prog_tab_lock);
        return q;
    }
    uint32_t slot = pr.full ? tab_evict_slot() : pr.slot;
    Prog *p = calloc(1, sizeof *p);
    prog_tab[slot].prog = p;
    __atomic_store_n(&prog_tab[slot].key, h, __ATOMIC_RELEASE);
    same_add(sk, p);
    pthread_mutex_unlock(&prog_tab_lock);
    for (int i = 0; i < 2; i++) {
        p->h[i] = np->stages[i].h64;
        p->code[i] = np->stages[i].code_addr;
        p->cmax[i] = np->stages[i].const_offset ? np->stages[i].const_offset : 0x10000;
        // the constant data (c[1]) lives in the same blob after the code (fix 8: BRX tables)
        p->c1[i] = np->stages[i].const_offset
                       ? (const uint8_t *)(uintptr_t)(np->stages[i].code_addr + np->stages[i].const_offset)
                       : NULL;
        p->c1sz[i] = np->stages[i].const_offset ? np->stages[i].const_size : 0;
    }
    p->vkey = *vkey;
    p->fkey = *fkey;
    p->vkey0 = *vkey;   // copy BEFORE translating: translate_program patches fkey (vs_out_mask,
    p->fkey0 = *fkey;   // exec.c:1424) and the record must store the keys the game looks up
    atomic_store(&p->wanted, true);
    queue_translate(p, true);
    return p;
}

// ================================================================== vertex formats / fixed function tables
static int attr_kind(uint32_t fmt) {
    switch (fmt) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x1B: case 0x20: case 0x23:
    case 0x27: case 0x2C: case 0x2F: case 0x3E:
        return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x1C: case 0x21: case 0x24:
    case 0x28: case 0x2D: case 0x30:
        return 1;
    default: return 0;
    }
}

static VkFormat vertex_format(uint32_t f) {
    switch (f) {
    case 0x01: return VK_FORMAT_R8_UNORM;
    case 0x02: return VK_FORMAT_R8_SNORM;
    case 0x03: return VK_FORMAT_R8_UINT;
    case 0x04: return VK_FORMAT_R8_SINT;
    case 0x05: return VK_FORMAT_R16_SFLOAT;
    case 0x06: return VK_FORMAT_R16_UNORM;
    case 0x07: return VK_FORMAT_R16_SNORM;
    case 0x08: return VK_FORMAT_R16_UINT;
    case 0x09: return VK_FORMAT_R16_SINT;
    case 0x0A: return VK_FORMAT_R32_SFLOAT;
    case 0x0B: return VK_FORMAT_R32_UINT;
    case 0x0C: return VK_FORMAT_R32_SINT;
    case 0x0D: return VK_FORMAT_R8G8_UNORM;
    case 0x0E: return VK_FORMAT_R8G8_SNORM;
    case 0x0F: return VK_FORMAT_R8G8_UINT;
    case 0x10: return VK_FORMAT_R8G8_SINT;
    case 0x11: return VK_FORMAT_R16G16_SFLOAT;
    case 0x12: return VK_FORMAT_R16G16_UNORM;
    case 0x13: return VK_FORMAT_R16G16_SNORM;
    case 0x14: return VK_FORMAT_R16G16_UINT;
    case 0x15: return VK_FORMAT_R16G16_SINT;
    case 0x16: return VK_FORMAT_R32G32_SFLOAT;
    case 0x17: return VK_FORMAT_R32G32_UINT;
    case 0x18: return VK_FORMAT_R32G32_SINT;
    case 0x19: return VK_FORMAT_R8G8B8_UNORM;
    case 0x1A: return VK_FORMAT_R8G8B8_SNORM;
    case 0x1B: return VK_FORMAT_R8G8B8_UINT;
    case 0x1C: return VK_FORMAT_R8G8B8_SINT;
    case 0x1D: return VK_FORMAT_R16G16B16_SFLOAT;
    case 0x1E: return VK_FORMAT_R16G16B16_UNORM;
    case 0x1F: return VK_FORMAT_R16G16B16_SNORM;
    case 0x20: return VK_FORMAT_R16G16B16_UINT;
    case 0x21: return VK_FORMAT_R16G16B16_SINT;
    case 0x22: return VK_FORMAT_R32G32B32_SFLOAT;
    case 0x23: return VK_FORMAT_R32G32B32_UINT;
    case 0x24: return VK_FORMAT_R32G32B32_SINT;
    case 0x25: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x26: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x27: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x28: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x29: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x2A: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x2B: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x2C: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x2D: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x2E: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x2F: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x30: return VK_FORMAT_R32G32B32A32_SINT;
    case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x69: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 0x3F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 0x51: return VK_FORMAT_R8_UINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

// 3-component 8/16-bit vertex formats aren't universally supported: read 4 components instead.
static VkFormat vertex_format_supported(VkFormat f) {
    static uint8_t known[256];  // 1 ok, 2 not
    uint32_t i = f < 256 ? f : 0;
    if (!known[i]) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
        known[i] = (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? 1 : 2;
    }
    if (known[i] == 1) return f;
    { static uint8_t told[256]; if (!told[i]++) LOG("[vk] vertex format %d unsupported: read as 4 components\n", f); }
    switch (f) {
    case VK_FORMAT_R8G8B8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R8G8B8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
    case VK_FORMAT_R8G8B8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
    case VK_FORMAT_R16G16B16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VK_FORMAT_R16G16B16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case VK_FORMAT_R16G16B16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
    case VK_FORMAT_R16G16B16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
    case VK_FORMAT_R16G16B16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

static VkBlendFactor blend_factor(uint8_t f) {
    switch (f) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: {
        static uint8_t warned[256];
        if (!warned[f]++) LOG("[vk] unknown blend factor %#x\n", f);
        return VK_BLEND_FACTOR_ONE;
    }
    }
}

static VkBlendOp blend_op(uint8_t e) {
    switch (e) {
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

static VkCompareOp compare_fn(uint8_t f) {
    switch (f) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

static VkStencilOp stencil_op(uint8_t o) {
    switch (o) {
    case 2: return VK_STENCIL_OP_ZERO;
    case 3: return VK_STENCIL_OP_REPLACE;
    case 4: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 5: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 6: return VK_STENCIL_OP_INVERT;
    case 7: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 8: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

static int rt_kind(uint32_t f) {
    switch (f) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x27: case 0x2C: case 0x2F: case 0x3E: return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x28: case 0x2D: case 0x30: return 1;
    default: return 0;
    }
}

// ================================================================== graphics pipelines
// Everything a pipeline bakes in, captured by value so it can be built on a worker thread.
#define ZERO_BINDING 16
typedef struct {
    Prog *prog;
    VkFormat color[8], depth, stencil;
    uint32_t ncolor, samples;
    uint32_t attr_fmt[32], attr_off[32], attr_bind[32];
    uint32_t attr_mask;
    uint32_t stride[17], divisor[17], used_streams;
    uint8_t blend[8][8];
    uint8_t blend_on, a2c, topo_class, poly_fill;
    uint32_t write_mask[8];
} PipeKey;

typedef struct Pipe { PipeKey k; uint64_t hash;    _Atomic VkPipeline pipe;  // 31: atomic (fast link swap)
    _Atomic int state;  // 0 building, 1 ready, 2 failed
                 uint64_t t_queued, t_ini, t_fin; int dumped;  // ns timestamps for the hung-pipeline watcher
    _Atomic int orphan, done;  // 33b: pump marks orphan / worker frees, under keys_lock, last section
} Pipe;
#define PIPE_TAB 65536   // 31: 8192 filled up in a long session (the while never ended)
static struct { uint64_t key; Pipe *pipe; } pipe_tab[PIPE_TAB];

static Probe pipe_probe(uint64_t ph) {  // (as prog_probe, with the pipe table's shift)
    Probe r = {(uint32_t)(ph ^ (ph >> 29)) & (PIPE_TAB - 1), false, true};
    for (uint32_t n = 0; n < PIPE_TAB; n++, r.slot = (r.slot + 1) & (PIPE_TAB - 1)) {
        uint64_t k = pipe_tab[r.slot].key;
        if (k == ph) { r.found = true; r.full = false; return r; }
        if (!k) { r.full = false; return r; }
    }
    return r;
}

// The oldest slot of a table with no empty one left, and a line the first time it happens. Not thread-locked on
// its own: prog_tab_lock (or keys_lock for the pipe table) is the caller's, and the cursor is an atomic add so
// two tables may take one slot each at the same time.
static uint32_t tab_evict_slot(void) {
    if (!tab_full_logged) {  // (one line per boot: vk_exec_reset clears it)
        tab_full_logged = 1;
        LOG("[vk] program/pipeline tables full (%d/%d): reusing their oldest slots\n", PROG_TAB, PIPE_TAB);
    }
    return __atomic_fetch_add(&tab_evict, 1, __ATOMIC_RELAXED) & (PROG_TAB - 1);
}

// 8 bytes a step (PipeKey is ~700 bytes, hashed per draw); in-memory tables only - hmix values are compared with
// stored constants (fragment-shader hashes) and must not change.
static uint64_t hash_words(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; n; n--, b++) { h = (h ^ *b) * 0x100000001B3ull; }
    return h ^ (h >> 32);
}

static uint64_t hmix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

static VkPrimitiveTopology topo_class_base(uint8_t c) {
    return c == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : c == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

// ================================================================== GPL (fix 31)
// VK_EXT_graphics_pipeline_library: each program is compiled as two LIBRARIES when translating
// (SetShaders arrives well in advance: from SetShaders to the first draw >=0.5 s pass) and the
// first draw only LINKS them with the two fixed interfaces (vi_lib/fo_lib, cached because
// almost all programs share attr_kind=0): <1 ms with FastLinking instead of LLPC's 40-97 ms
// from cold. The full pipeline as always is queued anyway and when it ends it swaps pp->pipe
// atomically (the temporary one is destroyed when its submissions end).
static _Atomic uint32_t stat_links;
static _Atomic uint64_t stat_link_ns;

// lib_pr/lib_fs of each program (created in compile_program, on a worker)
static void prog_gpl_libs(Prog *p) {
    uint64_t t0 = SDL_GetTicksNS();
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = NDYN, .pDynamicStates = DYN};
    // pre-rasterisation: VS + viewport/raster FILL lineWidth 1 (the rest of the fixed state comes
    // with the interfaces when linking; with dynamic topology input assembly is not needed)
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineShaderStageCreateInfo stv = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                           .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = p->vs, .pName = "main"};
    VkPipelineRenderingCreateInfo rip = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};  // no formats: it does not see the attachments
    VkGraphicsPipelineLibraryCreateInfoEXT li = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                 .pNext = &rip,
                                                 .flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &li,
                                       .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR, .stageCount = 1, .pStages = &stv,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pDynamicState = &dy, .layout = p->layout};
    // fragment: FS (with the 32 subgroup from build_pipeline) + depthStencil at zero (Fragment
    // Shader Stage group); pMultisampleState NULL: fo_lib brings the raster of samples when linking
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rss_f = {0};
    if (p->fi && p->fi->uses_subgroup && g_vk.sub_min && g_vk.sub_min <= 32 && 32 <= g_vk.sub_max &&
        (g_vk.sub_stages & VK_SHADER_STAGE_FRAGMENT_BIT))
        rss_f = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
            .requiredSubgroupSize = 32};
    VkPipelineShaderStageCreateInfo stf = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                           .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = p->fs, .pName = "main",
                                           .pNext = rss_f.requiredSubgroupSize ? (void *)&rss_f : NULL};
    VkPipelineDepthStencilStateCreateInfo dsz = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT lif = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                  .pNext = &rip,
                                                  .flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT};
    VkGraphicsPipelineCreateInfo pif = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &lif,
                                        .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR, .stageCount = 1, .pStages = &stf,
                                        .pDepthStencilState = &dsz, .pDynamicState = &dy, .layout = p->layout};
    VkResult r1 = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p->lib_pr);
    VkResult r2 = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pif, NULL, &p->lib_fs);
    if (r1 != VK_SUCCESS || r2 != VK_SUCCESS) {  // without both there is no link: the full pipeline, as today
        if (r1 == VK_SUCCESS) vkDestroyPipeline(g_vk.dev, p->lib_pr, NULL);
        if (r2 == VK_SUCCESS) vkDestroyPipeline(g_vk.dev, p->lib_fs, NULL);
        p->lib_pr = p->lib_fs = VK_NULL_HANDLE;
        static int nlog;
        if (nlog++ < 10) LOG("[gpl] libraries failed vs=%llx fs=%llx r1=%d r2=%d\n", (unsigned long long)p->code[0],
                             (unsigned long long)p->code[1], r1, r2);
        return;
    }
    uint64_t ms = (SDL_GetTicksNS() - t0) / 1000000ull;
    if (ms > 5) LOG("[gpl] vs/fs %llx/%llx %llums\n", (unsigned long long)p->code[0], (unsigned long long)p->code[1],
                    (unsigned long long)ms);
}

// cached fixed interfaces (hash_words, open table of 1024; only the draw thread creates them:
// no lock) - almost all programs share the same ones (attr_kind 0 / same render target)
typedef struct { uint64_t key; VkPipeline pipe; } LibEnt;
#define LIB_TAB 1024
static LibEnt vi_tab[LIB_TAB], fo_tab[LIB_TAB];

static VkPipeline lib_get(LibEnt *tab, uint64_t key, VkPipeline (*make)(const PipeKey *), const PipeKey *k) {
    uint32_t slot = (uint32_t)(key ^ (key >> 33)) & (LIB_TAB - 1);
    for (int i = 0; i < LIB_TAB; i++, slot = (slot + 1) & (LIB_TAB - 1)) {
        if (!tab[slot].key) {
            VkPipeline p = make(k);
            if (!p) return VK_NULL_HANDLE;
            tab[slot].key = key;
            tab[slot].pipe = p;
            return p;
        }
        if (tab[slot].key == key) return tab[slot].pipe;
    }
    return make(k);  // table full: no cache (should not happen: <100 variants measured)
}

static VkPipeline vi_lib_make(const PipeKey *k) {
    VkVertexInputAttributeDescription va[32];
    VkVertexInputBindingDescription vb[17];
    VkVertexInputBindingDivisorDescriptionEXT vd[17];
    uint32_t na = 0, nb = 0, nd = 0;
    for (int i = 0; i < 32; i++)
        if (k->attr_mask & (1u << i)) va[na++] = (VkVertexInputAttributeDescription){(uint32_t)i, k->attr_bind[i], k->attr_fmt[i], k->attr_off[i]};
    for (uint32_t s = 0; s < 17; s++) {
        if (!(k->used_streams & (1u << s))) continue;
        bool inst = k->divisor[s] != 0;
        vb[nb++] = (VkVertexInputBindingDescription){s, k->stride[s], inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
        if (inst && k->divisor[s] > 1 && g_vk.divisor) vd[nd++] = (VkVertexInputBindingDivisorDescriptionEXT){s, k->divisor[s]};
    }
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT,
                                                          .vertexBindingDivisorCount = nd, .pVertexBindingDivisors = vd};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = nd ? &dvi : NULL,
                                               .vertexBindingDescriptionCount = nb, .pVertexBindingDescriptions = vb,
                                               .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = topo_class_base(k->topo_class)};
    VkGraphicsPipelineLibraryCreateInfoEXT li = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                 .flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &li,
                                       .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia};
    VkPipeline p = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p);
    return p;
}

static VkPipeline fo_lib_make(const PipeKey *k) {
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cba[i].colorWriteMask = k->write_mask[i];
        if ((k->blend_on >> i) & 1) {
            const uint8_t *b = k->blend[i];
            cba[i].blendEnable = VK_TRUE;
            cba[i].srcColorBlendFactor = blend_factor(b[1]);
            cba[i].dstColorBlendFactor = blend_factor(b[2]);
            cba[i].srcAlphaBlendFactor = blend_factor(b[3]);
            cba[i].dstAlphaBlendFactor = blend_factor(b[4]);
            cba[i].colorBlendOp = blend_op(b[5]);
            cba[i].alphaBlendOp = blend_op(b[6]);
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = k->ncolor, .pAttachments = cba};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = (VkSampleCountFlagBits)k->samples, .alphaToCoverageEnable = k->a2c};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = k->ncolor,
                                        .pColorAttachmentFormats = k->color, .depthAttachmentFormat = k->depth,
                                        .stencilAttachmentFormat = k->stencil};
    VkGraphicsPipelineLibraryCreateInfoEXT li = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT,
                                                 .pNext = &ri,
                                                 .flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &li,
                                       .flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR, .pMultisampleState = &ms,
                                       .pColorBlendState = &cb};
    VkPipeline p = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p);
    return p;
}

static VkPipeline vi_lib_get(const PipeKey *k) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = hash_words(h, k->attr_fmt, sizeof k->attr_fmt);
    h = hash_words(h, k->attr_off, sizeof k->attr_off);
    h = hash_words(h, k->attr_bind, sizeof k->attr_bind);
    h = hash_words(h, k->stride, sizeof k->stride);
    h = hash_words(h, k->divisor, sizeof k->divisor);
    h = hash_words(h, &k->attr_mask, sizeof k->attr_mask);
    h = hash_words(h, &k->used_streams, sizeof k->used_streams);
    h = hash_words(h, &k->topo_class, sizeof k->topo_class);
    return lib_get(vi_tab, h ? h : 1, vi_lib_make, k);
}

static VkPipeline fo_lib_get(const PipeKey *k) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = hash_words(h, &k->ncolor, sizeof k->ncolor);
    h = hash_words(h, k->color, sizeof k->color);
    h = hash_words(h, &k->depth, sizeof k->depth);
    h = hash_words(h, &k->stencil, sizeof k->stencil);
    h = hash_words(h, &k->samples, sizeof k->samples);
    h = hash_words(h, k->blend, sizeof k->blend);
    h = hash_words(h, &k->blend_on, sizeof k->blend_on);
    h = hash_words(h, &k->a2c, sizeof k->a2c);
    h = hash_words(h, k->write_mask, sizeof k->write_mask);
    return lib_get(fo_tab, h ? h : 1, fo_lib_make, k);
}

// replaced pipelines (the fast link's temporary one): destroyed once the submissions that
// may use them have finished (like vk_collect_dead in textures.c)
typedef struct { VkPipeline pipe; uint64_t seq; } DeadPipe;
// Parked temporary pipelines, destroyed once the submissions that may use them have ended. The list is as long as
// the worst window needs: when the 64 of before were all waiting, each extra one was LEAKED on purpose with its
// layout and descriptor set (row 6 of docs/LONG_SESSIONS.md). Now it first frees what the GPU is done with, and
// only grows (doubling) when that is not enough; a failed realloc still leaks, with a line once.
static DeadPipe *dead_pipes;
static int ndead_pipes, cap_dead_pipes;
static pthread_mutex_t dead_lock = PTHREAD_MUTEX_INITIALIZER;  // (added by the workers, collected by the frame)

static void dead_collect_locked(void) {
    uint64_t done = vk_completed_seq();
    int k = 0;
    for (int i = 0; i < ndead_pipes; i++) {
        if (dead_pipes[i].seq > done) { dead_pipes[k++] = dead_pipes[i]; continue; }
        vkDestroyPipeline(g_vk.dev, dead_pipes[i].pipe, NULL);
    }
    ndead_pipes = k;
}
static void pipe_dead_collect(void) {
    pthread_mutex_lock(&dead_lock);
    dead_collect_locked();
    pthread_mutex_unlock(&dead_lock);
}
static void pipe_dead_add(VkPipeline p) {
    if (!p) return;
    // +SUBS: a command recorded before the change lands in one of the next 8 submissions at most
    pthread_mutex_lock(&seq_lock);
    uint64_t seq = submit_seq + SUBS;
    pthread_mutex_unlock(&seq_lock);
    pthread_mutex_lock(&dead_lock);
    if (ndead_pipes == cap_dead_pipes) {
        dead_collect_locked();  // (everything whose submissions have ended goes now)
        if (ndead_pipes == cap_dead_pipes) {
            int ncap = cap_dead_pipes ? cap_dead_pipes * 2 : 64;
            DeadPipe *n = realloc(dead_pipes, (size_t)ncap * sizeof *n);
            if (!n) {
                static int once;
                if (!once++) LOG("[vk] dead_pipes: no memory for %d pending pipelines: leaking 1\n", ndead_pipes);
                pthread_mutex_unlock(&dead_lock);
                return;
            }
            static int grown;
            if (!grown++) LOG("[vk] dead_pipes: %d temporary pipelines waiting at once (list grown to %d)\n", ndead_pipes, ncap);
            dead_pipes = n;
            cap_dead_pipes = ncap;
        }
    }
    dead_pipes[ndead_pipes++] = (DeadPipe){p, seq};
    pthread_mutex_unlock(&dead_lock);
}

static pthread_mutex_t keys_lock;  // (defined with PTHREAD_MUTEX_INITIALIZER in the PMP3 keys section, further down)

static void build_pipeline(void *arg) {
    Pipe *pp = arg;
    PipeKey *k = &pp->k;
    pp->t_ini = SDL_GetTicksNS();
    LOG("[pipe] start vs=%llx fs=%llx\n", (unsigned long long)k->prog->code[0], (unsigned long long)k->prog->code[1]);
    // fix 13: fragments that use SHFL/VOTE with a mask also count on a subgroup of 32
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rss_f = {0};  // local: pipeline threads in parallel
    if (k->prog->fi && k->prog->fi->uses_subgroup && g_vk.sub_min && g_vk.sub_min <= 32 && 32 <= g_vk.sub_max &&
        (g_vk.sub_stages & VK_SHADER_STAGE_FRAGMENT_BIT))
        rss_f = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
            .requiredSubgroupSize = 32};
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = k->prog->vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = k->prog->fs, .pName = "main",
         .pNext = rss_f.requiredSubgroupSize ? (void *)&rss_f : NULL}};
    VkVertexInputAttributeDescription va[32];
    VkVertexInputBindingDescription vb[17];
    VkVertexInputBindingDivisorDescriptionEXT vd[17];
    uint32_t na = 0, nb = 0, nd = 0;
    for (int i = 0; i < 32; i++)
        if (k->attr_mask & (1u << i)) va[na++] = (VkVertexInputAttributeDescription){(uint32_t)i, k->attr_bind[i], k->attr_fmt[i], k->attr_off[i]};
    for (uint32_t s = 0; s < 17; s++) {
        if (!(k->used_streams & (1u << s))) continue;
        bool inst = k->divisor[s] != 0;
        vb[nb++] = (VkVertexInputBindingDescription){s, k->stride[s], inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
        if (inst && k->divisor[s] > 1 && g_vk.divisor) vd[nd++] = (VkVertexInputBindingDivisorDescriptionEXT){s, k->divisor[s]};
    }
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT,
                                                          .vertexBindingDivisorCount = nd, .pVertexBindingDivisors = vd};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = nd ? &dvi : NULL,
                                               .vertexBindingDescriptionCount = nb, .pVertexBindingDescriptions = vb,
                                               .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = topo_class_base(k->topo_class)};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = (k->poly_fill & 1) ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE, .lineWidth = 1,
                                                 .depthClampEnable = (k->poly_fill & 2) && g_vk.depth_clamp};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = (VkSampleCountFlagBits)k->samples, .alphaToCoverageEnable = k->a2c};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cba[i].colorWriteMask = k->write_mask[i];
        if ((k->blend_on >> i) & 1) {
            const uint8_t *b = k->blend[i];
            cba[i].blendEnable = VK_TRUE;
            cba[i].srcColorBlendFactor = blend_factor(b[1]);
            cba[i].dstColorBlendFactor = blend_factor(b[2]);
            cba[i].srcAlphaBlendFactor = blend_factor(b[3]);
            cba[i].dstAlphaBlendFactor = blend_factor(b[4]);
            cba[i].colorBlendOp = blend_op(b[5]);
            cba[i].alphaBlendOp = blend_op(b[6]);
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = k->ncolor, .pAttachments = cba};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = NDYN, .pDynamicStates = DYN};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = k->ncolor,
                                        .pColorAttachmentFormats = k->color, .depthAttachmentFormat = k->depth,
                                        .stencilAttachmentFormat = k->stencil};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = k->prog->layout};
    // fix 31: the fast link may already have put a temporary pipeline in pp->pipe (state 1):
    // the full one is created separately and swapped atomically; the old one is destroyed when its
    // submissions have finished. If the full one fails, the temporary one keeps serving (state 1).
    VkPipeline np = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &np);
    pp->t_fin = SDL_GetTicksNS();
    uint64_t pms = (pp->t_fin - pp->t_ini) / 1000000ull;
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 10) LOG("[vk] pipeline creation failed: %d\n", r);
    } else {  // measurement (fix 6/7): end always; in 074 the slow and the fast ones were lost alike
        VkPipeline old = atomic_exchange(&pp->pipe, np);
        if (old) pipe_dead_add(old);
        LOG("[pipe] end vs=%llx fs=%llx %llums\n", (unsigned long long)k->prog->code[0],
            (unsigned long long)k->prog->code[1], (unsigned long long)pms);
    }
    atomic_fetch_add(&stat_compiles, 1);
    atomic_fetch_add(&stat_compiles_total, 1);
    atomic_store(&pp->state, r == VK_SUCCESS ? 1 : atomic_load(&pp->pipe) ? 1 : 2);
    if (r == VK_SUCCESS) key3_record_pipe(pp);  // for the boot prewarm list (pipe keys section)
    // 33b: the pump marks orphans / frees the finished ones under THIS same lock; this section is
    // the last one the worker touches, so if the pump sees done==1 it can free without races
    pthread_mutex_lock(&keys_lock);
    atomic_store(&pp->done, 1);
    int orphan = atomic_load(&pp->orphan);
    pthread_mutex_unlock(&keys_lock);
    if (orphan) {  // the draw already registered its own: destroy ours and release the object
        VkPipeline old = atomic_exchange(&pp->pipe, VK_NULL_HANDLE);
        if (old) pipe_dead_add(old);
        free(pp);
    }
}

// ---- hung-pipeline watcher ---------------------------------------------------------------
// Measured: the title screen reported "skipped: pipeline compiling 150" for 80 s with compile 0 - the
// vkCreateGraphicsPipelines calls never returned and the 12-16 shader workers all died on them, so every
// later pipeline stayed queued forever. The process is killed with taskkill /F (no atexit), so dump from
// a thread: any pipeline still state==0 after >15 s gets its GLSL + SPIR-V + key written to
// build/hung_pipes/ and one [pipe] HUNG line (queued = worker never started it, building = inside
// vkCreateGraphicsPipelines right now).
static void pipe_dump_hung(Pipe *pp, const char *phase, uint64_t age_s) {
    Prog *pr = pp->k.prog;
    mkdir("build/hung_pipes", 0755);
    char path[512];
    snprintf(path, sizeof path, "build/hung_pipes/pipe_%llx_%llx.txt", (unsigned long long)pr->code[0],
             (unsigned long long)pr->code[1]);
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s age=%llus hash=%llx\n", phase, (unsigned long long)age_s, (unsigned long long)pp->hash);
        fprintf(f, "vs_code=%llx fs_code=%llx ncolor=%u topo=%d samples=%d\n", (unsigned long long)pr->code[0],
                (unsigned long long)pr->code[1], pp->k.ncolor, pp->k.topo_class, pp->k.samples);
        fprintf(f, "attr_mask=%x used_streams=%x blend_on=%x poly_fill=%d a2c=%d\n", pp->k.attr_mask, pp->k.used_streams,
                pp->k.blend_on, pp->k.poly_fill, pp->k.a2c);
        for (uint32_t i = 0; i < pp->k.ncolor && i < 8; i++)
            fprintf(f, "  color[%u] fmt=%d mask=%x blend=%02x %02x %02x %02x %02x %02x %02x\n", i, pp->k.color[i],
                    pp->k.write_mask[i], pp->k.blend[i][0], pp->k.blend[i][1], pp->k.blend[i][2], pp->k.blend[i][3],
                    pp->k.blend[i][4], pp->k.blend[i][5], pp->k.blend[i][6]);
        fprintf(f, "  depth=%d stencil=%d nbinds=%d\n", pp->k.depth, pp->k.stencil, pr->nbinds);
        fclose(f);
    }
    for (int sd = 0; sd < 2; sd++) {
        const char *sfx = sd ? "fs" : "vs";
        const char *src = sd ? (pr->fi ? pr->fi->msl : NULL) : (pr->vi ? pr->vi->msl : NULL);
        if (src && *src) {
            snprintf(path, sizeof path, "build/hung_pipes/pipe_%llx_%llx.%s.glsl", (unsigned long long)pr->code[0],
                     (unsigned long long)pr->code[1], sfx);
            FILE *g = fopen(path, "w");
            if (g) { fputs(src, g); fclose(g); }
        } else if (pr->spv_path[sd][0]) {
            // 33: the compiled Prog freed the GLSL: the SPIR-V is recovered from cache/spirv (spv_path,
            // computed with the live source in compile_program)
            FILE *in = fopen(pr->spv_path[sd], "rb");
            if (in) {
                fseek(in, 0, SEEK_END);
                long n = ftell(in);
                fseek(in, 0, SEEK_SET);
                if (n > 0 && n < (1 << 26)) {
                    uint32_t *d = malloc((size_t)n);
                    if (d && fread(d, 1, (size_t)n, in) == (size_t)n) {
                        snprintf(path, sizeof path, "build/hung_pipes/pipe_%llx_%llx.%s.spv",
                                 (unsigned long long)pr->code[0], (unsigned long long)pr->code[1], sfx);
                        FILE *g = fopen(path, "wb");
                        if (g) { fwrite(d, 1, (size_t)n, g); fclose(g); }
                    }
                    free(d);
                }
                fclose(in);
            }
        }
        if (pr->spv[sd]) {
            snprintf(path, sizeof path, "build/hung_pipes/pipe_%llx_%llx.%s.spv", (unsigned long long)pr->code[0],
                     (unsigned long long)pr->code[1], sfx);
            FILE *g = fopen(path, "wb");
            if (g) { fwrite(pr->spv[sd], 1, pr->spvn[sd], g); fclose(g); }
        }
    }
    static int nlines;
    if (nlines++ < 10)
        LOG("[pipe] HUNG %s age=%llus vs=%llx fs=%llx (dump in build/hung_pipes/)\n", phase,
            (unsigned long long)age_s, (unsigned long long)pr->code[0], (unsigned long long)pr->code[1]);
}

static void *pipe_watch(void *a) {
    (void)a;
    for (;;) {
        usleep(5000000);  // 5 s
        uint64_t now = SDL_GetTicksNS();
        int npend = 0, nqueued = 0;
        for (uint32_t s = 0; s < PIPE_TAB; s++) {
            Pipe *pp = pipe_tab[s].pipe;
            if (!pp || atomic_load(&pp->state) != 0) continue;
            npend++;
            if (!pp->t_ini) { nqueued++; if (!pp->dumped && pp->t_queued && now - pp->t_queued > 15000000000ull) { pp->dumped = 1; pipe_dump_hung(pp, "queued", (now - pp->t_queued) / 1000000000ull); } continue; }
            if (pp->t_fin) continue;  // state still 0 only until the store below; not hung
            uint64_t age = (now - pp->t_ini) / 1000000000ull;
            if (age > 15 && !pp->dumped) { pp->dumped = 1; pipe_dump_hung(pp, "building", age); }
        }
        static int last = -1;
        if (npend && npend != last) { LOG("[pipe] pending %d (not started %d)\n", npend, nqueued); last = npend; }
        // (fix 7) save the cache every 60 s if there are new compilations: tools/try_run.py and
        // taskkill close the process BY FORCE (no clean shutdown) and everything compiled
        // would be lost; saving is the only real speed-up of the startups.
        static uint64_t last_save;
        static int last_count;
        int ncmp = atomic_load(&stat_compiles_total);  // monotonic: the HUD does not touch it
        if (ncmp != last_count && now - last_save > 60000000000ull) {
            last_save = now; last_count = ncmp;
            vk_pipeline_cache_save();
            LOG("[pipe] cache saved (%d compilations)\n", ncmp);
        }
    }
    return NULL;
}

static void pipe_watch_start(void) {
    static bool started;
    if (started) return;
    started = true;
    pthread_t t;
    if (pthread_create(&t, NULL, pipe_watch, NULL) == 0) pthread_detach(t);
}

// ================================================================== prewarm by content (PMP3, fix 33)
// First visit to a zone pops: draws skip while programs translate and pipelines build off thread
// (measured: 724 skipped at the title, 1444 later on). A pipeline is deterministic from
// (a) the shader code pair and (b) fixed-function state, so we record them and replay them —
// BUT indexed by CONTENT, not by address (33): addresses change with the load
// order (hundreds of "translate failed" translating garbage from old addresses, nothing portable
// between machines), so the identity is the h64 content fingerprint (set_shaders, objects.c):
//   - RECORD: when compile_program / build_pipeline ends it is appended to cache/pipe_keys3.bin:
//       program {h_vs, h_fs, vkey, fkey} and pipeline {h_vs, h_fs, vkey, fkey, kbytes (PipeKey without the
//       pointer)}, deduped by hash in tables (before: linear scan). Append + fflush as before.
//   - REPLAY: set_shaders calls the vk_program_set hook: if the pair (h_vs, h_fs) is in the table
//       and it has not been asked for those addresses yet, it queues ONE request; the per-frame pump
//       (vk_prewarm_pump, <= 1.5 ms) materialises the Prog of each recorded variant (same fields
//       as get_program, run_translate in the LOW queue) and, once it is ready (state 1), creates its
//       recorded pipelines (run_job in the LOW queue). Before translating, the fingerprint is recomputed
//       from the content: if the blob changed, it is dropped - the garbage "translate failed" ends.
//   - data/pipe_keys3.bin: curated versioned copy; cache/pipe_keys3.bin: the machine's own (loaded
//       afterwards). PMP2 (pipe_keys.bin) is ignored and stops being written.
//   EOWRECOMP_PIPE_PREWARM=0  don't load / replay the lists
#define KEYS3_MAGIC 0x33504D50  // "PMP3"
#define PIPEKB (sizeof(PipeKey) - sizeof(void *))
typedef struct { uint64_t h[2]; ShaderKey vkey, fkey; } Keys3Prog;                          // tag 1
typedef struct { uint64_t h[2]; ShaderKey vkey, fkey; uint8_t kbytes[PIPEKB]; } Keys3Pipe;  // tag 2
// recorded program variants: identity (h_vs, h_fs, vkey, fkey); a variant keeps the Prog
// materialised for the addresses of the last matching SetShaders and the chaining of its pipelines
typedef struct { uint64_t h[2]; ShaderKey vkey, fkey; uint64_t last_code[2];
                 Prog *own; bool pipes_done, redund; int pipe0, next; Prog *serviced[8]; } VProg;
typedef struct { uint64_t h[2]; ShaderKey vkey, fkey; uint8_t kbytes[PIPEKB];
                 int var, pnext, next; } VPipe;
#define HVTAB 8192
static int32_t vchead[HVTAB];   // variants per pair (h_vs, h_fs) (the hook and the dedupe walk it)
static int32_t pdhead[HVTAB];   // pipelines per hash of the full record (dedupe)
static VProg *vprogs; static int nvprogs, cap_vprogs;
static VPipe *vpipes; static int nvpipes, cap_vpipes;
static pthread_mutex_t keys_lock = PTHREAD_MUTEX_INITIALIZER;  // tables + file (recorders = workers, hook/pump = game)

static uint32_t vt_slot_h(const uint64_t *h) {
    uint64_t x = hash_words(0x9E3779B97F4A7C15ull, h, 16);
    return (uint32_t)(x ^ (x >> 33)) & (HVTAB - 1);
}
static uint32_t vt_slot_v(const Keys3Prog *r) {
    uint64_t x = hash_words(0xcbf29ce484222325ull, r, sizeof *r);
    return (uint32_t)(x ^ (x >> 33)) & (HVTAB - 1);
}
static uint32_t vt_slot_p(const Keys3Pipe *r) {
    uint64_t x = hash_words(0xcbf29ce484222325ull, r, sizeof(Keys3Pipe) - 3 * sizeof(int));  // content only
    return (uint32_t)(x ^ (x >> 33)) & (HVTAB - 1);
}
static int vfind(const Keys3Prog *r) {  // exact variant (pair + keys), by hash
    for (int i = vchead[vt_slot_h(r->h)]; i >= 0; i = vprogs[i].next)
        if (vprogs[i].h[0] == r->h[0] && vprogs[i].h[1] == r->h[1] &&
            !memcmp(&vprogs[i].vkey, &r->vkey, sizeof(ShaderKey)) && !memcmp(&vprogs[i].fkey, &r->fkey, sizeof(ShaderKey)))
            return i;
    return -1;
}
static void vpush(const Keys3Prog *r) {
    if (nvprogs == cap_vprogs) { cap_vprogs = cap_vprogs ? cap_vprogs * 2 : 256; vprogs = realloc(vprogs, (size_t)cap_vprogs * sizeof *vprogs); }
    VProg *v = &vprogs[nvprogs];
    memset(v, 0, sizeof *v);
    v->h[0] = r->h[0]; v->h[1] = r->h[1]; v->vkey = r->vkey; v->fkey = r->fkey;
    v->pipe0 = -1; v->next = vchead[vt_slot_h(r->h)]; vchead[vt_slot_h(r->h)] = nvprogs;
    nvprogs++;
}
static bool pseen(const Keys3Pipe *r) {  // pipeline already recorded, by hash of the record
    for (int i = pdhead[vt_slot_p(r)]; i >= 0; i = vpipes[i].next)
        if (!memcmp(&vpipes[i].h, &r->h, sizeof(Keys3Pipe) - sizeof(int) - sizeof(int) - sizeof(int))) return true;
    return false;
}
static void ppush(Keys3Pipe *r) {
    if (nvpipes == cap_vpipes) { cap_vpipes = cap_vpipes ? cap_vpipes * 2 : 256; vpipes = realloc(vpipes, (size_t)cap_vpipes * sizeof *vpipes); }
    VPipe *vp = &vpipes[nvpipes];
    vp->h[0] = r->h[0]; vp->h[1] = r->h[1]; vp->vkey = r->vkey; vp->fkey = r->fkey;
    memcpy(vp->kbytes, r->kbytes, PIPEKB);
    vp->var = vfind((Keys3Prog *)r); vp->pnext = -1;
    if (vp->var >= 0) { vp->pnext = vprogs[vp->var].pipe0; vprogs[vp->var].pipe0 = nvpipes; }
    vp->next = pdhead[vt_slot_p(r)]; pdhead[vt_slot_p(r)] = nvpipes;
    nvpipes++;
}

// compute programs the game has used (tag 3: compute_key): it registers some 440 and runs a dozen
static uint64_t *cs_known; static int ncs_known, cap_cs_known;
static bool cs_is_known(uint64_t k) {
    for (int i = 0; i < ncs_known; i++) if (cs_known[i] == k) return true;
    return false;
}
static void cs_know(uint64_t k) {
    if (ncs_known == cap_cs_known) { cap_cs_known = cap_cs_known ? cap_cs_known * 2 : 64; cs_known = realloc(cs_known, (size_t)cap_cs_known * sizeof *cs_known); }
    cs_known[ncs_known++] = k;
}
static int nboot3_progs, nboot3_pipes;  // records loaded at startup (log)
static bool key3_cache_bad;  // cache/pipe_keys3.bin is not the current format: rewrite on save
static void key3_load(const char *path);
static void keys3_boot_load(void) {
    // the chaining tables start at -1 (static: 0 would be a valid index)
    memset(vchead, 0xFF, sizeof vchead);
    memset(pdhead, 0xFF, sizeof pdhead);
    // The curated list ships next to the exe (the package's data/), not in the data root: RecompLauncher runs the game
    // with {data} as the working directory, where a plain "data/pipe_keys3.bin" is not there. The source tree has it in
    // the starting folder, which rt_resource also looks in.
    char pk[1200];
    if (rt_resource("data/pipe_keys3.bin", "data/pipe_keys3.bin", pk, sizeof pk)) key3_load(pk);
    else key3_load("data/pipe_keys3.bin");
    key3_load("cache/pipe_keys3.bin");  // (this machine's own: {data}/cache under the launcher too, the cwd)
    // bind the pipelines whose program came in the other file (data before cache, so
    // a pipeline from data/ may find its variant among those of cache/)
    int orphan = 0;
    for (int i = 0; i < nvpipes; i++)
        if (vpipes[i].var < 0) {
            Keys3Prog r = {.h = {vpipes[i].h[0], vpipes[i].h[1]}, .vkey = vpipes[i].vkey, .fkey = vpipes[i].fkey};
            int v = vfind(&r);
            if (v >= 0) { vpipes[i].var = v; vpipes[i].pnext = vprogs[v].pipe0; vprogs[v].pipe0 = i; }
            else orphan++;
        }
    if (nboot3_progs || nboot3_pipes)
        LOG("[prewarm] %d programs, %d pipelines and %d compute programs in the table (%d variants, %d pipelines without a program)\n",
            nboot3_progs, nboot3_pipes, ncs_known, nvprogs, orphan);
}
static void key3_load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint32_t magic;
    if (fread(&magic, 4, 1, f) != 1 || magic != KEYS3_MAGIC) { fclose(f); key3_cache_bad = true; return; }
    for (;;) {
        uint32_t tag;
        if (fread(&tag, 4, 1, f) != 1) break;
        if (tag == 1) {
            Keys3Prog r; memset(&r, 0, sizeof r);
            if (fread(&r, sizeof r, 1, f) != 1) break;
            if (vfind(&r) < 0) { vpush(&r); nboot3_progs++; }
        } else if (tag == 2) {
            Keys3Pipe r; memset(&r, 0, sizeof r);
            if (fread(&r, sizeof r, 1, f) != 1) break;
            if (!pseen(&r)) { ppush(&r); nboot3_pipes++; }
        } else if (tag == 3) {
            uint64_t k;
            if (fread(&k, sizeof k, 1, f) != 1) break;
            if (!cs_is_known(k)) cs_know(k);
        } else break;  // unknown tag: stop (the rest of the file is unreadable anyway)
    }
    fclose(f);
}
static FILE *keys_out;
static void key3_open(void) {
    if (keys_out) return;
    bool fresh = key3_cache_bad || access("cache/pipe_keys3.bin", 0) != 0;
    mkdir("cache", 0755);
    keys_out = fopen("cache/pipe_keys3.bin", key3_cache_bad ? "wb" : "ab");
    if (keys_out && fresh) { uint32_t m = KEYS3_MAGIC; fwrite(&m, 4, 1, keys_out); }
}
// The content a program is made of. (Never read again from its address once it is known: by the time a pipeline is recorded the
// game may have something else there.)
static void prog_content(const Prog *p, uint64_t *h) {
    for (int s = 0; s < 2; s++)
        h[s] = atomic_load(&p->same) == 1 ? p->h[s] : nvn_stage_h64(p->code[s], p->c1[s] ? (uint32_t)p->cmax[s] : 0, p->c1sz[s]);  // same as set_shaders
}
static void key3_record_prog(Prog *p) {
    if (!key_rec_on) return;
    Keys3Prog r; memset(&r, 0, sizeof r);
    prog_content(p, r.h);
    r.vkey = p->vkey0; r.fkey = p->fkey0;  // the ORIGINAL ones: the variant's identity is the game's
    pthread_mutex_lock(&keys_lock);
    if (vfind(&r) < 0) {
        key3_open();
        if (keys_out) { uint32_t tag = 1; fwrite(&tag, 4, 1, keys_out); fwrite(&r, sizeof r, 1, keys_out); fflush(keys_out); }
        vpush(&r);
    }
    pthread_mutex_unlock(&keys_lock);
}
static void key3_record_cs(uint64_t k) {
    if (!key_rec_on) return;
    pthread_mutex_lock(&keys_lock);
    if (!cs_is_known(k)) {
        key3_open();
        if (keys_out) { uint32_t tag = 3; fwrite(&tag, 4, 1, keys_out); fwrite(&k, sizeof k, 1, keys_out); fflush(keys_out); }
        cs_know(k);
    }
    pthread_mutex_unlock(&keys_lock);
}
static void key3_record_pipe(Pipe *pp) {
    if (!key_rec_on) return;
    Keys3Pipe r; memset(&r, 0, sizeof r);
    prog_content(pp->k.prog, r.h);
    r.vkey = pp->k.prog->vkey0; r.fkey = pp->k.prog->fkey0;
    memcpy(r.kbytes, (const char *)&pp->k + sizeof(void *), PIPEKB);
    pthread_mutex_lock(&keys_lock);
    if (!pseen(&r)) {
        key3_open();
        if (keys_out) { uint32_t tag = 2; fwrite(&tag, 4, 1, keys_out); fwrite(&r, sizeof r, 1, keys_out); fflush(keys_out); }
        ppush(&r);
    }
    pthread_mutex_unlock(&keys_lock);
}

// 33b: recorded pipelines of a freshly compiled Prog, created HERE (worker) and queued for
// build_pipeline; the pump registers them in pipe_tab (cheap, game thread) and so the draw
// finds the Pipe and waits for what is missing inside the 6 ms budget (31 A) instead of creating
// its own one frame later. hi = a draw asked for the Prog (the hook did not materialise it).
// 33b-measured: queueing them at LOW priority leaves them BEHIND the ~30 compiles (hi) of the loading
// screen and the map's first frame skips 89 draws waiting for them; at HIGH priority they
// interleave (~1-2 ms each, 8-16 workers) and are built by the time the first draw arrives.
typedef struct { uint64_t key; Pipe *pp; } PendPipe;
static PendPipe *pend_pipes; static int n_pend, cap_pend;  // pending pipe_tab registrations (worker -> pump)
static void key3_pipes_for(Prog *p) {
    if (!prewarm_on) return;
    Keys3Prog r; memset(&r, 0, sizeof r);
    prog_content(p, r.h);
    r.vkey = p->vkey0; r.fkey = p->fkey0;  // exact variant (pair + keys), same as the hook's vfind
    pthread_mutex_lock(&keys_lock);
    int v = vfind(&r);
    bool mine = false;
    // 33b: there may be SEVERAL Progs of the same variant (the game reloads shaders per area, 27-B:
    // same content with different code addresses; the hook materialised the first one and the
    // draw creates the second: the first one's pipelines do not serve the second because the pipeline
    // hash includes the Prog pointer). ALL the Progs that compile are served, not only the
    // first (own): serviced list of 8.
    if (v >= 0) {
        VProg *vv = &vprogs[v];
        int k = 0;
        for (; k < 8 && vv->serviced[k]; k++)
            if (vv->serviced[k] == p) break;
        if (k < 8 && !vv->serviced[k]) {
            vv->serviced[k] = p;
            if (vv->own == NULL) vv->own = p;  // asked for by a draw: adopt it (informative)
            mine = true;
        }
    }
    // (the tables and the pending list are moved by other workers' vpush / ppush / here: all of it under keys_lock)
    Pipe **mk = NULL;
    int nmk = 0, cmk = 0;
    for (int pi = mine ? vprogs[v].pipe0 : -1; pi >= 0; pi = vpipes[pi].pnext) {
        Pipe *pp = calloc(1, sizeof *pp);
        pp->k.prog = p;
        memcpy((char *)&pp->k + sizeof(void *), vpipes[pi].kbytes, PIPEKB);
        uint64_t ph = hash_words(0xcbf29ce484222325ull, &pp->k, sizeof pp->k);
        if (!ph) ph = 1;
        pp->t_queued = SDL_GetTicksNS();
        if (n_pend == cap_pend) { cap_pend = cap_pend ? cap_pend * 2 : 256; pend_pipes = realloc(pend_pipes, (size_t)cap_pend * sizeof *pend_pipes); }
        pend_pipes[n_pend].key = ph; pend_pipes[n_pend].pp = pp; n_pend++;
        if (nmk == cmk) { cmk = cmk ? cmk * 2 : 32; mk = realloc(mk, (size_t)cmk * sizeof *mk); }
        mk[nmk++] = pp;
    }
    if (mine) vprogs[v].pipes_done = true;
    pthread_mutex_unlock(&keys_lock);
    for (int i = 0; i < nmk; i++) {
        pipe_watch_start();
        run_jobp(build_pipeline, mk[i], 2);  // 33b: pipeline queue, above the compiles (see the comment above)
    }
    free(mk);
}

// ---- trigger (hook from set_shaders) and per-frame pump ----
// The hook MATERIALISES and queues the translation right away (low priority, < 10 µs): the content
// has just arrived from SetShaders itself and so the translation starts during the loading screen -
// if it waited for the pump, the areas with no presented frame would lose the whole advantage (2nd pass:
// 291 skipped in minute 2 for exactly that reason). The pump only links the pipelines once the
// Prog is ready.
typedef struct { uint64_t h[2]; uint64_t code[2]; uint32_t co[2], csz[2], csz0[2]; } WarmReq;  // csz0: const_size as SetShaders had it
static int var_mat, var_redund, var_failed;        // variants materialised / already the game's / failed
static int pipe_pre, pipe_redund;                  // prewarmed pipelines / already built by the game
static void var_materialize(VProg *v, const WarmReq *rq);

static uint64_t compute_key(const NvnShaderStage *ss);
static void compute_prewarm(NvnProgram *np);
void vk_program_set(NvnProgram *np) {
    if (!prewarm_on) return;
    if (np->stage_mask & 0x20) {
        pthread_mutex_lock(&keys_lock);
        bool known = np->stages[5].h64 && cs_is_known(compute_key(&np->stages[5]));
        pthread_mutex_unlock(&keys_lock);
        if (known) compute_prewarm(np);
        return;
    }
    if ((np->stage_mask & 3) != 3) return;  // VS+FS only (objects.c's hook already filters it)
    uint64_t h[2] = {np->stages[0].h64, np->stages[1].h64};
    if (!h[0] || !h[1]) return;  // blob not resident at SetShaders: nothing to match
    uint64_t code[2] = {np->stages[0].code_addr, np->stages[1].code_addr};
    WarmReq rq;
    memset(&rq, 0, sizeof rq);
    rq.h[0] = h[0]; rq.h[1] = h[1];
    for (int s = 0; s < 2; s++) {
        rq.code[s] = code[s];
        rq.co[s] = np->stages[s].const_offset;
        rq.csz[s] = rq.co[s] ? np->stages[s].const_size : 0;
        rq.csz0[s] = np->stages[s].const_size;
    }
    pthread_mutex_lock(&keys_lock);
    bool seen = false;
    for (int i = vchead[vt_slot_h(h)]; i >= 0; i = vprogs[i].next) {
        if (vprogs[i].h[0] != h[0] || vprogs[i].h[1] != h[1]) continue;
        if (vprogs[i].last_code[0] == code[0] && vprogs[i].last_code[1] == code[1]) seen = true;
        vprogs[i].last_code[0] = code[0]; vprogs[i].last_code[1] = code[1];
    }
    if (!seen)  // first time for these addresses: ONE request per pair (all the variants)
        for (int i = vchead[vt_slot_h(h)]; i >= 0; i = vprogs[i].next)
            if (vprogs[i].h[0] == h[0] && vprogs[i].h[1] == h[1]) var_materialize(&vprogs[i], &rq);
    pthread_mutex_unlock(&keys_lock);
}
static void var_materialize(VProg *v, const WarmReq *rq) {
    uint64_t sk = same_hash(rq->h, &v->vkey, &v->fkey);
    Prog *same = same_find(sk);
    if (same) {  // it is there from another time the game loaded it (or the game already created it)
        v->own = same;
        v->redund = true;
        var_redund++;
        return;
    }
    // the Prog's identity is the game's (address + fingerprint + keys): get_program will find it
    uint64_t fp[2] = {shader_code_fp(rq->code[0], rq->co[0], rq->csz0[0]), shader_code_fp(rq->code[1], rq->co[1], rq->csz0[1])};
    uint64_t h = prog_hash(rq->code[0], fp[0], rq->code[1], fp[1], &v->vkey, &v->fkey);
    pthread_mutex_lock(&prog_tab_lock);
    Probe pr = prog_probe(h);
    if (pr.found) {  // the game already created this Prog: its recorded pipelines will be created
        v->own = prog_tab[pr.slot].prog;  // 33b: key3_pipes_for will create them while compiling (own == p)
        pthread_mutex_unlock(&prog_tab_lock);
        v->redund = true;
        var_redund++;
        return;
    }
    uint32_t slot = pr.full ? tab_evict_slot() : pr.slot;
    Prog *p = calloc(1, sizeof *p);
    for (int s = 0; s < 2; s++) {
        p->h[s] = rq->h[s];
        p->code[s] = rq->code[s];
        p->cmax[s] = rq->co[s] ? rq->co[s] : 0x10000;
        p->c1[s] = rq->co[s] ? (const uint8_t *)(uintptr_t)(rq->code[s] + rq->co[s]) : NULL;
        p->c1sz[s] = rq->co[s] ? rq->csz[s] : 0;
    }
    p->vkey = v->vkey;
    p->fkey = v->fkey;
    p->vkey0 = v->vkey;  // copy BEFORE translating: translate_program patches fkey (vs_out_mask)
    p->fkey0 = v->fkey;
    prog_tab[slot].prog = p;
    __atomic_store_n(&prog_tab[slot].key, h, __ATOMIC_RELEASE);
    same_add(sk, p);
    pthread_mutex_unlock(&prog_tab_lock);
    v->own = p;
    var_mat++;
    atomic_store(&p->inflight, true);  // same as the draw: there is a translation queued
    queue_translate(p, false);  // among the others: the draw goes first
}
void vk_prewarm_pump(void) {
    if (!prewarm_on) return;
    pthread_mutex_lock(&keys_lock);
    // 33b: register in pipe_tab the pipelines the workers created while compiling the Prog (locked
    // "ready/in progress" list). Cheap and on the game thread: the draw already finds the Pipe and
    // at most waits for its build inside the 6 ms budget (31 A). Duplicates: if the draw already
    // registered the same key, ours is marked orphan (its build goes on and it is freed at the end).
    for (int i = 0; i < n_pend; i++) {
        Pipe *pp = pend_pipes[i].pp;
        uint64_t ph = pend_pipes[i].key;
        Probe pr = pipe_probe(ph);
        if (pr.found) {
            atomic_store(&pp->orphan, 1);
            if (atomic_load(&pp->done)) {  // its build already ended and will leave it alive: free it here
                VkPipeline old = atomic_exchange(&pp->pipe, VK_NULL_HANDLE);
                if (old) pipe_dead_add(old);
                free(pp);
            }
            pipe_redund++;
            continue;
        }
        uint32_t pslot = pr.full ? tab_evict_slot() : pr.slot;
        pipe_tab[pslot].key = ph;
        pipe_tab[pslot].pipe = pp;
        pipe_pre++;
    }
    n_pend = 0;
    // variants: clean up real failures for the statistics (the draw carries its own retry)
    for (int i = 0; i < nvprogs; i++)
        if (vprogs[i].own && !vprogs[i].redund && !vprogs[i].pipes_done &&
            atomic_load(&vprogs[i].own->state) == 2) { vprogs[i].own = NULL; var_failed++; }
    // [prewarm] every 10 s while there is work; [vk] every 60 s with the accumulated skips
    static uint64_t last_line, last_vk;
    uint64_t now = SDL_GetTicksNS();
    if (!last_line) last_line = now;
    if (now - last_line >= 10000000000ull) {
        last_line = now;
        static bool h64_logged;
        if (!h64_logged && nvn_h64_n) {
            h64_logged = true;
            LOG("[prewarm] content fingerprints: %llu computed, %.1f ms in all\n",
                (unsigned long long)nvn_h64_n, nvn_h64_ns / 1e6);
        }
        int mat = 0, ready = 0;
        for (int i = 0; i < nvprogs; i++)
            if (vprogs[i].own && !vprogs[i].redund && !vprogs[i].pipes_done) {
                if (atomic_load(&vprogs[i].own->state) == 0) mat++;
                else ready++;
            }
        if (mat || ready)
            LOG("[prewarm] table %d programs / %d pipelines (materialising %d, ready %d) | "
                "variants %d materialised, %d failed, %d already the game's | prewarmed pipelines %d (duplicated %d)\n",
                nvprogs, nvpipes, mat, ready, var_mat, var_failed, var_redund, pipe_pre, pipe_redund);
    }
    if (!last_vk) last_vk = now;
    if (now - last_vk >= 60000000000ull) {
        last_vk = now;
        LOG("[vk] skipped so far: program compiling %llu, pipeline compiling %llu\n",
            (unsigned long long)skip_prog_comp_total, (unsigned long long)skip_pipe_comp_total);
    }
    pthread_mutex_unlock(&keys_lock);
}

// ================================================================== feedback snapshots (renderer.m resolve_feedback)
static NvnTexture *feedback_tex[4];
static VkImageView feedback_view[4];
static int nfeedback;
static uint64_t g_cur_fs_hash;
static NvnTexture *snap_tex[8];
static bool snap_ok[8];
static const char *snap_why[8];
static const char *snap_reason = "?";
static void snapshots_invalidate(NvnTexture *t) {
    for (int i = 0; i < 8; i++) if ((!t || snap_tex[i] == t) && snap_ok[i]) { snap_ok[i] = false; snap_why[i] = snap_reason; }
}

typedef struct { NvnTexture *key; TexBackend copy; } Snap;
static Snap snaps[16];
static int nsnaps;

static NvnTexture *shader_texture_object(int stage, ShaderTexture *st_) {
    int slot = ((int)st_->handle_offset - 0x20) / 8;
    uint64_t h = (slot >= 0 && slot < 32) ? st.tex[stage][slot] : 0;
    uint32_t tic = h & 0xFFFFF;
    if (!h || !st.tpool || tic >= (uint32_t)st.tpool->count) return NULL;
    return ((NvnTexEntry *)st.tpool->entries)[tic].tex;
}

static bool is_attachment(NvnTexture *t) {
    if (!t) return false;
    if (t == st.rt.depth) return true;
    for (int i = 0; i < st.rt.ncolor; i++) if (t == st.rt.color[i]) return true;
    return false;
}

static TexBackend *snapshot_image(NvnTexture *t, TexBackend *src) {
    Snap *s = NULL;
    for (int i = 0; i < nsnaps; i++) if (snaps[i].key == t) s = &snaps[i];
    if (!s) {
        if (nsnaps == 16) { static int rr; s = &snaps[rr++ & 15]; } else s = &snaps[nsnaps++];
        s->key = t;
    }
    TexBackend *d = &s->copy;
    if (d->image && (d->width != src->width || d->height != src->height || d->format != src->format)) {
        vk_views_forget(d);  // (resolution change)
        vk_defer_image(d->image, d->mem);
        d->image = VK_NULL_HANDLE;
        d->mem = VK_NULL_HANDLE;
    }
    if (!d->image) {
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = src->format,
                                .extent = {src->width, src->height, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = (VkSampleCountFlagBits)src->samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK_MEM(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        d->format = src->format; d->width = src->width; d->height = src->height; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = src->samples; d->aspect = src->aspect; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

// (debug frames) a depth image's depth values as a greyscale PGM, stretched over its own min..max
static void debug_save_depth(TexBackend *b, const char *path) {
    if (!b || !b->image || !(b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || b->format != VK_FORMAT_D32_SFLOAT_S8_UINT) return;
    uint64_t n = (uint64_t)b->width * b->height;
    VkSpan out = vk_readback(n * 4);
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                           .imageExtent = {b->width, b->height, 1}};
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    const float *d = out.ptr;
    float lo = 1e30f, hi = -1e30f;
    for (uint64_t i = 0; i < n; i++) { if (d[i] < lo) lo = d[i]; if (d[i] > hi) hi = d[i]; }
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5 %u %u 255\n", b->width, b->height);
    for (uint64_t i = 0; i < n; i++) fputc(hi > lo ? (int)((d[i] - lo) / (hi - lo) * 255.0f) : 0, f);
    fclose(f);
    LOG("[vk] saved %s (%ux%u depth %.6f..%.6f)\n", path, b->width, b->height, lo, hi);
}

// (debug) EOWRECOMP_COPY_TRACE=<frame>: draws' attachments / sampled textures, copies and snapshots of that frame ("[ct]")
static bool ct_on(void) {
    static const char *e = (const char *)1;
    if (e == (const char *)1) e = getenv("EOWRECOMP_COPY_TRACE");
    if (!e) return false;
    static uint64_t memo_f = ~0ull;
    static bool memo;
    uint64_t f = renderer_present_count();
    if (f == memo_f) return memo;
    memo_f = f;
    memo = false;
    for (const char *p = e; *p;) {
        if ((uint64_t)strtoll(p, (char **)&p, 10) == f) { memo = true; break; }
        if (*p == ',') p++; else break;
    }
    if (memo) LOG("[ct] ===== frame %llu\n", (unsigned long long)f);
    return memo;
}
static void ct_draw(Prog *pr, const char *what) {
    LOG("[ct] %s fs %016llx rt", what, (unsigned long long)g_cur_fs_hash);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) LOG(" c%d=%p/%#x", i, (void *)st.rt.color[i], st.rt.color[i]->format);
    if (st.rt.depth) LOG(" d=%p/%#x%s", (void *)st.rt.depth, st.rt.depth->format, st.ds[0] && st.ds[1] ? "W" : "");
    LOG(" cm %08x vp %.0f %.0f %.0f %.0f sc %d %d %d %d | tex", st.channel_mask, st.viewport[0][0], st.viewport[0][1], st.viewport[0][2],
        st.viewport[0][3], st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < (infos[sg] ? infos[sg]->ntex : 0); i++) {
            NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[i]);
            if (t) LOG(" %s%p/%#x", sg ? "" : "v:", (void *)t, t->format);
        }
    LOG("\n");
}

// ================================================================== copy elision (depth copies)
// The game copies its main depth buffer whole, every frame, into textures that are then only sampled while the
// source keeps its depth (the water / transparency depth input), or that get their depth cleared right away
// (stencil kept). At 3x internal resolution each such copy is ~0.15 ms of pure bandwidth. Instead of copying, the
// destination becomes an alias: sampling it (and copying from it) reads the source's image. The alias ends before
// anything changes either side:
//   - the source is about to be overwritten whole (both aspects cleared): the two images swap - the destination
//     keeps the contents without a copy, the source is cleared in the destination's old image;
//   - the destination is about to be overwritten in some aspects (its depth cleared): only the other aspects are
//     copied (stencil, a quarter of the bytes);
//   - anything else (a draw writing depth / stencil, a partial clear, a copy or upload into either, the
//     destination bound as an attachment, a texture freed or reallocated): the real copy is made first.
// Only same-size, same-format, single-level, single-sample depth/stencil images, whole-image copies.
// EOWRECOMP_VK_COPY_OPT=0: always copy (the old behaviour).
typedef struct { NvnTexture *src, *dst; VkImage simg, dimg; } CopyAlias;
extern uint32_t vk_view_gen;
static CopyAlias aliases[8];
static int naliases;
static uint64_t stat_alias_made, stat_alias_renamed, stat_alias_partial, stat_alias_copied;

static int copy_opt(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("EOWRECOMP_VK_COPY_OPT"); on = e && *e ? atoi(e) : 1; }
    return on;
}

// still valid: both textures keep the images the alias was made with (a resolution change reallocates them)
static bool alias_valid(const CopyAlias *a) {
    const TexBackend *s = a->src->backend, *d = a->dst->backend;
    return s && d && s->image == a->simg && d->image == a->dimg;
}

static void alias_drop(int i) {
    aliases[i] = aliases[--naliases];
    vk_view_gen++;  // (exec.c's per-frame view memo: the destination's views change)
}

// the real copy of the aspects asked for, into the destination's own image
static void alias_copy(CopyAlias *a, VkImageAspectFlags aspects, const char *why) {
    TexBackend *s = a->src->backend, *d = a->dst->backend;
    aspects &= d->aspect;
    if (!aspects) return;
    vk_end_pass();
    st.rt_dirty = true;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    gp_mark(cb, "copy texture (deferred, %s%s) %ux%u", why, aspects == d->aspect ? "" : ", stencil only", a->dst->width, a->dst->height);
    VkImageCopy c = {.srcSubresource = {aspects, 0, 0, 1}, .dstSubresource = {aspects, 0, 0, 1}, .extent = {d->width, d->height, 1}};
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    if (aspects == d->aspect) stat_alias_copied++; else stat_alias_partial++;
    if (ct_on()) LOG("[ct] alias copy %p -> %p aspects %#x (%s)\n", (void *)a->src, (void *)a->dst, aspects, why);
}

// t is about to be written; full: the aspects of it the write overwrites whole (0: unknown / partial)
static void alias_before_write(NvnTexture *t, VkImageAspectFlags full, const char *why) {
    if (!naliases || !t) return;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (!alias_valid(a)) { alias_drop(i); continue; }
        if (a->dst != t) continue;
        // (EOWRECOMP_VK_COPY_OPT=2: all aspects even then - for comparing the stencil-only copy's cost)
        alias_copy(a, ((TexBackend *)t->backend)->aspect & (copy_opt() == 2 ? ~0u : ~full), why);
        alias_drop(i);
    }
    NvnTexture *heir = NULL;  // t overwritten whole: one destination can take its image instead of a copy
    if (t->backend && (((TexBackend *)t->backend)->aspect & ~full) == 0)
        for (int i = 0; i < naliases && !heir; i++) if (aliases[i].src == t) heir = aliases[i].dst;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (a->src != t || a->dst == heir) continue;
        alias_copy(a, ((TexBackend *)a->dst->backend)->aspect, why);
        alias_drop(i);
    }
    int rename = -1;
    for (int i = 0; i < naliases; i++) if (heir && aliases[i].src == t && aliases[i].dst == heir) rename = i;
    if (rename >= 0) {
        CopyAlias *a = &aliases[rename];
        TexBackend *s = a->src->backend, *d = a->dst->backend;
        vk_end_pass();
        st.rt_dirty = true;
        VkImage im = s->image; s->image = d->image; d->image = im;
        VmaAllocation m = s->mem; s->mem = d->mem; d->mem = m;
        vk_views_forget(s);
        vk_views_forget(d);
        stat_alias_renamed++;
        if (ct_on()) LOG("[ct] alias rename %p -> %p (%s)\n", (void *)a->src, (void *)a->dst, why);
        alias_drop(rename);
    }
}

// the texture whose image holds t's contents (t itself unless it is an alias)
static NvnTexture *alias_read(NvnTexture *t) {
    for (int i = 0; i < naliases; i++)
        if (aliases[i].dst == t) {
            if (alias_valid(&aliases[i])) return aliases[i].src;
            alias_drop(i);
            return t;
        }
    return t;
}

// copy_texture: a whole-image copy that can be an alias instead (true: done)
static bool alias_make(NvnTexture *src, NvnTexture *dst, TexBackend *s, TexBackend *d) {
    if (!copy_opt() || src == dst) return false;
    if (!(s->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) return false;
    if (s->format != d->format || s->width != d->width || s->height != d->height || s->aspect != d->aspect || s->levels != 1 ||
        d->levels != 1 || s->layers != 1 || d->layers != 1 || s->depth != 1 || d->depth != 1 || s->samples != 1 || d->samples != 1 ||
        s->base_type != d->base_type || s->presented || d->presented || !s->image || !d->image || !s->gpu_owned || !d->gpu_owned)
        return false;
    // the destination's previous contents (or alias) are replaced whole; a destination that is itself the source of
    // aliases gets those resolved first
    alias_before_write(dst, d->aspect, "copy dst");
    src = alias_read(src);  // (a copy of an alias: of its source)
    s = src->backend;
    if (src == dst) return true;  // (copied back onto itself)
    if (naliases == (int)(sizeof aliases / sizeof aliases[0])) return false;
    aliases[naliases++] = (CopyAlias){src, dst, s->image, d->image};
    vk_view_gen++;
    stat_alias_made++;
    return true;
}

// textures.c: t is being freed - an alias source hands its contents over first
void vk_alias_texture_destroyed(NvnTexture *t) {
    if (naliases) alias_before_write(t, 0, "freed");
}
void vk_alias_reset(void) { naliases = 0; }  // (reboot: every texture goes)

// (renderer_stats, once per stats interval) copies made aliases / renamed / partly or fully copied later
void vk_alias_stats(void) {
    static int n;
    if (!stat_alias_made || (n++ > 5 && n % 30)) return;
    LOG("[vk] copy alias: %llu made, %llu renamed, %llu stencil-only, %llu copied later (live %d)\n",
        (unsigned long long)stat_alias_made, (unsigned long long)stat_alias_renamed, (unsigned long long)stat_alias_partial,
        (unsigned long long)stat_alias_copied, naliases);
    stat_alias_made = stat_alias_renamed = stat_alias_partial = stat_alias_copied = 0;
}

// draws: attachments written (or a destination bound at all) end the aliases involved
static void alias_draw_check(void) {
    if (!naliases) return;
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i]) alias_before_write(st.rt.color[i], 0, "color target");
    NvnTexture *d = st.rt.depth;
    if (!d) return;
    bool writes = (st.ds[0] && st.ds[1]) || (st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF));
    bool is_dst = false;
    for (int i = 0; i < naliases; i++) is_dst |= aliases[i].dst == d;
    if (writes || is_dst) alias_before_write(d, 0, writes ? "depth write" : "dst bound");
}

static void resolve_feedback(Prog *pr) {
    nfeedback = 0;
    static int off = -1;
    if (off < 0) off = getenv("EOWRECOMP_NO_FEEDBACK") != NULL;
    if (off) return;
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < infos[sg]->ntex; i++) {
            NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[i]);
            if (!is_attachment(t)) continue;
            bool have = false;
            for (int k = 0; k < nfeedback; k++) have |= feedback_tex[k] == t;
            if (have || nfeedback == 4) continue;
            static int nosnap = -1;
            if (nosnap < 0) nosnap = getenv("EOWRECOMP_NO_SNAPSHOT_REUSE") != NULL;
            int si = -1;
            for (int k = 0; k < 8; k++) if (snap_tex[k] == t) si = k;
            bool self_write = t == st.rt.depth && st.ds[0] && st.ds[1];
            TexBackend *src = vk_tex(t, true);
            Snap *existing = NULL;
            for (int k = 0; k < nsnaps; k++) if (snaps[k].key == t && snaps[k].copy.image) existing = &snaps[k];
            VkImageAspectFlags sa = src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : src->aspect;
            static const VkComponentMapping id = {0};
            if (!nosnap && si >= 0 && (snap_ok[si] || self_write) && existing) {
                feedback_tex[nfeedback] = t;
                feedback_view[nfeedback++] = vk_image_view(&existing->copy, VK_IMAGE_VIEW_TYPE_2D, src->format, 0, 1, 0, 1, id, sa);
                continue;
            }
            stat_feedback_copies++;
            if (ct_on()) LOG("[ct] snapshot %p %ux%u (was %s, slot %d)\n", (void *)t, src->width, src->height, si >= 0 ? snap_why[si] : "new", si);
            vk_end_pass();
            TexBackend *dst = snapshot_image(t, src);
            VkCommandBuffer cb = vk_cmd();
            vk_full_barrier(cb);
            gp_mark(cb, "feedback snapshot %ux%u fmt %d", src->width, src->height, src->format);
            VkImageCopy rg = {.srcSubresource = {src->aspect, 0, 0, 1}, .dstSubresource = {src->aspect, 0, 0, 1},
                              .extent = {src->width, src->height, 1}};
            vkCmdCopyImage(cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
            if (g_debug_frame && (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
                static int nd;
                char path[128];
                snprintf(path, sizeof path, "build/fbdepth_%03d_src.pgm", nd);
                debug_save_depth(src, path);
                snprintf(path, sizeof path, "build/fbdepth_%03d_snap.pgm", nd++);
                debug_save_depth(dst, path);
                cb = vk_cmd();
            }
            feedback_tex[nfeedback] = t;
            feedback_view[nfeedback++] = vk_image_view(dst, VK_IMAGE_VIEW_TYPE_2D, src->format, 0, 1, 0, 1, id, sa);
            if (si < 0) { static int rr; si = rr++ & 7; snap_tex[si] = t; }
            snap_ok[si] = true;
            st.rt_dirty = true;
        }
}

// ================================================================== resource binding
static VkDescriptorBufferInfo ubo_span(VkSpan s, uint64_t size) {
    uint64_t max = g_vk.props.limits.maxUniformBufferRange;
    return (VkDescriptorBufferInfo){s.buf, s.off, size > max ? max : size};
}

// Constant buffer k of a stage (renderer.m bind_cbufs), copied into transient memory.
static VkDescriptorBufferInfo cbuf_info(int stage, ShaderInfo *si, int k, uint32_t gx, uint32_t gy, uint32_t gz) {
    static const uint8_t zeros[0x10000];
    if (k == 0) {
        uint32_t drv[0x800 / 4] = {0};
        if (stage == 5) {
            drv[0x200 / 4] = gx; drv[0x204 / 4] = gy; drv[0x208 / 4] = gz;
            for (int i = 0; i < 16; i++) {
                uint32_t *u = &drv[(0x210 + 16 * i) / 4];
                u[0] = (uint32_t)st.ubuf[5][i].addr; u[1] = (uint32_t)(st.ubuf[5][i].addr >> 32); u[2] = (uint32_t)st.ubuf[5][i].size;
                uint32_t *e = &drv[(0x310 + 16 * i) / 4];
                e[0] = (uint32_t)st.sbuf[5][i].addr; e[1] = (uint32_t)(st.sbuf[5][i].addr >> 32); e[2] = (uint32_t)st.sbuf[5][i].size;
            }
        } else {
            uint32_t base = 0x110 + 0x100 * (stage == 1 ? 4 : 0);
            for (int i = 0; i < 16; i++) {
                uint32_t *e = &drv[(base + 16 * i) / 4];
                e[0] = (uint32_t)st.sbuf[stage][i].addr;
                e[1] = (uint32_t)(st.sbuf[stage][i].addr >> 32);
                e[2] = (uint32_t)st.sbuf[stage][i].size;
            }
        }
        uint64_t size = si->cbuf_size[0] > sizeof drv ? sizeof drv : (si->cbuf_size[0] ? si->cbuf_size[0] : 256);
        if (size < 0x500 && stage == 5) size = 0x500;
        return ubo_span(copy_dedupe(stage == 5 ? DEDUPE_DRV_C : stage == 1 ? DEDUPE_DRV_F : DEDUPE_DRV_V, drv, size, 256), size);
    }
    if (k == 1) {  // compiler constants stored after the shader code
        NvnShaderStage *ss = &st.program->stages[stage];
        uint64_t size = ss->const_size ? ss->const_size : 16;
        if (size < si->cbuf_size[1]) size = si->cbuf_size[1];
        return ubo_span(guest_copy(ss->code_addr + ss->const_offset, size), size);  // (constant: shared per submission)
    }
    int idx = k - 3;  // cbuf_base
    Range r = (idx >= 0 && idx < 18) ? st.ubuf[stage][idx] : (Range){0, 0};
    uint64_t size = si->cbuf_size[k] ? si->cbuf_size[k] : 256;
    if (!r.addr) return ubo_span(vk_transient_copy(zeros, size, 256), size);
    if ((si->cbuf_dynamic & (1u << k)) && r.size) size = r.size > 0x10000 ? 0x10000 : r.size;
    if (size > r.size && r.size) size = r.size;
    if (size < 16) size = 16;
    // snapshot: later CPU writes must not leak in. Shared by the draws of one submission binding the same range:
    // within a command list nothing writes guest memory (no inline UpdateUniformBuffer: that writes through below
    // and drops the shared copies).
    return ubo_span(guest_copy(r.addr, size), size);
}

// Global memory (shader LDG/STG, maxwell_gmem_base = HEAP_BASE): the guest heap imported as a GPU buffer
// (VK_EXT_external_memory_host), zero-copy like metal.m's g_guest_buffer, so compute results land in guest
// memory. The import pins its pages, so it covers only the heap the game set up (SetHeapSize), made on first use.
// EOWRECOMP_VK_NO_GMEM=1: no import, reads return zero.
static VkBuffer gmem_buf;
static VkDeviceMemory gmem_mem;
static uint64_t gmem_size;

static bool gmem_import(uint64_t size) {
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT mp = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (!props || props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)(uintptr_t)HEAP_BASE, &mp) != VK_SUCCESS ||
        !mp.memoryTypeBits)
        return false;
    VkImportMemoryHostPointerInfoEXT imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                            .pHostPointer = (void *)(uintptr_t)HEAP_BASE};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = size,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(mp.memoryTypeBits)};
    VkDeviceMemory mem;
    if (vkAllocateMemory(g_vk.dev, &ai, NULL, &mem) != VK_SUCCESS) return false;
    VkExternalMemoryBufferCreateInfo eb = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    VkBuffer buf;
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, &buf) != VK_SUCCESS) { vkFreeMemory(g_vk.dev, mem, NULL); return false; }
    vkBindBufferMemory(g_vk.dev, buf, mem, 0);
    if (gmem_buf) {  // the heap grew: the old import may still be in use by submitted work
        vk_wait_seq(submit_seq);
        vkDestroyBuffer(g_vk.dev, gmem_buf, NULL);
        vkFreeMemory(g_vk.dev, gmem_mem, NULL);
    }
    gmem_buf = buf;
    gmem_mem = mem;
    gmem_size = size;
    LOG("[vk] guest heap imported for shader global memory: %llu MB\n", (unsigned long long)(size >> 20));
    return true;
}

static uint64_t gmem_tried;  // heap size the import was last attempted for (gmem_info imports / re-imports)

static VkDescriptorBufferInfo gmem_info(void) {
    static int off = -1;
    if (off < 0) off = getenv("EOWRECOMP_VK_NO_GMEM") != NULL || !g_vk.host_import;
    uint64_t want = (kernel_heap_size() + 0xFFFF) & ~0xFFFFull;
    if (want > HEAP_MAX) want = HEAP_MAX;
    if (!off && want > gmem_size && !gmem_import(want)) {
        LOG("[vk] guest heap import failed (%llu MB): shader global memory reads return zero\n", (unsigned long long)(want >> 20));
        off = 1;
    }
    if (gmem_buf) return (VkDescriptorBufferInfo){gmem_buf, 0, gmem_size};
    static uint32_t zero[1024];
    VkSpan s = vk_transient_copy(zero, sizeof zero, 256);
    return (VkDescriptorBufferInfo){s.buf, s.off, sizeof zero};
}

// Compute dispatches that use global memory: the imported heap is host memory across PCIe on a discrete GPU, and a
// shader storing to it in a loop crawls (the little chain chomps in Madam MeowMeow's house: ~8 ms a frame on a GTX 1660
// Super and on an RTX 3080 Ti alike, which the game then waits for on its fence - 49-53 fps there on the 1660). Before
// such a dispatch its bound storage buffers (sorted, merged) are copied into a device-local buffer, the address table
// (binding GMAP_BUFFER_INDEX) tells the shader (translate.c, GLSL compute) where each range sits, loads and stores
// inside them use that copy, and a shader that stores gets the ranges copied back to the heap right after it (the
// game alternates its buffer sets per frame: the CPU isn't writing them meanwhile). Accesses outside the table use
// the heap as before. EOWRECOMP_VK_GMEM_FAST=0: no copy (empty table: everything goes to the heap, the old behaviour);
// off by default on unified-memory GPUs (gfast_prepare).

// ---- NVN memory pools outside the heap (Fix 15)
// This game puts every pool in the alias region (MapPhysicalMemory, ALIAS_BASE..: 1590 pools measured), which the
// heap import (gmem) does not cover: shader loads from there read 0 (the lighting compute's lights) and vertex / index
// data was copied per draw. Each such pool is imported as host memory (zero-copy, like gmem) on its first GPU use:
// whatever the GPU copies or reads from it is what the CPU last wrote, with no per-frame upload of the pool.
typedef struct { uint64_t lo, hi; VkBuffer buf; VkDeviceMemory mem; bool tried; } PoolImp;
static PoolImp *pimp;
static int pimp_n, pimp_cap;
static struct { VkBuffer buf; VkDeviceMemory mem; uint64_t seq; } pimp_dead[64];
static int pimp_ndead;
static pthread_mutex_t pimp_lock = PTHREAD_MUTEX_INITIALIZER;

// Importing a pool pins its pages: 15-28 ms even for a few KB, and the game has thousands of them (2700 for three maps). It
// used to fall in the first draw that read each one: hitches at the start of every battle and map. Now the alias region is
// imported in 64 MB pieces, once each. (The region is never decommitted, so a piece stays valid whatever the game unmaps and
// maps there again.) A pool that crosses from a piece into the next one gets a bridge, BRIDGE bytes at each side of the
// boundary: a buffer range lies in one piece or in one bridge.
// A piece has to be imported BEFORE the game uses any of its memory (backend_guest_map, called by the kernel before it hands
// out a mapping): to pin the pages, the driver reads the first byte of each and writes it back, and a byte the game stores
// in between is lost. (Importing them while the game was running corrupted, once in a few thousand pages, data being
// decompressed there: the checksum did not match and the loading never ended, about one new game in ten at 120 FPS.
// Measured: 4-19 lost stores in 30 imports with six threads storing at the start of every page, whatever the state of the
// pages.) The neighbours of a piece in use are prepared beforehand by a thread, so that the game seldom waits for one.
// EOWRECOMP_POOL_PIECES=0: off.
#define PIECE (64ull << 20)
#define NPIECES ((int)(ALIAS_SIZE / PIECE))
#define BRIDGE (16ull << 20)
typedef struct { VkBuffer buf; VkDeviceMemory mem; _Atomic int state; } Piece;  // state: 0 none, 2 ready, 3 failed
static Piece piece[ALIAS_SIZE / (64ull << 20)], bridge[ALIAS_SIZE / (64ull << 20)];  // (bridge[c]: between c and c + 1)
static _Atomic bool piece_done[ALIAS_SIZE / (64ull << 20)];  // the piece and its two bridges have been dealt with
static int piece_next[16], piece_nnext;  // neighbours to prepare
static pthread_cond_t piece_cond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t piece_lock = PTHREAD_MUTEX_INITIALIZER;  // (held during the imports)
static uint64_t piece_ns;
static bool host_import(uint64_t addr, uint64_t size, VkBuffer *pbuf, VkDeviceMemory *pmem);
static void piece_import(Piece *p, uint64_t lo, uint64_t size, const char *what, int c) {  // piece_lock
    if (atomic_load(&p->state)) return;
    uint64_t t0 = SDL_GetTicksNS();
    plat_commit(lo, size);  // (the import needs every page of it)
    bool ok = host_import(lo, size, &p->buf, &p->mem);
    piece_ns += SDL_GetTicksNS() - t0;
    atomic_store(&p->state, ok ? 2 : 3);
    if (!ok || getenv("EOWRECOMP_LOG_POOLS"))
        LOG("[vk] %s %d (%llx, %d MB): %s in %.0f ms (%.0f ms in all)\n", what, c, (unsigned long long)lo, (int)(size >> 20),
            ok ? "imported" : "import FAILED", (SDL_GetTicksNS() - t0) / 1e6, piece_ns / 1e6);
}
static void piece_prepare(int c) {  // piece_lock
    if (c < 0 || c >= NPIECES || atomic_load(&piece_done[c])) return;
    uint64_t lo = ALIAS_BASE + (uint64_t)c * PIECE;
    piece_import(&piece[c], lo, PIECE, "piece", c);
    // the bridges: with a neighbour already in use they exist (made here, before its first use)
    if (c > 0) piece_import(&bridge[c - 1], lo - BRIDGE, 2 * BRIDGE, "bridge", c - 1);
    if (c + 1 < NPIECES) piece_import(&bridge[c], lo + PIECE - BRIDGE, 2 * BRIDGE, "bridge", c);
    atomic_store(&piece_done[c], true);
}
static void *piece_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&piece_lock);
    for (;;) {
        while (!piece_nnext) pthread_cond_wait(&piece_cond, &piece_lock);
        int c = piece_next[--piece_nnext];
        piece_prepare(c);
        pthread_mutex_unlock(&piece_lock);  // (a thread of the game may be waiting for another one)
        SDL_Delay(1);
        pthread_mutex_lock(&piece_lock);
    }
    return NULL;
}
void backend_guest_map(uint64_t addr, uint64_t size) {  // any guest thread, before it can use [addr, addr + size)
    if (addr < ALIAS_BASE || addr + size > ALIAS_BASE + ALIAS_SIZE || !size || !g_vk.dev || !g_vk.host_import) return;
    int c0 = (int)((addr - ALIAS_BASE) / PIECE), c1 = (int)((addr + size - 1 - ALIAS_BASE) / PIECE);
    bool all = true;
    for (int c = c0; c <= c1 && all; c++) all = atomic_load(&piece_done[c]);
    if (all) return;
    static int on = -1;
    pthread_mutex_lock(&piece_lock);
    if (on < 0) {
        const char *e = getenv("EOWRECOMP_POOL_PIECES");
        on = (!e || atoi(e) != 0) && !getenv("EOWRECOMP_VK_NO_POOLS") && !getenv("EOWRECOMP_VK_NO_GMEM");
        pthread_t t;
        if (on && pthread_create(&t, NULL, piece_thread, NULL) == 0) pthread_detach(t);
        else on = 0;
    }
    if (on) {
        for (int c = c0; c <= c1; c++) piece_prepare(c);
        for (int k = 0; k < 2; k++) {
            int c = k ? c1 + 1 : c0 - 1;
            if (c >= 0 && c < NPIECES && !atomic_load(&piece_done[c]) && piece_nnext < 16) piece_next[piece_nnext++] = c;
        }
        pthread_cond_signal(&piece_cond);
    }
    pthread_mutex_unlock(&piece_lock);
}
void backend_pool_created(uint64_t addr, uint64_t size, uint32_t flags) {
    if (!addr || !size || (addr >= HEAP_BASE && addr + size <= HEAP_BASE + HEAP_MAX)) return;  // (the heap: gmem)
    pthread_mutex_lock(&pimp_lock);
    if (pimp_n == pimp_cap) { pimp_cap = pimp_cap ? pimp_cap * 2 : 256; pimp = realloc(pimp, (size_t)pimp_cap * sizeof *pimp); }
    pimp[pimp_n++] = (PoolImp){addr, addr + size, VK_NULL_HANDLE, VK_NULL_HANDLE, false};
    pthread_mutex_unlock(&pimp_lock);
    (void)flags;
}

static void pimp_free_dead(bool all) {
    uint64_t done = all ? ~0ull : vk_completed_seq();
    for (int i = 0; i < pimp_ndead;)
        if (pimp_dead[i].seq <= done) {
            vkDestroyBuffer(g_vk.dev, pimp_dead[i].buf, NULL);
            vkFreeMemory(g_vk.dev, pimp_dead[i].mem, NULL);
            pimp_dead[i] = pimp_dead[--pimp_ndead];
        } else i++;
}

void backend_pool_destroyed(uint64_t addr) {
    pthread_mutex_lock(&pimp_lock);
    for (int i = 0; i < pimp_n; i++)
        if (pimp[i].lo == addr) {
            if (pimp[i].buf) {  // (submitted work may still read it: freed once the GPU is past it)
                if (pimp_ndead == 64) { vk_wait_seq(submit_seq); pimp_free_dead(true); }
                pimp_dead[pimp_ndead].buf = pimp[i].buf; pimp_dead[pimp_ndead].mem = pimp[i].mem;
                pimp_dead[pimp_ndead++].seq = vk_pending_seq();
            }
            pimp[i] = pimp[--pimp_n];
            break;
        }
    pthread_mutex_unlock(&pimp_lock);
}

static bool host_import(uint64_t addr, uint64_t size, VkBuffer *pbuf, VkDeviceMemory *pmem) {
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT mp = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (!props || props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)(uintptr_t)addr, &mp) != VK_SUCCESS ||
        !mp.memoryTypeBits)
        return false;
    VkImportMemoryHostPointerInfoEXT imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                            .pHostPointer = (void *)(uintptr_t)addr};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = size,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(mp.memoryTypeBits)};
    uint64_t t0 = SDL_GetTicksNS();
    if (vkAllocateMemory(g_vk.dev, &ai, NULL, pmem) != VK_SUCCESS) return false;
    static int log = -1;
    if (log < 0) log = getenv("EOWRECOMP_LOG_POOLS") != NULL;
    if (log) LOG("[pool] import %llx+%llx (%.1f MB): %.1f ms\n", (unsigned long long)addr, (unsigned long long)size, size / 1048576.0, (SDL_GetTicksNS() - t0) / 1e6);
    VkExternalMemoryBufferCreateInfo eb = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, pbuf) != VK_SUCCESS) { vkFreeMemory(g_vk.dev, *pmem, NULL); return false; }
    vkBindBufferMemory(g_vk.dev, *pbuf, *pmem, 0);
    return true;
}

// [addr, addr + size) inside an imported pool outside the heap: its buffer and offset (EOWRECOMP_VK_NO_POOLS=1: off)
static bool pool_span(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    static int no = -1;
    if (no < 0) no = getenv("EOWRECOMP_VK_NO_POOLS") != NULL || getenv("EOWRECOMP_VK_NO_GMEM") != NULL || !g_vk.host_import;
    if (no || !size) return false;
    if (addr >= ALIAS_BASE && addr + size <= ALIAS_BASE + ALIAS_SIZE) {  // inside one piece that is ready: no import at all
        uint64_t c = (addr - ALIAS_BASE) / PIECE;
        if (c == (addr + size - 1 - ALIAS_BASE) / PIECE && atomic_load(&piece[c].state) == 2) {
            *buf = piece[c].buf;
            *off = addr - ALIAS_BASE - c * PIECE;
            return true;
        }
        uint64_t lo = ALIAS_BASE + (c + 1) * PIECE - BRIDGE;
        if (addr >= lo && addr + size > lo + BRIDGE && addr + size <= lo + 2 * BRIDGE && atomic_load(&bridge[c].state) == 2) {
            *buf = bridge[c].buf;
            *off = addr - lo;
            return true;
        }
    }
    bool ok = false;
    pthread_mutex_lock(&pimp_lock);
    if (pimp_ndead) pimp_free_dead(false);
    for (int i = 0; i < pimp_n; i++) {
        PoolImp *p = &pimp[i];
        if (addr < p->lo || addr + size > p->hi) continue;
        if (!p->buf && !p->tried) {
            p->tried = true;
            uint64_t lo = p->lo & ~0xFFFull, hi = (p->hi + 0xFFF) & ~0xFFFull;
            if (lo == p->lo && host_import(lo, hi - lo, &p->buf, &p->mem)) {
                static uint64_t total;
                total += hi - lo;
                if (getenv("EOWRECOMP_LOG_POOLS")) LOG("[pool] imported %llx+%llx (%llu MB in all)\n", (unsigned long long)lo,
                                                       (unsigned long long)(hi - lo), (unsigned long long)(total >> 20));
            } else {
                p->buf = VK_NULL_HANDLE;
                LOG("[vk] pool %llx+%llx: host import failed\n", (unsigned long long)p->lo, (unsigned long long)(p->hi - p->lo));
            }
        }
        if (p->buf) { *buf = p->buf; *off = addr - p->lo; ok = true; }
        break;
    }
    pthread_mutex_unlock(&pimp_lock);
    return ok;
}

#define GFAST_SIZE (32ull << 20)
static VkBuffer gfast_buf;
static VmaAllocation gfast_mem;
static uint32_t gmap_tab[(GMAP_MAX + 1) * 4];  // this dispatch's table (stage_set copies it into binding 20)
static VkBufferCopy gfast_cp[GMAP_MAX];       // its copies source -> gfast_buf (reversed after a storing dispatch)
static VkBuffer gfast_src[GMAP_MAX];          // their sources (gmem_buf or an imported pool)
static int gfast_n;

static VkDescriptorBufferInfo gfast_info(void) {
    if (!gfast_buf) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = GFAST_SIZE,
                                 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK_MEM(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gfast_buf, &gfast_mem, NULL));
    }
    return (VkDescriptorBufferInfo){gfast_buf, 0, GFAST_SIZE};
}

static void gfast_prepare(VkCommandBuffer cb) {
    static int on = -1;
    // (default: discrete GPUs only - with unified memory (Apple Silicon, phones, integrated GPUs) the heap import is
    // the GPU's own memory already, and the copies would only add work)
    if (on < 0) {
        const char *e = getenv("EOWRECOMP_VK_GMEM_FAST");
        on = e ? atoi(e) != 0 : g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    }
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
    gmem_info();  // (the heap import, made on first use)
    gfast_info();
    if (getenv("EOWRECOMP_LOG_GFAST")) {  // (debug) its bound storage buffers, wherever they are
        static int nlog0;
        if (st.program->stages[5].code_addr == strtoull(getenv("EOWRECOMP_LOG_GFAST"), NULL, 16) && nlog0++ < 20) {
            LOG("[gfast] cs %llx sbuf:", (unsigned long long)st.program->stages[5].code_addr);
            for (int i = 0; i < 16; i++)
                if (st.sbuf[5][i].addr) LOG(" %d=%llx+%llx", i, (unsigned long long)st.sbuf[5][i].addr, (unsigned long long)st.sbuf[5][i].size);
            LOG("\n");
        }
    }
    if (!on) return;
    // the bound storage buffers, 256-aligned, wherever they are: the heap (gmem) or an imported pool (pool_span)
    struct { uint64_t lo, hi; VkBuffer src; VkDeviceSize so; } r[16];
    int n = 0;
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[5][i].addr, sz = st.sbuf[5][i].size;
        if (!a || !sz) continue;
        uint64_t lo = a & ~255ull, hi = (a + sz + 255) & ~255ull;
        VkBuffer src;
        VkDeviceSize so;
        if (gmem_buf && a >= HEAP_BASE && a - HEAP_BASE + sz <= gmem_size) {
            if (hi > HEAP_BASE + gmem_size) hi = HEAP_BASE + gmem_size;
            src = gmem_buf; so = lo - HEAP_BASE;
        } else if (pool_span(a, sz, &src, &so)) {
            lo = a; hi = a + sz;  // (pools are only 4 KiB aligned at their start: no rounding past their ends)
        } else continue;
        int k = n++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }  // (insertion sort by start)
        r[k].lo = lo; r[k].hi = hi; r[k].src = src; r[k].so = so;
    }
    int m = 0;
    for (int i = 0; i < n; i++) {  // merge overlapping / nearby ranges of one source (a small gap costs less than an entry)
        if (m && r[i].src == r[m - 1].src && r[i].lo <= r[m - 1].hi + 4096) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    VkBufferCopy cp[16];
    uint64_t off = 0;
    for (int i = 0; i < m; i++) {
        uint64_t len = r[i].hi - r[i].lo;
        if (m > GMAP_MAX || off + len > GFAST_SIZE) return;  // (too much: the heap as before)
        cp[i] = (VkBufferCopy){r[i].so, off, len};
        gmap_tab[i * 4 + 0] = (uint32_t)r[i].lo;
        gmap_tab[i * 4 + 1] = (uint32_t)len;
        gmap_tab[i * 4 + 2] = (uint32_t)(off >> 2);
        gmap_tab[i * 4 + 3] = (uint32_t)(r[i].lo >> 32);
        gfast_src[i] = r[i].src;
        off += (len + 255) & ~255ull;
    }
    if (!m) return;
    if (getenv("EOWRECOMP_LOG_GFAST")) {  // (debug) =<shader code address hex>: that shader's first tables
        static int nlog;
        if (st.program->stages[5].code_addr == strtoull(getenv("EOWRECOMP_LOG_GFAST"), NULL, 16) && nlog++ < 40) {
            LOG("[gfast] cs %llx: %d ranges, %llu KB:", (unsigned long long)st.program->stages[5].code_addr, m, (unsigned long long)(off >> 10));
            for (int i = 0; i < m; i++) LOG(" %llx+%llx", (unsigned long long)r[i].lo, (unsigned long long)(r[i].hi - r[i].lo));
            LOG("\n");
        }
    }
    for (int i = 0; i < m; i++) vkCmdCopyBuffer(cb, gfast_src[i], gfast_buf, 1, &cp[i]);
    vk_full_barrier(cb);
    gmap_tab[GMAP_MAX * 4] = (uint32_t)m;
    memcpy(gfast_cp, cp, (size_t)m * sizeof cp[0]);
    gfast_n = m;
}

// After a storing dispatch: its ranges back to the heap (before anything else reads them: draws, the CPU after the fence).
static void gfast_finish(VkCommandBuffer cb) {
    if (!gfast_n) return;
    VkBufferCopy back[GMAP_MAX];
    for (int i = 0; i < gfast_n; i++) back[i] = (VkBufferCopy){gfast_cp[i].dstOffset, gfast_cp[i].srcOffset, gfast_cp[i].size};
    vk_full_barrier(cb);
    for (int i = 0; i < gfast_n; i++) vkCmdCopyBuffer(cb, gfast_buf, gfast_src[i], 1, &back[i]);
    vk_full_barrier(cb);
    gfast_n = 0;
}

// The storage buffers of a vertex or fragment shader (binding GMAP_BUFFER_INDEX, as in compute: address -> word). The ones it names
// (sbuf_mask): the small ones are copied, like the uniform buffers (the parameters of the objects, 80 bytes each, the lights); a large
// one (what the lighting compute wrote) is read in place, from the heap import or from its pool's.
#define GDRAW_SMALL 0x20000ull
static uint32_t gdraw_tab[(GMAP_MAX + 1) * 4];
static VkDescriptorBufferInfo gdraw_fast, gdraw_mem;  // gfast_ and gmem_ of the stage being bound

static void gdraw_prepare(int stage, const ShaderInfo *si) {
    memset(gdraw_tab, 0, sizeof gdraw_tab);
    gdraw_mem = gmem_info();
    gdraw_tab[GMAP_MAX * 4 + 1] = gmem_buf != VK_NULL_HANDLE;  // gmem_ is the heap
    struct { uint64_t addr, size; } small[16];
    int nsmall = 0, n = 0;
    uint64_t total = 0;
    bool large = false;
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[stage][i].addr, sz = st.sbuf[stage][i].size;
        if (!((si->sbuf_mask >> i) & 1) || !a || !sz) continue;
        if (sz <= GDRAW_SMALL) {
            small[nsmall].addr = a;
            small[nsmall++].size = sz;
            total += (sz + 15) & ~15ull;
            continue;
        }
        if (gmem_buf && a >= HEAP_BASE && a - HEAP_BASE + sz <= gmem_size) continue;  // (in the heap: found without the table)
        VkBuffer b;
        VkDeviceSize o;
        if (large || !pool_span(a, sz, &b, &o) || (o & 3)) continue;
        large = true;
        gdraw_mem = (VkDescriptorBufferInfo){b, o & ~255ull, sz + (o & 255)};
        gdraw_tab[GMAP_MAX * 4 + 1] = 0;
        gdraw_tab[n * 4 + 0] = (uint32_t)a;
        gdraw_tab[n * 4 + 1] = (uint32_t)sz;
        gdraw_tab[n * 4 + 2] = 0x80000000u | (uint32_t)((o & 255) >> 2);
        gdraw_tab[n++ * 4 + 3] = (uint32_t)(a >> 32);
    }
    static const uint32_t none[4];
    // (several: one block, shared by the draws of one submission that use the same ones, as guest_copy)
    static struct { uint64_t key, seq; VkSpan span; } blocks[64];
    uint64_t key = total, seq = vk_pending_seq() + (gcopy_gen << 40);
    for (int i = 0; i < nsmall; i++) key = (key ^ small[i].addr ^ (small[i].size << 48)) * 0x9E3779B97F4A7C15ull;
    int bk = (int)(key >> 58);
    bool made = nsmall > 1 && blocks[bk].seq == seq && blocks[bk].key == key;
    VkSpan s = made ? blocks[bk].span : nsmall == 1 ? guest_copy(small[0].addr, small[0].size)
             : nsmall ? vk_transient(total, 256) : vk_transient_copy(none, sizeof none, 256);
    if (nsmall > 1) { blocks[bk].key = key; blocks[bk].seq = seq; blocks[bk].span = s; }
    gdraw_fast = (VkDescriptorBufferInfo){s.buf, s.off, nsmall ? total : sizeof none};
    uint64_t off = 0;
    for (int i = 0; i < nsmall && n < GMAP_MAX; i++) {
        if (nsmall > 1 && !made) memcpy((uint8_t *)s.ptr + off, (const void *)(uintptr_t)small[i].addr, small[i].size);
        gdraw_tab[n * 4 + 0] = (uint32_t)small[i].addr;
        gdraw_tab[n * 4 + 1] = (uint32_t)small[i].size;
        gdraw_tab[n * 4 + 2] = (uint32_t)(off >> 2);
        gdraw_tab[n++ * 4 + 3] = (uint32_t)(small[i].addr >> 32);
        off += (small[i].size + 15) & ~15ull;
    }
    gdraw_tab[GMAP_MAX * 4] = (uint32_t)n;
}

// ---- vertex / index cache
// Reading vertex / index data in place from the imported heap crosses PCIe for every vertex fetched on a discrete GPU
// (outdoors at 3x internal resolution on an RTX 3080 Ti: ~0.7-1.9 ms of GPU a frame; more on PCIe 3.0), and copying it
// per draw instead moves about as much onto the CPU. So each range bound for drawing gets a device-local copy, refreshed
// only where the CPU wrote since (the OS's page write tracking, plat_written_pages, asked at submission: vc_flush): one
// sequential GPU copy of the written pages in the submission's upload buffer (which completes before its draws) instead
// of fetches across the bus. Overlapping ranges are separate entries; the per-page generation keeps them all current.
// Pages the GPU writes itself (a compute dispatch's copy-back, gfast_finish) are never cached: draws over them read the
// heap in place as before, and so does everything when the OS gives no write tracking. EOWRECOMP_VK_VCACHE=0: off.
#define VC_PAGE 4096ull
#define VC_TAB 8192                   // entries (open addressing)
#define VC_MAX_RANGE (64ull << 20)    // larger bound ranges: read in place
#define VC_BUDGET (768ull << 20)      // device-local bytes kept; the least recently used go first
typedef struct { uint64_t lo, hi, used_seq; uint32_t gen, epoch; VkBuffer buf; VmaAllocation mem; bool gpu; } VcEnt;
static VcEnt vc_tab[VC_TAB];
static uint32_t vc_pend[VC_TAB];  // entries the pending submission draws from (vc_flush brings them up to date)
static int vc_npend;
static uint32_t *vc_page_gen;  // per heap page: the generation of its last CPU write seen (vc_gen when observed)
static uint8_t *vc_page_gpu;   // per heap page: written by the GPU
static uint32_t vc_gen = 1, vc_epoch = 1;  // (epoch: bumped when pages turn GPU-written: entries check again)
static uint64_t vc_bytes;
#define VC_DEAD 1024
static struct { VkBuffer b; VmaAllocation m; uint64_t seq; } vc_dead[VC_DEAD];
static int vc_ndead;
static int vc_on = -1;
// (profiler: draws served / read in place, bytes refreshed, write tracking queries, written pages seen, query time)
uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;

static void vc_free_dead(bool all) {
    uint64_t done = vk_completed_seq();
    int k = 0;
    for (int i = 0; i < vc_ndead; i++) {
        if (!all && vc_dead[i].seq > done) { vc_dead[k++] = vc_dead[i]; continue; }
        vmaDestroyBuffer(g_vk.vma, vc_dead[i].b, vc_dead[i].m);
    }
    vc_ndead = k;
}

static bool vc_drop(VcEnt *e) {  // (freed once the submissions that may read it are done)
    if (vc_ndead == VC_DEAD) { vk_wait_seq(vk_pending_seq() - 1); vc_free_dead(false); }
    if (vc_ndead == VC_DEAD) return false;  // (all read by the pending submission: keep it)
    vc_dead[vc_ndead].b = e->buf; vc_dead[vc_ndead].m = e->mem; vc_dead[vc_ndead++].seq = e->used_seq;
    vc_bytes -= e->hi - e->lo;
    memset(e, 0, sizeof *e);
    return true;
}

// The page tables (vc_page_gen / vc_page_gpu) exist whenever the OS gives write tracking: the vertex cache and the
// texture upload checks (vk_pages_changed) share them. Each write tracking query resets the OS bits, so every query
// stamps the pages it saw written with a new generation, and each user compares against the generation it last saw.
static int pt_state = -1;  // 1: tracking, 0: none
static bool pt_init(void) {
    if (pt_state >= 0) return pt_state;
    uint64_t pg = VC_PAGE, one;
    int n = plat_written_pages(HEAP_BASE, VC_PAGE, &one, 1, &pg);  // (is there write tracking?)
    pt_state = n >= 0 && pg == VC_PAGE;
    if (!pt_state) { LOG("[vk] no page write tracking (%d, page %llu)\n", n, (unsigned long long)pg); return false; }
    vc_page_gen = calloc(HEAP_MAX / VC_PAGE, sizeof *vc_page_gen);
    vc_page_gpu = calloc(HEAP_MAX / VC_PAGE, 1);
    vc_page_gen[0] = ++vc_gen;  // (the probe took page 0's tracking)
    return true;
}

// The same for the alias region, where this game keeps every pool (its textures too; the vertex cache is the heap's).
static uint32_t *al_page_gen;
static uint8_t *al_page_gpu;
static bool al_init(void) {
    static int state = -1;
    if (state < 0) {
        uint64_t pg = VC_PAGE, one;
        int n = plat_written_pages(ALIAS_BASE, VC_PAGE, &one, 1, &pg);
        state = n >= 0 && pg == VC_PAGE;
        if (state) {  // (64 + 16 MB, touched only where there are textures)
            al_page_gen = calloc(ALIAS_SIZE / VC_PAGE, sizeof *al_page_gen);
            al_page_gpu = calloc(ALIAS_SIZE / VC_PAGE, 1);
            state = al_page_gen && al_page_gpu;
        }
        if (!state) LOG("[vk] alias region: no page write tracking (%d, page %llu)\n", n, (unsigned long long)pg);
        else al_page_gen[0] = ++vc_gen;
    }
    return state > 0;
}

// Texture upload checks (textures.c): may guest memory [addr, addr + size) have changed since generation `since`?
// 0: no CPU write since, 1: written, -1: unknown (no tracking, outside the heap, or pages the GPU writes).
// *now: the generation to pass next time.
int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now) {
    uint64_t base = HEAP_BASE;
    uint32_t *gen;
    uint8_t *gpu;
    if (!size) return -1;
    if (addr >= ALIAS_BASE && addr + size <= ALIAS_BASE + ALIAS_SIZE) {
        if (!al_init()) return -1;
        base = ALIAS_BASE, gen = al_page_gen, gpu = al_page_gpu;
    } else {
        if (addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || !pt_init()) return -1;
        gen = vc_page_gen, gpu = vc_page_gpu;
    }
    uint64_t lo = (addr - base) & ~(VC_PAGE - 1), hi = (addr - base + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    static uint64_t pages[4096];
    uint64_t pg = VC_PAGE;
    int n = plat_written_pages(base + lo, hi - lo, pages, 4096, &pg);
    if (n < 0) return -1;
    uint32_t g = ++vc_gen;
    if (n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) gen[p] = g;
    else for (int k = 0; k < n; k++) gen[(pages[k] - base) / VC_PAGE] = g;
    *now = g;
    int changed = 0;
    for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) {
        if (gpu[p]) return -1;
        if (gen[p] > since) changed = 1;
    }
    return changed;
}

// Heap pages [lo, hi) (offsets) written by the GPU: never cached from now on.
static void vc_mark_gpu(uint64_t lo, uint64_t hi) {
    if (!pt_init()) return;
    for (uint64_t p = lo / VC_PAGE; p < (hi + VC_PAGE - 1) / VC_PAGE && p < HEAP_MAX / VC_PAGE; p++) vc_page_gpu[p] = 1;
    vc_epoch++;
}

// A storing shader (stage 0 / 1 / 5) may write any of its bound storage buffers.
static void vc_mark_sbufs(int stage) {
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[stage][i].addr, sz = st.sbuf[stage][i].size;
        if (a >= HEAP_BASE && sz && a - HEAP_BASE < HEAP_MAX) vc_mark_gpu(a - HEAP_BASE, a - HEAP_BASE + sz);
        else if (a >= ALIAS_BASE && sz && a + sz <= ALIAS_BASE + ALIAS_SIZE && al_init()) {
            uint64_t lo = (a - ALIAS_BASE) / VC_PAGE, hi = (a - ALIAS_BASE + sz - 1) / VC_PAGE;
            if (!al_page_gpu[lo] || !al_page_gpu[hi]) memset(al_page_gpu + lo, 1, hi - lo + 1);
        }
    }
}

static bool vcache_lookup_(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
static bool vcache_lookup(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (!prof) return vcache_lookup_(addr, size, buf, off);
    uint64_t t0 = SDL_GetTicksNS();
    bool r = vcache_lookup_(addr, size, buf, off);
    hb_ns[4] += SDL_GetTicksNS() - t0;
    return r;
}
static bool vcache_lookup_(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (vc_on < 0) {
        const char *e = getenv("EOWRECOMP_VK_VCACHE");
        vc_on = !e || atoi(e) != 0;
        if (vc_on && !pt_init()) {
            LOG("[vk] vertex cache off: no page write tracking\n");
            vc_on = 0;
        }
    }
    if (!vc_on || !gmem_buf || size > VC_MAX_RANGE) return false;
    uint64_t lo = (addr - HEAP_BASE) & ~(VC_PAGE - 1), hi = (addr - HEAP_BASE + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    if (hi > gmem_size) return false;
    uint64_t pend = vk_pending_seq();
    uint64_t h = (lo * 0x9E3779B97F4A7C15ull) ^ (hi * 0xC2B2AE3D27D4EB4Full);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VC_TAB - 1), free_slot = ~0u, old_slot = ~0u;
    VcEnt *e = NULL;
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VC_TAB - 1)) {
        VcEnt *c = &vc_tab[slot];
        if (c->buf && c->lo == lo && c->hi == hi) { e = c; break; }
        if (!c->buf && free_slot == ~0u) free_slot = slot;
        if (c->buf && c->used_seq < pend && (old_slot == ~0u || c->used_seq < vc_tab[old_slot].used_seq)) old_slot = slot;
    }
    if (!e) {  // a new range: its own device-local buffer (gen 0: copied whole at the submission)
        if (vc_npend == VC_TAB) return false;
        if (vc_ndead) vc_free_dead(false);
        if (free_slot == ~0u) {
            if (old_slot == ~0u || !vc_drop(&vc_tab[old_slot])) return false;
            free_slot = old_slot;
        }
        while (vc_bytes + (hi - lo) > VC_BUDGET) {  // over budget: the least recently used entry goes
            int lru = -1;
            for (int i = 0; i < VC_TAB; i++)
                if (vc_tab[i].buf && vc_tab[i].used_seq < pend && (lru < 0 || vc_tab[i].used_seq < vc_tab[lru].used_seq)) lru = i;
            if (lru < 0 || !vc_drop(&vc_tab[lru])) return false;
        }
        e = &vc_tab[free_slot];
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = hi - lo,
                                 .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &e->buf, &e->mem, NULL) != VK_SUCCESS) { memset(e, 0, sizeof *e); return false; }
        e->lo = lo; e->hi = hi;
        vc_bytes += hi - lo;
    }
    if (e->epoch != vc_epoch) {  // (pages turned GPU-written since: is this range one of them?)
        e->gpu = false;
        for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE && !e->gpu; p++) e->gpu = vc_page_gpu[p];
        e->epoch = vc_epoch;
    }
    if (e->gpu) { prof_vc_bypass++; return false; }
    if (e->used_seq != pend) {  // first use in this submission: brought up to date by vc_flush before it runs
        e->used_seq = pend;
        vc_pend[vc_npend++] = (uint32_t)(e - vc_tab);
    }
    prof_vc_hits++;
    *buf = e->buf;
    *off = addr - HEAP_BASE - lo;
    return true;
}

static int vc_pend_cmp(const void *a, const void *b) {
    uint64_t x = vc_tab[*(const uint32_t *)a].lo, y = vc_tab[*(const uint32_t *)b].lo;
    return x < y ? -1 : x > y;
}

// At submission (vk_submit_extra, before the upload buffer closes): the pages the CPU wrote in the ranges this
// submission draws from - one write tracking query per run of nearby ranges (a query costs about as much as scanning
// ~64 pages: ranges closer than that share one) - and their copies into the cache, ahead of the draws.
void vc_flush(void) {
    if (!vc_npend) return;
    qsort(vc_pend, (size_t)vc_npend, sizeof vc_pend[0], vc_pend_cmp);
    uint32_t g = ++vc_gen;
    static uint64_t pages[4096];
    uint64_t t0 = SDL_GetTicksNS();
    for (int i = 0; i < vc_npend;) {
        uint64_t lo = vc_tab[vc_pend[i]].lo, hi = vc_tab[vc_pend[i]].hi;
        int j = i + 1;
        for (; j < vc_npend && vc_tab[vc_pend[j]].lo <= hi + 64 * VC_PAGE; j++)
            if (vc_tab[vc_pend[j]].hi > hi) hi = vc_tab[vc_pend[j]].hi;
        uint64_t pg = VC_PAGE;
        int n = plat_written_pages(HEAP_BASE + lo, hi - lo, pages, 4096, &pg);
        prof_vc_queries++;
        if (n < 0 || n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) vc_page_gen[p] = g;  // (all)
        else for (int k = 0; k < n; k++) vc_page_gen[(pages[k] - HEAP_BASE) / VC_PAGE] = g;
        if (n > 0) prof_vc_scan_pages += (uint64_t)n;
        i = j;
    }
    prof_vc_scan_ns += SDL_GetTicksNS() - t0;
    VkCommandBuffer cb = vk_upload_cmd();
    for (int i = 0; i < vc_npend; i++) {
        VcEnt *e = &vc_tab[vc_pend[i]];
        VkBufferCopy cp[64];
        int nc = 0;
        for (uint64_t p = e->lo / VC_PAGE; p < e->hi / VC_PAGE; p++) {
            if (e->gen && vc_page_gen[p] <= e->gen) continue;
            uint64_t o = p * VC_PAGE;
            if (nc && cp[nc - 1].srcOffset + cp[nc - 1].size == o) { cp[nc - 1].size += VC_PAGE; continue; }
            if (nc == 64) { nc = 1; cp[0] = (VkBufferCopy){e->lo, 0, e->hi - e->lo}; break; }  // (scattered: the whole range)
            cp[nc++] = (VkBufferCopy){o, o - e->lo, VC_PAGE};
        }
        if (nc) {
            vkCmdCopyBuffer(cb, gmem_buf, e->buf, (uint32_t)nc, cp);
            for (int k = 0; k < nc; k++) prof_vc_copied += cp[k].size;
        }
        e->gen = g;
    }
    vc_npend = 0;
}

// Vertex / index data from the imported guest heap (renderer.m bind_guest reads g_guest_buffer the same way): the
// device-local cache above, else read in place - no per-draw copy, no index scan for the copy size. The game fences its
// CPU writes as on the Switch. Falls back to copies outside the heap or without the import; EOWRECOMP_VK_COPY_VERTICES=1
// forces copies.
static bool guest_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    static int copy = -1;
    if (copy < 0) copy = getenv("EOWRECOMP_VK_COPY_VERTICES") != NULL;
    if (copy) return false;
    if (addr < HEAP_BASE || addr >= HEAP_BASE + HEAP_MAX) return pool_span(addr, size, buf, off);  // (read in place)
    if (addr + size > HEAP_BASE + gmem_size && kernel_heap_size() != gmem_tried) { gmem_tried = kernel_heap_size(); gmem_info(); }
    if (!gmem_buf || addr + size > HEAP_BASE + gmem_size) return false;
    if (vcache_lookup(addr, size, buf, off)) return true;
    *buf = gmem_buf;
    *off = addr - HEAP_BASE;
    return true;
}

static int g_cs_n;  // (compute program table below)

// In-place reboot (device.c backend_reset; GPU idle): drop what is keyed by guest addresses - programs by code
// address (the old Prog / Pipe objects are leaked, so pipeline keys holding their pointers can't collide), compute
// programs, shared copies - and the heap import: its pages are replaced (re-imported on first use).
void vk_exec_reset(void) {
    memset(prog_tab, 0, sizeof prog_tab);
    tab_full_logged = 0;
    memset(same_tab, 0, sizeof same_tab);
    memset(pipe_tab, 0, sizeof pipe_tab);
    g_cs_n = 0;
    gcopy_gen++;
    if (gmem_buf) {
        vkDestroyBuffer(g_vk.dev, gmem_buf, NULL);
        vkFreeMemory(g_vk.dev, gmem_mem, NULL);
        gmem_buf = VK_NULL_HANDLE;
        gmem_mem = VK_NULL_HANDLE;
    }
    gmem_size = gmem_tried = 0;
    pthread_mutex_lock(&piece_lock);
    piece_nnext = 0;
    for (int c = 0; c < NPIECES * 2; c++) {  // (the pieces and bridges: their pages are replaced too)
        Piece *p = c & 1 ? &bridge[c >> 1] : &piece[c >> 1];
        if (atomic_load(&p->state) == 2) {
            vkDestroyBuffer(g_vk.dev, p->buf, NULL);
            vkFreeMemory(g_vk.dev, p->mem, NULL);
        }
        atomic_store(&p->state, 0);
        atomic_store(&piece_done[c >> 1], false);
    }
    pthread_mutex_unlock(&piece_lock);
    for (int i = 0; i < VC_TAB; i++)  // (the vertex cache: copies of the old pages)
        if (vc_tab[i].buf) vmaDestroyBuffer(g_vk.vma, vc_tab[i].buf, vc_tab[i].mem);
    memset(vc_tab, 0, sizeof vc_tab);
    vc_npend = 0;
    vc_free_dead(true);
    vc_bytes = 0;
    if (vc_page_gpu) memset(vc_page_gpu, 0, HEAP_MAX / VC_PAGE);
    if (al_page_gpu) memset(al_page_gpu, 0, ALIAS_SIZE / VC_PAGE);
    vc_epoch++;
    st_defaults();
}

static void texture_info(int stage, ShaderInfo *si, int i, VkDescriptorImageInfo *out, float sc[2], uint32_t wh[2]) {
    ShaderTexture *st_ = &si->tex[i];
    int slot = ((int)st_->handle_offset - 0x20) / 8;  // 64-bit handles from offset 0x20
    uint64_t h = (slot >= 0 && slot < 32) ? st.tex[stage][slot] : 0;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler smp = VK_NULL_HANDLE;
    uint32_t tic = h & 0xFFFFF, tsc = (uint32_t)(h >> 20) & 0xFFF;
    sc[0] = sc[1] = 1;
    wh[0] = wh[1] = 0;
    if (h && st.tpool && tic < (uint32_t)st.tpool->count) {
        NvnTexEntry *e = &((NvnTexEntry *)st.tpool->entries)[tic];
        if (e->tex) {
            // Per-frame memo: ~2400 lookups per overworld frame recomputed the view (format / range math, cache
            // probe). The first lookup of a frame still runs vk_view (upload check); a view that may have been
            // destroyed (eviction, image re-created) bumps vk_view_gen. EOWRECOMP_VK_NO_TEX_MEMO=1 disables.
            extern uint32_t vk_view_gen;
            extern uint64_t vk_frame_counter(void);
            static int nomemo = -1;
            if (nomemo < 0) nomemo = getenv("EOWRECOMP_VK_NO_TEX_MEMO") != NULL;
            static struct { NvnTexture *tex; uint64_t vh, frame; uint32_t gen; uint8_t type, has_view; VkImageView view; } memo[1024];
            uint64_t vh = e->has_view ? hash_words(0, &e->view, sizeof e->view) : 0, frame = vk_frame_counter();
            uint32_t ms = (uint32_t)((((uintptr_t)e->tex >> 4) ^ vh ^ (uint64_t)st_->type * 0x9E3779B97F4A7C15ull) & 1023);
            if (!nomemo && memo[ms].tex == e->tex && memo[ms].vh == vh && memo[ms].frame == frame && memo[ms].gen == vk_view_gen &&
                memo[ms].type == st_->type && memo[ms].has_view == e->has_view) {
                view = memo[ms].view;
            } else {
                view = vk_view(naliases ? alias_read(e->tex) : e->tex, &e->view, e->has_view, false, st_->type);
                memo[ms].tex = e->tex; memo[ms].vh = vh; memo[ms].frame = frame; memo[ms].gen = vk_view_gen;
                memo[ms].type = (uint8_t)st_->type; memo[ms].has_view = e->has_view; memo[ms].view = view;
            }
            renderer_texture_scale(e->tex, &sc[0], &sc[1]);
            wh[0] = e->tex->width; wh[1] = e->tex->height;
            if (g_debug_frame && getenv("EOWRECOMP_LOG_TEXINFO") && (stage == 5 || stage == atoi(getenv("EOWRECOMP_LOG_TEXINFO")))) {
                NvnTexture *tt = naliases ? alias_read(e->tex) : e->tex;  // (fix 16: tint; format and swizzle)
                LOG("[texinfo] st%d t%d slot %d tic %u type %d fmt %u %ux%ux%u tswz %d%d%d%d view %d fmt %u vswz %d%d%d%d mask %x\n",
                    stage, i, slot, tic, st_->type, tt->format, tt->width, tt->height, tt->depth, tt->swizzle[0], tt->swizzle[1],
                    tt->swizzle[2], tt->swizzle[3], e->has_view, e->view.format, e->view.swizzle[0], e->view.swizzle[1],
                    e->view.swizzle[2], e->view.swizzle[3], e->view.setmask);
                if (tt->format == 63 && tt->depth > 1 && tt->backend && ((TexBackend *)tt->backend)->image) {  // 3D R11G11B10F: medias
                    TexBackend *tb = (TexBackend *)tt->backend;
                    uint32_t W = tt->width, H = tt->height, D = tt->depth;
                    uint64_t n3 = (uint64_t)W * H * D;
                    VkSpan out = vk_readback(n3 * 4);
                    VkCommandBuffer cb3 = vk_cmd();
                    VkBufferImageCopy c3 = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                            .imageExtent = {W, H, D}};
                    vk_full_barrier(cb3);
                    vkCmdCopyImageToBuffer(cb3, tb->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c3);
                    renderer_flush();
                    const uint32_t *q = (const uint32_t *)out.ptr;
                    double sm[3] = {0}, mx[3] = {0};
                    for (uint64_t k = 0; k < n3; k++) {
                        uint32_t f[3] = {q[k] & 0x7ff, (q[k] >> 11) & 0x7ff, (q[k] >> 22) & 0x3ff};
                        int mb[3] = {6, 6, 5};
                        for (int j = 0; j < 3; j++) {
                            uint32_t ex = f[j] >> mb[j], m = f[j] & ((1u << mb[j]) - 1);
                            float o = ex == 0 ? ldexpf((float)m, -14 - mb[j]) : ex < 31 ? ldexpf((float)(m | (1u << mb[j])), (int)ex - 15 - mb[j]) : 0.0f;
                            sm[j] += o; if (o > mx[j]) mx[j] = o;
                        }
                    }
                    LOG("[texinfo] t%d 3D media R %.4f G %.4f B %.4f  max %.3f %.3f %.3f  w0 %08x w1 %08x\n", i, sm[0] / n3,
                        sm[1] / n3, sm[2] / n3, mx[0], mx[1], mx[2], q[0], q[n3 / 2]);
                }
            }
            for (int k = 0; k < nfeedback; k++)
                if (e->tex == feedback_tex[k] && (st_->type == TEXTYPE_2D || st_->type == TEXTYPE_2D_ARRAY)) {
                    view = feedback_view[k];
                    if (st_->type == TEXTYPE_2D_ARRAY) view = vk_dummy_view(TEXTYPE_2D_ARRAY);  // (2D snapshot as array: rare)
                }
        }
    }
    if (h && st.spool && tsc < (uint32_t)st.spool->count) smp = vk_sampler(&((NvnSamplerDesc *)st.spool->entries)[tsc]);
    if (!view) view = vk_dummy_view(st_->type);
    if (!smp) smp = vk_default_sampler(true);
    *out = (VkDescriptorImageInfo){smp, view, VK_IMAGE_LAYOUT_GENERAL};
}

// Writes the descriptor set of one stage. gx..gz: compute group counts (driver constants).
// pre_ii: texture descriptors already resolved by the caller (draw: fragment textures, needed earlier for the
// viewport decision), or NULL.
static VkDescriptorSet stage_set(Prog *p, VkDescriptorSetLayout layout, uint32_t set, int stage, ShaderInfo *si, const float *rscale_row0,
                                 const float tint[8], uint32_t gx, uint32_t gy, uint32_t gz, const VkDescriptorImageInfo *pre_ii) {
    VkDescriptorSet ds = vk_alloc_set(layout);
    VkWriteDescriptorSet w[MAX_BIND];
    VkDescriptorBufferInfo bi[MAX_BIND];
    VkDescriptorImageInfo ii[MAX_BIND];
    int n = 0;
    int sg = stage == 1 ? 1 : 0;
    float rs[66][4] = {{1, 1, 0, 0}};  // ([65]: a mirrored composite's width in LAS Recomp; unused, 0)
    if (rscale_row0) memcpy(rs[0], rscale_row0, 16);
    if (stage != 5 && si->uses_gmem_map) gdraw_prepare(stage, si);
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
        if (b->set != set) continue;
        w[n] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type};
        if (b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && b->binding >= 32) {
            int ti = (int)b->binding - 32;
            float sc[2]; uint32_t wh[2];
            if (ti < si->ntex && pre_ii && ti < 64) { ii[n] = pre_ii[ti]; sc[0] = tex_sc[sg][ti][0]; sc[1] = tex_sc[sg][ti][1]; wh[0] = tex_wh[sg][ti][0]; wh[1] = tex_wh[sg][ti][1]; }
            else if (ti < si->ntex) texture_info(stage, si, ti, &ii[n], sc, wh);
            else { ii[n] = (VkDescriptorImageInfo){vk_default_sampler(true), vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL}; sc[0] = sc[1] = 1; wh[0] = wh[1] = 0; }
            if (ti < 64) {
                tex_sc[sg][ti][0] = sc[0]; tex_sc[sg][ti][1] = sc[1];
                tex_wh[sg][ti][0] = wh[0]; tex_wh[sg][ti][1] = wh[1];
            }
            w[n].pImageInfo = &ii[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b->binding < 17) {
            bi[n] = cbuf_info(stage, si, (int)b->binding, gx, gy, gz);
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            if (stage != 5 && si->uses_gmem_map) bi[n] = b->binding == GFAST_BUFFER_INDEX ? gdraw_fast : gdraw_mem;
            else bi[n] = b->binding == GFAST_BUFFER_INDEX ? gfast_info() : gmem_info();
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b->binding >= 96) {
            // SUST/SULD (translator: binding 96 + slot). The HANDLE was chosen by the game when binding
            // images (CMD_BIND_IMAGES -> st.img[stage][slot]); the handle is a texture handle just like st.tex.
            // The texture is WRITTEN by the GPU: mark it (gpu_owned) or the next sampling would upload it
            // again from the game's memory (zeros) and it would come out black. The dependency is covered by
            // the vk_full_barrier that already wraps dispatches and passes (everything in GENERAL layout).
            int slot = (int)b->binding - 96;
            uint64_t h = slot >= 0 && slot < 8 ? st.img[stage][slot] : 0;
            uint32_t tic = (uint32_t)(h & 0xFFFFF);
            NvnTexture *tx = NULL;
            if (h && st.tpool && tic < (uint32_t)st.tpool->count) {
                NvnTexEntry *e = &((NvnTexEntry *)st.tpool->entries)[tic];
                if (e->tex) tx = naliases ? alias_read(e->tex) : e->tex;
            }
            if (!tx && stage == STAGE_COMPUTE) {
                static int wlogged;
                if (wlogged++ < 12) LOG("[img] compute binding %u slot %d with no valid texture (handle %#llx) -> dummy\n",
                                        b->binding, slot, (unsigned long long)h);
            }
            ii[n] = (VkDescriptorImageInfo){VK_NULL_HANDLE, tx ? vk_storage_view(tx) : vk_dummy_storage_view(),
                                            VK_IMAGE_LAYOUT_GENERAL};
            if (tx) renderer_mark_gpu_owned(tx);
            w[n].pImageInfo = &ii[n];
        } else {
            continue;  // rscale / tint: written below, once the textures (and their scales) are known
        }
        n++;
    }
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
        if (b->set != set || b->type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            (b->binding != 18 && b->binding != 19 && b->binding != GMAP_BUFFER_INDEX)) continue;
        w[n] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type};
        if (b->binding == GMAP_BUFFER_INDEX) {  // this dispatch's fast-copy table (gfast_prepare) or this draw's (gdraw_prepare)
            bi[n] = ubo_span(vk_transient_copy(stage == 5 ? gmap_tab : gdraw_tab, sizeof gmap_tab, 256), sizeof gmap_tab);
        } else if (b->binding == 18) {
            for (int t = 0; t < si->ntex && t < 64; t++) { rs[1 + t][0] = tex_sc[sg][t][0]; rs[1 + t][1] = tex_sc[sg][t][1]; }
            bi[n] = ubo_span(copy_dedupe(sg ? DEDUPE_RSCALE_F : DEDUPE_RSCALE_V, rs, sizeof rs, 256), sizeof rs);
        } else {
            float zero[8] = {0};
            bi[n] = ubo_span(copy_dedupe(DEDUPE_TINT, tint ? tint : zero, 32, 256), 32);
        }
        w[n].pBufferInfo = &bi[n];
        n++;
    }
    if (n) vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, w, 0, NULL);
    return ds;
}

// ================================================================== compute
typedef struct { Prog p; ShaderInfo *si; VkPipeline pipe; uint32_t local[3]; uint64_t addr, t_ini, t_fin; } CsProg;

// SPIR-V saved for the diagnostic (fix 7): if vkCreateComputePipelines hangs in the driver,
// the module must be reproducible on its own (spirv-val + a harness apart), as with the graphics ones.
static void save_spv(const uint32_t *spv, size_t n, uint64_t addr, const char *suffix) {
    if (!getenv("EOWRECOMP_SAVE_MSL")) return;
    mkdir("build/spv", 0755);
    char path[256];
    snprintf(path, sizeof path, "build/spv/%llx_%s.spv", (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(spv, 1, n, f); fclose(f); }
}

static void build_compute(void *arg) {
    CsProg *cp = arg;
    size_t n = 0;
    uint64_t t0 = SDL_GetTicksNS();
    LOG("[pipe cs] start addr=%llx\n", (unsigned long long)cp->addr);
    cp->t_ini = t0;
    uint32_t *spv = vk_glsl_to_spirv(cp->si->msl, STAGE_COMPUTE, "cs", &n);
    if (!spv) { atomic_store(&cp->p.state, 2); LOG("[pipe cs] end addr=%llx SPIRV-FAIL\n", (unsigned long long)cp->addr); return; }
    save_spv(spv, n, cp->addr, "cs");
    cp->p.nbinds = vk_reflect(spv, n, cp->p.binds, MAX_BIND);
    VkShaderModule m = vk_module(spv, n);
    free(spv);
    cp->p.layout = make_layout(&cp->p, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0);
    VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    VkSpecializationInfo spec = {3, me, 12, cp->local};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = &spec},
                                      .layout = cp->p.layout};
    // fix 13: the game counts on SUBGROUPS OF 32 (Maxwell). On AMD they come out as 64 by default and
    // subgroupBallot(true).x only sees 32 lanes: require 32 in the pipelines that use LaneId /
    // masks / VOTE / SHFL (subgroupSizeControl is core in Vulkan 1.3).
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rss;  // local: the cs build runs on its own thread
    if (cp->si->uses_subgroup) {
        if (g_vk.sub_min && g_vk.sub_min <= 32 && 32 <= g_vk.sub_max && (g_vk.sub_stages & VK_SHADER_STAGE_COMPUTE_BIT)) {
            rss = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
                .requiredSubgroupSize = 32};
            ci.stage.pNext = &rss;
            LOG("[compute cs %llx] subgrupo exigido a 32 (min %u max %u)\n", (unsigned long long)cp->addr, g_vk.sub_min, g_vk.sub_max);
        } else
            LOG("[compute] NO subgroup of 32: min=%u max=%u stages=%#x (the lights may come out wrong)\n",
                g_vk.sub_min, g_vk.sub_max, (unsigned)g_vk.sub_stages);
    }
    VkResult r = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &cp->pipe);
    cp->t_fin = SDL_GetTicksNS();
    LOG("[pipe cs] end addr=%llx %llums r=%d\n", (unsigned long long)cp->addr,
        (unsigned long long)((cp->t_fin - cp->t_ini) / 1000000ull), (int)r);
    atomic_fetch_add(&stat_compiles, 1);
    atomic_fetch_add(&stat_compiles_total, 1);
    atomic_store(&cp->p.state, r == VK_SUCCESS ? 1 : 2);
    if (r != VK_SUCCESS) LOG("[compute] pipeline failed: %d\n", r);
}

// Compute programs by what they are made of (SetShaders' content fingerprint and the group size, which is in the control section):
// by code address alone, another shader loaded there later would have run as the first one.
static struct CsEnt { uint64_t key; CsProg *cp; } g_cs_tab[256];
static pthread_mutex_t cs_lock = PTHREAD_MUTEX_INITIALIZER;  // (dispatches, and SetShaders for the prewarm)

static uint64_t compute_key(const NvnShaderStage *ss) {
    uint64_t key = ss->h64 ? ss->h64 : ss->code_addr;
    return ss->control ? hash_words(key, ss->control + 0x748, 12) : key;
}

static CsProg *compute_program(NvnProgram *np) {
    NvnShaderStage *ss = &np->stages[5];
    if (!ss->code_addr) return NULL;
    struct CsEnt *tab = g_cs_tab;
    uint64_t key = compute_key(ss);
    pthread_mutex_lock(&cs_lock);
    int n = g_cs_n;
    for (int i = 0; i < n; i++) if (tab[i].key == key) { CsProg *q = tab[i].cp; pthread_mutex_unlock(&cs_lock); return q; }
    CsProg *cp = calloc(1, sizeof *cp);
    cp->addr = ss->code_addr;
    if (n < 256) { tab[n].key = key; tab[n].cp = cp; g_cs_n = n + 1; }
    pthread_mutex_unlock(&cs_lock);
    if (ss->h64) key3_record_cs(key);
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
    ShaderKey k = {0};
    k.glsl = 1;
    uint64_t cs_t0 = prof ? SDL_GetTicksNS() : 0;
    pthread_mutex_lock(&translate_lock);
    // EOWRECOMP_CS_DBG=<addr hex>:<pc hex>:<reg>: the compute at that address writes into its images the register
    // <reg> as it stands after instruction <pc> (as float; +1000/+2000: f16 low/high half)
    const char *csd = getenv("EOWRECOMP_CS_DBG");
    const uint8_t *dbg_prev = maxwell_dbg_code;
    if (csd) {
        unsigned long long a = 0; unsigned dpc = 0; int dreg = 0;
        if (sscanf(csd, "%llx:%x:%d", &a, &dpc, &dreg) == 3 && a == ss->code_addr) {
            const uint8_t *blob = (const uint8_t *)(uintptr_t)ss->code_addr;
            maxwell_dbg_code = blob;  // (translate compares with the blob, not with the code)
            maxwell_dbg_pc = dpc;
            maxwell_dbg_reg = dreg;
            LOG("[compute] CS_DBG active at %llx: pc %x r%d\n", a, dpc, dreg);
        }
    }
    cp->si = maxwell_translate((const uint8_t *)(uintptr_t)ss->code_addr, ss->const_offset ? ss->const_offset : 0x10000, STAGE_COMPUTE,
                               &k, ss->const_offset ? (const uint8_t *)(uintptr_t)(ss->code_addr + ss->const_offset) : NULL,
                               ss->const_offset ? ss->const_size : 0);
    maxwell_dbg_code = dbg_prev;
    pthread_mutex_unlock(&translate_lock);
    if (prof) prof_cs += SDL_GetTicksNS() - cs_t0;  // (this translate runs ON the game thread: it eats "other")
    cp->p.vi = cp->si;
    if (!cp->si->msl) {
        LOG("[compute] translate failed: %s (code %llx)\n", cp->si->error, (unsigned long long)ss->code_addr);
        const uint32_t *wd = (const uint32_t *)(uintptr_t)ss->code_addr;  // (the blob's start: header layout)
        LOG("[compute]   blob:");
        for (int i = 0; i < 40; i++) LOG("%s%08x", i % 8 ? " " : "\n[compute]     ", wd[i]);
        int nz = 1;
        while (nz < 4096 && !wd[nz]) nz++;
        LOG("\n[compute]   first non-zero word after the magic at +%#x:", nz * 4);
        for (int i = nz & ~7; i < (nz & ~7) + 16; i++) LOG(" %08x", wd[i]);
        LOG("\n");
        extern __thread uint32_t maxwell_fail_pc;  // pc (relative to the code start) of the instruction that failed
        if (maxwell_fail_pc != 0xFFFFFFFFu) {
            const uint8_t *code = *(const uint32_t *)(uintptr_t)ss->code_addr == 0x12345679u
                                      ? (const uint8_t *)(uintptr_t)ss->code_addr + 0x100
                                      : (const uint8_t *)(uintptr_t)ss->code_addr;
            uint32_t p0 = 0;
            LOG("[compute]   window @%#x:", maxwell_fail_pc);
            for (uint32_t i = p0; i < 0x3000; i += 8) {
                if (i % 32u < 8u) continue;  // the first 8 of each block of 32 is the control word
                uint64_t q;
                memcpy(&q, code + i, 8);
                LOG("\n[compute]     +%#05x %016llx", i, (unsigned long long)q);
            }
            LOG("\n");
        }
        atomic_store(&cp->p.state, 2);
        return cp;
    }
    for (int i = 0; i < 3; i++) {
        cp->local[i] = ss->control ? *(const uint32_t *)(ss->control + 0x748 + 4 * i) : 1;
        if (!cp->local[i]) cp->local[i] = 1;
    }
    save_glsl(cp->si->msl, ss->code_addr, "cs");
    run_jobp(build_compute, cp, 3);  // (made when it is first dispatched: ahead of what the area will need later)
    return cp;
}

static void compute_prewarm(NvnProgram *np) { compute_program(np); }

static void dispatch_compute(uint32_t gx, uint32_t gy, uint32_t gz) {
    snap_reason = "compute"; snapshots_invalidate(NULL);
    if (!st.program || !gx || !gy || !gz) return;
    CsProg *cp = compute_program(st.program);
    // A draw that comes a few frames late only appears late; what a dispatch writes may be needed for good (and some are done only
    // once): it waits for its program. 0.1 to 1.2 s, the first time on a computer; the known ones are made while the area loads.
    if (cp) {
        uint64_t t0 = SDL_GetTicksNS();
        while (atomic_load(&cp->p.state) == 0 && SDL_GetTicksNS() - t0 < 4000000000ull) SDL_Delay(1);
    }
    if (!cp || atomic_load(&cp->p.state) != 1) { SKIP(SKIP_COMPUTE_PROG); return; }
    {   // EOWRECOMP_SKIP_CS=<code address hex> (debug): skip that compute shader's dispatches, to see what it does
        static uint64_t skip = ~0ull;
        if (skip == ~0ull) { const char *e = getenv("EOWRECOMP_SKIP_CS"); skip = e ? strtoull(e, NULL, 16) : 0; }
        if (skip && st.program->stages[5].code_addr == skip) { SKIP(SKIP_LIST); return; }
    }
    if (cp->si->uses_gmem && getenv("EOWRECOMP_LOG_CS_SBUF")) {  // (debug) the storage buffers bound to gmem dispatches
        static uint64_t seen_cs[16];
        static int seen_n[16];
        int k = 0;
        while (k < 15 && seen_cs[k] && seen_cs[k] != st.program->stages[5].code_addr) k++;
        seen_cs[k] = st.program->stages[5].code_addr;
        if (seen_n[k]++ < 24) {
            LOG("[cs] %llx %ux%ux%u:", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
            for (int i = 0; i < 16; i++)
                if (st.sbuf[5][i].addr) LOG(" sb%d %llx+%llx", i, (unsigned long long)st.sbuf[5][i].addr, (unsigned long long)st.sbuf[5][i].size);
            LOG("\n");
        }
    }
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    gp_mark(cb, "dispatch %ux%ux%u (local %ux%ux%u) cs %llx gmem %d", gx, gy, gz, cp->local[0], cp->local[1], cp->local[2],
            (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    dl_note("dispatch %ux%ux%u cs %llx gmem %d", gx, gy, gz, (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    nfeedback = 0;
    if (ct_on()) {
        LOG("[ct] dispatch cs %llx %ux%ux%u | tex", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
        for (int i = 0; i < cp->si->ntex; i++) {
            NvnTexture *t = shader_texture_object(5, &cp->si->tex[i]);
            if (t) LOG(" %s%p/%#x", cp->si->tex[i].is_image ? "I:" : "", (void *)t, t->format);
        }
        LOG("\n");
    }
    if (cp->si->uses_gmem_map) gfast_prepare(cb);
    VkDescriptorSet ds = stage_set(&cp->p, cp->p.set_layout[0], 0, 5, cp->si, NULL, NULL, gx, gy, gz, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->p.layout, 0, 1, &ds, 0, NULL);
    vkCmdDispatch(cb, gx, gy, gz);
    if (cp->si->uses_gmem_map && cp->si->uses_gmem_store) gfast_finish(cb);
    if (cp->si->uses_gmem_store) vc_mark_sbufs(5);
    // fix 10/11: on the debug frame, dump the compute storage images (0 and 1)
    // after the dispatch: there one sees whether the per-tile lights reach the image or go to (0,0).
    if (g_debug_frame && cp->si->nimg) {
        for (int i = 0; i < cp->si->nimg && i < 2; i++) {
            int slot = cp->si->img[i].slot;
            uint64_t h = slot >= 0 && slot < 8 ? st.img[5][slot] : 0;
            uint32_t tic = (uint32_t)(h & 0xFFFFF);
            NvnTexture *tx = NULL;
            if (h && st.tpool && tic < (uint32_t)st.tpool->count) {
                NvnTexEntry *e = &((NvnTexEntry *)st.tpool->entries)[tic];
                if (e->tex) tx = alias_read(e->tex);
            }
            if (tx && tx->backend) {
                char p2[256];
                // fix 11: with a sequence number - the same compute may be dispatched several times per
                // frame and the last dump (same name) overwrote the earlier ones
                static uint64_t seq_frame = ~0ull;
                static int img_seq = 0;
                uint64_t pc = renderer_present_count();
                if (pc != seq_frame) { seq_frame = pc; img_seq = 0; }
                snprintf(p2, sizeof p2, "build/pass_%llu_img%d_%d_%llx.png", (unsigned long long)pc, i,
                         img_seq++, (unsigned long long)cp->addr);
                save_raw_gray(tx->backend, p2);
            }
        }
    }
    stat_dispatches++;
}

// ================================================================== draws
static void debug_draw(Prog *pr, CmdRec *r, bool indexed);

// Quads / fans / polygons as a 32-bit triangle index list.
static uint32_t *expand_indices(uint32_t mode, uint32_t count, const void *indices, int itype, uint32_t first, uint32_t *out_count) {
    uint32_t tris = mode == 7 ? count / 4 * 2 : count >= 3 ? count - 2 : 0;
    uint32_t *out = malloc(tris * 3 * 4 + 4);
    uint32_t n = 0;
#define IDX(i) (indices ? (itype == 0 ? ((const uint8_t *)indices)[i] : itype == 1 ? ((const uint16_t *)indices)[i] : ((const uint32_t *)indices)[i]) : first + (i))
    if (mode == 7) {
        for (uint32_t q = 0; q + 3 < count; q += 4) {
            out[n++] = IDX(q); out[n++] = IDX(q + 1); out[n++] = IDX(q + 2);
            out[n++] = IDX(q); out[n++] = IDX(q + 2); out[n++] = IDX(q + 3);
        }
    } else {
        for (uint32_t i = 1; i + 1 < count; i++) { out[n++] = IDX(0); out[n++] = IDX(i); out[n++] = IDX(i + 1); }
    }
#undef IDX
    *out_count = n;
    return out;
}

static bool topology(uint32_t mode, VkPrimitiveTopology *t, uint8_t *cls) {
    switch (mode) {
    case 0: *t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; *cls = 0; return true;
    case 1: *t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; *cls = 1; return true;
    case 3: *t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; *cls = 1; return true;
    case 4: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return true;
    case 5: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; *cls = 2; return true;
    default: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return false;
    }
}

static void draw_(CmdRec *r, bool indexed);
static void draw(CmdRec *r, bool indexed) {
    PROF_T0();
    draw_(r, indexed);
    PROF_ADD(prof_draw);
}
static uint64_t prof_tp_;
static void draw_(CmdRec *r, bool indexed) {
    if (prof) prof_tp_ = SDL_GetTicksNS();
    if (!st.program) { SKIP(SKIP_NO_PROGRAM); return; }
    ShaderKey vkey = {0}, fkey = {0};
    vkey.glsl = fkey.glsl = 1;
    vkey.flip_y = fkey.flip_y = nvn_window_origin() == 0;
    vkey.depth_minus_one = nvn_depth_mode() == 0;
    for (int i = 0; i < st.nattrib; i++) vkey.attr_kind[i] = (uint8_t)attr_kind(st.attrib[i] & 0xFF);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) fkey.rt_kind[i] = (uint8_t)rt_kind(st.rt.color[i]->format);
    Prog *pr = get_program(st.program, &vkey, &fkey);
    if (!pr || atomic_load(&pr->state) != 1) {
        int pst = pr ? atomic_load(&pr->state) : 2;
        if (pr && pst == 0) prog_hurry(pr);
        if (pr && pst == 2 && !atomic_load(&pr->inflight)) {
            // The blob may arrive at any moment (an object can appear long after
            // entering the area): the pump's long backoff (fix 26-B) is no good here.
            // With the code at zero: look at the first two words every frame and translate as
            // soon as they stop being zero. With real code that failed: compare the fingerprint every 100 ms and
            // translate as soon as it changes (shader reloaded at the same address). The long
            // backoff is left to the pump. The check costs < 1 µs every 100 ms.
            uint64_t now = SDL_GetTicksNS();
            const uint64_t *cw0 = (const uint64_t *)(uintptr_t)pr->code[0];
            const uint64_t *cw1 = (const uint64_t *)(uintptr_t)pr->code[1];
            bool listo = false;
            if (pr->pend_zero) {
                listo = (cw0[0] || cw0[1]) && (cw1[0] || cw1[1]);  // it stopped being zeros: translate NOW
            } else {
                if (now - pr->last_draw_look >= 100000000ull) {
                    pr->last_draw_look = now;
                    listo = prog_code_hash(pr) != pr->fail_hash;  // the code changed: translate
                }
                // 27-A: the 1st failure is not recorded (it may be transient); if 200 ms later the
                // fingerprint is still the same, ONE second attempt: if it fails again with the same fingerprint,
                // translate_program takes it as a real failure ("translate failed" line + dump)
                if (!listo && pr->fail_tries == 1 && pr->fail_first_ns
                    && now - pr->fail_first_ns >= 200000000ull)
                    listo = true;
            }
            if (listo) {
                atomic_store(&pr->inflight, true);
                queue_translate(pr, true);
                pst = 0;  // meanwhile: as "compiling"
            }
        }
        SKIP(pr && (pst == 0 || (pst == 2 && pr->pend)) ? SKIP_PROG_PENDING : SKIP_PROG_FAILED);
        if (pr && (pst == 0 || (pst == 2 && pr->pend))) skip_prog_comp_total++;  // 33: 60 s [vk] line
        // 27-A: two seconds being skipped: one line with everything that identifies the object. Without
        // requiring pend: the programs with a REAL failure (garbage blob in the pool, pend=0: fix 28, FoldRoom)
        // ended up with no line and no diagnostic - the 197 "translate failed" of W0C1_FoldRoom.
        if (pr && pst == 2 && !pr->sigue_reported && pr->fail_first_ns
            && SDL_GetTicksNS() - pr->fail_first_ns >= 2000000000ull) {
            // 27-A: two seconds being skipped: one line with everything that identifies the object
            pr->sigue_reported = true;
            NvnTexture *rt0 = st.rt.ncolor ? st.rt.color[0] : NULL;
            LOG("[skip] STILL vs=%llx fs=%llx error=\"%s\" rt=%ux%u fmt=%#x vertices=%u topology=%u textures=",
                (unsigned long long)pr->code[0], (unsigned long long)pr->code[1],
                pr->fail_err[0] ? pr->fail_err : "(pendiente)",
                rt0 ? rt0->width : 0, rt0 ? rt0->height : 0, rt0 ? rt0->format : 0,
                (uint32_t)r->x[2], (uint32_t)r->x[0]);
            for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
                NvnTexture *t = shader_texture_object(1, &pr->fi->tex[i]);
                if (t) LOG("%s%ux%u fmt=%#x", i ? ", " : "", t->width, t->height, t->format);
            }
            LOG("\n");
        }
        if (pr) skip_report_add(pr);  // the [vk] lists it the first time (max. 4 per line)
        return;
    }
    {   // fragment-shader hash: skip lists (EOWRECOMP_SKIP_FSHASH), debug logging
        static uint64_t last_fs, last_hash;
        uint64_t fs = st.program->stages[1].code_addr;
        if (fs != last_fs) {
            last_fs = fs;
            last_hash = fs ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(fs + 0x30), 0x200) : 0;
        }
        static uint64_t skip[16];
        static int nskip = -1;
        if (nskip < 0) {
            nskip = 0;
            for (const char *p = getenv("EOWRECOMP_SKIP_FSHASH"); p && *p && nskip < 16;) {
                skip[nskip++] = strtoull(p, (char **)&p, 16);
                while (*p == ',') p++;
            }
        }
        for (int i = 0; i < nskip; i++) if (last_hash == skip[i]) { SKIP(SKIP_LIST); return; }
        if (g_debug_frame && getenv("EOWRECOMP_LOG_FSHASH")) LOG("[fshash] fs=%llx hash %016llx\n", (unsigned long long)fs, (unsigned long long)last_hash);
        g_cur_fs_hash = last_hash;
    }
    if (g_debug_frame) debug_draw(pr, r, indexed);
    if (ct_on()) ct_draw(pr, "draw");
    alias_draw_check();
    resolve_feedback(pr);
    snap_reason = "draw-depthwrite";
    if (st.rt.depth && st.ds[0] && st.ds[1]) snapshots_invalidate(st.rt.depth);
    snap_reason = "draw-colorwrite";
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i] && ((st.channel_mask >> (i * 4)) & 0xF)) snapshots_invalidate(st.rt.color[i]);
    begin_pass();
    VkCommandBuffer cb = vk_cmd();

    uint32_t mode = (uint32_t)r->x[0];
    VkPrimitiveTopology topo;
    uint8_t cls;
    bool native = topology(mode, &topo, &cls);
    if (!native && mode != 6 && mode != 7 && mode != 9) { SKIP(SKIP_TOPOLOGY); return; }

    uint64_t prof_tk_ = prof ? SDL_GetTicksNS() : 0;
    if (prof) prof_pre += prof_tk_ - prof_tp_;
    // ---- pipeline
    PipeKey k;
    memset(&k, 0, sizeof k);
    k.prog = pr;
    k.ncolor = pass_ncolor;
    memcpy(k.color, pass_color, sizeof k.color);
    k.depth = pass_depth;
    k.stencil = pass_stencil;
    k.samples = pass_samples;
    for (int i = 0; i < 32; i++) {
        if (!(pr->vi->attr_mask & (1u << i))) continue;
        k.attr_mask |= 1u << i;
        uint32_t a = i < st.nattrib ? st.attrib[i] : 0x2E;
        uint32_t fmt = a & 0xFF, stream = (a >> 8) & 0x1F, off = a >> 13;
        if (i >= st.nattrib || fmt == 0 || stream >= 16) {  // unbound attribute: (0, 0, 0, 1) from a constant stream
            k.attr_fmt[i] = VK_FORMAT_R32G32B32A32_SFLOAT;
            k.attr_bind[i] = ZERO_BINDING;
            k.used_streams |= 1u << ZERO_BINDING;
            continue;
        }
        k.attr_fmt[i] = vertex_format_supported(vertex_format(fmt));
        k.attr_off[i] = off;
        k.attr_bind[i] = stream;
        k.used_streams |= 1u << stream;
    }
    for (int s = 0; s < 16; s++) {
        if (!(k.used_streams & (1u << s))) continue;
        k.stride[s] = s < st.nstream ? st.stream[s][0] : 0;
        k.divisor[s] = s < st.nstream && k.stride[s] ? st.stream[s][1] : 0;
        if (k.divisor[s] > 1 && !g_vk.divisor) k.divisor[s] = 1;
    }
    for (uint32_t i = 0; i < k.ncolor && i < 8; i++) {
        if (!st.rt.color[i] || k.color[i] == VK_FORMAT_UNDEFINED) continue;
        // Targets the fragment shader doesn't output keep their contents on Metal, but are undefined in Vulkan
        // (NVIDIA writes black): mask them. Foliage depth pre-passes left black silhouettes (user 2026-10-08).
        k.write_mask[i] = ((pr->fi->out_mask >> (i * 4)) & 0xF) ? (st.channel_mask >> (i * 4)) & 0xF : 0;
        if (((st.color_state[0] >> i) & 1) && !rt_kind(st.rt.color[i]->format)) {
            k.blend_on |= (uint8_t)(1u << i);
            memcpy(k.blend[i], st.blend[i], 8);
        }
    }
    k.a2c = st.ms[0xC] != 0;
    k.topo_class = cls;
    if (st.color_state[2] && st.color_state[2] != 8) {
        static bool said[8];
        if (!said[st.color_state[2] & 7]) { said[st.color_state[2] & 7] = true; LOG("[vk] alpha test func %d not implemented\n", st.color_state[2]); }
    }
    k.poly_fill = (uint8_t)((st.poly[2] != 1) | (st.depth_clamp ? 2 : 0));  // bit 1 = depth clamp (same record size as PMP3)
    uint64_t ph = hash_words(0xcbf29ce484222325ull, &k, sizeof k);
    if (!ph) ph = 1;
    Probe sl = pipe_probe(ph);  // (not `pr`: that is this draw's Prog)
    uint32_t pslot = sl.slot;
    Pipe *pp = sl.found ? pipe_tab[pslot].pipe : NULL;
    if (!pp) {
        // 33b: if the prewarmed pipeline was compiled in the middle of exec, its registration is still in the pump's
        // pending list: register it HERE (cheap) instead of creating another one and skipping the draw
        pthread_mutex_lock(&keys_lock);
        for (int i = 0; i < n_pend; i++)
            if (pend_pipes[i].key == ph) { pp = pend_pipes[i].pp; pend_pipes[i] = pend_pipes[--n_pend]; pipe_pre++; break; }
        pthread_mutex_unlock(&keys_lock);
        if (!pp) {
            if (sl.full) pslot = tab_evict_slot();
            pp = calloc(1, sizeof *pp);
            pp->k = k;
            pp->t_queued = SDL_GetTicksNS();
            pipe_watch_start();
            pipe_tab[pslot].key = ph;
            pipe_tab[pslot].pipe = pp;
            run_jobp(build_pipeline, pp, 3);  // 33b: the draw is waiting for this pipeline: above everything
        }
    }
    // fix 31: first draw of a pipeline with GPL: synchronous fast link of the 4
    // libraries (lib_pr+lib_fs of the program + cached vi_lib+fo_lib): <1 ms and it draws right away.
    // The full pipeline is still queued (above); when it ends it will swap pp->pipe atomically.
    if (g_vk.gpl && atomic_load(&pp->state) != 1 && k.poly_fill == 1 && pp->k.prog->lib_pr && pp->k.prog->lib_fs) {
        VkPipeline libs[4] = {pp->k.prog->lib_pr, pp->k.prog->lib_fs, vi_lib_get(&k), fo_lib_get(&k)};
        if (libs[2] && libs[3]) {
            VkPipelineLibraryCreateInfoKHR libinf = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
                                                     .libraryCount = 4, .pLibraries = libs};
            VkGraphicsPipelineCreateInfo lpi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &libinf,
                                                .layout = pp->k.prog->layout};  // without LINK_TIME_OPTIMIZATION: FastLinking
            VkPipeline lp = VK_NULL_HANDLE;
            uint64_t t0lk = SDL_GetTicksNS();
            if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &lpi, NULL, &lp) == VK_SUCCESS) {
                atomic_store(&pp->pipe, lp);
                atomic_store(&pp->state, 1);
                atomic_fetch_add(&stat_links, 1);
                uint64_t ns = SDL_GetTicksNS() - t0lk, mx = atomic_load(&stat_link_ns);
                while (ns > mx && !atomic_compare_exchange_weak(&stat_link_ns, &mx, ns)) {}
            }
        }
    }
    if (atomic_load(&pp->state) != 1) {
        int64_t budget = atomic_load(&pipe_wait_budget);
        if (budget > 0) {
            uint64_t wt0 = SDL_GetTicksNS();
            while (atomic_load(&pp->state) == 0 && SDL_GetTicksNS() - wt0 < (uint64_t)budget) SDL_Delay(1);
            uint64_t spent = SDL_GetTicksNS() - wt0;
            hb_ns[3] += spent;
            atomic_store(&pipe_wait_budget, budget - (int64_t)(spent < (uint64_t)budget ? spent : budget));
        }
        if (atomic_load(&pp->state) == 0) { SKIP(SKIP_PIPE_PENDING); skip_pipe_comp_total++; return; }  // 33: 60 s [vk] line
        if (atomic_load(&pp->state) != 1) { SKIP(SKIP_PIPE_FAILED); return; }
    }
    ss_enabled();
    if (ss_need(SS_PIPE, ss.pipe == atomic_load(&pp->pipe))) { ss.pipe = atomic_load(&pp->pipe); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ss.pipe); }
    uint64_t prof_td_ = prof ? SDL_GetTicksNS() : 0;
    if (prof) prof_key += prof_td_ - prof_tk_;

    // ---- depth / stencil (dynamic)
    static int nodt = -1;
    if (nodt < 0) nodt = getenv("EOWRECOMP_NO_DEPTH_TEST") != NULL;
    bool dt = st.ds[0] && !nodt && pass_depth;
    if (ss_need(SS_DT, ss.dt == (VkBool32)dt)) { ss.dt = dt; vkCmdSetDepthTestEnable(cb, dt); }
    VkBool32 dw = dt && st.ds[1];
    if (ss_need(SS_DW, ss.dw == dw)) { ss.dw = dw; vkCmdSetDepthWriteEnable(cb, dw); }
    VkCompareOp dop = dt ? compare_fn(st.ds[2]) : VK_COMPARE_OP_ALWAYS;
    // EQUAL against a depth pre-pass written by a different vertex shader (foliage, trees) needs both shaders to land
    // on identical depths. They do since the translator stopped using unpackHalf2x16 (NVIDIA ran the half math after
    // it in fp16, differently per shader: black slashes in foliage). EOWRECOMP_VK_EQUAL_TOL=1 brings back the old
    // workaround: LESS_OR_EQUAL with a few ulps of bias towards the camera, which also let walls paint over the
    // plants stuck flat on them (beach) - so it is off.
    static int tol = -1;
    if (tol < 0) tol = getenv("EOWRECOMP_VK_EQUAL_TOL") != NULL;
    bool equal_tol = dop == VK_COMPARE_OP_EQUAL && tol;
    if (equal_tol) dop = VK_COMPARE_OP_LESS_OR_EQUAL;
    if (ss_need(SS_DOP, ss.dop == dop)) { ss.dop = dop; vkCmdSetDepthCompareOp(cb, dop); }
    bool sten = st.ds[3] && pass_stencil;
    if (ss_need(SS_STEN, ss.sten == (VkBool32)sten)) { ss.sten = sten; vkCmdSetStencilTestEnable(cb, sten); }
    if (sten) {
        uint32_t ops = st.ds[5] | st.ds[6] << 8 | st.ds[7] << 16;
        for (int f = 0; f < 2; f++) {
            uint32_t o = f ? ops >> 12 : ops;
            VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
            uint32_t v[7] = {stencil_op(o & 0xF), stencil_op((o >> 8) & 0xF), stencil_op((o >> 4) & 0xF),
                             compare_fn(f ? st.ds[4] >> 4 : st.ds[4] & 0xF), st.stencil_vmask[f] & 0xFF, st.stencil_mask[f] & 0xFF,
                             st.stencil_ref[f]};
            if (!ss_need(f ? SS_SFACE1 : SS_SFACE0, !memcmp(v, ss.sface[f], sizeof v))) continue;
            memcpy(ss.sface[f], v, sizeof v);
            vkCmdSetStencilOp(cb, face, (VkStencilOp)v[0], (VkStencilOp)v[1], (VkStencilOp)v[2], (VkCompareOp)v[3]);
            vkCmdSetStencilCompareMask(cb, face, v[4]);
            vkCmdSetStencilWriteMask(cb, face, v[5]);
            vkCmdSetStencilReference(cb, face, v[6]);
        }
    }
    if (ss_need(SS_BC, !memcmp(ss.bc, st.blend_color, sizeof ss.bc))) { memcpy(ss.bc, st.blend_color, sizeof ss.bc); vkCmdSetBlendConstants(cb, st.blend_color); }

    // ---- rasterizer
    uint8_t cull = st.poly[0];
    VkCullModeFlags cm = cull == 1 ? VK_CULL_MODE_FRONT_BIT : cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    if (ss_need(SS_CULL, ss.cull == cm)) { ss.cull = cm; vkCmdSetCullMode(cb, cm); }
    bool ccw = st.poly[1] == 1;
    static int flipw = -1;  // EOWRECOMP_VK_FLIP_WINDING: invert the front-face mapping (A/B against Metal)
    if (flipw < 0) flipw = getenv("EOWRECOMP_VK_FLIP_WINDING") != NULL;
    bool front_ccw = (ccw != vkey.flip_y) != (flipw != 0);
    VkFrontFace ff = front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    if (ss_need(SS_FF, ss.ff == ff)) { ss.ff = ff; vkCmdSetFrontFace(cb, ff); }
    VkPrimitiveTopology tp = native ? topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (ss_need(SS_TOPO, ss.topo == tp)) { ss.topo = tp; vkCmdSetPrimitiveTopology(cb, tp); }
    VkBool32 pre = st.prim_restart && native && (mode == 3 || mode == 5);
    if (ss_need(SS_PRE, ss.pre == pre)) { ss.pre = pre; vkCmdSetPrimitiveRestartEnable(cb, pre); }
    {
        float f[3] = {0, 0, 0};
        static int off = -1;
        if (off < 0) off = getenv("EOWRECOMP_NO_DEPTH_BIAS") != NULL;
        bool on = (st.poly[3] & 4) && !off;
        if (on) memcpy(f, st.poly_offset, sizeof f);
        if (equal_tol) { f[1] -= 8; on = true; }  // (see the EQUAL comment above: a few depth ulps nearer)
        if (ss_need(SS_DBE, ss.dbe == (VkBool32)on)) { ss.dbe = on; vkCmdSetDepthBiasEnable(cb, on); }
        if (ss_need(SS_DB, !memcmp(ss.db, f, sizeof f))) { memcpy(ss.db, f, sizeof f); vkCmdSetDepthBias(cb, f[1], f[2], f[0]); }
    }

    // ---- textures first (their scales feed the widescreen decision and the rscale table), then the viewport
    float *vp = st.viewport[0];
    float zn = st.depth_range[0][0], zf = st.depth_range[0][1];
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    float tint[8] = {0};  // (per-draw tint, binding 19: no EoW feature uses it yet)
    // fragment textures are bound before deciding the viewport (tex_sc / tex_wh), rscale depends on the decision:
    // build the vertex set now and the fragment set after the decision (stage_set fills tex_sc for stage 1).
    if (prof) prof_dyn += SDL_GetTicksNS() - prof_td_;
    PROF_T0();
    VkDescriptorSet vset = stage_set(pr, pr->set_layout[0], 0, 0, pr->vi, NULL, NULL, 0, 0, 0, NULL);
    PROF_ADD(prof_sets);
    VkDescriptorImageInfo fii[64];
    uint64_t prof_tx_ = prof ? SDL_GetTicksNS() : 0;
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
        float sc[2]; uint32_t wh[2];
        texture_info(1, pr->fi, i, &fii[i], sc, wh);
        tex_sc[1][i][0] = sc[0]; tex_sc[1][i][1] = sc[1]; tex_wh[1][i][0] = wh[0]; tex_wh[1][i][1] = wh[1];
    }
    if (prof) prof_tex += SDL_GetTicksNS() - prof_tx_;
    if (fabsf(pass_sx - pass_sy) > 0.01f * pass_sy && st.rt.ncolor && renderer_texture_presented(st.rt.color[0])) {
        // Draws into the swapchain image (see renderer.m): composites fill the window, UI goes in a centred 16:9 box.
        bool reads_scene = false;
        for (int i = 0; i < pr->fi->ntex && i < 64; i++)
            if ((tex_sc[1][i][0] != 1 || tex_sc[1][i][1] != 1) && tex_wh[1][i][0] == st.rt.color[0]->width &&
                tex_wh[1][i][1] == st.rt.color[0]->height)
                reads_scene = true;
        bool fullscreen_quad = r->x[2] <= 6 && st.viewport[0][0] == 0 && st.viewport[0][1] == 0 &&
                               st.viewport[0][2] >= st.rt.color[0]->width && st.viewport[0][3] >= st.rt.color[0]->height;
        bool fullscreen_fill = pr->fi->ntex == 0 && fullscreen_quad;
        if (fullscreen_quad && !reads_scene && pr->fi->ntex == 1 && (tex_sc[1][0][0] != 1 || tex_sc[1][0][1] != 1)) reads_scene = true;
        static uint64_t wide_frame = ~0ull;
        if (reads_scene) wide_frame = renderer_present_count();
        bool fade_fill = false;
        if (fullscreen_fill && st.ubuf[1][0].addr && st.ubuf[1][0].size >= 12) {
            const float *c = (const float *)(uintptr_t)st.ubuf[1][0].addr;
            bool black = c[0] < 0.01f && c[1] < 0.01f && c[2] < 0.01f, white = c[0] > 0.99f && c[1] > 0.99f && c[2] > 0.99f;
            fade_fill = black || white;
        }
        bool composite = reads_scene || fade_fill || (fullscreen_fill && wide_frame == renderer_present_count());
        if (!composite) wide_frame = ~0ull;
        if (!composite) {
            int pw, ph;
            pass_size(&pw, &ph);
            float u = fminf(pass_sx, pass_sy);
            vp_sx = vp_sy = u;
            vp_ox = (pw - st.rt.color[0]->width * u) * 0.5f;
            vp_oy = (ph - st.rt.color[0]->height * u) * 0.5f;
        }
    }
    {
        float k = 1.0f;  // (LAS Recomp widened 16:9 camera effects here; EoW's widescreen is not done yet)
        float vx = vp[0] * vp_sx + vp_ox, vw = vp[2] * vp_sx;
        set_viewport(vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, zn, zf);
        if (g_debug_frame) {
            VkRect2D sr = scissor_rect();
            LOG("[draw]   vp %.2f %.2f %.2f %.2f (stretch %.3f, fs hash %016llx) scissor %d %d %u %u | guest sc %d %d %d %d | pass %ux%u s %.4f %.4f\n",
                vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, k, (unsigned long long)g_cur_fs_hash, sr.offset.x, sr.offset.y,
                sr.extent.width, sr.extent.height, st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3], pass_w, pass_h,
                vp_sx, vp_sy);
        }
    }
    apply_scissor();
    float rs0[4] = {vp_sx, vp_sy, vp_ox, vp_oy};
    uint64_t prof_t1_ = prof ? SDL_GetTicksNS() : 0;
    VkDescriptorSet fset = stage_set(pr, pr->set_layout[1], 1, 1, pr->fi, rs0, tint, 0, 0, 0, fii);
    if (prof) prof_sets += SDL_GetTicksNS() - prof_t1_;
    VkDescriptorSet sets[2] = {vset, fset};
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, 0, 2, sets, 0, NULL);  // (always new sets)
    if (pr->vi->uses_gmem_store) vc_mark_sbufs(0);
    if (pr->fi->uses_gmem_store) vc_mark_sbufs(1);

    uint64_t prof_t2_ = prof ? SDL_GetTicksNS() : 0;
    // ---- indices (copied; the largest index bounds the vertex data copied below)
    uint32_t first = 0, count = (uint32_t)r->x[2], inst, base_inst, max_index = 0;
    int32_t base_vertex = 0;
    VkSpan ib = {0};
    VkIndexType itype_vk = VK_INDEX_TYPE_UINT32;
    uint32_t icount = 0;
    bool use_index = indexed || !native;
    const void *scan_src = NULL;  // deferred index scan (direct index buffer)
    uint32_t scan_isz = 0, scan_restart = 0;
    if (!indexed) {
        first = (uint32_t)r->x[1]; base_inst = (uint32_t)r->x[3]; inst = (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 1;
        max_index = first + count;
        if (!native) {
            uint32_t *e = expand_indices(mode, count, NULL, 0, first, &icount);
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
    } else {
        uint32_t itype = (uint32_t)r->x[1];
        uint64_t iaddr = r->x[3];
        base_vertex = (int32_t)r->x[4];
        base_inst = (uint32_t)r->x[5];
        inst = (uint32_t)r->x[6] ? (uint32_t)r->x[6] : 1;
        const void *src = (const void *)(uintptr_t)iaddr;
        uint32_t restart = st.prim_restart ? st.restart_index : 0xFFFFFFFFu;
        if (native && itype != 0) {
            uint32_t isz = itype == 1 ? 2 : 4;
            itype_vk = itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            icount = count;
            if (iaddr % isz == 0 && guest_direct(iaddr, (uint64_t)count * isz, &ib.buf, &ib.off)) {
                scan_src = src; scan_isz = isz; scan_restart = restart;  // max_index only if a stream gets copied
            } else {
                ib = vk_transient_copy(src, (uint64_t)count * isz + 4, 4);
                if (isz == 2) { const uint16_t *s = src; for (uint32_t i = 0; i < count; i++) if (s[i] > max_index && s[i] != (uint16_t)restart) max_index = s[i]; }
                else { const uint32_t *s = src; for (uint32_t i = 0; i < count; i++) if (s[i] > max_index && s[i] != restart) max_index = s[i]; }
            }
        } else if (native) {  // 8-bit indices: widen to 16
            ib = vk_transient((uint64_t)count * 2 + 4, 4);
            uint16_t *w = ib.ptr;
            const uint8_t *s = src;
            for (uint32_t i = 0; i < count; i++) { w[i] = s[i] == 0xFF && st.prim_restart ? 0xFFFF : s[i]; if (s[i] > max_index && w[i] != 0xFFFF) max_index = s[i]; }
            itype_vk = VK_INDEX_TYPE_UINT16;
            icount = count;
        } else {
            uint32_t *e = expand_indices(mode, count, src, (int)itype, 0, &icount);
            for (uint32_t i = 0; i < icount; i++) if (e[i] > max_index) max_index = e[i];
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
        if (!scan_src) {
            max_index += 1;
            if (base_vertex > 0) max_index += (uint32_t)base_vertex;
        }
    }
    if (use_index && ss_need(SS_IB, ss.ib == ib.buf && ss.io == ib.off && ss.it == itype_vk)) {
        ss.ib = ib.buf; ss.io = ib.off; ss.it = itype_vk;
        vkCmdBindIndexBuffer(cb, ib.buf, ib.off, itype_vk);
    }

    // ---- vertex streams: the range this draw can read, copied once per submission
    for (int s = 0; s < 17; s++) {
        if (!(k.used_streams & (1u << s))) continue;
        VkSpan sp;
        if (s == ZERO_BINDING) {
            static const float zero[4] = {0, 0, 0, 1};
            sp = vk_transient_copy(zero, 16, 16);
        } else {
            Range v = st.vbuf[s];
            VkBuffer dbuf;
            VkDeviceSize doff;
            if (v.addr && v.size && guest_direct(v.addr, v.size, &dbuf, &doff)) {
                if (ss_on && (ss.vb_known >> s & 1) && ss.vb[s] == dbuf && ss.vo[s] == doff) continue;
                ss.vb[s] = dbuf; ss.vo[s] = doff; ss.vb_known |= 1u << s;
                vkCmdBindVertexBuffers(cb, (uint32_t)s, 1, &dbuf, &doff);
                continue;
            }
            if (scan_src) {  // copying after all: the index scan bounds the copy
                if (scan_isz == 2) { const uint16_t *q = scan_src; for (uint32_t i = 0; i < icount; i++) if (q[i] > max_index && q[i] != (uint16_t)scan_restart) max_index = q[i]; }
                else { const uint32_t *q = scan_src; for (uint32_t i = 0; i < icount; i++) if (q[i] > max_index && q[i] != scan_restart) max_index = q[i]; }
                max_index += 1;
                if (base_vertex > 0) max_index += (uint32_t)base_vertex;
                scan_src = NULL;
            }
            uint64_t stride = k.stride[s], need;
            if (!stride) need = 256;
            else if (k.divisor[s]) need = ((uint64_t)base_inst + inst + k.divisor[s] - 1) / k.divisor[s] * stride + 256;
            else need = (uint64_t)max_index * stride + 256;
            if (v.size && need > v.size) need = v.size;
            if (!v.addr) { static const uint8_t zero[256]; sp = vk_transient_copy(zero, 256, 16); }
            else sp = guest_copy(v.addr, need ? need : 16);
        }
        VkDeviceSize off = sp.off;
        if (ss_on && (ss.vb_known >> s & 1) && ss.vb[s] == sp.buf && ss.vo[s] == off) continue;
        ss.vb[s] = sp.buf; ss.vo[s] = off; ss.vb_known |= 1u << s;
        vkCmdBindVertexBuffers(cb, (uint32_t)s, 1, &sp.buf, &off);
    }

    if (prof) prof_vtx += SDL_GetTicksNS() - prof_t2_;
    // ---- draw
    // Draws can be split into runs of instances, each with its own fragment set (LAS Recomp tinted some; one run here.
    // gl_InstanceIndex includes the base instance, so a run [b + k, b + k + n) draws exactly those).
    enum { MAX_RUNS = 64 };
    uint32_t run_at[MAX_RUNS], run_n[MAX_RUNS];
    bool run_gold[MAX_RUNS];
    int nruns = 0;
    if (!nruns) { run_at[0] = 0; run_n[0] = inst; nruns = 1; run_gold[0] = false; }
    for (int ri = 0; ri < nruns; ri++) {
        if (nruns > 1 || run_gold[0]) {  // this run's tint: a fragment set of its own
            float rtint[8] = {0};
            VkDescriptorSet rset = stage_set(pr, pr->set_layout[1], 1, 1, pr->fi, rs0, rtint, 0, 0, 0, fii);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, 1, 1, &rset, 0, NULL);
        }
        occl_draw(cb);
        if (!use_index) vkCmdDraw(cb, count, run_n[ri], first, base_inst + run_at[ri]);
        else vkCmdDrawIndexed(cb, icount, run_n[ri], 0, base_vertex, base_inst + run_at[ri]);
    }
    pass_draws += nruns;
    stat_draws++;
    cum_draws++;
    if (g_gpuprof_frame && gp_n) {
        if (!gp_draws[gp_n - 1]) {  // first draw of the row: its fragment shader hash
            size_t l = strlen(gp_label[gp_n - 1]);
            snprintf(gp_label[gp_n - 1] + l, sizeof gp_label[0] - l, ", first fs %016llx", (unsigned long long)g_cur_fs_hash);
        }
        gp_draws[gp_n - 1]++;
    }
}

static void debug_draw(Prog *pr, CmdRec *r, bool indexed) {
    LOG("[draw] %s inst %llu mode %llu count %llu prog vs=%llx fs=%llx | vs cb %#x fs cb %#x | rt %d", indexed ? "e" : "a",
        (unsigned long long)(indexed ? r->x[6] : r->x[4]), (unsigned long long)r->x[0], (unsigned long long)r->x[2],
        (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr,
        pr->vi->cbuf_mask, pr->fi->cbuf_mask, st.rt.ncolor);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) LOG(" %ux%u/f%#x", st.rt.color[i]->width, st.rt.color[i]->height, st.rt.color[i]->format);
    if (st.rt.depth) LOG(" d%#x %p", st.rt.depth->format, (void *)st.rt.depth);
    LOG(" | vp %.0f %.0f %.0f %.0f | attrs %#x blend %#x ds %02x%02x%02x poly %02x%02x chmask %08x\n", st.viewport[0][0], st.viewport[0][1],
        st.viewport[0][2], st.viewport[0][3], pr->vi->attr_mask, st.color_state[0], st.ds[0], st.ds[1], st.ds[2], st.poly[0], st.poly[1],
        st.channel_mask);
    if (getenv("EOWRECOMP_DEBUG_DATA")) {  // vertex streams 0-1 and fragment cbufs: the first floats
        for (int i = 0; i < st.nattrib && i < 32; i++)
            if ((pr->vi->attr_mask >> i) & 1)
                LOG("[draw]   a%d: format %#x stream %u offset %u stride %u divisor %u\n", i, st.attrib[i] & 0xFF, (st.attrib[i] >> 8) & 0x1F,
                    st.attrib[i] >> 13, st.stream[(st.attrib[i] >> 8) & 0xF][0], st.stream[(st.attrib[i] >> 8) & 0xF][1]);
        if (getenv("EOWRECOMP_DEBUG_VERTS") && (indexed ? r->x[6] : r->x[4]) > 1 && st.vbuf[0].addr) {  // the whole first stream, in hexadecimal
            const uint32_t *w = (const uint32_t *)(uintptr_t)st.vbuf[0].addr;
            for (uint64_t k = 0; k < st.vbuf[0].size / 4 && k < 512; k += 8) {
                LOG("[draw]   v%03llx:", (unsigned long long)k * 4);
                for (int q = 0; q < 8; q++) LOG(" %08x", w[k + q]);
                LOG("\n");
            }
        }
        for (int s = 0; s < 2; s++) {
            if (!st.vbuf[s].addr) continue;
            const float *v = (const float *)(uintptr_t)st.vbuf[s].addr;
            LOG("[draw]   vbuf%d %llx size %llu:", s, (unsigned long long)st.vbuf[s].addr, (unsigned long long)st.vbuf[s].size);
            for (int k = 0; k < 16; k++) LOG(" %.4g", v[k]);
            LOG("\n");
        }
        for (int c = 0; c < 18; c++) {
            if (!((pr->fi->cbuf_mask >> c) & 1) || !st.ubuf[1][c].addr) continue;
            const float *u = (const float *)(uintptr_t)st.ubuf[1][c].addr;
            LOG("[draw]   fcb%d %llx size %u:", c, (unsigned long long)st.ubuf[1][c].addr, (unsigned)st.ubuf[1][c].size);
            for (int k = 0; k < 96 && k * 4 < (int)st.ubuf[1][c].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
        for (int c = 3; c < 18; c++) {  // (vertex: cN is the buffer N - 3)
            if (!((pr->vi->cbuf_mask >> c) & 1) || !st.ubuf[0][c - 3].addr) continue;
            const float *u = (const float *)(uintptr_t)st.ubuf[0][c - 3].addr;
            LOG("[draw]   vcb%d %llx size %u:", c, (unsigned long long)st.ubuf[0][c - 3].addr, (unsigned)st.ubuf[0][c - 3].size);
            for (int k = 0; k < (getenv("EOWRECOMP_DEBUG_VERTS") && (indexed ? r->x[6] : r->x[4]) > 1 ? 12288 : 96) && k * 4 < (int)st.ubuf[0][c - 3].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
        for (int c = 0; c < 18; c++) {
            if (((pr->fi->cbuf_mask >> c) & 1) || !st.ubuf[1][c].addr) continue;
            const float *u = (const float *)(uintptr_t)st.ubuf[1][c].addr;
            LOG("[draw]   ubuf%d %llx size %u:", c, (unsigned long long)st.ubuf[1][c].addr, (unsigned)st.ubuf[1][c].size);
            for (int k = 0; k < 96 && k * 4 < (int)st.ubuf[1][c].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
        for (int c = 0; c < 16; c++) {
            if (!st.sbuf[1][c].addr) continue;
            const float *u = (const float *)(uintptr_t)st.sbuf[1][c].addr;
            LOG("[draw]   fsb%d %llx size %u:", c, (unsigned long long)st.sbuf[1][c].addr, (unsigned)st.sbuf[1][c].size);
            for (int k = 0; k < 40 && k * 4 < (int)st.sbuf[1][c].size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
    }
    for (int i = 0; i < pr->vi->ntex && i < 64; i++) {
        NvnTexture *t = shader_texture_object(0, &pr->vi->tex[i]);
        if (!t) LOG("[draw]   vtex%d: none\n", i);
        else LOG("[draw]   vtex%d: %p %ux%u f%#x lv %u\n", i, (void *)t, t->width, t->height, t->format, t->levels);
    }
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {  // fragment textures: guest size / format, allocation, scale
        NvnTexture *t = shader_texture_object(1, &pr->fi->tex[i]);
        const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
        if (!t) { LOG("[draw]   tex%d: none\n", i); continue; }
        LOG("[draw]   tex%d: %p %ux%u f%#x lv %u -> %ux%u scale %.4f %.4f%s\n", i, (void *)t, t->width, t->height, t->format,
            b ? b->levels : 0, b ? b->width : 0, b ? b->height : 0, b ? b->sx : 0, b ? b->sy : 0, b && b->scalable ? " scalable" : "");
    }
}

// ================================================================== texture copies
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; } TexRefRec;

static void copy_region_dims(NvnTexture *t, const TexRefRec *ref, const FormatInfo **fi, int32_t rg[6], int *level,
                             uint64_t *row, uint64_t *img) {
    *fi = nvn_format_info(t->format);
    memcpy(rg, ref->region, sizeof ref->region);
    if (!rg[3]) rg[3] = (int32_t)t->width;
    if (!rg[4]) rg[4] = (int32_t)t->height;
    if (!rg[5]) rg[5] = 1;
    *level = ref->has_view && (ref->view.setmask & 1) ? ref->view.base_level : 0;
    uint32_t wb = ((uint32_t)rg[3] + (*fi)->bw - 1) / (*fi)->bw, hb = ((uint32_t)rg[4] + (*fi)->bh - 1) / (*fi)->bh;
    *row = st.copy_row_stride ? st.copy_row_stride : (uint64_t)wb * (*fi)->bpb;
    *img = st.copy_image_stride ? st.copy_image_stride : *row * hb;
}

static void copy_buffer_to_texture(uint64_t src, const TexRefRec *dst) {
    snap_reason = "buf2tex"; snapshots_invalidate(NULL);
    NvnTexture *t = (NvnTexture *)(uintptr_t)dst->tex;
    if (!t || !src) return;
    alias_before_write(t, 0, "upload");
    vk_end_pass();
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, dst, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb) return;
    TexBackend *b = vk_tex(t, false);  // prior CPU contents uploaded first
    renderer_mark_gpu_owned(t);
    if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) return;
    if (b->astc_bw) {  // (blocks would need the CPU decode: not seen in the game yet)
        static int nlog;
        if (nlog++ < 5) LOG("[vk] buffer -> ASTC texture copy skipped (%ux%u)\n", t->width, t->height);
        return;
    }
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t hb = ((uint32_t)rg[4] + fi->bh - 1) / fi->bh, wb = ((uint32_t)rg[3] + fi->bw - 1) / fi->bw;
    uint32_t out_bpb = fi->bpb == 3 ? 4 : fi->bpb;
    uint32_t nz = (uint32_t)rg[5];
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    uint64_t out_row = (uint64_t)wb * out_bpb;
    VkSpan s = vk_transient(out_row * hb * nz, 16);
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++) {
            const uint8_t *sr = (const uint8_t *)(uintptr_t)(src + (uint64_t)z * img + (uint64_t)y * row);
            uint8_t *dr = (uint8_t *)s.ptr + ((uint64_t)z * hb + y) * out_row;
            if (out_bpb == fi->bpb) memcpy(dr, sr, out_row);
            else for (uint32_t x = 0; x < wb; x++) { memcpy(dr + x * 4, sr + x * 3, 3); dr[x * 4 + 3] = 255; }
        }
    VkBufferImageCopy c = {.bufferOffset = s.off, .bufferRowLength = wb * fi->bw, .bufferImageHeight = hb * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
}

static void copy_texture_to_buffer(const TexRefRec *src, uint64_t dst) {
    NvnTexture *t = (NvnTexture *)(uintptr_t)src->tex;
    if (!t || !dst || dst < ALIAS_BASE) return;  // (any guest memory: pools live in the alias region too)
    t = alias_read(t);
    vk_end_pass();
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, src, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb || fi->bpb == 3 || row % fi->bpb) return;
    TexBackend *b = vk_tex(t, false);
    float tsx, tsy;
    renderer_texture_scale(t, &tsx, &tsy);
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImage srcimg = b->image;
    VmaAllocation small_mem = NULL;
    if ((tsx != 1 || tsy != 1) && level == 0 && !renderer_format_is_depth(t->format)) {
        // the CPU expects guest-sized texels: filter the scaled allocation down first
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = b->format,
                                .extent = {t->width, t->height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK_MEM(vmaCreateImage(g_vk.vma, &ci, &ai, &srcimg, &small_mem, NULL));
        vk_image_init_layout(cb, srcimg, VK_IMAGE_ASPECT_COLOR_BIT);
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)b->width, (int32_t)b->height, 1}},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)t->width, (int32_t)t->height, 1}}};
        vkCmdBlitImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, srcimg, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        vk_full_barrier(cb);
    }
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t nz = (uint32_t)rg[5];
    uint64_t total = img * nz;
    static int sync_rb = -1;  // EOWRECOMP_VK_READBACK=sync: every copy waits for the GPU, as before (test)
    if (sync_rb < 0) { const char *e = getenv("EOWRECOMP_VK_READBACK"); sync_rb = e && !strcmp(e, "sync"); }
    VkSpan out = sync_rb || small_mem ? (VkSpan){VK_NULL_HANDLE, 0, NULL} : rb_span(dst, total);
    bool later = out.buf != VK_NULL_HANDLE;
    if (!later) out = vk_readback(total);
    VkBufferImageCopy c = {.bufferOffset = out.off, .bufferRowLength = (uint32_t)(row / fi->bpb) * fi->bw,
                           .bufferImageHeight = (uint32_t)(img / row) * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    vkCmdCopyImageToBuffer(cb, srcimg, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    VkMemoryBarrier2 hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo hd = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &hb};
    vkCmdPipelineBarrier2(cb, &hd);
    {
        static int log = -1, nl;
        if (log < 0) log = getenv("EOWRECOMP_LOG_READBACK") != NULL;
        if (log && nl++ % 30 == 0) LOG("[readback] %ux%u f%#x level %d at %d,%d %dx%d -> %llx%s\n", t->width, t->height, t->format, level, rg[0], rg[1], rg[3], rg[4], (unsigned long long)dst, later ? "" : " (waits)");
    }
    if (later) return;
    wait_why = "texture -> buffer readback";
    renderer_flush();  // the CPU may read the result right after the fence
    memcpy((void *)(uintptr_t)dst, out.ptr, total);
    if (small_mem) vmaDestroyImage(g_vk.vma, srcimg, small_mem);
}

static void copy_texture(const TexRefRec *src, const TexRefRec *dst, uint64_t flags) {
    snap_reason = "tex2tex"; snapshots_invalidate(NULL);
    NvnTexture *st_ = (NvnTexture *)(uintptr_t)src->tex, *dt = (NvnTexture *)(uintptr_t)dst->tex;
    if (!st_ || !dt) return;
    vk_end_pass();
    if (dl_on == 2) renderer_flush();  // (EOWRECOMP_VK_DEVLOST_TRACE=2: each copy its own submission, waited on)
    gp_mark(vk_cmd(), "copy texture %ux%u -> %ux%u", st_->width, st_->height, dt->width, dt->height);
    dl_note("copy texture %ux%u f%#x -> %ux%u f%#x (%p -> %p)", st_->width, st_->height, st_->format, dt->width, dt->height,
            dt->format, (void *)st_, (void *)dt);
    TexBackend *s = vk_tex(st_, false), *d = vk_tex(dt, true);
    renderer_mark_gpu_owned(dt);
    if (renderer_texture_presented(dt) && st_->width == dt->width && st_->height == dt->height) renderer_texture_mark_presented(st_);
    renderer_texture_first_write(dt);
    renderer_texture_level_fresh(dt);
    const int32_t *sr = src->region, *dr = dst->region;
    float ssx, ssy, dsx, dsy;
    renderer_texture_scale(st_, &ssx, &ssy);
    renderer_texture_scale(dt, &dsx, &dsy);
    int sx0 = (int)lroundf(sr[0] * ssx), sy0 = (int)lroundf(sr[1] * ssy);
    int dx0 = (int)lroundf(dr[0] * dsx), dy0 = (int)lroundf(dr[1] * dsy);
    int sw = sr[3] ? (int)lroundf(sr[3] * ssx) : (int)s->width, sh = sr[4] ? (int)lroundf(sr[4] * ssy) : (int)s->height;
    int dw = dr[3] ? (int)lroundf(dr[3] * dsx) : (int)d->width, dh = dr[4] ? (int)lroundf(dr[4] * dsy) : (int)d->height;
    uint32_t slv = src->has_view && (src->view.setmask & 1) ? src->view.base_level : 0;
    uint32_t dlv = dst->has_view && (dst->view.setmask & 1) ? dst->view.base_level : 0;
    uint32_t sly = src->has_view && (src->view.setmask & 2) ? src->view.min_layer : 0;
    uint32_t dly = dst->has_view && (dst->view.setmask & 2) ? dst->view.min_layer : 0;
    if (slv >= s->levels || dlv >= d->levels || sly >= s->layers || dly >= d->layers) return;
    {   // whole-image regions are the level's extent, and every region stays inside its level: scaled allocations
        // (internal resolution below 1x) round guest regions past the edge, and out-of-bounds copies / blits are
        // undefined in Vulkan (garbage that changed every frame on NVIDIA: flicker in the depth pyramid's users)
        int slw = (int)level_extent(s->width, slv), slh = (int)level_extent(s->height, slv);
        int dlw = (int)level_extent(d->width, dlv), dlh = (int)level_extent(d->height, dlv);
        if (!sr[3]) sw = slw - sx0;
        if (!sr[4]) sh = slh - sy0;
        if (!dr[3]) dw = dlw - dx0;
        if (!dr[4]) dh = dlh - dy0;
        if (sx0 + sw > slw) sw = slw - sx0;
        if (sy0 + sh > slh) sh = slh - sy0;
        if (dx0 + dw > dlw) dw = dlw - dx0;
        if (dy0 + dh > dlh) dh = dlh - dy0;
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    }
    if (g_debug_frame || ct_on())
        LOG("[copytex] %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] -> %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] phys (%d,%d %dx%d) -> (%d,%d %dx%d) flags %llx\n",
            (void *)st_, st_->width, st_->height, st_->format, slv, sr[0], sr[1], sr[3], sr[4], s->width, s->height, (void *)dt, dt->width,
            dt->height, dt->format, dlv, dr[0], dr[1], dr[3], dr[4], d->width, d->height, sx0, sy0, sw, sh, dx0, dy0, dw, dh,
            (unsigned long long)flags);
    if (copy_opt() && sx0 == 0 && sy0 == 0 && dx0 == 0 && dy0 == 0 && sw == (int)s->width && sh == (int)s->height && dw == (int)d->width &&
        dh == (int)d->height && slv == 0 && dlv == 0 && sly == 0 && dly == 0 && alias_make(st_, dt, s, d)) {
        if (ct_on()) LOG("[ct] alias made %p -> %p\n", (void *)st_, (void *)dt);
        return;
    }
    alias_before_write(dt, 0, "copy dst");
    if (naliases) s = alias_read(st_)->backend;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImageAspectFlags sa = s->aspect, da = d->aspect;
    if (s->samples > 1 && d->samples == 1 && sw == dw && sh == dh && s->format == d->format && !(sa & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        VkImageResolve rv = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                             .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
        vkCmdResolveImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
        return;
    }
    if (s->samples != d->samples) return;
    if (sw == dw && sh == dh && s->format == d->format) {
        VkImageCopy c = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                         .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
        vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        return;
    }
    // scaled / converting copy: the game builds its depth pyramid this way (nearest), colour copies filter if asked
    bool depth = (sa | da) & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (depth && s->format != d->format) return;
    VkImageBlit bl = {.srcSubresource = {depth ? (sa & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : sa) : sa, slv, sly, 1},
                      .srcOffsets = {{sx0, sy0, 0}, {sx0 + sw, sy0 + sh, 1}},
                      .dstSubresource = {depth ? (da & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : da) : da, dlv, dly, 1},
                      .dstOffsets = {{dx0, dy0, 0}, {dx0 + dw, dy0 + dh, 1}}};
    bool linear = (flags & 1) && !depth && !rt_kind(st_->format);
    dl_note("  blit %p lv%u/%u %ux%u (%d,%d %dx%d) -> %p lv%u/%u %ux%u (%d,%d %dx%d) %s", (void *)s->image, slv, s->levels, s->width,
            s->height, sx0, sy0, sw, sh, (void *)d->image, dlv, d->levels, d->width, d->height, dx0, dy0, dw, dh, linear ? "linear" : "nearest");
    vkCmdBlitImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

// ================================================================== present helpers (device.c)
static VkPipelineLayout present_layout;
static VkDescriptorSetLayout present_set_layout;

static VkPipeline present_pipeline(VkFormat fmt) {
    static struct { VkFormat f; VkPipeline p; } cache[4];
    for (int i = 0; i < 4; i++) if (cache[i].p && cache[i].f == fmt) return cache[i].p;
    if (!present_layout) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &present_set_layout));
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &present_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &present_layout));
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("present.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader("present.frag"), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = present_layout};
    VkPipeline p;
    VK_CHECK(vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p));
    for (int i = 0; i < 4; i++) if (!cache[i].p) { cache[i].f = fmt; cache[i].p = p; break; }
    return p;
}

// Scanout shows the bytes the game wrote: sRGB images are read through a UNORM view (no decode), like metal.m.
static VkImageView raw_view(TexBackend *b) {
    VkFormat f = b->format == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM
               : b->format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : b->format;
    static const VkComponentMapping id = {0};
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, f, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// ---- post passes (Video tab "Anti-aliasing" / "Upscaler"): SMAA 1x at the game image's size, then AMD FSR 1 (EASU
// upscale to the image's size in the window, RCAS sharpen) when it is smaller than its place in the window, as
// metal.m does with MetalFX. Each pass: a fullscreen triangle into an RGBA8 image (gamma-encoded, like the input);
// up to three inputs (bindings 0-2), sampled linear / clamp.
static VkPipelineLayout post_layout;
static VkDescriptorSetLayout post_set_layout;

static VkPipeline post_pipeline(const char *fs) {
    static struct { const char *fs; VkPipeline p; } cache[8];
    for (int i = 0; i < 8; i++) if (cache[i].p && cache[i].fs == fs) return cache[i].p;
    if (!post_layout) {
        VkDescriptorSetLayoutBinding b[3];
        for (uint32_t i = 0; i < 3; i++)
            b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b};
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &post_set_layout));
        VkPushConstantRange r = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &post_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &post_layout));
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("post.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fs), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = post_layout};
    VkPipeline p;
    VK_CHECK(vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p));
    for (int i = 0; i < 8; i++) if (!cache[i].p) { cache[i].fs = fs; cache[i].p = p; break; }
    return p;
}

// Post image `i` at w x h (RGBA8, kept until the size changes). 0, 1: SMAA edges / weights, 2: SMAA output,
// 3, 4: FSR EASU / RCAS.
static TexBackend *post_image(int i, uint32_t w, uint32_t h) {
    static TexBackend img[5];
    TexBackend *d = &img[i];
    if (d->image && (d->width != w || d->height != h)) {
        vk_views_forget(d);
        vk_defer_image(d->image, d->mem);
        d->image = VK_NULL_HANDLE;
        d->mem = VK_NULL_HANDLE;
    }
    if (!d->image) {
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK_MEM(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        d->format = VK_FORMAT_R8G8B8A8_UNORM; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

static VkImageView post_view(TexBackend *d) {
    static const VkComponentMapping id = {0};
    return vk_image_view(d, VK_IMAGE_VIEW_TYPE_2D, d->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// SMAA's lookup textures (runtime/nvn/smaa_data.c): 0 = area (160 x 560 R8G8), 1 = search (64 x 16 R8), uploaded once.
static VkImageView smaa_lut(int i) {
    static TexBackend t[2];
    TexBackend *d = &t[i];
    if (!d->image) {
        extern const unsigned char *smaa_area_tex(void);
        extern const unsigned char *smaa_search_tex(void);
        uint32_t w = i ? 64 : 160, h = i ? 16 : 560, bpp = i ? 1 : 2;
        VkFormat f = i ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM;
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK_MEM(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        VkCommandBuffer cb = vk_cmd();
        vk_image_init_layout(cb, d->image, d->aspect);
        VkSpan s = vk_transient_copy(i ? smaa_search_tex() : smaa_area_tex(), (uint64_t)w * h * bpp, 16);
        VkBufferImageCopy c = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyBufferToImage(cb, s.buf, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    return post_view(d);
}

// One post pass (outside the window image's rendering): srcs (bindings 0..n-1) -> dst, fragment shader `fs`.
// clear: start from zero (SMAA's edge pass only writes edge pixels; its weights / output read them).
static void post_pass(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n, TexBackend *dst, const float pc[8],
                      bool clear) {
    VkPipeline pipe = post_pipeline(fs);  // (before the rendering begins: created inside it, the NVIDIA driver crashed)
    vk_full_barrier(cb);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = post_view(dst),
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {dst->width, dst->height}},
                          .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    VkDescriptorSet ds = vk_alloc_set(post_set_layout);
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet w[3];
    for (int i = 0; i < n; i++) {
        ii[i] = (VkDescriptorImageInfo){vk_default_sampler(true), srcs[i], VK_IMAGE_LAYOUT_GENERAL};
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = (uint32_t)i,
                                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &ii[i]};
    }
    vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)dst->width, (float)dst->height, 0, 1};
    VkRect2D sc = {{0, 0}, {dst->width, dst->height}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdPushConstants(cb, post_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
}

// The view the present samples: the game image, or its anti-aliased / upscaled version. ow x oh: the whole image's
// size in the window (its crop is drawn into the viewport).
static VkImageView post_process(VkCommandBuffer cb, TexBackend *b, double ow_d, double oh_d) {
    VkImageView v = raw_view(b);
    bool smaa = g_settings.antialias == AA_SMAA;
    uint32_t ow = (uint32_t)lround(ow_d), oh = (uint32_t)lround(oh_d);
    if (ow > 16384) ow = 16384;
    if (oh > 16384) oh = 16384;
    bool fsr = g_settings.upscaler == UPSCALE_FSR1 && (ow > b->width + 1 || oh > b->height + 1);  // (an upscale only)
    if (!smaa && !fsr) return v;
    extern void vk_frame_suspend(void);
    extern void vk_frame_resume(void);
    vk_frame_suspend();
    if (smaa) {  // SMAA 1x: luma edges -> blending weights -> neighbourhood blending
        float w = (float)b->width, h = (float)b->height;
        float m[8] = {1.0f / w, 1.0f / h, w, h};
        TexBackend *edges = post_image(0, b->width, b->height), *weights = post_image(1, b->width, b->height);
        TexBackend *out = post_image(2, b->width, b->height);
        VkImageView in[3] = {v};
        post_pass(cb, "smaa_edge.frag", in, 1, edges, m, true);
        VkImageView wi[3] = {post_view(edges), smaa_lut(0), smaa_lut(1)};
        post_pass(cb, "smaa_weight.frag", wi, 3, weights, m, true);
        VkImageView bi[3] = {v, post_view(weights)};
        post_pass(cb, "smaa_blend.frag", bi, 2, out, m, false);
        v = post_view(out);
    }
    if (fsr) {
        float iw = (float)b->width, ih = (float)b->height;
        TexBackend *e = post_image(3, ow, oh), *r = post_image(4, ow, oh);
        float pe[8] = {iw / ow, ih / oh, 0.5f * iw / ow - 0.5f, 0.5f * ih / oh - 0.5f, iw, ih};
        VkImageView ei[3] = {v};
        post_pass(cb, "easu.frag", ei, 1, e, pe, false);
        float pr[8] = {exp2f(-0.2f), 0, 0, 0, (float)ow, (float)oh};  // (sharpness 0.2 stops: AMD's default)
        VkImageView ri_[3] = {post_view(e)};
        post_pass(cb, "rcas.frag", ri_, 1, r, pr, false);
        v = post_view(r);
    }
    vk_full_barrier(cb);
    vk_frame_resume();
    {
        static uint32_t piw, pih, pow_, poh;
        static int psm = -1, pfs = -1;
        if (b->width != piw || b->height != pih || ow != pow_ || oh != poh || smaa != psm || fsr != pfs)
            LOG("[post] %ux%u%s%s -> %ux%u\n", b->width, b->height, smaa ? " smaa" : "", fsr ? " fsr1" : "", ow, oh);
        piw = b->width; pih = b->height; pow_ = ow; poh = oh; psm = smaa; pfs = fsr;
    }
    return v;
}

// Inside the window image's rendering (device.c vk_frame_begin): the game image into (vx, vy, vw, vh).
void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]) {
    if (!b || !b->image || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) return;
    VkImageView src = post_process(cb, b, pv[6] > 0 ? vw / pv[6] : vw, pv[7] > 0 ? vh / pv[7] : vh);
    VkPipeline p = present_pipeline(g_vk.sc_format);
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(true), src, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    // (pre-rotated swapchain: the rectangle in the image's own coordinates, the triangle turned in the shader)
    VkRect2D r = vk_sc_rect((int)lroundf(vx), (int)lroundf(vy), (int)lroundf(vw), (int)lroundf(vh));
    VkViewport vp = {(float)r.offset.x, (float)r.offset.y, (float)r.extent.width, (float)r.extent.height, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp);
    float pq[8];
    memcpy(pq, pv, sizeof pq);
    pq[1] = (float)g_vk.sc_quarter;
    vkCmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pq);
    vkCmdDraw(cb, 3, 1, 0, 0);
    VkViewport full = {0, 0, (float)g_vk.sc_phys.width, (float)g_vk.sc_phys.height, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &full);
}

// Screenshot of a game texture (presented crop applied to build/frame_* shots), via the present shader into RGBA8.
void renderer_save_texture_tex(TexBackend *b, const char *path) {
    if (!b || !b->image || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) return;
    extern const float *vk_shot_crop(void);
    float crop[4] = {0, 0, 1, 1};
    if (strstr(path, "frame_")) memcpy(crop, vk_shot_crop(), sizeof crop);
    uint32_t w = (uint32_t)(b->width * crop[2]), h = (uint32_t)(b->height * crop[3]);
    if (!w || !h) return;
    vk_end_pass();
    VkImage img;
    VmaAllocation mem;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK_MEM(vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL));
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    vk_image_init_layout(cb, img, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView tv;
    VK_CHECK(vkCreateImageView(g_vk.dev, &vci, NULL, &tv));
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = tv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    VkPipeline p = present_pipeline(VK_FORMAT_R8G8B8A8_UNORM);
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(true), raw_view(b), VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    float pv[8] = {renderer_origin_lower_left() && !strstr(path, "window") ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
    vkCmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pv);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    vk_full_barrier(cb);
    VkSpan out = vk_readback((uint64_t)w * h * 4);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    {   // live SHOT (EOWRECOMP_LIVE): box-downscale before the PNG (640x360 for the outer driver)
        extern volatile int g_live_shot_scale[2];
        int sw = g_live_shot_scale[0], sh = g_live_shot_scale[1];
        if (sw > 0 && sh > 0 && w > (uint32_t)sw && h > (uint32_t)sh) {
            uint8_t *d = malloc((size_t)sw * sh * 4);
            if (d) {
                for (int y = 0; y < sh; y++)
                    for (int x = 0; x < sw; x++) {
                        uint32_t x0 = (uint32_t)x * w / sw, x1 = (uint32_t)(x + 1) * w / sw;
                        uint32_t y0 = (uint32_t)y * h / sh, y1 = (uint32_t)(y + 1) * h / sh;
                        uint32_t r = 0, g = 0, bl = 0, a = 0, n = 0;
                        for (uint32_t yy = y0; yy < y1; yy++)
                            for (uint32_t xx = x0; xx < x1; xx++) {
                                const uint8_t *s = out.ptr + ((size_t)yy * w + xx) * 4;
                                r += s[0], g += s[1], bl += s[2], a += s[3], n++;
                            }
                        uint8_t *o = d + ((size_t)y * sw + x) * 4;
                        o[0] = (uint8_t)(r / n), o[1] = (uint8_t)(g / n), o[2] = (uint8_t)(bl / n), o[3] = (uint8_t)(a / n);
                    }
                vk_save_png(path, d, sw, sh);
                free(d);
                vkDestroyImageView(g_vk.dev, tv, NULL);
                vmaDestroyImage(g_vk.vma, img, mem);
                return;
            }
        }
    }
    vk_save_png(path, out.ptr, w, h);
    vkDestroyImageView(g_vk.dev, tv, NULL);
    vmaDestroyImage(g_vk.vma, img, mem);
}

// ================================================================== executor (renderer.m exec_list)
static void exec_list(uint64_t handle, int depth) {
    // (the shadow this list lives in is in use: the sweep must leave it alone. False: it is already gone - a list
    // sent after the sweep freed its shadow - and walking it would read freed memory)
    if (!nvn_cmdbuf_touch(handle)) return;
    uint64_t p = handle;
    for (int guard = 0; guard < 10000000; guard++) {
        CmdRec *r = (CmdRec *)(uintptr_t)p;
        void *x = r->extra;
        if (r->op < CMD_COUNT) op_counts[r->op]++;
        uint64_t op_t0 = prof ? SDL_GetTicksNS() : 0;
        switch (r->op) {
        case CMD_END: return;
        case CMD_JUMP:
            p = r->x[0];
            if (!nvn_cmdbuf_touch(p)) return;  // (another chunk's shadow: also in use, and maybe gone)
            continue;
        case CMD_CALL: {
            const uint64_t *h = x;
            for (uint64_t i = 0; i < r->x[0] && depth < 8; i++) exec_list(h[i], depth + 1);
            break;
        }
        case CMD_BIND_PROGRAM: st.program = (NvnProgram *)(uintptr_t)r->x[0]; break;
        case CMD_BIND_BLEND: { uint8_t *b = x; memcpy(st.blend[b[0] & 7], b, 8); break; }
        case CMD_BIND_CHANNEL_MASK: memcpy(&st.channel_mask, x, 4); break;
        case CMD_BIND_COLOR: memcpy(st.color_state, x, 4); break;
        case CMD_BIND_DEPTH_STENCIL: memcpy(st.ds, x, 8); break;
        case CMD_BIND_MULTISAMPLE: memcpy(st.ms, x, 0x18); break;
        case CMD_BIND_POLYGON: memcpy(st.poly, x, 4); break;
        case CMD_BIND_VERTEX_ATTRIB:
            st.nattrib = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            memcpy(st.attrib, x, st.nattrib * 4);
            break;
        case CMD_BIND_VERTEX_STREAM:
            st.nstream = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            memcpy(st.stream, x, st.nstream * 8);
            break;
        case CMD_BIND_VERTEX_BUFFERS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(&st.vbuf[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_UNIFORM_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 18 && r->x[0] < 6; i++)
                memcpy(&st.ubuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_STORAGE_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 16 && r->x[0] < 6; i++)
                memcpy(&st.sbuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_TEXTURES:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 32 && r->x[0] < 6; i++)
                memcpy(&st.tex[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_BIND_IMAGES:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 8 && r->x[0] < 6; i++)
                memcpy(&st.img[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            // Probe (limited sample): the kernel's SUST reads the handle from c[2][0x120+8i] and we
            // resolve it by st.img[stage][i]; if the game never binds images in the compute stage
            // (5), the handle falls to the dummy and the compute movie is not seen.
            static int n_imgbind;
            if (n_imgbind++ < 30) LOG("[img-bind] stage %llu first %llu n %llu h0 %#llx\n",
                                      (unsigned long long)r->x[0], (unsigned long long)r->x[1],
                                      (unsigned long long)r->x[2], (unsigned long long)(x ? *(const uint64_t *)x : 0));
            break;
        case CMD_SET_TEXTURE_POOL: st.tpool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_SAMPLER_POOL: st.spool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_RENDER_TARGETS: {
            const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth;
                           NvnTextureView dview; uint8_t has_dview; } *rt = x;
            RtState prev = st.rt;  // the same targets again: keep the pass (a restart = full barrier + reload)
            memset(&st.rt, 0, sizeof st.rt);
            st.rt.ncolor = (int)r->x[0] > 8 ? 8 : (int)r->x[0];
            for (int i = 0; i < st.rt.ncolor; i++) {
                st.rt.color[i] = (NvnTexture *)(uintptr_t)rt->tex[i];
                st.rt.cview[i] = rt->views[i];
                st.rt.has_cview[i] = rt->has_view[i];
            }
            st.rt.depth = (NvnTexture *)(uintptr_t)rt->depth;
            st.rt.dview = rt->dview;
            st.rt.has_dview = rt->has_dview;
            static int always = -1;
            if (always < 0) always = getenv("EOWRECOMP_VK_PASS_RESTART") != NULL;
            if (always || memcmp(&prev, &st.rt, sizeof prev)) st.rt_dirty = true;
            break;
        }
        case CMD_SET_VIEWPORTS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.viewport[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_SCISSORS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.scissor[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_DEPTH_RANGES:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.depth_range[r->x[0] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_SET_BLEND_COLOR: memcpy(st.blend_color, x, 16); break;
        case CMD_SET_STENCIL: {
            int face = (int)r->x[0];
            for (int f = 0; f < 2; f++) {
                if (!(face & (1 << f))) continue;
                if (r->x[6] == 0) st.stencil_ref[f] = (uint32_t)r->x[1];
                else if (r->x[6] == 1) st.stencil_mask[f] = (uint32_t)r->x[1];
                else st.stencil_vmask[f] = (uint32_t)r->x[1];
            }
            break;
        }
        case CMD_SET_POLYGON_OFFSET: memcpy(st.poly_offset, r->f, sizeof st.poly_offset); break;
        case CMD_SET_DEPTH_CLAMP: {
            st.depth_clamp = r->x[0] & 1;
            static uint64_t nclamp[2];
            if (nclamp[st.depth_clamp]++ == 0) LOG("[vk] SetDepthClamp(%d) first use\n", st.depth_clamp);
            break;
        }
        case CMD_SET_RASTERIZER_DISCARD: {
            static uint64_t nrd[2];
            if (nrd[r->x[0] & 1]++ == 0) LOG("[vk] SetRasterizerDiscard(%d) first use\n", (int)(r->x[0] & 1));
            break;
        }
        case CMD_SET_ALPHA_REF: case CMD_SET_DEPTH_BOUNDS: case CMD_SET_LINE_WIDTH: case CMD_SET_POINT_SIZE:
        case CMD_SET_SAMPLE_MASK: case CMD_SET_RENDER_ENABLE: {  // not implemented: log the distinct values used
            static struct { int op; uint64_t x; float f, g; } seen[64];
            static int nseen;
            int q = 0;
            while (q < nseen && !(seen[q].op == (int)r->op && seen[q].x == r->x[0] && seen[q].f == r->f[0] && seen[q].g == r->f[1])) q++;
            if (q == nseen && nseen < 64) {
                seen[nseen].op = (int)r->op; seen[nseen].x = r->x[0]; seen[nseen].f = r->f[0]; seen[nseen++].g = r->f[1];
                LOG("[vk] state not implemented: op %d (alpha ref %d, depth bounds %d, line %d, point %d, sample mask %d, render enable %d) x0 %#llx f %g %g\n",
                    (int)r->op, CMD_SET_ALPHA_REF, CMD_SET_DEPTH_BOUNDS, CMD_SET_LINE_WIDTH, CMD_SET_POINT_SIZE, CMD_SET_SAMPLE_MASK,
                    CMD_SET_RENDER_ENABLE, (unsigned long long)r->x[0], r->f[0], r->f[1]);
            }
            break;
        }
        case CMD_SET_PRIMITIVE_RESTART: st.prim_restart = r->x[0] != 0; st.restart_index = (uint32_t)r->x[1]; break;
        case CMD_SET_COPY_STRIDES: st.copy_row_stride = r->x[0]; st.copy_image_stride = r->x[1]; break;
        case CMD_CLEAR_COLOR: {
            snap_reason = "clear-color"; snapshots_invalidate(NULL);
            int index = (int)r->x[0];
            if (getenv("EOWRECOMP_LOG_CLEARS") && index < st.rt.ncolor && st.rt.color[index])
                LOG("[cclear] frame %llu idx %d %ux%u f%#x mask %#x\n", (unsigned long long)renderer_present_count(), index,
                    st.rt.color[index]->width, st.rt.color[index]->height, st.rt.color[index]->format, (uint32_t)r->x[2]);
            if (ct_on() && index < st.rt.ncolor && st.rt.color[index])
                LOG("[ct] clear-color %p mask %#x sc %d %d %d %d\n", (void *)st.rt.color[index], (uint32_t)r->x[2], st.scissor[0][0], st.scissor[0][1],
                    st.scissor[0][2], st.scissor[0][3]);
            if (index < st.rt.ncolor && st.rt.color[index]) alias_before_write(st.rt.color[index], 0, "clear");
            if (index < st.rt.ncolor && st.rt.color[index]) clear(index, (int)r->x[5], x, (uint32_t)r->x[2], false, 0, false, 0, 0);
            break;
        }
        case CMD_CLEAR_TEXTURE: {
            // ClearTexture(cmd, texture, view, region, color, mask): a render-target clear of the texture alone (renderer.m)
            const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } *ct = x;
            NvnTexture *t = (NvnTexture *)(uintptr_t)ct->tex;
            if (!t) break;
            snap_reason = "clear-texture"; snapshots_invalidate(NULL);
            alias_before_write(t, 0, "clear");
            RtState saved = st.rt;
            int32_t sc[4];
            memcpy(sc, st.scissor[0], sizeof sc);
            vk_end_pass();
            memset(&st.rt, 0, sizeof st.rt);
            st.rt.ncolor = 1;
            st.rt.color[0] = t;
            if (ct->has_view) { st.rt.cview[0] = ct->view; st.rt.has_cview[0] = 1; }
            st.rt_dirty = true;
            const int32_t *rg = ct->region;
            if (rg[3] > 0 && rg[4] > 0) { st.scissor[0][0] = rg[0]; st.scissor[0][1] = rg[1]; st.scissor[0][2] = rg[3]; st.scissor[0][3] = rg[4]; }
            else { st.scissor[0][0] = st.scissor[0][1] = 0; st.scissor[0][2] = st.scissor[0][3] = 16384; }
            clear(0, (int)r->x[6], ct->color, (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 0xF, false, 0, false, 0, 0);
            vk_end_pass();
            st.rt = saved;
            memcpy(st.scissor[0], sc, sizeof sc);
            st.rt_dirty = true;
            break;
        }
        case CMD_CLEAR_DEPTH_STENCIL:
            snap_reason = "clear-depth"; snapshots_invalidate(NULL);
            if (ct_on() && st.rt.depth)
                LOG("[ct] clear-depth %p d%d s%d sc %d %d %d %d\n", (void *)st.rt.depth, r->x[0] != 0, r->x[2] != 0, st.scissor[0][0],
                    st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
            if (st.rt.depth && naliases) {  // (copy aliases: which aspects of the depth target this clear replaces whole)
                NvnTexture *d = st.rt.depth;
                bool whole = st.scissor[0][0] <= 0 && st.scissor[0][1] <= 0 && (int64_t)st.scissor[0][0] + st.scissor[0][2] >= (int64_t)d->width &&
                             (int64_t)st.scissor[0][1] + st.scissor[0][3] >= (int64_t)d->height &&
                             !(st.rt.has_dview && (((st.rt.dview.setmask & 1) && st.rt.dview.base_level) ||
                                                   ((st.rt.dview.setmask & 2) && st.rt.dview.min_layer)));
                for (int i = 0; i < st.rt.ncolor; i++)  // (the clear covers the smallest attachment only)
                    if (st.rt.color[i] && (st.rt.color[i]->width < d->width || st.rt.color[i]->height < d->height)) whole = false;
                VkImageAspectFlags full = 0;
                if (whole && r->x[0] != 0) full |= VK_IMAGE_ASPECT_DEPTH_BIT;
                if (whole && renderer_format_has_stencil(d->format) && (r->x[2] & 0xFF) == 0xFF) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (!renderer_format_has_stencil(d->format)) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (ct_on())
                    LOG("[ct] alias clear %p full %#x (whole %d, x0 %llu x1 %#llx x2 %#llx, dview %d/%#x, ncolor %d)\n", (void *)d, full, whole,
                        (unsigned long long)r->x[0], (unsigned long long)r->x[1], (unsigned long long)r->x[2], st.rt.has_dview,
                        st.rt.dview.setmask, st.rt.ncolor);
                alias_before_write(d, full, "clear");
            }
            if (st.rt.depth) {
                bool has_stencil = renderer_format_has_stencil(st.rt.depth->format);
                clear(-1, 0, NULL, 0, r->x[0] != 0, r->f[0], has_stencil && r->x[2] != 0, (uint32_t)r->x[1], (uint32_t)r->x[2]);
            }
            break;
        case CMD_DISPATCH: dispatch_compute((uint32_t)r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2]); break;
        case CMD_DRAW_ARRAYS: draw(r, false); break;
        case CMD_DRAW_ELEMENTS: draw(r, true); break;
        case CMD_UPDATE_UNIFORM_BUFFER:
            memcpy((void *)(uintptr_t)(r->x[0] + r->x[2]), x, r->x[3]);
            guest_copy_flush();  // (cbuf copies shared within the submission are stale now)
            break;
        case CMD_FENCE_SYNC: {
            static int fence_flush = -1;
            if (fence_flush < 0) fence_flush = getenv("EOWRECOMP_FENCE_FLUSH") ? 1 : 0;
            if (fence_flush) renderer_flush();
            extern void nvn_sync_set_seq(uint64_t guest, uint64_t seq);
            if (r->x[1]) nvn_sync_set_seq(r->x[1], renderer_fence_seq());
            break;
        }
        case CMD_REPORT_COUNTER: {
            // The game times its GPU work with these (two per frame) and drops to 30 fps when that looks slow: the
            // host clock now, replaced by the GPU's time at this point once the submission is done (cq_resolve).
            uint64_t *out = (uint64_t *)(uintptr_t)r->x[1];
            uint32_t type = (uint32_t)r->x[0];
            static uint32_t seen;
            if (type < 32 && !(seen & (1u << type))) { seen |= 1u << type; LOG("[nvn] ReportCounter type %u\n", type); }
            if (type == 1) {  // samples passed (the timestamp of the pair is not read by the game)
                if (out) occl_report(out);
                break;
            }
            int mode = vk_counter_mode();
            static uint64_t frame_seen = ~0ull, frame_ts;
            extern uint64_t vk_frame_counter(void);
            if (mode == 1 && vk_frame_counter() != frame_seen) { frame_seen = vk_frame_counter(); frame_ts = ns_to_gpu_ticks(plat_now_ns()); }
            if (!out) break;
            out[0] = 0;
            out[1] = mode == 1 ? frame_ts : mode == 3 ? SDL_GetTicksNS() : ns_to_gpu_ticks(plat_now_ns());  // (3 legacy: ns, the old bug)
            static uint64_t *prev_out;  // (frame pacing: the pair's start)
            if (mode == 0 || mode == 2) out[1] = pace_end_counter(prev_out, out, out[1]);
            prev_out = out;
            {   // (test) EOWRECOMP_TEST_COUNTER_DELAY_MS=<ms>: stall the host after a frame's first counter - a slow CPU
                static double delay = -1;
                static uint64_t delayed_frame = ~0ull;
                if (delay < 0) delay = getenv("EOWRECOMP_TEST_COUNTER_DELAY_MS") ? atof(getenv("EOWRECOMP_TEST_COUNTER_DELAY_MS")) : 0;
                if (delay > 0 && vk_frame_counter() != delayed_frame) {
                    delayed_frame = vk_frame_counter();
                    SDL_DelayPrecise((Uint64)(delay * 1e6));
                }
            }
            if (mode == 2 && type == 0) {  // (type 0: timestamp)
                VkCommandBuffer cb = vk_cmd();  // (first: may begin the buffer, which resets the slot's queries)
                CounterQ *q = &cq[cur_sub];
                pthread_mutex_lock(&cq_lock);
                if (q->pool && q->n < CQ_MAX) {
                    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q->pool, q->n);
                    q->out[q->n++] = out;
                }
                pthread_mutex_unlock(&cq_lock);
            }
            break;
        }
        case CMD_RESET_COUNTER: if (r->x[0] == 1) occl_reset(); break;
        case CMD_COPY_TEXTURE_TO_TEXTURE: { const TexRefRec *t = x; copy_texture(&t[0], &t[1], r->x[6]); break; }
        case CMD_DOWNSAMPLE: { const TexRefRec *t = x; copy_texture(&t[0], &t[1], 1); break; }
        case CMD_COPY_BUFFER_TO_TEXTURE: copy_buffer_to_texture(r->x[0], x); break;
        case CMD_COPY_TEXTURE_TO_BUFFER: copy_texture_to_buffer(x, r->x[3]); break;
        case CMD_COPY_BUFFER_TO_BUFFER:
            wait_why = "buffer -> buffer copy";
            renderer_flush();
            memmove((void *)(uintptr_t)r->x[1], (void *)(uintptr_t)r->x[0], r->x[2]);
            break;
        default: break;
        }
        if (prof && r->op < CMD_COUNT) {
            uint64_t dt = SDL_GetTicksNS() - op_t0;
            hb_op_ns[r->op] += dt;
            if (dt > hb_max_ns) { hb_max_ns = dt; hb_max_op = (int)r->op; }
        }
        p += r->size;
    }
}

void backend_execute(uint64_t handle) {
    PROF_T0();
    // 33: pump BEFORE the display list's draws (the one in vk_present goes AFTER drawing): the
    // recorded pipelines get registered and stay waiting inside the wait budget (31 A)
    // instead of skipping the first draw because it is not in pipe_tab yet.
    vk_prewarm_pump();
    exec_list(handle, 0);
    PROF_ADD(prof_exec);
    if (prof) cum_exec += SDL_GetTicksNS() - prof_t0_;
    static int sync_submit = -1;
    if (sync_submit < 0) sync_submit = getenv("EOWRECOMP_SYNC_SUBMIT") ? 1 : 0;
    if (sync_submit) renderer_flush();
    else renderer_submit();
}

// ==================================================== [mem] fix 22.3 ====================
// The process grew from 1.7 to 6.3 GB in 20 min (measured in review). [mem] line every ~10 s
// (with the fps line): process RSS + a breakdown per component to see what grows without a ceiling:
// VMA (Vulkan memory allocations per type), live textures/targets (g_tex_bytes), vertex
// cache (vc_bytes, already with a VC_BUDGET) and SPIR-V kept per program (spv, for the
// hung-pipeline dump). After those: every program and pipeline in the tables, the transient ring
// and its peak, the command shadows (cmdbuf.c) and, per memory type, bytes used / bytes of the
// blocks holding them (the difference is memory asked for and not used).
void vk_mem_report(double now) {
    static double last;
    if (now - last < 10.0) return;
    last = now;
    PROCESS_MEMORY_COUNTERS_EX pmc = {.cb = sizeof pmc};  // EX: PrivateUsage (mingw does not give it in the base one)
    unsigned long long rss = 0;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PPROCESS_MEMORY_COUNTERS)&pmc, sizeof pmc))
        rss = pmc.WorkingSetSize;  // EX is a superset: the cast is the canonical Win32 pattern
    VmaTotalStatistics ts;
    vmaCalculateStatistics(g_vk.vma, &ts);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    unsigned long long used = 0, budget = 0;
    VmaBudget hb[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, hb);
    for (uint32_t i = 0; i < mp.memoryHeapCount; i++) {
        used += hb[i].usage;
        budget += hb[i].budget;
    }
    extern _Atomic uint64_t g_tex_bytes;
    extern _Atomic int g_tex_imgs;
    extern uint64_t kernel_heap_size(void), kernel_phys_mapped(void);  // guest (kernel.c)
    unsigned long long spv = 0;
    int progs_ready = 0, progs_total = 0, pipes = 0;
    for (int i = 0; i < PROG_TAB; i++)
        if (prog_tab[i].prog) {
            progs_total++;
            spv += prog_tab[i].prog->spvn[0] + prog_tab[i].prog->spvn[1];
            if (atomic_load(&prog_tab[i].prog->state) == 1) progs_ready++;
        }
    for (int i = 0; i < PIPE_TAB; i++)
        if (pipe_tab[i].pipe) pipes++;
    unsigned long long ring = 0;  // (same thread as new_chunk and ring_retire)
    for (int i = 0; i < nchunks; i++) ring += chunks[i].size;
    extern void nvn_shadow_bytes(uint64_t *live, uint64_t *replaced);  // (cmdbuf.c)
    uint64_t shadows = 0, shadows_replaced = 0;
    nvn_shadow_bytes(&shadows, &shadows_replaced);
    char types[VK_MAX_MEMORY_TYPES * 40] = "";  // " <type> <used>/<blocks>" for each type with blocks
    for (uint32_t i = 0, n = 0; i < mp.memoryTypeCount; i++)
        if (ts.memoryType[i].statistics.blockBytes)
            n += snprintf(types + n, sizeof types - n, " %u %.0f/%.0f", i,
                          ts.memoryType[i].statistics.allocationBytes / 1048576.0,
                          ts.memoryType[i].statistics.blockBytes / 1048576.0);
    // 23c: priv = PrivateUsage (what the OS considers privately reserved, not only the working
    // set); heap/phys = guest heap and physical: if they grow for no reason it is the game leaking.
    LOG("[mem] t=%.0f rss %.2f priv %.2f GB | vma %.2f GB in %d allocs | heaps %.2f/%.2f GB | "
        "tex %d (%.2f GB) vtx %.2f GB spv %.1f MB progs %d | guest heap %.2f GB phys %.2f GB | "
        "progs_total %d pipes %d | ring %.0f MB (peak %.0f) | shadows %.1f MB (replaced %.1f) | "
        "types used/blocks MB:%s\n",
        now, rss / 1073741824.0, pmc.PrivateUsage / 1073741824.0,
        ts.total.statistics.allocationBytes / 1073741824.0,
        ts.total.statistics.allocationCount, used / 1073741824.0, budget / 1073741824.0,
        atomic_load(&g_tex_imgs), atomic_load(&g_tex_bytes) / 1073741824.0, vc_bytes / 1073741824.0,
        spv / 1048576.0, progs_ready, kernel_heap_size() / 1073741824.0,
        kernel_phys_mapped() / 1073741824.0, progs_total, pipes, ring / 1048576.0, ring_peak / 1048576.0,
        (shadows + shadows_replaced) / 1048576.0, shadows_replaced / 1048576.0, types);
}

// ==================================================== [mmap] fix 25-D ====================
// ~25 MB/min leak with no owner. EOWRECOMP_MEMMAP=<sec> (off by default): every N seconds it
// walks the address space with VirtualQuery, sums MEM_COMMIT per AllocationBase (type,
// protection, size) and compares with the previous snapshot: it lists the 12 reservations that grew most or are
// new, labelled (Win32 heap through GetProcessHeaps/HeapWalk summary, or "ring"/"VMA"/
// "guest" if the address falls in ours).
typedef struct { uint64_t base; unsigned long long bytes; long type, prot; } MemRes;
static MemRes *mmap_prev;
static int nmmap_prev;

static const char *mmap_tag(uint64_t base) {
    for (int i = 0; i < nchunks; i++)  // the transient ring: mappings of its chunks
        if (chunks[i].ptr && (uint64_t)(uintptr_t)chunks[i].ptr <= base &&
            base < (uint64_t)(uintptr_t)chunks[i].ptr + chunks[i].size)
            return "ring";
    if (base >= GUEST_LO && base < GUEST_HI) return "guest";
    return "VMA";
}

static const char *mmap_type(long t) {
    return t == MEM_PRIVATE ? "priv" : t == MEM_MAPPED ? "mapped" : t == MEM_IMAGE ? "image" : "?";
}

static const char *mmap_prot(long p) {
    switch (p & 0xFF) {
    case PAGE_NOACCESS: return "-";
    case PAGE_READONLY: return "R";
    case PAGE_READWRITE: return "RW";
    case PAGE_WRITECOPY: return "WC";
    case PAGE_EXECUTE: return "X";
    case PAGE_EXECUTE_READ: return "RX";
    case PAGE_EXECUTE_READWRITE: return "RWX";
    default: return "?";
    }
}

static int mmap_cmp(const void *a, const void *b) {
    uint64_t x = ((const MemRes *)a)->base, y = ((const MemRes *)b)->base;
    return x < y ? -1 : x > y ? 1 : 0;
}

// called from device.c (next to vk_mem_report)
void mmap_report(void) {
    const char *e = getenv("EOWRECOMP_MEMMAP");
    double seg = e ? atof(e) : 0.0;
    if (seg <= 0) return;
    static double last;
    double now = SDL_GetTicksNS() / 1e9;
    if (last && now - last < seg) return;
    last = now;

    // Win32 heaps: ranges of their regions (HeapWalk, summary only) to label
    enum { NHEAPR = 512 };
    static struct { uint64_t lo, hi; } heapr[NHEAPR];
    static int nheapr;
    nheapr = 0;
    HANDLE heaps[128];
    DWORD nheaps = GetProcessHeaps(128, heaps);
    for (DWORD h = 0; h < nheaps && nheapr < NHEAPR; h++) {
        PROCESS_HEAP_ENTRY he = {.lpData = NULL};
        while (HeapWalk(heaps[h], &he) && nheapr < NHEAPR)
            if (he.wFlags & PROCESS_HEAP_REGION) {
                heapr[nheapr].lo = (uint64_t)(uintptr_t)he.Region.lpFirstBlock;
                heapr[nheapr].hi = (uint64_t)(uintptr_t)he.Region.lpLastBlock;
                nheapr++;
            }
    }

    // walk of the space: sum MEM_COMMIT per AllocationBase
    MemRes *cur = NULL;
    int ncur = 0, cap = 0;
    uint64_t addr = 0;
    MEMORY_BASIC_INFORMATION mb;
    for (;;) {
        SIZE_T got = VirtualQuery((LPCVOID)(uintptr_t)addr, &mb, sizeof mb);
        if (got != sizeof mb) break;
        if (mb.State == MEM_COMMIT && mb.AllocationBase) {
            uint64_t b = (uint64_t)(uintptr_t)mb.AllocationBase;
            int f = -1;
            for (int i = 0; i < ncur; i++)
                if (cur[i].base == b) { f = i; break; }
            if (f < 0) {
                if (ncur == cap) { cap = cap ? cap * 2 : 1024; cur = realloc(cur, cap * sizeof *cur); }
                f = ncur++;
                cur[f].base = b;
                cur[f].bytes = 0;
                cur[f].type = mb.Type;
                cur[f].prot = mb.Protect;
            }
            cur[f].bytes += mb.RegionSize;
        }
        uint64_t next = (uint64_t)(uintptr_t)mb.BaseAddress + mb.RegionSize;
        if (next <= addr) break;  // end of the space
        addr = next;
    }
    qsort(cur, ncur, sizeof *cur, mmap_cmp);
    qsort(mmap_prev, nmmap_prev, sizeof *mmap_prev, mmap_cmp);

    // deltas against the previous snapshot (linear merge); the 12 with the biggest growth or new
    struct { uint64_t base; long long delta; unsigned long long bytes; long type, prot; } top[12];
    int ntop = 0;
    int i0 = 0, i1 = 0, nnew = 0;
    while (i1 < ncur) {
        long long delta = (long long)cur[i1].bytes;
        while (i0 < nmmap_prev && mmap_prev[i0].base < cur[i1].base) i0++;
        if (i0 < nmmap_prev && mmap_prev[i0].base == cur[i1].base) { delta -= (long long)mmap_prev[i0].bytes; i0++; }
        else nnew++;
        if (delta > 0) {
            if (ntop < 12 || delta > (long long)top[11].delta) {
                if (ntop < 12) ntop++;
                int j = ntop - 1;
                while (j > 0 && (long long)top[j - 1].delta < delta) { top[j] = top[j - 1]; j--; }
                top[j].base = cur[i1].base;
                top[j].delta = delta;
                top[j].bytes = cur[i1].bytes;
                top[j].type = cur[i1].type;
                top[j].prot = cur[i1].prot;
            }
        }
        i1++;
    }
    LOG("[mmap] t=%.0f reservations %d (%d new since the previous snapshot)\n", now, ncur, nnew);
    for (int i = 0; i < ntop; i++) {
        const char *tag = mmap_tag(top[i].base);
        const char *htag = NULL;
        for (int h = 0; h < nheapr && !htag; h++)
            if (top[i].base >= heapr[h].lo && top[i].base < heapr[h].hi) htag = "heap";
        LOG("[mmap] %+7.1f MB base=%llx %s now %.1f MB %s %s %s\n", (double)top[i].delta / 1048576.0,
            (unsigned long long)top[i].base, htag ? htag : mmap_tag(top[i].base),
            (double)top[i].bytes / 1048576.0, mmap_type(top[i].type), mmap_prot(top[i].prot),
            htag ? "(Win32)" : tag);
    }
    free(mmap_prev);
    mmap_prev = cur;
    nmmap_prev = ncur;
}
