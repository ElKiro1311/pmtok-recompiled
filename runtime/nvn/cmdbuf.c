// NVN command buffers: commands are recorded into the guest-provided command memory as CmdRec
// records, so the game's own memory management and out-of-memory callbacks work as designed.
// A command handle is the guest address of a list's first record.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "nvn.h"
#include "platform.h"

#define JUMP_RESERVE (sizeof(CmdRec) + 8)

static NvnCmdBuf *cb_of(uint64_t guest) { return HOST(NvnCmdBuf, guest); }
static void shadow_ref(uint64_t guest, int delta);  // (the shadow table: below, with the rest of it)

NVN(nvnCommandBufferInitialize) {
    NvnCmdBuf *cb = calloc(1, sizeof *cb);
    cb->guest = A(0);
    SET_HOST(A(0), cb);
    RET(1);
}
NVN(nvnCommandBufferFinalize) {
    if (cb_of(A(0))->mem) shadow_ref(cb_of(A(0))->mem, -1);
    free(cb_of(A(0)));
    SET_HOST(A(0), 0);
}
NVN(nvnCommandBufferSetDebugLabel) { (void)c; }

static CmdRec *raw_rec(uint64_t at, uint32_t op, uint32_t size) {
    CmdRec *r = (CmdRec *)(uintptr_t)at;
    memset(r, 0, sizeof *r);
    r->op = op;
    r->size = size;
    return r;
}

// Shadow command memory. Our records (CmdRec, 80+ bytes) are several times the size of NVN's own command encoding, and
// games size their command memory for the latter: Echoes of Wisdom hands some command buffers 2 KB chunks and has no
// out-of-memory handler behind their callback (a null function pointer: it never runs out on the console). So the
// records go to a host shadow of each guest chunk, CMD_SHADOW times its size, and the game sees the shadow's use
// divided by CMD_SHADOW. A chunk's shadow is kept with the chunk's guest address: the game reuses a chunk only once
// the GPU is done with it, and its shadow is reused with it. The game makes new chunks, of up to 512 KB, every time it loads a map
// and uses a small part of most of them: a shadow takes memory as it is written (shadow_back).
#define CMD_SHADOW 8
#define SHADOW_STEP 0x10000ull
#define SHADOW_TOMB 1ull            // a freed entry: probes walk over it, the next insert reuses it
#define SHADOW_DEAD 32              // shadows replaced by a bigger chunk at the same address, waiting for the TTL
#define SHADOW_TTL 600000000000ull  // 10 min (ns) without a write: no list can still be reading it
typedef struct { uint64_t guest, size, host, done, last; int refs; } Shadow;  // done: bytes of the shadow backed by memory
typedef struct { uint64_t host, size, last; } DeadShadow;
static Shadow *g_shadow;
static uint64_t g_nshadow, g_shadow_cap;
static DeadShadow shadow_dead[SHADOW_DEAD];
static int n_shadow_dead;
static pthread_mutex_t g_shadow_lock = PTHREAD_MUTEX_INITIALIZER;

// The game makes new chunks (up to 512 KB) every time it loads a map and never says when a list is done with its
// chunk, so the table only ever grew: one entry per chunk ever seen, its backing memory with it, and none of it
// freed - not even at a reboot (row 4 of docs/LONG_SESSIONS.md). Now a shadow a command buffer still holds
// (refs) is never freed, one nobody has written to for SHADOW_TTL is (a list that has not touched its chunk for
// 10 min is not being recorded into), and the whole table goes at a reboot.
// How long a shadow may sit untouched before it is freed: EOWRECOMP_CMD_SHADOW_TTL=<seconds> to move it.
static uint64_t shadow_ttl(void) {
    static uint64_t ttl;
    if (!ttl) {
        const char *e = getenv("EOWRECOMP_CMD_SHADOW_TTL");
        ttl = e ? (uint64_t)strtoull(e, NULL, 10) * 1000000000ull : SHADOW_TTL;
        if (!ttl) ttl = ~0ull;  // (0 turns the sweep off)
    }
    return ttl;
}

// The range of a shadow that has just been freed, kept for a while: a list recorded into that chunk and sent
// again later arrives with a handle inside it, and is skipped (one line) instead of being walked over freed
// memory. The shadow cannot be rebuilt: what it held is our own record encoding, and the guest only ever had
// NVN's. This ring is what makes a late submission visible instead of a crash.
#define SHADOW_FREED_RING 64
static struct { uint64_t host, bytes; } shadow_freed[SHADOW_FREED_RING];
static int next_freed;

static void shadow_freed_note(uint64_t host, uint64_t bytes) {
    if (!host || !bytes) return;
    shadow_freed[next_freed].host = host;
    shadow_freed[next_freed].bytes = bytes;
    next_freed = (next_freed + 1) & (SHADOW_FREED_RING - 1);
}

static void shadow_block_free(uint64_t host, uint64_t size) {
    if (!host) return;
    shadow_freed_note(host, size * CMD_SHADOW);
    if (size * CMD_SHADOW <= SHADOW_STEP) free((void *)(uintptr_t)host);
    else plat_mem_free((void *)(uintptr_t)host, size * CMD_SHADOW);
}

