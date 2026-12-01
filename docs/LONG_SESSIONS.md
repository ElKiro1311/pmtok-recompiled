# Long sessions: what can still grow or fill up

Static audit of `runtime/` (everything except `renderer.m`/`metal.m`) after the three
stress-test fixes (5f71736, 5e9504c, eecc57b): programs by content, threads
returning stack/TLS/object, lazy command-list shadows. Nothing here is fixed yet —
this document only lists what a read-through of the code shows. Every row was checked
line by line; quotes are verbatim. Rows 1-10 are the ones worth reviewing first.

Severity = how soon a 20 h session notices it (saves, then hangs, then memory).

## 1. OpenFile leaks the host fd and the HostFile — saving stops when the fd table fills

`runtime/services/fs.c:692` (fsp-srv `case 8: // OpenFile(mode)`):

```c
        int fd = open(p, (mode & 2) ? O_RDWR : O_RDONLY);
        if (fd < 0) { resp->result = errno_result(); break; }
        HostFile *f = calloc(1, sizeof *f);
        f->fd = fd;
        strlcpy(f->path, p, sizeof f->path);
        ipc_return_object(resp, service_new("IFile", file, f));
```

The `file()` handler implements cmds 0-4 (Read/Write/GetOffset fakes/fsync/ftruncate/SetSize);
the game's Close (cmd 20) falls into `runtime/services/fs.c:508`:

```c
    default: LOG("[fs] IFile cmd %u (ok)\n", req->cmd);
```

and `fs.c` sets no `svc->on_close` (only `audio.c:1360` and `opus.c:94` set one in the
whole runtime), so `close(f->fd)` is never called: every guest file close leaks one
host fd + one `HostFile` (~530 B). `case 9: // OpenDirectory` (fs.c:702) does the same
with `opendir()`'s `DIR *` + `HostDir`. Only `CreateFile` (fs.c:670) closes its fd.

- Grows: per save write, per autosave, per opened directory — once per guest Open.
- Limit: the host fd table (UCRT `open()`: 512 by default, 8192 max).
- At the limit: `open()` fails → `errno_result()` → the game's own save-error path
  (file open fails, save fails); the runtime does not crash.
- Emptied by: nothing (not even `RT_ON_RESET` — `save_reset` only clears `saves[8]`).
- Player: after hundreds of saves/autosaves (a 20 h session autosaves thousands of
  times, easily >512 Opens) saving silently starts failing.
- Fix: handle IFile cmd 20 / IDirectory cmd 2 (Close) — `close(f->fd); free(f);` —
  or set `svc->on_close` on the IFile/IDirectory services (the audout pattern).
- **Fixed in 0.11.5** (5e97635, merged into `ui` as 2bd9aa8): the services go with the second option —
  `svc->on_close = file_close` / `directory_close` (`runtime/services/fs.c:716/728`) close the host fd,
  the `DIR *` and free their struct when the game closes the last session of the object.

## 2. Closing any other kernel object frees the handle but not the object

`runtime/kernel.c:60`:

```c
void handle_close(uint32_t h) {
    ...
    KObject *o = handles[h].o;
    if (o && o->type == KOBJ_THREAD && ((KThread *)o)->ended) thread_reap((KThread *)o);
```

The handle slot returns to the free list, but the KObject itself is only reaped for
ended threads. `runtime/ipc.c:54` drops the session ref and calls the optional hook:

```c
    if (s && --s->refs == 0 && s->on_close) s->on_close(s);
```

with `on_close` set in exactly two places (`audio.c:1360`, `opus.c:94`). Every other
`service_new` object (every KSession from every `RegisterClient`, every stub service,
every IFile above) and every `KEvent`/`KMutex`/`KSemaphore` from `svc 0x45 CreateEvent`
(`kernel.c:973-981`, which hands out two handles per event) leaks its calloc'd object
forever.

- Grows: per object create/close — menus, movies (4 events per decoder), audio,
  service registrations.
