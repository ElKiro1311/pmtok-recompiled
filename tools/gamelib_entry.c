// Entry of the game code library (runtime/gamelib.h), compiled into it with the generated code: the function
// tables, found by name when the app loads the library. Everything else in it stays hidden.
#include "gamelib.h"
#include <stdio.h>
#include <windows.h>

// M2 diagnostic probe: dump nn::diag::detail::VAbortImpl arguments (called from generated sdk_011.c).
static const char *probe_cstr(uint64_t a) {
    if (!a || a >= 0x8000000000ull) return "(bad)";
    return (const char *)(uintptr_t)a;
}

void rt_probe_vabort(Cpu *c) {
    fprintf(stderr, "[abort] file=%s\n[abort] func=%s\n[abort] expr=%s line=%u\n",
            probe_cstr(c->x[0]), probe_cstr(c->x[1]), probe_cstr(c->x[2]), (unsigned)(uint32_t)c->x[3]);
    uint32_t res = 0;
    if (c->x[4] && c->x[4] < 0x8000000000ull && (c->x[4] & 3) == 0)
        res = *(const uint32_t *)(uintptr_t)c->x[4];
    fprintf(stderr, "[abort] result=%llx -> u32=%08x (mod=%u desc=%u) uei=%llx va=%llx/%llx\n",
            (unsigned long long)c->x[4], res, res & 0x1ff, (res >> 9) & 0x3f,
            (unsigned long long)c->x[5], (unsigned long long)c->x[6], (unsigned long long)c->x[7]);
    // guest fp-chain walk: frame = [x29] -> {next_fp, lr}
    uint64_t fp = c->x[29];
    uint64_t f2 = fp;
    for (int i = 0; i < 12 && fp && fp < 0x8000000000ull; i++) {
        const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
        fprintf(stderr, "[abort] frame %d: fp=%llx lr=%llx\n", i, (unsigned long long)fp,
                (unsigned long long)frame[1]);
        if (frame[1] < 0x7000000000ull || frame[1] >= 0x7320000000ull) break;
        if (i == 2) f2 = frame[0];
        fp = frame[0];
    }
    // M2f: stack of the StandardAllocator::Initialize frame (frame 2) to see sizes/region
    if (f2 && f2 < 0x8000000000ull) {
        fprintf(stderr, "[abort] SA frame stack [%llx..%llx):\n",
                (unsigned long long)(f2 - 0xE0), (unsigned long long)(f2 + 8));
        for (uint64_t a = f2 - 0xE0; a <= f2; a += 8) {
            const uint64_t *p = (const uint64_t *)(uintptr_t)a;
            fprintf(stderr, "  %llx: %016llx\n", (unsigned long long)a, (unsigned long long)*p);
        }
    }
    fflush(stderr);
}


// M2: who calls VAbortImpl (first 8 calls): x30 + fp chain.
void rt_probe_vabort_impl(Cpu *c) {
    static int n = 0;
    if (n++ >= 8) return;
    fprintf(stderr, "[vabort#%d] x30=%llx x0=%llx x1=%llx x2=%llx x3=%x x19=%llx\n", n,
            (unsigned long long)c->x[30], (unsigned long long)c->x[0], (unsigned long long)c->x[1],
            (unsigned long long)c->x[2], (unsigned)(uint32_t)c->x[3], (unsigned long long)c->x[19]);
    uint64_t fp = c->x[29];
    for (int i = 0; i < 8 && fp && fp < 0x8000000000ull; i++) {
        const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
        fprintf(stderr, "[vabort#%d]  fp%d=%llx lr=%llx\n", n, i, (unsigned long long)fp,
                (unsigned long long)frame[1]);
        if (frame[1] < 0x7000000000ull || frame[1] >= 0x7320000000ull) break;
        fp = frame[0];
    }
    fflush(stderr);
}

#define DECLARE(name, base) \
    extern const uint64_t name##_fn_addrs[], name##_fn_count; \
    extern const GuestFn name##_fn_ptrs[];