// The entry of a chunk, or NULL (g_shadow_lock held). Tombstones are skipped: they are not a chain's end.
static Shadow *shadow_at(uint64_t guest) {
    if (!g_shadow_cap) return NULL;
    uint64_t k = (guest >> 8) & (g_shadow_cap - 1);
    for (uint64_t n = 0; n <= g_shadow_cap; n++, k = (k + 1) & (g_shadow_cap - 1)) {
        if (!g_shadow[k].guest) return NULL;
        if (g_shadow[k].guest == guest) return &g_shadow[k];
    }
    return NULL;
}

// Free what nothing has touched for SHADOW_TTL (g_shadow_lock held).
static void shadow_sweep(uint64_t now) {
    int freed = 0, k = 0;
    uint64_t bytes = 0, ttl = shadow_ttl();
    for (uint64_t i = 0; i < g_shadow_cap; i++) {
        Shadow *e = &g_shadow[i];
        if (e->guest <= SHADOW_TOMB || e->refs) continue;  // (empty, tombstone, or a command buffer holds it)
        if (now - e->last < ttl) continue;
        bytes += e->done;
        shadow_block_free(e->host, e->size);  // (its range goes to the freed ring: see shadow_freed_note)
        e->guest = SHADOW_TOMB;
        e->host = e->size = e->done = e->last = 0;
        g_nshadow--;
        freed++;
    }
    for (int i = 0; i < n_shadow_dead; i++) {
        if (now - shadow_dead[i].last < ttl) { shadow_dead[k++] = shadow_dead[i]; continue; }
        shadow_block_free(shadow_dead[i].host, shadow_dead[i].size);
        freed++;
    }
    n_shadow_dead = k;
    if (freed) LOG("[nvn] command shadows: %d unused for %llu s freed (%llu MB of guest chunks)\n", freed,
                   (unsigned long long)(ttl / 1000000000ull), (unsigned long long)(bytes >> 20));
}

static void shadow_grow(void) {  // g_shadow_lock held (open addressing, grown at half full; drops the tombstones)
    uint64_t ncap = g_shadow_cap ? g_shadow_cap * 2 : 4096;
    Shadow *n = calloc(ncap, sizeof *n);
    if (!n) FATAL("nvn: no memory for the command shadow table (%llu entries)\n", (unsigned long long)ncap);
    for (uint64_t i = 0; i < g_shadow_cap; i++)
        if (g_shadow[i].guest > SHADOW_TOMB) {
            uint64_t k = (g_shadow[i].guest >> 8) & (ncap - 1);
            while (n[k].guest) k = (k + 1) & (ncap - 1);
            n[k] = g_shadow[i];
        }
    free(g_shadow);
    g_shadow = n;
    g_shadow_cap = ncap;
}

// The entry of a chunk, made if it is not there yet (g_shadow_lock held). Bounded: a table with no empty slot left
// - every shadow swept, which leaves only tombstones - is rehashed by shadow_grow instead of walked for ever.
static Shadow *shadow_entry(uint64_t guest) {
    for (;;) {
        uint64_t k = (guest >> 8) & (g_shadow_cap - 1), tomb = ~0ull, slot = ~0ull;
        for (uint64_t n = 0; n < g_shadow_cap; n++, k = (k + 1) & (g_shadow_cap - 1)) {
            if (g_shadow[k].guest == guest) return &g_shadow[k];
            if (g_shadow[k].guest == SHADOW_TOMB) {
                if (tomb == ~0ull) tomb = k;
                continue;
            }
            if (!g_shadow[k].guest) { slot = tomb != ~0ull ? tomb : k; break; }
        }
        if (slot == ~0ull && tomb != ~0ull) slot = tomb;  // (no empty slot, but a tombstone to take)
        if (slot == ~0ull) {                              // (every slot holds a live shadow: grow and look again)
            shadow_grow();
            continue;
        }
        g_shadow[slot].guest = guest;
        g_shadow[slot].host = g_shadow[slot].size = g_shadow[slot].done = g_shadow[slot].refs = 0;
        g_nshadow++;
        return &g_shadow[slot];
    }
}

static uint64_t shadow_of(uint64_t guest, uint64_t size, uint64_t *done) {
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&g_shadow_lock);
    if (g_nshadow * 2 >= g_shadow_cap) shadow_grow();
    static uint64_t next_sweep;
    if (now >= next_sweep) {  // (at most once a second: this runs on every AddCommandMemory)
        next_sweep = now + 1000000000ull;
        shadow_sweep(now);
    }
    Shadow *e = shadow_entry(guest);
    e->refs++;
    e->last = now;
    if (e->size < size) {  // (a bigger chunk at the same address)
        if (e->host) {       // the old shadow is left alone - a list may use it - and freed by the sweep
            if (n_shadow_dead == SHADOW_DEAD) {
                shadow_block_free(shadow_dead[0].host, shadow_dead[0].size);
                memmove(&shadow_dead[0], &shadow_dead[1], (SHADOW_DEAD - 1) * sizeof *shadow_dead);
                n_shadow_dead--;
            }
            shadow_dead[n_shadow_dead++] = (DeadShadow){e->host, e->size, now};
        }
        bool whole = size * CMD_SHADOW <= SHADOW_STEP;
        e->host = (uint64_t)(uintptr_t)(whole ? malloc(size * CMD_SHADOW) : plat_mem_reserve(size * CMD_SHADOW));
        if (!e->host) FATAL("nvn: no memory for a %llu KB command shadow\n", (unsigned long long)(size * CMD_SHADOW >> 10));
        e->size = size;
        e->done = whole ? size * CMD_SHADOW : 0;
    }
    uint64_t h = e->host;
    *done = e->done;
    pthread_mutex_unlock(&g_shadow_lock);
    return h;
}

