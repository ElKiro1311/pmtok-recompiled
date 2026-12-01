# Architecture

This is **static recompilation**, not emulation. The game's ARM64 code is translated to C at build time and
compiled natively; the process that runs is ordinary host code, with a small runtime standing in for Horizon
(the Switch's OS) and for NVN (its graphics API). No CPU is interpreted at run time and no Nintendo file is
part of the repository: the user's own dump supplies the code and data, locally.

```
your own copy of the game, already extracted (exefs/ + romfs/)
        │  start screen: copies them into extracted/, builds extracted/romfs.bin (romfs_build.c)
        ▼
extracted/exefs (+ code), extracted/romfs.bin (data)
                                              │
                     tools/gen.py ────────────┴──► generated/main_000.c … (AArch64 lifted to C)
                                              │
                          host C compiler ────┴──► eowgame.dll/.so/.dylib  (+ address/function tables)
                                              │
       build/pmtok-recomp (runtime, C)  ── loads it, boots nn::init::Start, replaces Horizon + NVN ──► window
```

## 1. Repository layout

| Path | What it is |
|---|---|
| `tools/` | build-time toolchain: NSO reader (`nso.py`), discovery and census (`analyze.py`), the lifter (`lifter.py`), the generator (`gen.py`), per-instruction patches (`patches.py`), tests, and the Python drivers used for play-testing and measurement |
| `runtime/` | the host runtime: entry point, loader, kernel, IPC, services, HLE features, renderer backends, UI |
| `runtime/nvn/` | NVN emulation: object model, command recording, texture formats, and the backends (`vulkan/`, `metal.m` + `renderer.m`) |
| `runtime/nvn/maxwell/` | Maxwell shader binary → MSL / GLSL translator |
| `runtime/hle/` | host implementations and features that sit above the kernel: input, sensors, movies, fonts, live control, frame pacing, font/text patching |
| `runtime/services/` | the Horizon services the game asks for (`fs`, `am`, `hid`, `audren`, `audout`, `acc`, `time`, `hwopus`, …) |
| `runtime/ui/` | start screen, overlay menu, on-screen keyboard, touch controls |
| `runtime/platform/` | the OS-specific bits: threads, memory, crash handler, logging, core pinning, packaged driver |
| `docs/` | technical notes: architecture, tests, measurements, environment variables, release record |
| `tests/` | host unit tests with their own `main()` (fibres, six-axis, the upload pool, AUX) |
| `third_party/` | Dear ImGui, SMAA textures, fonts |

Generated code (`generated/`), game files (`extracted/`, `input/`) and build output (`build/`, `cache/`) are
never committed.

## 2. Build time: from ARM64 to C

### 2.1 The module (`tools/nso.py`, `tools/analyze.py`)

`nso.py` decompresses an NSO (LZ4 blocks in the MOD0 header), builds the in-memory image and exposes the
dynamic section: symbols, relocations and the module's segments. `analyze.eh_frame_functions()` reads the
`.eh_frame` CIE/FDE entries to get the compiler's own function boundaries, which is the most reliable source
of function starts — the code is built without frame pointers, so nothing else gives them.

### 2.2 Finding functions (`tools/gen.py`, `Module.boundaries`)

Four sources are merged and then refined until a fixpoint:

1. `.eh_frame` FDE starts (the compiler's functions);
2. `STT_FUNC` symbols;
3. `R_AARCH64_RELATIVE` relocation targets (pointers the loader fills in: vtables, callbacks);
4. every `BL` target inside `.text`, plus every code address materialized in a register — an `ADR`, or an
   `ADRP` followed within 8 instructions by an `ADD` on the same register. `adr_feeds_br()` excludes the
   `ADR` that only forms a jump table's case base, which is code *inside* a function, not a new one.

Then `scan()` records, per piece, the labels it branches to and the entries it calls out to; any target
outside the piece splits the containing function, and the loop repeats (`rounds` in the log) until nothing new
appears.

### 2.3 The lifter (`tools/lifter.py`)

`Lifter.lift(word, pc)` decodes one instruction word into an `Insn` whose `kind` is one of `op` (C
statements), `asm` (FP/SIMD passed through as inline assembly), `b`, `bcond`, `bl`, `blr`, `br`, `ret`,
`trap`. The top-level dispatch follows the AArch64 encoding groups:

* **data processing (immediate)** — moves, add/sub, logical with bitmask immediates (`decode_bit_masks`
  follows the ARM manual), shifts, bitfield, `ADR`/`ADRP`. `c->x[]` and `c->sp` are the register file; every
  32-bit write zero-extends (guest semantics) via `set_reg()`.
* **branch, exception, system** — `B`/`BL`/`B.cond`/`CBZ`/`TBZ`, `BR`/`BLR`/`RET`, `SVC` → `rt_svc(c, imm,
  pc)`, `BRK` → `rt_brk`, barriers → `__atomic_thread_fence`, `DC ZVA` → `memset`, and the handful of
  `MRS`/`MSR` the guest uses (`TPIDR_EL0`, `NZCV`, `FPCR`/`FPSR`, the 19.2 MHz counter). Anything else raises
  `Unsupported`, which `gen.py` turns into a `rt_udf` trap with the reason in a comment — visible, not silent.
* **loads and stores** — literal, pair, register-offset, unsigned/scaled immediates; SIMD loads/stores go to
  the FP/SIMD path. Exclusives and atomics are the interesting part: `LDXR/STXR` become the runtime's
  `ldx64`/`stx64` helpers (which model the guest's exclusive monitor in `cpu.excl_addr`), `LDXP/STXP` and the
  CAS family become `ldx*`/`stx*`/`cas*`, and ARMv8.1 LSE (`LDADD`, `SWP`, `LDAPR`, …) become the
  `ldadd*`/`swp*`/`lda*` helpers. All of them are sequentially consistent: stronger than any
  acquire/release encoding asks for.
* **FP/SIMD** — two strategies. With `--simd asm` (the default on AArch64 hosts) the instruction is emitted
  in batches as `.inst` with the guest registers loaded into and stored back from the `Cpu` struct around the
  batch (`emit_asm_batch`: up to 9 scratch GPRs, `qN` register loads, NZCV saved/restored), so semantics are
  bit-exact by construction. With `--simd c` the same instruction is lowered to portable C (`simd_c.py` +
  `runtime/simd.h`), which is what x86 builds use; `tools/test_simd.py` differentially tests that lowering
  against Unicorn.

`tools/test_lift.py` and `tools/inventory.py --lift` check the lifter over a whole module and count the
`Unsupported` reasons.

### 2.4 Code generation (`tools/gen.py`)

For each function piece, `scan()` also resolves `br` instructions. A `br` whose register is computed by
nearby arithmetic (`computed_target`) is a jump table: `jump_table()` emulates the bounds check and table
lookup in Unicorn — once per possible index — and collects the targets, with the fake memory of the emulation
backed on demand so pointer chains do not abort. If the table cannot be resolved, the function gets the
**all-instruction fallback**: every word is a label and a `switch (c->pc)` dispatches to it, so the jump lands
somewhere valid. A `br` that loads its target from memory (vtables, `longjmp`, scripting) is legitimate and
stays `rt_dispatch`; one that computes it and is still unresolved is a generation error (`ERROR: br unresolved`), because the game would jump into loose instructions.

`emit_function()` writes C for one function: labels, C for integer instructions, `goto`/`musttail` calls for
branches, `c->x[30] = <return address>` + direct call for a `BL` inside the module and `rt_dispatch` for one
outside it, a `switch` for resolved tables. Very large functions with a jump table are compiled
`optnone` (clang would otherwise spend an hour optimizing tens of thousands of labels). Output is chunked into
files of ~1500 functions / 1.5 MB of C, big functions get a file each, and `write_if_changed()` leaves
untouched files alone so `make` only recompiles what a change affected. A final `<module>_table.c` exports the
sorted address array, the function-pointer array and the count.

### 2.5 Patches (`tools/patches.py`)

`PATCHES` maps a guest address to a function returning replacement C. Every patch first calls
`expect(gen, addr, word)`, which asserts the original instruction word: a patch on the wrong address, or on a
different game build, fails generation loudly instead of miscompiling. Today `PATCHES` is empty — the
mechanism stays because the translation hacks it exists for (and the base project's) need it occasionally.

### 2.6 The game library

`tools/gamelib_entry.c` + the generated chunks are compiled into one shared library (`eowgame.dll`, `.so`,
`.dylib`) that exports three things per module: the sorted guest addresses, the matching `void f(Cpu*)`
pointers, and the count (`runtime/gamelib.h`). `gamelib_load()` finds and loads it (env var, game folder, exe
folder, or packed in the Android APK), checks its id file against the build it was generated from, and hands
the tables to `dispatch_init()`. On Android the library is built on the device by `gamebuild.c`, which drives
the bundled generator and a bundled `zig cc`, streaming progress to the start screen.

The library and the environment variables keep the base project's names (`eowgame.dll`, `EOWRECOMP_*`) on
purpose: the runtime is shared with EoWRecomp, its documentation and tests name them, and renaming them would
break every tool and every note for no gain. The program itself is PMTOK Recomp (`pmtok-recomp.exe`); only
the executable's own file names changed.

## 3. Runtime: how the guest runs

### 3.1 Boot (`runtime/main.c`)

1. A constructor reserves the guest address space before the allocator can take it: the 12.5 GB window at
   `0x7000000000` and the alias region at `0x6000000000`. If either is taken the process re-executes itself
   (`EOWRECOMP_REEXEC`, up to 20 times) for a fresh layout.
2. `rt_paths_init()` resolves the data root and `chdir`s into it; the start screen may run (`launcher_run`).
3. `boot(root)`: `gamelib_load`, `loader_load` (maps the NSO segments at their guest addresses and applies
   relocations), `settings_load`, `kernel_init` (reserves TLS, stack and module regions), `dispatch_init`,
   the optional hooks (map/live, fibres, watchdog), then `nn::init::Start` is found and run on a guest thread.
4. `ui_run()` drives the window and input on the main thread until a reboot is requested; `teardown()` stops
   every guest thread, resets the renderer and all per-boot host state (`RT_ON_RESET` hooks), wipes guest
   memory and boots again (or returns to the start screen).

### 3.2 Address space (`runtime/rt.h`)

Guest addresses *are* host addresses: the module is mapped where it expects to be, so a guest pointer is
usable directly from C and the only job of the memory layer is to keep the layout the game expects.

| Range | Use |
|---|---|
| `0x7000000000`–`0x7320000000` | the window the modules are mapped in |
| `0x7080000000` | HLE stub addresses (`HLE_BASE + 16·i`, one per registered name) |
| `0x7090000000` | TLS blocks (one 0x200-byte block per thread) |
| `0x7092000000` | HLE heap: guest-visible memory owned by host code (`hle_alloc`) |
| `0x7200000000` + 1 GB | the main thread's guest stack; other stacks come from the game's heap |
| `0x7240000000`–`0x7310000000` | the game's heap (`svcSetHeapSize`, up to 3.25 GB) |
| `0x6000000000`–`0x7000000000` | alias / VA-manager region (64 GiB) and where `MapPhysicalMemory` lands |

Every guest address must stay below `2^39`: IPC buffer descriptors carry only 39 bits, so a buffer above that
arrives truncated on the other side and the read lands elsewhere. That constraint is why the alias region
sits below the window rather than above it.

`kernel.c` keeps a sorted region table for `QueryMemory` (unioned on overlap, merged when adjacent, so the
32k chunks of the VA arena do not overflow it), a bitmap of the physically mapped pages of the alias region
(only the pages that change state are touched, so a re-map does not zero what was already written), and the
heap size. Big mappings stay lazily committed; the platform fault handler backs each page on first touch.

### 3.3 Dispatch (`runtime/dispatch.c`)

`rt_dispatch(Cpu*)` is the only way control enters recompiled code. A per-thread direct-mapped cache (4096
entries) in front of a binary search over the module's address table resolves `c->pc` to a `void f(Cpu*)`,
which is entered with `musttail` — so a chain of indirect jumps does not grow the host stack. HLE stubs live
in a reserved address range; the lookup notices, and calls the host function (or a stub that logs
`UNIMPLEMENTED` once and returns 0). `hle_override()` lets an address-keyed host function win over the
generated code (the live control's map hooks use it); `EOWRECOMP_HLE_SKIP` instead filters the name registry,
so a named implementation is not found and the guest's own code runs. A missing function is a
fatal error that dumps the call site, the surrounding word, `lr` with its symbol, and a pseudo backtrace built
from the guest stack.

### 3.4 Kernel (`runtime/kernel.c`)

The kernel is small and only implements what the game uses:

* **handles** — a fixed table of 4096 slots, `0x100 + i`, reference counted. Objects (threads, events,
  sessions, shared memory, transfer memory) are host `calloc`s that live as long as the boot.
* **threads** — one host `pthread` per guest thread, each with its own `Cpu` and a condition variable for
  waits; guest priorities order the wait queues. Stacks are 256 MB on POSIX (guest recursion runs on the host
  stack) and come from the executable's reserved stack on Windows.
* **synchronisation** — `svcWaitSynchronization` over a handle list, `SignalEvent`/`ClearEvent`/`ResetSignal`,
  mutex and condition variable syscalls with Horizon's exact semantics (including that a timed-out
  `KConditionVariable::Wait` leaves the mutex *unheld*), and the address arbiter with its three wait and
  three signal types.
* **memory** — `SetHeapSize`, `MapMemory`/`UnmapMemory` (a copy, since the source is inaccessible while
  mapped), `MapSharedMemory` (zeroed, then the owner's `on_map` fills it), `MapPhysicalMemory` bookkeeping,
  `QueryMemory`, and the `GetInfo` ids the SDK asks for (heap, alias region, used memory including physical
  pages, random, program id).
* **reboot** — stopping the guest is cooperative: `g_rt_unwind` is raised, every waiter is woken, and each
  guest thread longjmps back to `thread_main` at its next safe point (`svc` entry/exit, an HLE call, a kernel
  wait). Recompiled frames are dropped wholesale because their state lives in guest memory, which is wiped
  next.

### 3.5 IPC and services (`runtime/ipc.c`, `runtime/services/`)

Services register themselves into a linker section with the `SERVICE("name:u", handler)` macro, so adding one
is adding a file. A `ConnectToNamedPort` creates a session handle; `SendSyncRequest` parses the guest's
message — both the classic `nn::sf` layout and the newer TIPC one, including buffer descriptors, handles
being copied in and out, and the "return an object" case used to hand out interfaces — then calls the
handler and serialises the reply.

Implemented: `fsp-srv` (a host filesystem view over RomFS and the save folder), `am` (application manager:
display resolution, operation mode, focus, events), `hid` + `hid:sys` (shared-memory controller state,
six-axis handles, keyboard, touch), `set:sys` (language, settings), `audren:u`, `audout:u`, `acc:u0`,
`time:*`, `hwopus` (Opus decoding through libopus), `pl` (system fonts), `vi` (display, layers, vsync),
`sm:` (the service manager itself), and a set of mostly-stubbed ones in `misc.c`.

### 3.6 NVN (`runtime/nvn/`)

The game sees the real NVN API: `nvnDeviceBuilder`, `nvnWindowBuilder`, `nvnMemoryPool`, `nvnTexture`,
`nvnBuffer`, `nvnSampler`, `nvnProgram`, `nvnCommandBuffer`. The runtime keeps those objects in guest-visible
host memory (`SET_HOST`/`HOST` in `nvn.h`), so the game can hold pointers to them and they survive a reboot's
renderer reset only as long as the reset hooks say so.

**Recording.** NVN's command buffer is memory the game provides. `cmdbuf.c` keeps a *shadow* of that memory
(`CMD_SHADOW` times its size) where each call becomes a `CmdRec`: an opcode, the call's integer and float
arguments, and any data copied in (shader bindings, uniform blocks). The guest's own addresses remain valid
handles (`nvnCommandBuffer` handle = address of the first record), which is what lets the game's
out-of-memory callback work as designed. `CMD_JUMP`, `CMD_CALL` and `CMD_END` reproduce the nested lists NVN
supports.

**Execution.** `backend_execute()` walks the records (`exec_list`, with a guard against runaway lists) and
translates each into Vulkan (or Metal) state changes and commands. Around it:

* **submissions** — eight submission slots, each an optional upload command buffer plus the main one,
  signalling a timeline semaphore with its sequence number. The game's fences map to those sequences, so a
  wait only waits for what it needs.
* **redundancy filters** — descriptor sets are allocated from per-submission pools; the dynamic-state filter
  (`ss_need`) only re-issues a `vkCmdSet*` when the value changed; identical vertex ranges and uniform blocks
  are deduplicated per submission.
* **transient memory** — buffers and images that live one frame come from a ring (`vk_transient`): chunks are
  allocated on demand, retired once their submission completes, and re-used. Uploads go through their own
  command buffer so they overlap with the previous frame's GPU work.
* **guest memory on the GPU** — the game's heap is imported as a VkBuffer (`VK_EXT_external_memory_host`) and
  read in place where the driver allows it, with memory pools imported as separate "pieces" in the
  background; where it does not, reads are copied (`guest_copy`, still tracked so a later write invalidates).
* **textures** — `textures.c` maps NVN formats to Vulkan ones, creates images and views on demand, and
  uploads content from guest memory only when it changed: page write tracking (`WRITE_TRACKING`) plus a hash
  of the changed range, with a periodic full hash as a safety net. A texture is never drawn with before its
  first full upload.
* **shaders** — the NVN program/window objects hold the Maxwell code; `translate.c` turns it into MSL or GLSL,
  `shaders.c` compiles the GLSL to SPIR-V with shaderc (with an on-disk cache, `cache/spirv`), reflects the
  descriptor layout out of the SPIR-V, and the pipeline is built on a worker thread. A pipeline key
  `(vs fingerprint, fs fingerprint, state)` is recorded and the next run prewarms it during the loading
  screen.
* **presentation** — the game image goes to the window through an optional post chain: SMAA 1x (edges, weights,
  neighbourhood blend, three full-screen passes at the image's own size) when the Video tab's antialiasing is SMAA, and
  an AMD FSR 1 upscale (EASU + RCAS) when the window is larger than the internal resolution (`exec.c`, `post_process`).
  The internal resolution scale, the aspect mode (`ASPECT_UNLOCKED` fills the window, `ASPECT_ORIGINAL` keeps a centred
  16:9 box), the upscaler and the antialiasing mode are the Video tab's settings; the Metal backend does the same with
  MetalFX.
* **counters and pacing** — the game times its GPU work with `nvnCommandBufferReportCounter`. Each counter
  also records a GPU timestamp where it sits in the stream, and the value the game reads is the real GPU time
  (calibrated into host-clock terms) rather than the host time it happened to be translated at; that is what
  keeps the game from deciding it is slow and dropping to 30 fps. `vk_pace_frame` does the same for waits.

**The shader translator** (`runtime/nvn/maxwell/translate.c`) reads the NVN header + shader program header,
then instruction groups of four 64-bit words, and emits a program whose registers are plain variables.
Straight-line code becomes straight-line source; shaders with branches become a `switch (pc)` state machine
with explicit SSY/PBK/PCNT stacks. The GLSL dialect is produced by rewriting the MSL spelling
(`glsl_rewrite`: `as_type` to `as_u`/`as_f`, `float4` to `vec4`, casts, stage I/O), so both backends share one
translator and `tools/test_translate.c` can assert the MSL text is identical to the MSL-only reference and
that the GLSL compiles and validates.

### 3.7 Audio (`runtime/services/audio.c`, `audren_aux.c`)

`audren:u` is a CPU mixer modelled on Ryujinx's renderer: voices decode PCM16, PCM float and DSP ADPCM wave
buffers, resample to the renderer's rate (4-point Hermite), apply their biquad filters and mix into their
mix's buffers with per-channel volumes; sub mixes route into their destination mix, deepest first, and the
final mix goes through the device sink's downmix to stereo and into an SDL audio stream. Reverb (effect type
4) is implemented with Ryujinx's delay-line network and parameter tables. The AUX effect (type 2) is the one
where the *game* is the DSP: `audren_aux.c` implements the send/return ring protocol exactly as the SDK's
`ReadAuxBuffer`/`WriteAuxBuffer` expect, one block per frame, so the game can process it on the CPU.

Two event/timing contracts matter more than the mixing: `RequestUpdate` must answer with a well-formed output
buffer (wrong section sizes make the SDK abort), and the renderer's event must be signalled once per rendered
frame or the game stops feeding voices. `audout:u` is separate: buffers are queued, copied into an SDL stream,
and released once the stream has drained below its target, so the host queue plays the role of the hardware
queue. `hwopus` decodes the game's `.opus` streams into PCM for audren.

### 3.8 Input, sensors, display timing

`hid` reports a docked Switch: only player 1's full-key Npad reports connected. The state comes from the
bindings (`hle/bindings.c`: keyboard and gamepad tables, rebindable from the menu and stored in the settings
file), the attached SDL gamepad read by position, the touch overlay, and the scripted input the test tools
push. `sixaxis.c` produces the 200 Hz six-axis samples the foldable-arms tutorial reads, from the pad's real
sensors, from the right stick (a virtual tilt), or flat, per the `gyro` setting. `vi.c` provides the display,
the layers and the vsync event the frame loop waits on.

### 3.9 Interface (`runtime/ui/`)

The start screen (`launcher.mm`) is where a fresh installation happens: it asks for the folder with the
user's extracted game (exefs and romfs), checks the main module's build id, copies the files, builds the data
image (`romfs_build.c`) and the game library (`gamebuild.c`), and keeps PLAY disabled until that worked. The overlay menu (`menu.mm`) is Dear ImGui drawn on
the render thread after the game image, with tabs for Controls (including live rebinding), Video, Audio and
Quit — the tab ids and which ones are greyed out come from the base project, so a page an unimplemented
feature would need simply is not shown; `osk.mm` is the on-screen keyboard (also used for the game's own name
entry, through `swkbd`), `touch.mm` the phone controls. Fonts are the user's own system font dump or bundled
substitutes; nothing Nintendo ships.

### 3.10 Platform layer (`runtime/platform/`)

Threads (naming, affinity, performance hints on Android), guest memory reservation and commit, page
protection for write tracking and watchpoints, the crash handler with an alternate signal stack, the log
redirection, symbol lookup and backtraces, Android JNI glue and the packaged driver, Linux/macOS/Windows
specifics. `runtime/cpu.h` defines the guest register file and the `LD*`/`WST*` memory accessors every
generated function and every runtime component uses.

## 4. Testing and measurement tooling

| Tool | What it does |
|---|---|
| `tools/regression.py` | the image regression gate: boots hidden, takes three screenshots (title, kart, Toad Town) and compares them against references with a colour-histogram intersection, a black-ratio bound and a vertical high-frequency energy bound (none of them time-sensitive); prints OK/FAIL, exit code 1 on failure |
| `tools/try_run.py` | one run for everything: N seconds hidden and silent, optional screenshots and scripted input, then frames presented, mean/worst-1%/worst frame, FATAL and unimplemented lines, and per-screenshot black/colour statistics |
| `tools/live.py` | live control: starts the game with `EOWRECOMP_LIVE`, then sends orders (buttons for N ms, stick, wait, screenshot, mark, map, quit) through files and waits for each one's acknowledgement |
| `tools/map_tour.py` | visits every map in the RomFS through the live `MAP` order, timing the load and capturing a screenshot per map, into a CSV plus contact sheets |
| `tools/pacing.py` | frame-pace measurement over a fixed route (title → kart → the panoramic Toad Town view), with the per-category breakdown of `EOWRECOMP_VK_PROF` |
| `tools/passes.py` | summarises a `EOWRECOMP_DEBUG_FRAME` log (`build/run_shot.log`): consecutive draws grouped by fragment-shader hash and render target, so one can see the pass structure of a frame as a table |
| `tools/memcmp.py` | private-memory growth comparison between two executables, measured from outside over a fixed idle itinerary |
`test_lift.py`, `test_simd.py`, `test_translate.c`, `test_shaders.c`, `test_astc.c`, `test_vk_pipelines.c` | unit and differential tests: every instruction word of a module through the lifter; the portable FP/SIMD lowering against Unicorn; the shader translator against its MSL reference plus shaderc/SPIRV-Tools; ASTC decoding against a reference; pipeline creation |
| `tests/test_aux.c`, `test_fiber.c`, `test_sixaxis.c`, `test_uppool.c` | host tests for the pure logic (AUX ring protocol, fibre scheduler, sensor filter, upload worker pool) |

## 5. Cross-cutting rules

* **Guest address == host address.** Anything that maps guest memory must respect the window, the alias
  region and the 2^39 limit; nothing may allocate inside them.
* **No host lock is held across a call into the guest.** HLE functions that need host state take it, drop it,
  and only then return to the guest; the reboot's unwind depends on this.
* **Per-boot state goes in an `RT_ON_RESET` hook.** Settings, the window, the GPU device and cached
  environment lookups survive a reboot; everything that points into guest memory does not.
* **A draw never sees a texture that has not been fully uploaded.** Deferred uploads are allowed; a first
  draw with a partially uploaded texture is not.
* **Anything touching `runtime/nvn` or `runtime/hle` is verified with `tools/regression.py`** before it is
  committed, and the result is recorded; a change is only "done" once it was *seen* working.