GAME_MODULES(DECLARE)

#define ENTRY(name, base) {#name, name##_fn_addrs, name##_fn_ptrs, &name##_fn_count},
static const GameLibModule modules[] = {GAME_MODULES(ENTRY)};

// M2 diagnostic: trace StandardAllocator::Initialize -> CentralHeap::Init call
GAMELIB_EXPORT void rt_sa_call(Cpu *c) {
    fprintf(stderr, "[sa] CentralHeap::Init(this=%p, addr=%p, size=0x%llx, flags=%u)\n",
            (void *)c->x[0], (void *)c->x[1], (unsigned long long)c->x[2], (unsigned)c->x[3]);
    fflush(stderr);
}
GAMELIB_EXPORT void rt_sa_ret(Cpu *c) {
    unsigned r = (unsigned)c->x[0];
    fprintf(stderr, "[sa] CentralHeap::Init -> Result 0x%x (module %u, desc %u)\n",
            r, r & 0x1ff, (r >> 9) & 0x3f);
    fflush(stderr);
}

// M2 diagnostic: AddressRegionManager::AllocateRegion (via AllocateAddressRegion).
// x0 = this (AddressRegionManager): +0=region base +8=region size +0x10=tree root,
// the tree nodes live in guest VA (UnitHeap arena, magic 'UNTH').
static int probe_readable(const void *p) {
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery((LPCVOID)(uintptr_t)p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
           mbi.State == MEM_COMMIT;
}
GAMELIB_EXPORT void rt_vamm_call(Cpu *c) {
    uint64_t self = c->x[0];
    fprintf(stderr, "[vamm] AllocateRegion(this=%p, addr=%p, size=0x%llx)\n",
            (void *)self, (void *)c->x[1], (unsigned long long)c->x[2]);
    if (self >= 0x8000000000ull) { fflush(stderr); return; }
    const uint64_t *m = (const uint64_t *)(uintptr_t)self;
    uint64_t mgr = m[8]; /* [VammMgr+0x40] = AddressRegionManager */
    fprintf(stderr, "[vamm]  VammMgr: region=[%llx,+%llx) +10=%llx  ARmgr=%llx\n",
            (unsigned long long)m[0], (unsigned long long)m[1],
            (unsigned long long)m[2], (unsigned long long)mgr);
    if (!mgr || mgr >= 0x8000000000ull || !probe_readable((const void *)(uintptr_t)mgr)) {
        fflush(stderr); return;
    }
    const uint64_t *a = (const uint64_t *)(uintptr_t)mgr;
    fprintf(stderr, "[vamm]  ARmgr: base=%llx size=%llx root=%llx heap=%llx+%llx..%llx\n",
            (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2],
            (unsigned long long)a[3], (unsigned long long)a[4], (unsigned long long)a[5]);
    // free node chain: root=[ARmgr+0x10], next=[n+8], (base,size)=[n+0x20]/[n+0x28]
    uint64_t n = a[2];
    for (int i = 0; i < 8 && n && n < 0x8000000000ull; i++) {
        if (!probe_readable((const void *)(uintptr_t)n)) {
            fprintf(stderr, "[vamm]  node[%d]@%llx UNMAPPED\n", i, (unsigned long long)n);
            break;
        }
        const uint64_t *nd = (const uint64_t *)(uintptr_t)n;
        fprintf(stderr, "[vamm]  node[%d]@%llx: +0=%llx +8=%llx +10=%llx +18=%llx base=%llx size=%llx\n",
                i, (unsigned long long)n, (unsigned long long)nd[0], (unsigned long long)nd[1],
                (unsigned long long)nd[2], (unsigned long long)nd[3],
                (unsigned long long)nd[4], (unsigned long long)nd[5]);
        n = nd[1];
    }
    fflush(stderr);
}
GAMELIB_EXPORT void rt_vamm_ret(Cpu *c) {
    unsigned r = (unsigned)c->x[0];
    fprintf(stderr, "[vamm] AllocateRegion -> raw 0x%llx (Result 0x%x: module %u, desc %u; value 0x%llx)\n",
            (unsigned long long)c->x[0], r, r & 0x1ff, (r >> 9) & 0x3f,
            (unsigned long long)(c->x[0] >> 32));
    fflush(stderr);
}

// M3 diagnostic: Main 0x70005db120 - alloc of FileDataCache's global buffer.
// x19 = game ctx: +0x4768=requested size, +0x4770=buffer; x27+0x738=StandardAllocator heap.
GAMELIB_EXPORT void rt_cache_probe_before(Cpu *c) {
    uint64_t heap = 0, size = 0, buf = 0;
    uint64_t hp = c->x[27] + 0x738ull, sp_ = c->x[19];
    if (probe_readable((const void *)(uintptr_t)hp)) heap = *(const uint64_t *)(uintptr_t)hp;
    if (probe_readable((const void *)(uintptr_t)(sp_ + 0x4768ull))) {
        size = *(const uint64_t *)(uintptr_t)(sp_ + 0x4768ull);
        buf = *(const uint64_t *)(uintptr_t)(sp_ + 0x4770ull);
    }
    fprintf(stderr, "[cache] pre-alloc: ctx=%llx heap=%llx size=%llx (%llu MB) buf=%llx\n",
            (unsigned long long)sp_, (unsigned long long)heap, (unsigned long long)size,
            (unsigned long long)(size >> 20), (unsigned long long)buf);
    fflush(stderr);
}
GAMELIB_EXPORT void rt_cache_probe_at(Cpu *c, int id) {
    uint64_t sp_ = c->x[19];
    uint64_t state = 0, v60 = 0, v68 = 0, v70 = 0, va0 = 0, vb0 = 0;
    if (probe_readable((const void *)(uintptr_t)(sp_ + 0x4758ull))) {
        state = *(const uint32_t *)(uintptr_t)(sp_ + 0x4758ull);
        v60 = *(const uint64_t *)(uintptr_t)(sp_ + 0x4760ull);
        v68 = *(const uint64_t *)(uintptr_t)(sp_ + 0x4768ull);
        v70 = *(const uint64_t *)(uintptr_t)(sp_ + 0x4770ull);
        va0 = *(const uint64_t *)(uintptr_t)(sp_ + 0x47a0ull);
        vb0 = *(const uint32_t *)(uintptr_t)(sp_ + 0x47b0ull);
    }
    fprintf(stderr, "[cprobe %d] ctx=%llx st=%llu 4760=%llx 4768=%llx 4770=%llx 47a0=%llx 47b0=%llx x0=%llx x20=%llx x21=%llx\n",
            id, (unsigned long long)sp_, (unsigned long long)state,
            (unsigned long long)v60, (unsigned long long)v68, (unsigned long long)v70,
            (unsigned long long)va0, (unsigned long long)vb0,
            (unsigned long long)c->x[0], (unsigned long long)c->x[20], (unsigned long long)c->x[21]);
    fflush(stderr);
}
GAMELIB_EXPORT void rt_cache_probe_after(Cpu *c) {
    fprintf(stderr, "[cache] alloc -> %llx\n", (unsigned long long)c->x[0]);
    fflush(stderr);
}

// 0.2.x M3 step c (3): live/dead table. The entry hook (0x70005c2140) leaves pending
// {thread, size, lr, type}; the exit one (0x70005c217c, mov x20,x0) pairs it with the real pointer and
// records it; the Free one (0x7000427c00, cbz x1) marks it freed or orphaned. When the RTO fails it
// dumps the LIVE blocks of the "Sound" heap (type==2) with the lr that reserved them.
struct rt_alloc_rec { uint64_t ptr, size, lr; uint64_t type; uint8_t taken, freed; };
static struct rt_alloc_rec g_alloc_rec[16384];
static int g_alloc_n;
static unsigned long long g_live_null;      // NULL returns from the HeapMgr
struct rt_pending { Cpu *c; uint64_t size, lr, type; };
static struct rt_pending g_pending[16];     // (one slot per Cpu* thread; no nesting in the manager)

static struct rt_pending *rt_pending_take(Cpu *c, int del) {
    for (int i = 0; i < 16; i++)
        if (g_pending[i].c == c) {
            if (del) g_pending[i].c = NULL;
            return &g_pending[i];
        }
    return NULL;
}

GAMELIB_EXPORT void rt_probe_alloc_exit(Cpu *c) {
    struct rt_pending *p = rt_pending_take(c, 1);
    if (!p) return;
    if (g_alloc_n < 16384) {
        struct rt_alloc_rec *r = &g_alloc_rec[g_alloc_n++];
        r->ptr = c->x[0]; r->size = p->size; r->lr = p->lr; r->type = p->type;
        r->taken = 1; r->freed = 0;
        if (!c->x[0]) {
            static int n = 0;
            if (n++ < 20)
                fprintf(stderr, "[alloc-null] size=%llx type=%llx lr=%llx\n",
                        (unsigned long long)p->size, (unsigned long long)p->type,
                        (unsigned long long)p->lr);
            g_live_null++;
        }
    }
}

GAMELIB_EXPORT void rt_probe_free_entry(Cpu *c) {
    uint64_t ptr = c->x[1];
    if (!ptr) return;
    for (int i = 0; i < g_alloc_n; i++)
        if (g_alloc_rec[i].taken && !g_alloc_rec[i].freed && g_alloc_rec[i].ptr == ptr) {
            g_alloc_rec[i].freed = 1;
            return;
        }
    static int n = 0;
    if (n++ < 20)
        fprintf(stderr, "[free-orphan] ptr=%llx lr=%llx\n",
                (unsigned long long)ptr, (unsigned long long)c->x[30]);
}

// 0.2.x M3 step c): nnHeapManager::Allocate (guest 0x70005c2140). x30 here is the FINAL caller
// (the wrappers do musttail). Accumulated per (heap, type) + dump of the reservations >= 1 MiB and
// of ALL the type 2 ones (the 256 MiB "Sound" allocator that fails the RTO). WARNING: the block
// 0x7001845710..730 are NOT permanent heap fields: it is the diagnostic that the allocator
// (this+0x148, this=slot+0x80 of the failing type) writes ONLY on failure; on entry it reads 0.
static struct { uint64_t mgr; uint64_t type; unsigned long long bytes; int count; } g_heap_stat[24];
static int g_heap_stat_n = 0;
struct rt_lr_stat { uint64_t lr; unsigned long long bytes; int count; };
struct rt_lr_stat rt_heap_lr_stat[120];
int rt_heap_lr_stat_n = 0;
GAMELIB_EXPORT void rt_probe_heapalloc(Cpu *c) {
    uint64_t mgr = c->x[0], size = c->x[1], type = c->x[3];
    int i;
    {   // leaves the pairing with rt_probe_alloc_exit pending (same Cpu*)
        struct rt_pending *p = rt_pending_take(c, 0);
        if (!p)
            for (int k = 0; k < 16; k++)
                if (!g_pending[k].c) { p = &g_pending[k]; break; }
        if (p) { p->c = c; p->size = size; p->lr = c->x[30]; p->type = type; }
    }
    for (i = 0; i < g_heap_stat_n; i++)
        if (g_heap_stat[i].mgr == mgr && g_heap_stat[i].type == type) {
            g_heap_stat[i].bytes += size; g_heap_stat[i].count++; break;
        }
    if (i == g_heap_stat_n && g_heap_stat_n < 24) {
        g_heap_stat[g_heap_stat_n].mgr = mgr;
        g_heap_stat[g_heap_stat_n].type = type;
        g_heap_stat[g_heap_stat_n].bytes = size;
        g_heap_stat[g_heap_stat_n].count = 1;
        g_heap_stat_n++;
    }
    if (size >= 0x100000ull || type == 2) {
        static int n = 0;
        if (type == 2) {
            int j;
            for (j = 0; j < rt_heap_lr_stat_n; j++)
                if (rt_heap_lr_stat[j].lr == c->x[30]) { rt_heap_lr_stat[j].bytes += size; rt_heap_lr_stat[j].count++; break; }
            if (j == rt_heap_lr_stat_n && rt_heap_lr_stat_n < 120) {
                rt_heap_lr_stat[rt_heap_lr_stat_n].lr = c->x[30];
                rt_heap_lr_stat[rt_heap_lr_stat_n].bytes = size;
                rt_heap_lr_stat[rt_heap_lr_stat_n].count = 1;
                rt_heap_lr_stat_n++;
            }
        }
        if (n++ < 200) {
            fprintf(stderr, "[ha#%d] mgr=%llx type=%llx size=%llx align=%llx lr=%llx\n", n,
                    (unsigned long long)mgr, (unsigned long long)type,
                    (unsigned long long)size, (unsigned long long)c->x[2],
                    (unsigned long long)c->x[30]);
            fflush(stderr);
        }
    }
}

// 0.2.x M3 step c (2): the blr x8 of the big size computations; log of this + vtable target.
GAMELIB_EXPORT void rt_probe_vtbl(Cpu *c, const char *tag) {
    static int n = 0;
    if (n++ >= 16) return;
    fprintf(stderr, "[vtbl %s] this=%llx vfunc=%llx x1=%llx x2=%llx\n", tag,
            (unsigned long long)c->x[0], (unsigned long long)c->x[8],
            (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
    fflush(stderr);
}

// 0.2.x M3: RTO buffer allocator (main 0x700006843c): the virtual Allocate(size x1, align x2) whose
// NULL return crashes memset(NULL) downstream. Log target + result (first 12 calls).
GAMELIB_EXPORT void rt_probe_alloc(Cpu *c) {
    static int n = 0;
    if (n++ >= 12) return;
    fprintf(stderr, "[rto-alloc#%d] this=%llx vfunc=%llx size=%llx align=%llx\n", n,
            (unsigned long long)c->x[0], (unsigned long long)c->x[8],
            (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
    fflush(stderr);
}
GAMELIB_EXPORT void rt_probe_alloc_ret(Cpu *c) {
    static int n = 0;
    if (n++ >= 12) return;
    fprintf(stderr, "[rto-alloc#%d] ret=%llx\n", n, (unsigned long long)c->x[0]);
    if (!c->x[0]) {
        // Diagnostic that the GAME ITSELF leaves behind when the HeapMgr fails (fixed memory, read
        // straight: the guest ranges are reserved identity on the host). Host pc + host lr of the
        // failure, to attribute who asked for too much.
        const unsigned char *d = (const unsigned char *)(uintptr_t)0x7001845710ull;
        const uint64_t *q = (const uint64_t *)(uintptr_t)0x7001845718ull;
        const char *name = (q[0] > 0x7000000000ull && q[0] < 0x7400000000ull)
                               ? (const char *)(uintptr_t)q[0] : "?";
        fprintf(stderr, "[rto-alloc#%d] heapmgr flag=%u name=%s total=%llx free=%llx maxhole=%llx mgr=%llx"
                        " lr=%llx\n", n, d[0], name,
                (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                (unsigned long long)*(const uint64_t *)(uintptr_t)0x7001845738ull,
                (unsigned long long)c->x[30]);
        // Hexdump of the failed StandardAllocator (slot type=2 = mgr+0x120 = 0x70018455d0): its
        // internal pointers (free list, arena, counters) to read the real state of the BlockManager.
        {
            const uint64_t *a = (const uint64_t *)(uintptr_t)0x70018455d0ull;
            for (int i = 0; i < 0x140 / 8; i += 4)
                fprintf(stderr, "  [sa+%03x] %016llx %016llx %016llx %016llx\n", i * 8,
                        (unsigned long long)a[i], (unsigned long long)a[i + 1],
                        (unsigned long long)a[i + 2], (unsigned long long)a[i + 3]);
            // Region headers of the TlsHeapStandard ("Sound", 6048c00000..6058c00000): the
            // global header and the first blocks, to work out the walk and list the live ones.
            const uint64_t *r = (const uint64_t *)(uintptr_t)0x6048c00000ull;
            for (int i = 0; i < 0x80 / 8; i += 4)
                fprintf(stderr, "  [rg+%03x] %016llx %016llx %016llx %016llx\n", i * 8,
                        (unsigned long long)r[i], (unsigned long long)r[i + 1],
                        (unsigned long long)r[i + 2], (unsigned long long)r[i + 3]);
            for (int blk = 0; blk < 6; blk++) {
                const uint64_t *b = (const uint64_t *)(uintptr_t)(0x6048c00000ull + 0x1000 * (unsigned)(blk + 1));
                fprintf(stderr, "  [blk+%d] %016llx %016llx %016llx %016llx\n", (blk + 1) * 0x1000,
                        (unsigned long long)b[0], (unsigned long long)b[1],
                        (unsigned long long)b[2], (unsigned long long)b[3]);
            }
        }
        // Accumulated per (heap, type) recorded by rt_probe_heapalloc: who filled the heap up.
        for (int i = 0; i < g_heap_stat_n; i++)
            fprintf(stderr, "  [heapstat#%d] mgr=%llx type=%llx count=%d bytes=%llx\n", i,
                    (unsigned long long)g_heap_stat[i].mgr, (unsigned long long)g_heap_stat[i].type,
                    g_heap_stat[i].count, g_heap_stat[i].bytes);
        {
            extern struct rt_lr_stat rt_heap_lr_stat[];
            extern int rt_heap_lr_stat_n;
            for (int i = 0; i < rt_heap_lr_stat_n; i++)
                fprintf(stderr, "  [lrstat#%d] lr=%llx count=%d bytes=%llx\n", i,
                        (unsigned long long)rt_heap_lr_stat[i].lr,
                        rt_heap_lr_stat[i].count, rt_heap_lr_stat[i].bytes);
        }
        // LIVE table: reservations recorded (manager entry+exit) minus those freed
        // (HeapMgr::Free entry). Totals per type and live listing of the "Sound" heap (type=2).
        {
            unsigned long long tbytes[8] = {0};
            int tcount[8] = {0}, nlive = 0;
            for (int i = 0; i < g_alloc_n; i++)
                if (!g_alloc_rec[i].freed) {
                    int ty = g_alloc_rec[i].type < 8 ? (int)g_alloc_rec[i].type : 7;
                    tbytes[ty] += g_alloc_rec[i].size; tcount[ty]++;
                }
            for (int ty = 0; ty < 8; ty++)
                if (tcount[ty])
                    fprintf(stderr, "  [live-ty%d] blocks=%d bytes=%llx\n", ty,
                            tcount[ty], (unsigned long long)tbytes[ty]);
            fprintf(stderr, "  [live-regs] n=%d nulls=%llx\n", g_alloc_n,
                    (unsigned long long)g_live_null);
            for (int i = 0; i < g_alloc_n && nlive < 90; i++) {
                struct rt_alloc_rec *r = &g_alloc_rec[i];
                if (r->type == 2 && !r->freed && r->size >= 0x2000ull) {
                    nlive++;
                    fprintf(stderr, "  [live#%d] ptr=%llx size=%llx lr=%llx\n", i,
                            (unsigned long long)r->ptr, (unsigned long long)r->size,
                            (unsigned long long)r->lr);
                }
            }
        }
        // Span table of the TlsHeapCentral ("Sound"): region header at 6048c00000:
        // +0 = number of 4KiB pages (0x10000), +8 = table (1 qword per page, 6048c00a48).
        // Walk it on the host: a run of equal qwords = span; dump each span and, for the first,
        // the header it points to (if the value is a pointer inside the region).
        {
            const uint64_t *hdr = (const uint64_t *)(uintptr_t)0x6048c00000ull;
            const uint64_t *tab = (const uint64_t *)(uintptr_t)hdr[1];
            uint64_t npages = hdr[0];
            if (npages > 0x10000) npages = 0x10000;
            fprintf(stderr, "  [spantab] base=%llx npages=%llx\n",
                    (unsigned long long)(uintptr_t)tab, (unsigned long long)npages);
            uint64_t prev = ~0ull; unsigned start = 0, nruns = 0;
            for (uint64_t i = 0; i <= npages; i++) {
                uint64_t v = (i < npages) ? tab[i] : ~1ull;
                if (v != prev) {
                    if (prev != ~0ull && prev != 0) {
                        if (nruns++ < 400)
                            fprintf(stderr, "  [span %5u..%5u] val=%016llx\n",
                                    start, (unsigned)(i - 1), (unsigned long long)prev);
                    }
                    start = (unsigned)i; prev = v;
                }
            }
            // Header of the first span with a pointer value: raw dump to decode it offline.
            for (uint64_t i = 0; i < npages; i++) {
                uint64_t v = tab[i];
                if (v >= 0x6048c00000ull && v < 0x6058c00000ull) {
                    const uint64_t *h = (const uint64_t *)(uintptr_t)v;
                    fprintf(stderr, "  [spanhdr @%llx]\n", (unsigned long long)v);
                    for (int j = 0; j < 0x80 / 8; j += 4)
                        fprintf(stderr, "    +%02x %016llx %016llx %016llx %016llx\n", j * 8,
                                (unsigned long long)h[j], (unsigned long long)h[j + 1],
                                (unsigned long long)h[j + 2], (unsigned long long)h[j + 3]);
                    break;
                }
            }
        }
    }
    fflush(stderr);
}

// Above 30 FPS: has the per-frame counter `key` (its instruction and its address) to count on this call? The game counts one per frame
// at 30 FPS, so the answer is yes once every 2 units of game time (sys::Time, 1/59.94 s each), on the last frame of those 2, as if the
// counter ran on the frames of 30: N counts and what the game does on the frame after them come exactly N/30 s after the first call.
// The table keeps the counters in use: when each one is due and when it was last asked. One that is asked at 30 Hz or less (the menus,
// the scripts) counts on every call, and so does everything at 30 FPS or slower.
int dt_count(uint64_t key) {
    static struct { uint64_t key; double due, last; int r; } tab[256][4];
    uint64_t t = LD64(0x700184A020ull);
    if (!t) return 1;
    float w = *(const float *)(uintptr_t)(t + 0x44);  // units this frame: 2 at 30 FPS, 1 at 60
    if (!(w < 1.75f)) return 1;
    double u = (double)LD64(t + 0x48) / 320320.0;     // units so far (ticks of the base clock)
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 56);
    int old = 0;
    for (int i = 0; i < 4; i++) {
        if (tab[h][i].key == key) {
            double since = u - tab[h][i].last;
            if (since < 0.01 && since >= 0.0) return tab[h][i].r;  // the same frame
            tab[h][i].last = u;
            if (since >= 2.0 - 0.5 * w || since < 0.0) {       // asked at 30 Hz or less, or (a while ago) stopped and started again
                tab[h][i].due = u + 2.0;
                return tab[h][i].r = since < 3.5 || !tab[h][i].r;
            }
            int r = u + w >= tab[h][i].due - 0.5 * w;
            if (r) tab[h][i].due += 2.0;
            return tab[h][i].r = r;
        }
        if (tab[h][i].last < tab[h][old].last) old = i;
    }
    if (tab[h][old].key && u - tab[h][old].last < 2.0) return (uint64_t)((u + w) / 2.0) != (uint64_t)(u / 2.0);  // (no room: a common phase)
    tab[h][old].key = key;
    tab[h][old].due = u + 2.0;
    tab[h][old].last = u;
    return tab[h][old].r = u + w >= u + 2.0 - 0.5 * w;
}

// Above 30 FPS: the part of a step of 1/30 s that corresponds to this call of `site` (tools/patches.py): what the game adds once per frame
// at 30 FPS, 0.5 at 60. By the time since the site was last run, so that what is updated at 30 Hz (the menu) goes on taking whole steps.
float dt_step(int site) {
    static struct { double last; float k; } st[192];
    uint64_t t = LD64(0x700184A020ull);
    if (!t) return 1.0f;
    float w = *(const float *)(uintptr_t)(t + 0x44);
    if (!(w < 1.75f)) return 1.0f;
    double u = (double)LD64(t + 0x48) / 320320.0, since = u - st[site].last;
    if (since >= 0.0 && since < 0.01) return st[site].k;  // the same frame (several objects)
    st[site].last = u;
    float k = since > 0.0 && since < 3.5 ? (float)since * 0.5f : w * 0.5f;
    return st[site].k = k < 1.0f ? k : 1.0f;
}

// The resolution of the scene (tools/patches.py, _res_after): the console's 1600 x 900 (1536 x 864 in some maps) times the setting,
// in steps of 8 pixels. The picture (1920 x 1080) stays, but for the 3840 x 2160 the engine has a mode of its own for.
uint32_t res_scale(uint32_t v) {
    float k = rt_res_scale();
    if (k == 1.0f) return v;
    if (v == 1536) v = 1600;  // (the same size in every map, so that the 3840 x 2160 one is taken in all of them)
    if (v == 864) v = 900;
    return ((uint32_t)((float)v * k + 0.5f) + 4) & ~7u;
}

uint32_t res_out(uint32_t v) { return res_scale(1600) == 3840 && (v == 1920 || v == 1080) ? v * 2 : v; }

// setjmp / longjmp of the game's libraries (tools/patches.py). A setjmp leaves, under the address of its jmp_buf, where in the host it
// was called from; the longjmp goes back there and lj_land() loads the registers the game's setjmp stored (x19-x30, sp, d8-d15).
typedef struct { uint64_t jb; jmp_buf host; } LjSlot;
static LjSlot lj_tab[1024];
static char lj_lock;
static LjSlot *lj_find(uint64_t jb, int make) {
    uint32_t h = (uint32_t)((jb * 0x9E3779B97F4A7C15ull) >> 54);
    LjSlot *s = NULL;
    while (__atomic_test_and_set(&lj_lock, __ATOMIC_ACQUIRE)) {}
    for (int i = 0; i < 16 && !s; i++)
        if (lj_tab[(h + i) & 1023].jb == jb) s = &lj_tab[(h + i) & 1023];
    for (int i = 0; i < 16 && !s && make; i++)
        if (!lj_tab[(h + i) & 1023].jb) s = &lj_tab[(h + i) & 1023];
    if (!s && make) s = &lj_tab[h];
    if (make) s->jb = jb;
    __atomic_clear(&lj_lock, __ATOMIC_RELEASE);
    return s;
}
void *lj_slot(uint64_t jb) { return lj_find(jb, 1)->host; }
void lj_jump(Cpu *c) {  // (longjmp(x0 = jmp_buf, x1 = value): what it was before if it is not one of ours)
    LjSlot *s = lj_find(c->x[0], 0);
    if (s) longjmp(s->host, 1);
}
void lj_land(Cpu *c) {
    uint64_t jb = c->x[0];
    for (int i = 0; i < 12; i++) c->x[19 + i] = LD64(jb + 8ull * i);
    c->sp = LD64(jb + 0x68);
    for (int i = 0; i < 8; i++) c->v[8 + i] = LD64(jb + 0x70 + 8ull * i);
    c->x[0] = c->x[1] ? c->x[1] : 1;
}

GAMELIB_EXPORT const GameLibTables *eowgame_tables(void) {
    static const GameLibTables t = {GAMELIB_ABI, GAMELIB_ID, GAME_NMODULES, modules};
    return &t;
}