// A list is being executed: the shadow it lives in is in use for as long as the game may send that list again, so
// its entry's `last` is refreshed from here too. Without this a list recorded once and resubmitted every frame (a
// menu's static list) was idle for the sweep's 10 minutes and got freed under a list still reading it - the
// recording refs only cover the command buffer, and executing never touched them (row 4's reserve in
// docs/LONG_SESSIONS.md). The scan is skipped for a host touched a moment ago: refreshing well inside the TTL is
// all that matters, and the same few lists come every frame.
// False when the list cannot be walked: its shadow is gone (a late submission, see shadow_freed_note).
bool nvn_cmdbuf_touch(uint64_t host) {
    if (!host || !g_shadow_cap) return true;
    static struct { uint64_t host, ns; } memo[16];
    static int next_memo, said_freed;
    uint64_t now = plat_now_ns();
    for (int i = 0; i < 16; i++)
        if (memo[i].host == host && now - memo[i].ns < shadow_ttl() / 8) return true;  // (live, and touched lately)
    pthread_mutex_lock(&g_shadow_lock);
    bool live = false;
    for (uint64_t i = 0; i < g_shadow_cap && !live; i++) {
        Shadow *e = &g_shadow[i];
        if (e->guest <= SHADOW_TOMB || !e->done) continue;
        if (host < e->host || host >= e->host + e->done) continue;
        e->last = now;
        live = true;
    }
    for (int i = 0; !live && i < SHADOW_FREED_RING; i++)
        if (host >= shadow_freed[i].host && host < shadow_freed[i].host + shadow_freed[i].bytes) {
            pthread_mutex_unlock(&g_shadow_lock);
            if (!said_freed++)  // (once: from here on the list is skipped without a line)
                LOG("[nvn] command shadows: a list was sent after the sweep freed its shadow (host %llx): skipped\n",
                    (unsigned long long)host);
            return false;
        }
    pthread_mutex_unlock(&g_shadow_lock);
    if (!live) return true;  // (not one of ours: nothing known about it)
    memo[next_memo].host = host;
    memo[next_memo].ns = now;
    next_memo = (next_memo + 1) & 15;
    return true;
}

// A command buffer takes (+1) or leaves (-1) this chunk: only one that is not held can ever be freed.
static void shadow_ref(uint64_t guest, int delta) {
    if (!guest) return;
    pthread_mutex_lock(&g_shadow_lock);
    Shadow *e = shadow_at(guest);
    if (e) {
        e->refs += delta;
        if (e->refs < 0) e->refs = 0;
        e->last = plat_now_ns();
    }
    pthread_mutex_unlock(&g_shadow_lock);
}

// [mem] line: bytes of the command shadows. `live`: what the table's shadows have backed; `replaced`: the ones a
// bigger chunk replaced, still waiting for the TTL, counted whole (an upper bound: what they had backed is not kept).
void nvn_shadow_bytes(uint64_t *live, uint64_t *replaced) {
    uint64_t l = 0, r = 0;
    pthread_mutex_lock(&g_shadow_lock);
    for (uint64_t i = 0; i < g_shadow_cap; i++)
        if (g_shadow[i].guest > SHADOW_TOMB) l += g_shadow[i].done;
    for (int i = 0; i < n_shadow_dead; i++) r += shadow_dead[i].size * CMD_SHADOW;
    pthread_mutex_unlock(&g_shadow_lock);
    *live = l;
    *replaced = r;
}

// Memory for the first `need` bytes of the chunk being recorded into.
static void shadow_back(NvnCmdBuf *cb, uint64_t need) {
    if (need <= cb->hdone) return;
    uint64_t end = (need + SHADOW_STEP - 1) & ~(SHADOW_STEP - 1);
    if (end > cb->hcap) end = cb->hcap;
    if (!plat_mem_back((void *)(uintptr_t)(cb->host + cb->hdone), end - cb->hdone))
        FATAL("nvn: no memory for a command shadow (%llu KB more)\n", (unsigned long long)(end - cb->hdone) >> 10);
    cb->hdone = end;
    pthread_mutex_lock(&g_shadow_lock);
    Shadow *e = shadow_at(cb->mem);
    if (e && e->host == cb->host) {
        if (e->done < end) e->done = end;
        e->last = plat_now_ns();  // (the sweep's only input besides refs: a shadow still being written is in use)
    }
    pthread_mutex_unlock(&g_shadow_lock);
}