- Limit: none (malloc heap); `handle_alloc` FATAL at 4096 handles (`kernel.c:35`) is
  not reached because closed handles are reused — the leak is memory + fds (row 1),
  not handles.
- Player: RAM creeps (~0.5-1.5 KB per closed object); noticeable after many hours.
- Fix: a `kobj_free(o)` in `handle_close` for the reaped types, plus a default
  `on_close` in `service_new` that frees the service object.
- **Fixed (058d294)**: `handle_close` now returns the object whose last reference went away and `svc 0x16` frees it with
  `kobj_free` OUTSIDE `g_klock` (a service's teardown joins threads that lock the kernel). Every object type
  goes through its `destruct` hook: `KEvent`/`KTransferMem` with `free`, a session with `session_destroy`
  (drops its service, frees the `Domain` when it was the last session sharing it, frees the `KSession`), and
  `service_release` frees the `Service` and its name at zero references. `KSharedMem` keeps a reference of its
  own: the runtime holds the pointer (hid, time) and hands the handle again.
- **Fixed (2nd pass, 8e0c231, the reviewer's D1)**: the `Service` of a domain's slot 1 had no reference of its own, so
  `session_destroy` skipped its release and the domain's loop started at index 2 — a `Service` (and its name) per
  session converted to a domain was left behind. `ConvertCurrentObjectToDomain` gives slot 1 a reference of its
  own, every session releases its own (close message or `CloseHandle`), and the domain releases slot 1 exactly
  once when its last session goes. Exercised: one regression converts **9** domains (`appletOE`, `pctl`,
  `pctl:s`, `pctl:a`, `pctl:r`, `prepo:u`, `time:u`, `fsp-srv`, `acc:u0`) and closes them.
- **Fixed (2nd pass, 9bc6512, the reviewer's D2)**: `ipc_handle_request` took the `KSession` from `handle_get` with no
  reference, so a guest thread closing that handle meanwhile freed the session under the request (`svc 0x16` →
  `session_destroy` → `handler` on freed memory). The request now takes a reference under `g_klock`, serves it
  (`ipc_serve`) and drops it at the end, freeing the session only if that was the last one. Not observable in the
  game (a guest closing a session it is using is UB on the console too): checked by compiling and by the image
  test and the stress run.

## 3. Program/pipeline tables: no full guard — the same infinite `while` the comments already record

`runtime/nvn/vulkan/exec.c:1903` and its insert loop (exec.c:1956):

```c
#define PROG_TAB 32768   // 31: a long session filled 4096 and the search while loop never ended
...
    while (prog_tab[slot].key && prog_tab[slot].key != h) slot = (slot + 1) & (PROG_TAB - 1);
```

`PIPE_TAB 65536` carries the same confession (exec.c:2182: `// 31: 8192 filled up in a
long session (the while never ended)`) and the same unguarded open-addressing insert.
Nothing evicts from `prog_tab`/`pipe_tab`/`same_tab` (only `dead_pipes` rotates, row 6).

- Grows: per unique (program/pipeline) content; 27-B (content fingerprint) bounds it
  by the game's real variant count instead of by address churn, but 20 h across every
  zone, battle and menu is exactly the case that has never been measured.
- Limit: 32768 / 65536 entries.
- At the limit: **hang** — the insert `while` spins forever (already happened at the
  old 4096/8192 sizes).
- Emptied by: `RT_ON_RESET` (`keys_reset`), not mid-session.
- Fix: cap the probe (`for (int i = 0; i < PROG_TAB; i++)`) and evict LRU, or at worst
  log + reuse the slot instead of spinning.
- **Fixed (a102cf6)**: every probe (`prog_probe`, `same_probe`, `pipe_probe`) reads at most the table's entry count and
  returns `found` / the first free slot / `full`. An insert that finds no room takes `tab_evict_slot()` — the
  cursor's slot, i.e. the oldest region — and logs one line per boot. The Prog/Pipe that loses its slot is not
  freed (draws, pipe keys and the prewarm may still point at it); it stops being found by key and the next draw
  makes another one. The seven unguarded probes in this file became calls to those three.

## 4. Command-list shadows: one entry per chunk ever seen, never freed, not even on reboot

`runtime/nvn/cmdbuf.c:39-44`:

```c
#define CMD_SHADOW 8
typedef struct { uint64_t guest, size, host, done; } Shadow;
static Shadow *g_shadow; static uint64_t g_nshadow, g_shadow_cap;
```

`shadow_of()` (cmdbuf.c:46-76) keys by guest address, grows the table at half full, and
when a chunk grows it re-reserves and drops the old shadow on purpose ("the old shadow
is left alone - a list may use it"). The header states the driver: "the game makes new
command chunks of up to 512 KB **every time it loads a map**". `cmdbuf.c` has an
`RT_ON_RESET` hook, but it only resets `copy_row_stride/copy_image_stride` — the shadow
table and its backing memory survive reboots.

- Grows: per map load (new chunk addresses), plus one abandoned reservation per chunk
  growth. A 20 h session with a map load every ~2 min ≈ 600 chunks; reservations are
  lazy (`shadow_back`) but entries are never released.
- Limit: none; a FATAL exists only if a new reservation fails
  (`cmdbuf.c:68 "nvn: no memory for a %llu KB command shadow"`).
- Player: steady RSS creep (tens of MB per 10 h on top of the flat 4 MB steady set).
- Fix: LRU-free shadows older than N seconds since their last use, and free the whole
  table in `cmdbuf_reset`.
- **Fixed (5738f46)**: every entry carries `refs` (a command buffer holds that chunk) and `last` (its last write);
  `shadow_sweep`, at most once a second, frees the shadows with no holder untouched for `SHADOW_TTL` (10 min,
  `EOWRECOMP_CMD_SHADOW_TTL`) over a tombstone the next insert reuses, and the replaced reservation of a chunk
  that grew goes to a 32-slot dead ring freed by the same sweep. `cmdbuf_reset` frees the table and the ring.
  Measured: one regression with the TTL at 30 s freed 29 shadows / 1 MB mid-run with the image intact.
- **Fixed (2nd pass, db4a954)**: the refs only covered recording, so a list recorded once and *resubmitted* (a menu's
  static list) could be swept while `exec_list` was still walking it. Executing counts as use now:
  `nvn_cmdbuf_touch`, called at the start of every list and at each `CMD_JUMP`, refreshes that shadow's `last`
  (after a cheap host memo, so the table is scanned for a list at most once every TTL/8). The insert probe of
  `shadow_of` is bounded too: a table holding only tombstones rehashes (`shadow_grow`) instead of walking for
  ever. Tested with `EOWRECOMP_CMD_SHADOW_TTL=5` (5 s instead of 10 min): **three minutes standing in
  `W1G1_KinokoTown`** — 37,564 draws, 0 skipped, 30.0 fps, 3 sweeps; and **`tools/battle.py 0`** from the basement
  save to the forest (rings, attacks, dialogues, movie): "OK: forest loaded and the game is still alive", 0
  skipped draws, 5 sweeps, no crash.
- **Fixed (3rd pass, correction 4)**: a list sent *after* the sweep took its shadow (more than the TTL without
  being re-recorded) used to be walked over freed memory. The freed range now goes to a 64-entry ring
  (`shadow_freed_note`, every way a shadow block is freed) and `nvn_cmdbuf_touch` returns false when a list's
  handle falls inside one: `exec_list` skips that list and says so once. Rebuilding the shadow is not possible —
  what it holds is our own record encoding and the guest only ever had NVN's — so this is a skip, not a copy.
  The Metal executor (`renderer.m` `exec_list`) has the same two touches now (start of a list, every `CMD_JUMP`):
  not compiled or run here (Vulkan/Windows only), reviewed by eye. Tested at `EOWRECOMP_CMD_SHADOW_TTL=1` (1 s,
  10x the pressure of the previous test): three minutes in `W1G1_KinokoTown`, **37,817 draws, 0 skipped, 30.0 fps,
  4 sweeps and no skip line** — the late-submission case did not happen; regression OK 12:49.

## 5. Samplers: `vkCreateSampler` per game sampler, no destroy anywhere

`runtime/nvn/vulkan/textures.c:1240-1243`:

```c
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    d->backend = (void *)s;
```

A grep of every `runtime/*.c` counts `vkCreateSampler` 2 (this one + `vk_default_sampler`)
and **zero** `vkDestroySampler` (also zero for DescriptorPool, CommandPool, Semaphore,
QueryPool, PipelineCache — the pipeline cache at `device.c:411` is created and saved but
never destroyed).

- Grows: per `nvn::Sampler` the game creates (per material set / per zone load, if the
  game rebuilds samplers per zone — the exact frequency needs one in-game count).
- At the limit: driver object table grows; AMD tolerates a lot but each sampler is
  driver memory + a slot.
- Emptied by: nothing mid-session.
- Fix: cache samplers by the packed `SamplerDesc` (like `vk_default_sampler` already
  caches the two defaults) instead of creating one per object.
- **Fixed (87ba8c5)**: `vk_sampler` hashes what the description asks the driver for (`sampler_key`: filters, wrap modes,
  LOD range, bias, anisotropy, compare, border colour) and looks it up in a 1024-slot cache before creating
  anything; a hit costs no `vkCreateSampler` at all. The cache owns them (nothing destroys a sampler, the device
  survives a reboot). Census: title → kart → Toad Town ask for **16** distinct descriptions in one regression.

## 6. `dead_pipes` full: leaks one pipeline per overflow, on purpose

`runtime/nvn/vulkan/exec.c:2381-2387`:

```c
static DeadPipe dead_pipes[64]; static int ndead_pipes;
...
    if (ndead_pipes == 64) {
        ...
        LOG("[vk] dead_pipes full: leaking 1 temporary pipeline\n");
```

Temp pipelines (battles/menus create them whenever the current Prog flips) are parked
here and destroyed 3 sequences later (exec.c:2399-2403); when 64 are pending at once
each extra one is leaked with its layout + descriptor set.

- Grows: during shader-churn windows (loading screens, first battle in a new area).
- Player: the LOG line appears; each event is a few KB of driver memory forever.
- Fix: ring buffer — destroy the oldest parked pipe when full.
- **Fixed (1f25149)**: the list is a heap array that first collects what the GPU has finished with and then grows
  (doubling, one line) when 64 are genuinely waiting, under a mutex (workers add, the frame collects — the
  static array was raced). No pipeline is dropped: the only case that still leaks is a failed `realloc`, and
  that says so once.

## 7. IAudioRenderer has no per-object close; the 9th renderer is silently untracked

`runtime/services/audio.c:1163-1169`:

```c
static Renderer *g_rens[8];
...
        if (r && !g_rens[i]) { g_rens[i] = r; r = NULL; }
```

and `case 0` of the audren service (audio.c:1084-1112) creates the renderer with its
own `pthread_create` + SDL stream + mix buffers and returns `service_new("IAudioRenderer", ...)`
with **no `on_close`** (only audout has one, `audio.c:1360`). If the game ever closes
and reopens the renderer mid-session, the thread keeps running (it reads guest audio
memory every 2 ms) until `RT_ON_RESET audio_reset`, which joins only the *tracked*
eight; a 9th renderer's thread is never joined and never stops.

- Grows: per renderer close/reopen (EOW keeps one per session, so this is mainly a
  reboot/9th-slot hazard, plus the noted "(reverb delay lines leak)" in `audio_reset`).
- Fix: set `svc->on_close` on IAudioRenderer to stop+free that renderer.
- **Fixed (3ff38dd)**: the teardown of `audio_reset` is `renderer_free` now and `svc->on_close = renderer_close` untracks and
  frees the renderer the game closes (the `mine` check of `audout_close`: a reboot that already freed it does not
  get a second one). `g_rens` is a list that grows instead of eight slots, so a renderer opened while another is
  still open is tracked too — the "9th renderer" is gone. Not exercised by this game (it keeps one renderer for
  the whole session: no `[audren] renderer closed` in a regression), so it was checked by compiling and the
  image test only.

## 8. Unknown service names: one fresh stub service (and handle) per call

`runtime/ipc.c:38-40`:

```c
static Service *service_find_or_stub(const char *name) {
    ...
    Service *s = service_new(name, NULL, NULL);
```

Every `RegisterClient`/`GetService` for a name the runtime does not implement callocs a
new stub Service each time it is asked (the guest closes the handle, but per row 2 the
object leaks).

- Grows: per call for stub names (which ones are stubs in EOW depends on what the game
  queries — check `svc: "..."` lines in a long log).
- Fix: one shared stub per name, created once.
- **Fixed (05574e5)**: `stub_service` keeps one `Service` per unimplemented name in a 64-slot table (it holds a reference of
  its own, so the sessions that come and go do not free it) and logs the name the first time; the table's reset
  drops the ones no session of the old boot holds. Checked: one regression asks for a single stub name
  (`prepo:u`) and logs it once.

## 9. PMP3 variant tables `vprogs`/`vpipes`: realloc-doubling, freed only on reboot

`runtime/nvn/vulkan/exec.c:2673` (and the identical block at 2686):

```c
    if (nvprogs == cap_vprogs) {
        cap_vprogs = cap_vprogs ? cap_vprogs * 2 : 256;
        vprogs = realloc(vprogs, (size_t)cap_vprogs * sizeof *vprogs);
    }
```

One entry per unique PMP3 vertex/fragment binary ever seen; freed by `keys_reset`
(`free(vprogs); free(vpipes); nvpipes = cap_vpipes = 0;`) at reboot only. Bounded by the
game's content, so the 20 h risk is "grows to full content coverage and stops", not
unbounded — kept here because the `realloc` only goes up within a boot.
- **Bounded by content, not fixed (ae586c3, checked).** An entry is one variant: `VProg` is 216 B and `VPipe` ~800 B (it
  carries the 692-B `PipeKey`), so the pair is a few hundred KB even at the caps. Measured in a 10-minute tour
  (`tools/stress.py 2 8 10`, 62 map jumps, 53 maps' worth of content): **99/185** programs/pipelines at boot →
  **297/767** and still there eight minutes later (the doubling caps of the two `realloc`s are at 512 and 1024
  slots by then: 0.3 MB). It converges with content coverage as the row said, and the slack is at most one factor
  of two.

## 10. Event pairs handed to the guest without keeping the write end closeable

`runtime/services/misc.c:31` and `runtime/services/audio.c:1074` share the pattern:

```c
static uint32_t new_event_handle(void) { uint32_t w, r; kernel_create_event_pair(&w, &r); return r; }
```

Only the read handle goes back to the guest; the write handle stays open forever from
the guest's point of view (`svc CloseHandle` never sees it) plus its two KEvents (row 2).
`audio_device` cmds 4/11/12 call it per request; the `misc.c` callers (pctl/ndev side)
were not listed — **still to check**: grep `new_event_handle()` call sites and one long
log's handle census.
- **Checked**: the callers are the five `new_event_handle()`/`new_event()` helpers (`misc.c:12`,
  `hid_set.c:8`, `am.c:34`, `audio.c:1053`) — seven sites in all with `audio.c:1074` (`audio_device` 4/11/12).
  None of them signals the event, so the writable handle was pure loss.
- **Fixed (0ab21d1)**: `kernel_create_event(handle, owned)` makes ONE handle, the guest's readable end; the runtime never
  needs a writable one because it is the one calling `kernel_signal`. `owned` gives the runtime its own
  reference (the renderers, the vsync clock, the am: message queue hold the pointer and signal it): it is
  released where their owner dies (`renderer_free`, `audout_free`), so the object is freed with the last of its
  guest handles. `kernel_create_event_pair` is gone and so are the seven write handles.

## Checked and fine (no action)

- **kernel region table**: bounded by design — adjacent same-kind maps merge
  ("the VA manager maps its arena in small chunks and a 1024-slot table would
  otherwise overflow", kernel.c:200-206) and `region_remove` compacts (`nregions--`,
  kernel.c:237); it is mutexed (`regions_lock`).
- **`uppool.c`**: worker pool started once, `up_enqueue()` runs the chunk inline when
  the queue is full (uppool.c:48-57); all state under `up_lock`.
- **`live.c`**: one detached thread, fixed command set, all state in atomics; the SHOT
  wait is bounded (<= 8 s, live.c:178).
- **`movie.c`**: extractor/decoder host objects freed in the guest dtors (`ex_dtor`,
  movie.c:446-456, fix 5); decoder buffers go back to a 64-slot reuse pool instead of
  the HLE heap (movie.c:550-572); objects tracked for reboot (`movie_reset`,
  `g_movie_objs[2][32]`); `MediaData` dtor zeroes the guest slot so address reuse gets
  a fresh object (movie.c:67-71); `MediaData` entries capped at 32.
- **audio out**: `audout_close` via `on_close` (audio.c:1360) is the correct teardown
  pattern — the one fs.c should copy. **opus**: same pattern (opus.c:94).
- **kernel handle table**: closed handles return to the free list and are reused; the
  4096 FATAL is a live-handle cap, not a churn cap.
- **threads**: `thread_reap` returns stack/TLS/object (the eecc57b fix); `tls_spare`
  recycles TLS slots ("the game makes about 16 threads every time it loads a map").
- **shaders.c**: `calloc/free` pairs in the translator paths are balanced; the named
  module `cache[64]` overflow (shaders.c:515) silently stops caching, and the number of
  named built-in modules is ~10.
- **RT_ON_RESET census** (what a reboot reaps): hle heap, fiber, input pad object,
  movie, pl fonts, sixaxis, vi, cmdbuf strides (partial — see row 4), nvn device state,
  descriptor/sampler pools, am queue, audio renderers (tracked ones), fs mounts,
  saves, hid/time shmem handles.
- **fs save slots**: `saves[8]` fixed, `nsaves` bounded by `sizeof saves`.

## Not read yet (honest list)

Files not opened (or only grepped) in this pass, so they may hold more rows:
`runtime/main.c`, `runtime/loader.c`, `runtime/dispatch.c` (reset hook grepped only),
`runtime/bindings.c`, `runtime/platform/*.c`, `runtime/hle/map_jump.c`,
`runtime/hle/input.c` (middle), `runtime/hle/sixaxis.c`, `runtime/hle/fiber.c` (read in
an earlier session, not re-verified now), `runtime/hle/output_scale.c`,
`runtime/hle/astc.c`, `runtime/hle/texpatch.c`, `runtime/hle/fps60_scripts.c`,
`runtime/hle/fps60_time.c`, `runtime/hle/framepace.c`, `runtime/hle/swkbd.c`,
`runtime/hle/applets.c`, `runtime/hle/vi.c`, `runtime/hle/pl.c` (middle),
`runtime/services/hid_set.c` (grep only), `runtime/services/am.c`,
`runtime/services/audren_aux.c`, `runtime/nvn/tegra.c`, `runtime/nvn/formats.c`,
`runtime/nvn/nvn_boot.c`, `runtime/nvn/maxwell/translate.c` (head/tail + greps),
`runtime/nvn/maxwell/glsl.c`, `runtime/nvn/vulkan/exec.c` (about 1200 of 6137 lines:
the middle — job queues, `chunks[]` ring (its seq-gated trim was seen), readback and
occlusion queues, `gcopy[]`, counter slots — greps + areas only), `textures.c` (middle),
`objects.c` (middle), `device.c` (areas), `movie.c` lines 699-962.

Open questions tied to rows: how often EOW creates samplers (row 5), which services end
up stubs (row 8), which callers use `new_event_handle()` (row 10), the real unique
Prog/Pipe counts over 20 h (row 3 — a one-line census log would answer it without
changing behaviour).