NVN(nvnCommandBufferAddCommandMemory) {
    NvnCmdBuf *cb = cb_of(A(0));
    uint64_t mem = HOST(NvnPool, A(1))->storage + A(2), size = A(3);
    if (cb->mem) shadow_ref(cb->mem, -1);  // (the chunk it was recording into: it no longer holds it)
    uint64_t done, host = shadow_of(mem, size, &done);
    if (cb->recording && cb->host) {
        // chain the list being recorded into the new chunk
        shadow_back(cb, cb->used + JUMP_RESERVE);
        CmdRec *j = raw_rec(cb->host + cb->used, CMD_JUMP, sizeof(CmdRec));
        j->x[0] = host;
    }
    cb->mem = mem;
    cb->size = size;
    cb->host = host;
    cb->hcap = size * CMD_SHADOW;
    cb->hdone = done;
    cb->used = 0;
}
NVN(nvnCommandBufferAddControlMemory) { (void)c; }
NVN(nvnCommandBufferGetCommandMemorySize) { RET(cb_of(A(0))->size); }
NVN(nvnCommandBufferGetCommandMemoryUsed) { RET((cb_of(A(0))->used + CMD_SHADOW - 1) / CMD_SHADOW); }
NVN(nvnCommandBufferGetCommandMemoryFree) {
    NvnCmdBuf *cb = cb_of(A(0));
    RET(cb->hcap > cb->used + JUMP_RESERVE ? (cb->hcap - cb->used - JUMP_RESERVE) / CMD_SHADOW : 0);
}
NVN(nvnCommandBufferGetControlMemorySize) { RET(0x10000); }
NVN(nvnCommandBufferGetControlMemoryUsed) { RET(0); }
NVN(nvnCommandBufferGetControlMemoryFree) { RET(0x10000); }
NVN(nvnCommandBufferSetMemoryCallback) { cb_of(A(0))->callback = A(1); }
NVN(nvnCommandBufferGetMemoryCallback) { RET(cb_of(A(0))->callback); }
NVN(nvnCommandBufferSetMemoryCallbackData) { cb_of(A(0))->callback_data = A(1); }
NVN(nvnCommandBufferGetMemoryCallbackData) { RET(cb_of(A(0))->callback_data); }
NVN(nvnCommandBufferSetCommandMemoryCallbackEnabled) { (void)c; }

// Reserve a record. May call back into the guest for more memory, so callers snapshot their
// arguments first.
static CmdRec *rec(Cpu *c, NvnCmdBuf *cb, uint32_t op, uint32_t extra) {
    uint32_t size = (uint32_t)((sizeof(CmdRec) + extra + 7) & ~7u);
    for (int tries = 0; !cb->host || cb->used + size + JUMP_RESERVE > cb->hcap; tries++) {
        if (!cb->callback || tries == 2) FATAL("nvn: out of command memory (need %u)\n", size);
        LOG("[nvn] cmdbuf %llx out of command memory: chunk %llx size %#llx used %#llx, op %u needs %u (callback %llx)\n",
            (unsigned long long)cb->guest, (unsigned long long)cb->mem, (unsigned long long)cb->size,
            (unsigned long long)cb->used, op, size, (unsigned long long)cb->callback);
        uint64_t saved[8];
        memcpy(saved, c->x, sizeof saved);
        c->x[0] = cb->guest;
        c->x[1] = 0;  // NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY
        c->x[2] = (size + JUMP_RESERVE + CMD_SHADOW - 1) / CMD_SHADOW;  // (in the game's units)
        c->x[3] = cb->callback_data;
        guest_call(c, cb->callback);
        memcpy(c->x, saved, sizeof saved);
    }
    shadow_back(cb, cb->used + size + JUMP_RESERVE);
    CmdRec *r = raw_rec(cb->host + cb->used, op, size);
    cb->used += size;
    return r;
}

NVN(nvnCommandBufferBeginRecording) {
    NvnCmdBuf *cb = cb_of(A(0));
    cb->recording = true;
    rec(c, cb, CMD_BARRIER, 0);  // makes sure memory exists; the list starts here
    cb->start = cb->host + cb->used - sizeof(CmdRec);
}
NVN(nvnCommandBufferEndRecording) {
    NvnCmdBuf *cb = cb_of(A(0));
    rec(c, cb, CMD_END, 0);
    cb->recording = false;
    RET(cb->start);
}
NVN(nvnCommandBufferIsRecording) { RET(cb_of(A(0))->recording); }

// ---- generic recorders
typedef struct { uint64_t x[8]; float f[4]; } Snap;
static Snap snap(Cpu *c) {
    Snap s;
    memcpy(s.x, c->x, sizeof s.x);
    for (int i = 0; i < 4; i++) s.f[i] = *(float *)&c->v[i];
    return s;
}
static CmdRec *record(Cpu *c, uint32_t op, uint32_t extra, Snap *s) {
    CmdRec *r = rec(c, cb_of(s->x[0]), op, extra);
    memcpy(r->x, s->x + 1, sizeof r->x);
    memcpy(r->f, s->f, sizeof r->f);
    return r;
}
// record with a copy of `len` bytes from the guest pointer in argument `arg`
static CmdRec *record_copy(Cpu *c, uint32_t op, int arg, uint32_t len) {
    Snap s = snap(c);
    CmdRec *r = record(c, op, len, &s);
    if (s.x[arg] && len) memcpy(r->extra, (void *)(uintptr_t)s.x[arg], len);
    return r;
}
#define PLAIN(name, op) NVN(name) { Snap s = snap(c); record(c, op, 0, &s); }
// NVN calls this backend ignores: the first use of each is logged, so that a missing feature shows up in the log instead of
// in the picture (SetDepthClamp was one of these and burnt the floors of every room with an invisible wall).
#define NOOP(name) NVN(name) { (void)c; static bool said; if (!said) { said = true; LOG("[nvn] ignored: " #name "\n"); } }

// ---- state binding
NVN(nvnCommandBufferBindProgram) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_PROGRAM, 0, &s);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnProgram, s.x[1]);  // host program
}
NVN(nvnCommandBufferBindBlendState) { record_copy(c, CMD_BIND_BLEND, 1, 8); }
NVN(nvnCommandBufferBindChannelMaskState) { record_copy(c, CMD_BIND_CHANNEL_MASK, 1, 4); }
NVN(nvnCommandBufferBindColorState) { record_copy(c, CMD_BIND_COLOR, 1, 4); }
NVN(nvnCommandBufferBindDepthStencilState) { record_copy(c, CMD_BIND_DEPTH_STENCIL, 1, 8); }
NVN(nvnCommandBufferBindMultisampleState) { record_copy(c, CMD_BIND_MULTISAMPLE, 1, 0x18); }
NVN(nvnCommandBufferBindPolygonState) { record_copy(c, CMD_BIND_POLYGON, 1, 4); }
NVN(nvnCommandBufferBindVertexAttribState) { record_copy(c, CMD_BIND_VERTEX_ATTRIB, 2, (uint32_t)A(1) * 4); }
NVN(nvnCommandBufferBindVertexStreamState) { record_copy(c, CMD_BIND_VERTEX_STREAM, 2, (uint32_t)A(1) * 8); }

// (cmd, first, count, const NVNbufferRange*) and the single-binding forms
NVN(nvnCommandBufferBindVertexBuffers) { record_copy(c, CMD_BIND_VERTEX_BUFFERS, 3, (uint32_t)A(2) * 16); }
NVN(nvnCommandBufferBindVertexBuffer) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_VERTEX_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = 1;
    memcpy(r->extra, &s.x[2], 16);
}
// (cmd, stage, first, count, const NVNbufferRange*)
NVN(nvnCommandBufferBindUniformBuffers) { record_copy(c, CMD_BIND_UNIFORM_BUFFERS, 4, (uint32_t)A(3) * 16); }
NVN(nvnCommandBufferBindUniformBuffer) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_UNIFORM_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 16);
}
NVN(nvnCommandBufferBindStorageBuffers) { record_copy(c, CMD_BIND_STORAGE_BUFFERS, 4, (uint32_t)A(3) * 16); }
NVN(nvnCommandBufferBindStorageBuffer) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_STORAGE_BUFFERS, 16, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 16);
}
// (cmd, stage, first, count, const handle*)
NVN(nvnCommandBufferBindTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8); }
NVN(nvnCommandBufferBindTexture) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_TEXTURES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NVN(nvnCommandBufferBindImages) { record_copy(c, CMD_BIND_IMAGES, 4, (uint32_t)A(3) * 8); }
NVN(nvnCommandBufferBindImage) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_IMAGES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NVN(nvnCommandBufferBindSeparateTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8); }
NVN(nvnCommandBufferBindSeparateTexture) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_TEXTURES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
}
NOOP(nvnCommandBufferBindSeparateSamplers)
NOOP(nvnCommandBufferBindSeparateSampler)
NOOP(nvnCommandBufferBindTransformFeedbackBuffers)
NOOP(nvnCommandBufferBindTransformFeedbackBuffer)
NOOP(nvnCommandBufferBindCoverageModulationTable)

NVN(nvnCommandBufferSetTexturePool) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_TEXTURE_POOL, 0, &s);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, s.x[1]);
}
NVN(nvnCommandBufferSetSamplerPool) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_SAMPLER_POOL, 0, &s);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, s.x[1]);
}

// SetRenderTargets(cmd, n, colors[], colorViews[], depth, depthView)
// extra: { u64 tex[8]; NvnTextureView views[8]; u8 has_view[8]; u64 depth; NvnTextureView dview; u8 has_dview }
typedef struct {
    uint64_t tex[8];
    NvnTextureView views[8];
    uint8_t has_view[8];
    uint64_t depth;
    NvnTextureView dview;
    uint8_t has_dview;
} RtRec;
NVN(nvnCommandBufferSetRenderTargets) {
    Snap s = snap(c);
    int n = (int)s.x[1];
    if (n > 8) n = 8;
    RtRec rt = {0};
    const uint64_t *colors = (const uint64_t *)(uintptr_t)s.x[2], *views = (const uint64_t *)(uintptr_t)s.x[3];
    for (int i = 0; i < n; i++) {
        rt.tex[i] = colors && colors[i] ? (uint64_t)(uintptr_t)HOST(NvnTexture, colors[i]) : 0;
        if (views && views[i]) { rt.has_view[i] = 1; memcpy(&rt.views[i], (void *)(uintptr_t)views[i], sizeof(NvnTextureView)); }
    }
    rt.depth = s.x[4] ? (uint64_t)(uintptr_t)HOST(NvnTexture, s.x[4]) : 0;
    if (s.x[5]) { rt.has_dview = 1; memcpy(&rt.dview, (void *)(uintptr_t)s.x[5], sizeof(NvnTextureView)); }
    CmdRec *r = record(c, CMD_SET_RENDER_TARGETS, sizeof rt, &s);
    r->x[0] = (uint64_t)n;
    memcpy(r->extra, &rt, sizeof rt);
}

// viewports/scissors/depth ranges
NVN(nvnCommandBufferSetViewports) { record_copy(c, CMD_SET_VIEWPORTS, 3, (uint32_t)A(2) * 16); }
NVN(nvnCommandBufferSetViewport) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_VIEWPORTS, 16, &s);
    float v[4] = {(float)(int32_t)s.x[1], (float)(int32_t)s.x[2], (float)(int32_t)s.x[3], (float)(int32_t)s.x[4]};
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN(nvnCommandBufferSetScissors) { record_copy(c, CMD_SET_SCISSORS, 3, (uint32_t)A(2) * 16); }
NVN(nvnCommandBufferSetScissor) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_SCISSORS, 16, &s);
    int32_t v[4] = {(int32_t)s.x[1], (int32_t)s.x[2], (int32_t)s.x[3], (int32_t)s.x[4]};
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN(nvnCommandBufferSetDepthRanges) { record_copy(c, CMD_SET_DEPTH_RANGES, 3, (uint32_t)A(2) * 8); }
NVN(nvnCommandBufferSetDepthRange) {
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_SET_DEPTH_RANGES, 8, &s);
    r->x[0] = 0; r->x[1] = 1;
    memcpy(r->extra, s.f, 8);
}
NVN(nvnCommandBufferSetBlendColor) { record_copy(c, CMD_SET_BLEND_COLOR, 1, 16); }
NVN(nvnCommandBufferSetStencilRef) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 0; }
NVN(nvnCommandBufferSetStencilMask) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 1; }
NVN(nvnCommandBufferSetStencilValueMask) { Snap s = snap(c); CmdRec *r = record(c, CMD_SET_STENCIL, 0, &s); r->x[6] = 2; }
PLAIN(nvnCommandBufferSetPrimitiveRestart, CMD_SET_PRIMITIVE_RESTART)
PLAIN(nvnCommandBufferSetAlphaRef, CMD_SET_ALPHA_REF)
PLAIN(nvnCommandBufferSetDepthBounds, CMD_SET_DEPTH_BOUNDS)
PLAIN(nvnCommandBufferSetPolygonOffsetClamp, CMD_SET_POLYGON_OFFSET)
PLAIN(nvnCommandBufferSetLineWidth, CMD_SET_LINE_WIDTH)
PLAIN(nvnCommandBufferSetPointSize, CMD_SET_POINT_SIZE)
PLAIN(nvnCommandBufferSetSampleMask, CMD_SET_SAMPLE_MASK)
PLAIN(nvnCommandBufferSetRenderEnable, CMD_SET_RENDER_ENABLE)
NOOP(nvnCommandBufferSetRenderEnableConditional)
// Depth clamp: the shadow passes turn it on so that casters in front of the light's near plane (the room's missing wall and
// ceiling) still write depth. Ignoring it let the sun through (W1G1_StoreRoom / BackRoom floors burnt white).
PLAIN(nvnCommandBufferSetDepthClamp, CMD_SET_DEPTH_CLAMP)
PLAIN(nvnCommandBufferSetRasterizerDiscard, CMD_SET_RASTERIZER_DISCARD)
NVN(nvnCommandBufferSetConservativeRasterEnable) {  // (the game's only call: its renderer state, off in every screen seen)
    static bool said;
    if ((c->x[1] & 1) && !said) said = true, LOG("[nvn] conservative raster asked for: ignored\n");
}
NOOP(nvnCommandBufferSetConservativeRasterDilate)
NOOP(nvnCommandBufferSetSubpixelPrecisionBias)
NOOP(nvnCommandBufferSetViewportSwizzles)
NOOP(nvnCommandBufferSetStencilCullCriteria)
NOOP(nvnCommandBufferSetColorReductionEnable)
NOOP(nvnCommandBufferSetColorReductionThresholds)
NOOP(nvnCommandBufferSetTiledCacheAction)
NOOP(nvnCommandBufferSetTiledCacheTileSize)
NOOP(nvnCommandBufferSetShaderScratchMemory)
NOOP(nvnCommandBufferSetPatchSize)
NOOP(nvnCommandBufferSetInnerTessellationLevels)
NOOP(nvnCommandBufferSetOuterTessellationLevels)
NOOP(nvnCommandBufferSetProgramSubroutines)
NOOP(nvnCommandBufferSaveZCullData)
NOOP(nvnCommandBufferRestoreZCullData)

static uint64_t copy_row_stride, copy_image_stride;
RT_ON_RESET(cmdbuf_reset) {
    copy_row_stride = copy_image_stride = 0;
    // The guest's command chunks went with the reboot (its memory is wiped): their shadows go too. They used to
    // survive every reboot of the session (row 4).
    pthread_mutex_lock(&g_shadow_lock);
    for (uint64_t i = 0; i < g_shadow_cap; i++)
        if (g_shadow[i].guest > SHADOW_TOMB) {
            shadow_block_free(g_shadow[i].host, g_shadow[i].size);
            g_shadow[i].guest = 0;
        }
    for (int i = 0; i < n_shadow_dead; i++) shadow_block_free(shadow_dead[i].host, shadow_dead[i].size);
    n_shadow_dead = 0;
    memset(shadow_freed, 0, sizeof shadow_freed);  // (a reboot: the guest's handles are gone with it)
    free(g_shadow);
    g_shadow = NULL;
    g_nshadow = g_shadow_cap = 0;
    pthread_mutex_unlock(&g_shadow_lock);
}
NVN(nvnCommandBufferSetCopyRowStride) {
    Snap s = snap(c);
    copy_row_stride = s.x[1];
    CmdRec *r = record(c, CMD_SET_COPY_STRIDES, 0, &s);
    r->x[0] = copy_row_stride; r->x[1] = copy_image_stride;
}
NVN(nvnCommandBufferSetCopyImageStride) {
    Snap s = snap(c);
    copy_image_stride = s.x[1];
    CmdRec *r = record(c, CMD_SET_COPY_STRIDES, 0, &s);
    r->x[0] = copy_row_stride; r->x[1] = copy_image_stride;
}
NVN(nvnCommandBufferGetCopyRowStride) { RET(copy_row_stride); }
NVN(nvnCommandBufferGetCopyImageStride) { RET(copy_image_stride); }

// ---- clears
NVN(nvnCommandBufferClearColor) { record_copy(c, CMD_CLEAR_COLOR, 2, 16); }
NVN(nvnCommandBufferClearColori) { CmdRec *r = record_copy(c, CMD_CLEAR_COLOR, 2, 16); r->x[5] = 1; }
NVN(nvnCommandBufferClearColorui) { CmdRec *r = record_copy(c, CMD_CLEAR_COLOR, 2, 16); r->x[5] = 2; }
PLAIN(nvnCommandBufferClearDepthStencil, CMD_CLEAR_DEPTH_STENCIL)
// ClearTexture(cmd, texture, view, region, color, mask)
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } ClearTexRec;
static void clear_texture(Cpu *c, int kind) {
    Snap s = snap(c);
    ClearTexRec ct = {0};
    ct.tex = (uint64_t)(uintptr_t)HOST(NvnTexture, s.x[1]);
    if (s.x[2]) { ct.has_view = 1; memcpy(&ct.view, (void *)(uintptr_t)s.x[2], sizeof ct.view); }
    if (s.x[3]) memcpy(ct.region, (void *)(uintptr_t)s.x[3], sizeof ct.region);
    if (s.x[4]) memcpy(ct.color, (void *)(uintptr_t)s.x[4], 16);
    CmdRec *r = record(c, CMD_CLEAR_TEXTURE, sizeof ct, &s);
    r->x[6] = (uint64_t)kind;
    memcpy(r->extra, &ct, sizeof ct);
}
NVN(nvnCommandBufferClearTexture) { clear_texture(c, 0); }
NVN(nvnCommandBufferClearTexturei) { clear_texture(c, 1); }
NVN(nvnCommandBufferClearTextureui) { clear_texture(c, 2); }
PLAIN(nvnCommandBufferClearBuffer, CMD_CLEAR_BUFFER)
// DiscardColor(cmdbuf, index): the target's contents become undefined. On the Switch a discarded (compressed)
// target reads back cleared; areas the game then leaves undrawn (e.g. a pit after a floor tile falls away) stay
// black there. Treated as a clear to (0,0,0,0) (EOWRECOMP_KEEP_DISCARD=1: old no-op behaviour).
NVN(nvnCommandBufferDiscardColor) {
    static int keep = -1, logged;
    if (keep < 0) keep = getenv("EOWRECOMP_KEEP_DISCARD") != NULL;
    if (logged < 5) { logged++; LOG("[nvn] DiscardColor index %llu%s\n", (unsigned long long)c->x[1], keep ? " (kept)" : " -> clear"); }
    if (keep) return;
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_CLEAR_COLOR, 16, &s);
    memset(r->extra, 0, 16);
    r->x[2] = 0xF;  // all channels
    r->x[5] = 0;    // float clear
}
NOOP(nvnCommandBufferDiscardDepthStencil)

// ---- draws (all integer arguments fit in x1..x7)
NVN(nvnCommandBufferDrawArrays) { Snap s = snap(c); CmdRec *r = record(c, CMD_DRAW_ARRAYS, 0, &s); r->x[3] = 0; r->x[4] = 1; }
NVN(nvnCommandBufferDrawArraysInstanced) { Snap s = snap(c); record(c, CMD_DRAW_ARRAYS, 0, &s); }
// Debug: EOWRECOMP_TRACE_COUNT=<n> logs the guest call chain of indexed draws with n indices.
static void trace_draw(Cpu *c, uint64_t count) {
    static long want = -2;
    if (want == -2) want = getenv("EOWRECOMP_TRACE_COUNT") ? atol(getenv("EOWRECOMP_TRACE_COUNT")) : -1;
    if (want < 0 || (long)count != want) return;
    static int n;
    if (n++ > 40) return;
    LOG("[trace] draw count %llu lr %llx chain:", (unsigned long long)count, (unsigned long long)c->x[30]);
    uint64_t fp = c->x[29];
    for (int i = 0; i < 14 && fp >= GUEST_LO && fp < GUEST(0x8000000000ull) && (fp & 7) == 0; i++) {
        uint64_t next = *(uint64_t *)(uintptr_t)fp, lr = *(uint64_t *)(uintptr_t)(fp + 8);
        LOG(" %llx", (unsigned long long)lr);
        if (next <= fp) break;
        fp = next;
    }
    LOG("\n");
}

NVN(nvnCommandBufferDrawElements) {
    trace_draw(c, c->x[3]);
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_DRAW_ELEMENTS, 0, &s);
    r->x[4] = 0; r->x[5] = 0; r->x[6] = 1;  // base vertex, base instance, instances
}
NVN(nvnCommandBufferDrawElementsBaseVertex) {
    trace_draw(c, c->x[3]);
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_DRAW_ELEMENTS, 0, &s);
    r->x[5] = 0; r->x[6] = 1;
}
NVN(nvnCommandBufferDrawElementsInstanced) { trace_draw(c, c->x[3]); Snap s = snap(c); record(c, CMD_DRAW_ELEMENTS, 0, &s); }
PLAIN(nvnCommandBufferDrawArraysIndirect, CMD_DRAW_ARRAYS_INDIRECT)
PLAIN(nvnCommandBufferDrawElementsIndirect, CMD_DRAW_ELEMENTS_INDIRECT)
NOOP(nvnCommandBufferMultiDrawArraysIndirectCount)
NOOP(nvnCommandBufferMultiDrawElementsIndirectCount)
NOOP(nvnCommandBufferDrawTransformFeedback)
NOOP(nvnCommandBufferDrawTexture)
PLAIN(nvnCommandBufferDispatchCompute, CMD_DISPATCH)
PLAIN(nvnCommandBufferDispatchComputeIndirect, CMD_DISPATCH_INDIRECT)
NOOP(nvnCommandBufferBeginTransformFeedback)
NOOP(nvnCommandBufferEndTransformFeedback)
NOOP(nvnCommandBufferPauseTransformFeedback)
NOOP(nvnCommandBufferResumeTransformFeedback)

// ---- copies
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; } TexRef;
static void tex_ref(TexRef *t, uint64_t tex, uint64_t view, uint64_t region) {
    t->tex = tex ? (uint64_t)(uintptr_t)HOST(NvnTexture, tex) : 0;
    if (view) { t->has_view = 1; memcpy(&t->view, (void *)(uintptr_t)view, sizeof t->view); }
    if (region) memcpy(t->region, (void *)(uintptr_t)region, sizeof t->region);
}
NVN(nvnCommandBufferCopyBufferToTexture) {  // (cmd, src, dst, dstView, dstRegion, flags)
    Snap s = snap(c);
    TexRef t = {0};
    tex_ref(&t, s.x[2], s.x[3], s.x[4]);
    CmdRec *r = record(c, CMD_COPY_BUFFER_TO_TEXTURE, sizeof t, &s);
    memcpy(r->extra, &t, sizeof t);
}
NVN(nvnCommandBufferCopyTextureToBuffer) {  // (cmd, src, srcView, srcRegion, dst, flags)
    Snap s = snap(c);
    TexRef t = {0};
    tex_ref(&t, s.x[1], s.x[2], s.x[3]);
    CmdRec *r = record(c, CMD_COPY_TEXTURE_TO_BUFFER, sizeof t, &s);
    memcpy(r->extra, &t, sizeof t);
}
NVN(nvnCommandBufferCopyTextureToTexture) {  // (cmd, src, srcView, srcRegion, dst, dstView, dstRegion, flags)
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], s.x[2], s.x[3]);
    tex_ref(&t[1], s.x[4], s.x[5], s.x[6]);
    CmdRec *r = record(c, CMD_COPY_TEXTURE_TO_TEXTURE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
PLAIN(nvnCommandBufferCopyBufferToBuffer, CMD_COPY_BUFFER_TO_BUFFER)
NVN(nvnCommandBufferDownsample) {
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], 0, 0);
    tex_ref(&t[1], s.x[2], 0, 0);
    CmdRec *r = record(c, CMD_DOWNSAMPLE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
NVN(nvnCommandBufferDownsampleTextureView) {
    Snap s = snap(c);
    TexRef t[2] = {{0}};
    tex_ref(&t[0], s.x[1], s.x[2], 0);
    tex_ref(&t[1], s.x[3], s.x[4], 0);
    CmdRec *r = record(c, CMD_DOWNSAMPLE, sizeof t, &s);
    memcpy(r->extra, t, sizeof t);
}
NOOP(nvnCommandBufferTiledDownsample)
NOOP(nvnCommandBufferTiledDownsampleTextureView)
NOOP(nvnCommandBufferResolveDepthBuffer)
// UpdateUniformBuffer(cmd, buffer, size, offset, dataSize, data)
NVN(nvnCommandBufferUpdateUniformBuffer) { record_copy(c, CMD_UPDATE_UNIFORM_BUFFER, 5, (uint32_t)A(4)); }

// ---- synchronization and misc
NVN(nvnCommandBufferFenceSync) {
    // work executes at submit time, so the sync is satisfied once this list has run
    Snap s = snap(c);
    record(c, CMD_FENCE_SYNC, 0, &s);
}
PLAIN(nvnCommandBufferWaitSync, CMD_WAIT_SYNC)
PLAIN(nvnCommandBufferBarrier, CMD_BARRIER)
PLAIN(nvnCommandBufferSignalEvent, CMD_SIGNAL_EVENT)
PLAIN(nvnCommandBufferWaitEvent, CMD_WAIT_EVENT)
PLAIN(nvnCommandBufferReportCounter, CMD_REPORT_COUNTER)
NOOP(nvnCommandBufferReportValue)
PLAIN(nvnCommandBufferResetCounter, CMD_RESET_COUNTER)
NVN(nvnCommandBufferCallCommands) { record_copy(c, CMD_CALL, 2, (uint32_t)A(1) * 8); }
NVN(nvnCommandBufferCopyCommands) { record_copy(c, CMD_CALL, 2, (uint32_t)A(1) * 8); }
NVN(nvnCommandBufferInsertDebugMarker) { (void)c; }
NVN(nvnCommandBufferInsertDebugMarkerDynamic) { (void)c; }
NVN(nvnCommandBufferInsertDebugMarkerStatic) { (void)c; }
NVN(nvnCommandBufferPushDebugGroup) { (void)c; }
NVN(nvnCommandBufferPushDebugGroupDynamic) { (void)c; }
NVN(nvnCommandBufferPushDebugGroupStatic) { (void)c; }
NVN(nvnCommandBufferPopDebugGroup) { (void)c; }
NVN(nvnCommandBufferPopDebugGroupId) { (void)c; }
