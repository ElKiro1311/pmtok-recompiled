# Audit — what the game can ask for that the recompilation cannot do

Static audit of the `ui` branch, written against base `5ee9dd8` and landed as six commits
(`129fdf8..cdcaf27`, 2026-11-25), pinned build **0100A3900C3E2000 v0**
(main `bdd6dc7da7a69290`, subsdk0 `a4b620d9c140a4ac`, sdk `86a2afd863c99062`). No game was started and no
screenshot was taken: everything here comes from disassembly (Capstone), the generator's own machinery
(`tools/gen.py`), the runtime's source and the playthrough logs of the live sessions
(25 `game.log` files of recorded runs, 17 MB in total: story tours, battles and menus).

Nothing is fixed in this document — each row ends with the proposed fix, not with a change. The measurement
scripts live in `build/audit/` (a git-ignored scratch directory: they are hand-run against the extracted
images, and the `.json` files they write are what the tables quote).
Sections are numbered as in the assignment: 1 indirect branches, 2 C++ exceptions, 3 instruction census,
4 services and HLE, 5 NVN, 6 Maxwell. Severity is per row: **high** = fires in a recorded playthrough or
is on the path of a normal action, **medium** = plausible in a normal playthrough, reachability unverified
where not stated, **low** = needs an unusual event.

## 1. Indirect branches

**How they are lifted** (`tools/lifter.py:283-319`, `tools/gen.py:428-556`):

| guest | emitted C | what resolves the target |
|---|---|---|
| `bl T` (in text) | `c->x[30] = a+4; f_T(c);` | the generator: a direct call, no dispatch |
| `bl T` (outside) | `c->x[30] = a+4; c->pc = T; rt_dispatch(c);` | runtime |
| `blr xN` | `c->pc = xN; c->x[30] = a+4; rt_dispatch(c);` | **runtime**, every time |
| `br xN` | `c->pc = xN; musttail return rt_dispatch(c);` (or a `switch`/`goto` when a table was resolved) | table if the generator resolved one, else runtime |
| `br x30` | `return;` — lifted as a **return**, unless the address is in `BR_X30_KEEP` | nothing: x30 is not even read |
| `ret` | `return;` | nothing: x30 is not read |

`rt_dispatch` → `dispatch_slow` → `dispatch_lookup` is an **exact** binary search over the addresses the
generator emitted (`runtime/dispatch.c:150-181`); a miss is `FATAL: no function at %llx (lr=…)` with a
dump of the target's memory and a guest pseudo-backtrace (`dispatch.c:160-181`). An address becomes an
entry point when (`tools/gen.py:612-644` + the fixpoint loop at `:647-665`): it is in the eh_frame
function table, or an `STT_FUNC` symbol, or **the addend of any `R_AARCH64_RELATIVE` relocation** (so
every vtable/function-pointer table the module carries is automatically dispatchable), or the target of a
`BL`, or an `ADR`/`ADRP+ADD` pair inside .text, or a branch target that falls outside its own function.

Jump tables are recovered by emulating the function's first instructions with Unicorn (`gen.py:98-…`,
`SCRATCH_MEM` at `:26` with a hook that maps unread pages to a fake pointer); a resolved table becomes a
`switch`, and every function that owns a table also gets the all-instruction fallback
(`labels = set(range(entry, end, 4))`, `gen.py:484-486`, emitted as the `L_dispatch` switch at
`:546-550`), so a case the emulation missed still reaches the right instruction. That fallback is
**internal to the function**: the dispatch table the runtime searches is `{name}_fn_addrs[] = order` — the
sorted function starts and nothing else (`gen.py:715-723`) — so a branch arriving from *outside* at a
mid-function address is a miss even inside a table-owning function. The rule that a `br` whose register is
built with `ADD`/`ADR` and stays unresolved is a **build error** (`br_add_pending`, marked at `gen.py:412-416`,
reported at `:728-733` "br unresolved (looks like a table)") is what keeps that from being discovered in play;
the rule's own comment records the numbers (`gen.py:560-563`: **main: 71 tables resolved, 1832 left to the
all-instruction fallback**) and explicitly excuses "legitimate brs with no table (longjmp, AngelScript,
threads…)" (`:729-730`), which are exactly the sites analysed below.

**Census** — Capstone pass over all three images (`build/audit/sec1_br2.py`, results in
`build/audit/{main,subsdk0,sdk}_branches.json`; the entry set above is rebuilt inside the script, so a
"not a dispatch entry" verdict here means what the running runtime would find):

| module | .text words | dispatch entries | `ret` | `blr xN` | `br xN` |
|---|---|---|---|---|---|
| main | 2,499,120 | 26,672 | 25,779 | 26,371 | 5,185 |
| subsdk0 | 897,572 | 13,302 | 10,444 | 3,955 | 4,297 |
| sdk | 1,376,796 | 34,121 | 29,527 | 10,989 | 9,272 |

Where each `br`/`blr` takes its target (same pass; the buckets are the tracer's verdict on the
instruction that last wrote the target register, and the rows add up to the `br`+`blr` totals):

| how the target is produced | main | subsdk0 | sdk |
|---|---|---|---|
| a register loaded from another register — a vtable slot, a container cell, a callback field | 29,158 | 4,007 | 11,548 |
| a GOT slot: `import` = the relocation names an undefined symbol (the loader fills it), `def`/`word` = a slot inside the image | 958 (631 import) | 3,777 (507 import, 3,259 defined) | 7,839 (9 import, 7,799 defined) |
| a pointer the **caller** left in a register (a callback argument; the tracer finds no store in the function) | 739 | 37 | 198 |
| the register modified by `ADD` — a switch-table delta, or a pointer adjustment | 608 | 336 | 543 |
| an `LDP` pair (a saved frame, a context block) | 76 | 87 | 106 |
| a load from this function's own frame (`[sp, #…]`, `[x29, #…]`) | 17 | 8 | 27 |
| **total `br` + `blr`** | **31,556** | **8,252** | **20,261** |

Two cross-cuts the same pass measures, used in the findings below: of the GOT/pointer slots some `br` reads,
the ones that hold **0 in the image with no relocation** (so only code can fill them) are **326 in main, 6 in
subsdk0, 25 in sdk**; the jump tables that resolve **entirely** to dispatch entries are **1 in main, 3,264 in
subsdk0, 7,802 in sdk**; and the sites where `ret`/`br x30` finds x30 loaded from something other than the
function's own frame are **2 in the whole game** (both in sdk).

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| **`ret` ignores x30: it is compiled to a host `return;`** (`gen.py:540`, `:448-451`). Any guest idiom that re-arms the link register before returning — a veneer that returns to a different caller, `setjmp`/`longjmp`, a hand-written trampoline, a context switch — goes back along the **host** call chain instead of the value in x30 | the function comes home to the wrong caller and the guest's own call chain silently diverges; no FATAL, no log, no assertion — the symptom is a game that keeps running with an inconsistent stack of "who called me", typically a hang or a corrupt object minutes later. **The mechanism is proven, not theoretical**: `runtime/hle/fiber.c:1-5` records that the SDK's `DispatchFiberContext` does a bare `ret` into the other context's x30 and that in this runtime that "returns into the wrong C caller", which crashed with `c0000005 accessing 0` when W1C1_LostForest loaded; fix 30 HLE'd the fibre switch with host fibres, and §2 shows the same shape ending an exception | **low** today, and measured so: with the fibres HLE'd, only **two** sites in the whole game load x30 from something other than their own frame — sdk `longjmp` at `0x700a4d8c80` (deliberately kept as a real branch) and sdk `0x700a4cef00` (libunwind's context restore, §2) — but it is a standing trap for any new library or module | make the rule structural instead of a hand-written address list: when a function writes x30 from a non-frame base (`[xN]` with N≠sp/x29) and contains a `ret`, emit `if (c->x[30] != <the address the host would return to>) rt_x30_mismatch(c, a);` — a counted log line, so the divergence names itself the first time it happens |
| **`longjmp` lands on an address that is not a dispatch entry — measured, and one of them is the JPEG decoder.** sdk `0x700a4d8c80` (`longjmp+0x3c`, kept in `BR_X30_KEEP`, `lifter.py:20-23`) is `ldp x29, x30, [x0, #0x50]; ldr x2, [x0, #0x68]; mov sp, x2; … br x30`: x30 is the value `setjmp` stored, i.e. **the instruction after the `bl setjmp`**. Following every reference to `setjmp`/`longjmp` in the three modules (the definitions, the import slots and the thunks that read them — `build/audit/sec1_setjmp3.py`) there are **7 call sites in the whole game, 4 of them `setjmp`, and none of their 4 landing pads is a dispatch entry** (the entry rules add `BL` *targets*, never return addresses; the `L_dispatch` fallback is internal to a function, so it cannot receive an outside branch): `0x700a034600` in `nn::image::JpegDecoder::Decode`, `0x700a034dec` in `nn::image::JpegEncoder::Encode`, `0x700a315f28` in `fnt_Execute+0x84` (FreeType), `0x700a51d1c0` in `__nnmusl_CreateThread+0x22c`. The matching `longjmp` calls sit in `nn::image::detail::HandleLibjpegError` (`0x700a0317a4`), `BAZOutlineSmooth+0x3ac` and `__nnmusl_ExitThread+0xf4` | `FATAL: no function at 700a034600` and the process dies, while the console's decoder just returns an error code and the game carries on. This is the class the task notes already recorded ("`longjmp` de libjpeg … «FATAL: no function at …»"), and the four addresses above are the complete set of landing pads that would produce it | **medium**: reaching `Decode` is normal (it is what shows a JPEG), and only the error path is needed — a truncated or unsupported JPEG in the RomFS, in an album photo, or a corrupt save thumbnail. The 25 logs never show it, which only means no JPEG was rejected in those runs | one rule in the generator: for every call to a `setjmp`/`_setjmp`/`sigsetjmp`-family function (found through the thunks, as this census does), add `site + 4` to `start_set` — it adds exactly 4 addresses here and repairs error recovery in libjpeg, FreeType and the musl thread starter at once. The `br x30` at `0x700a4d8c80` then needs no exception list. (HLE-ing `setjmp`/`longjmp` onto the runtime's own `jmp_buf` machinery, `kernel.c:260-280`, is the heavier alternative) |
| **one branch target is a weak-undefined import, which the loader leaves at NULL**: sdk `0x700a526c2c` branches through the GOT slot of `nnosGetDefaultUserExceptionStackForApplication`; `loader.c:136-146` binds weak-undefined imports to `0` | `br` to address 0 → `dispatch_slow` → `FATAL: no function at 0` (the dump is short because `pc < 0x100` skips the memory peek, `dispatch.c:163`) — a hard stop, not a degraded frame | **low** (it is the only such site among the 1,147 branch sites that go through an import thunk — 631 + 507 + 9 — and the 25 logs never show it: the game installs the user exception handler only on dev/debug paths) | for the weak-undefined imports that are **branched to** (this census lists them exactly), bind the slot to a `return 0` host stub rather than to NULL — cheap, and it turns a fatal pointer into a value the caller can live with |
| **326 branch sites in main read a pointer slot that is 0 until some code fills it** (no relocation, so the image really is 0; e.g. main `0x700021eda0` ← `0x70017dedb0`, `0x700025bad4` ← `0x70017e8f00`; 6 in subsdk0, 25 in sdk) | if the game reaches one of those before the writer (an init order the Switch happens to satisfy, a reboot path in the port that does not), the branch goes to 0 → the same `FATAL: no function at 0` | **low** (the recorded playthroughs, the reboot test and the loading stress never hit one) | nothing structural; add the "br to a slot that was never written" case to the crash dump (the dump already prints x8 and x0 — printing whether the slot is in `.data`/`.bss` and whether it is still 0 would name the culprit immediately) |
| **the 608 sites in main whose target register is built with `ADD`** (602 `br` + 6 `blr`) are the switch tables the generator resolves by emulation — for main that is the only path, because its table bases are computed rather than `ADRP+ADD` (only 1 table in main resolves statically, against 3,264 in subsdk0 and 7,802 in sdk). The `blr` ones are *calls* through a computed pointer, and the build-time check covers `br` only | an unresolved `br` in this class stops the build (good); an unresolved computed `blr` calls whatever the arithmetic produced, which for a member-function pointer is `entry + 4/8` — a mid-function address → `FATAL: no function at …` | **low** (member-pointer adjustments of that shape are rare in this code base; the 6 sites are the whole population) | extend the ADD-nearby rule to `blr` as a **warning** list in the build log (`gen.py:412-416`, `:728-733`), and in `dispatch_slow` say explicitly when the missed address is `entry + k` of a known function — that one word ("mid-function of X+0x…") turns a 30-minute hunt into a one-line diagnosis |
| **the `br x30` → `ret` rule is a heuristic with a hand-maintained exception list** (`lifter.py:20-23`: `BR_X30_KEEP = {0x700a4d8c80}`, born from `FATAL: no function at 700009dbd8`). The 6 AngelScript natives in main are `ldur x30, [sp, #-0x68]; br x30` at `0x700009df5c, …e1d4, …e434, …e66c, …e8c0, …eb00` — x30 comes from a *saved script frame*, and the value points into the middle of a main function, which is exactly why treating them as returns is right | if a future `br x30` restores x30 from a context (the longjmp shape) it would be silently turned into a host return: the guest's intended target never runs and the caller chain is wrong — the mirror image of the bug the exception list exists to fix | **low** (measured: no `br x30` with a non-frame x30 write exists in the three modules today) | replace the address list with the same structural test as row 1: `br x30` is a return only if the last write of x30 in that function is a frame load (`[sp, …]`/`[x29, …]`); otherwise emit a real `br`. Then `BR_X30_KEEP` disappears and longjmp is handled by the rule |
| **vtable and callback dispatch — 44,713 sites across the three modules — is only correct as long as every stored pointer is a function entry** | it holds because the generator turns every address the module itself materialises into an entry (relocation addend, `ADR`, `ADRP+ADD`), and the C++ ABI thunks (`virtual thunk to …`) are real symbols. It breaks for a pointer that exists only at run time as an arithmetic result | **low** (44,713 sites, and not one produced a miss in the 25 playthroughs, the reboot test or the loading stress) | keep it as is; the cheap insurance is the `dispatch_slow` message improvement above, since the failure mode is already fatal and loud |

**Is any of this a hit a normal playthrough would take?** Nothing in this section fires on a clean run — the
25 logs contain no `no function at` line. The closest is the JPEG landing pad (`0x700a034600`): reaching
`JpegDecoder::Decode` is ordinary, so the port dies the first time it is handed a JPEG libjpeg rejects, and
that has not happened in the recorded runs.

### Method (section 1)

* `build/audit/sec1_setjmp3.py <module>` — every reference to `setjmp`/`longjmp` (the definition, the import
  slots from the relocations, and the `adrp`+`ldr` thunks that read those slots), the `bl`/`b` sites that
  reach them, and whether `site + 4` — the landing pad `longjmp` returns to — is in the entry set. Output
  `build/audit/{main,subsdk0,sdk}_setjmp2.json`; main and subsdk0 have **no reference at all** to either
  name, the sdk has 7 call sites. `sec1_setjmp.py`/`sec1_setjmp2.py` are the earlier attempts (direct
  symbols only, and a thunk pattern that required the load and the `adrp` to use the same register).
* The entry-set reconstruction is cross-checked against a measured crash: `0x700009dbd8`, the address of the
  `FATAL: no function at 700009dbd8` that fix 7 recorded, comes out **not** an entry in this reconstruction,
  as it must.
* `build/audit/sec1_br2.py <module>` — one Capstone pass over .text (`skipdata` so literal pools do not
  stop it), a 40-instruction rolling window to find what wrote the target register, the jump-table readers
  (relocation-backed 8-byte entries, 32-bit delta tables, GOT slots), and the entry set rebuilt with
  `gen.py`'s rules. Run with CWD `../recomp/tools` and the venv python; `c++filt` from
  `/c/msys64/ucrt64/bin` for the names. Output: `build/audit/{main,subsdk0,sdk}_branches.json` (the counts
  in the tables are those files).
* Disassembly of the named sites: Capstone windows around `0x700009df5c`, `0x700009e1d4`, `0x700009e8c0`,
  `0x700009eb00` (main) and `0x700a4d8c80` (sdk) — quoted above.
* Read: `tools/lifter.py:20-23, 283-319`, `tools/gen.py:98-…`, `:428-460`, `:482-556`, `:612-644`,
  `:647-690`, `:690-735`, `runtime/dispatch.c:150-200`, `runtime/loader.c:136-178`, `runtime/kernel.c:260-280`.

## 2. C++ exceptions

**What the port provides: nothing, and nothing is needed for the calls themselves.** There is no host
implementation of any `__cxa_*` or `_Unwind_*` name — the HLE table is filled from the `.hle_impls` section
(`runtime/dispatch.c:30-46`, `runtime/hle/hle_symbols.txt` is empty, and `grep -i cxa runtime/` only finds
the reboot's host-side unwinding) — so the whole ABI resolves through `loader.c:resolve()` to the **sdk's own
recompiled code**: 72 exception symbols are defined there, `__cxa_throw` (`0x700a4c9d60`),
`_Unwind_RaiseException` (`0x700a4ce680`), `_Unwind_Resume` (`0x700a4ce8b0`), `__gxx_personality_v0`,
`_Unwind_SetIP`/`_Unwind_SetGR`/`_Unwind_GetIP`, `std::bad_alloc`'s vtable, and the rest. Those calls run as
ordinary guest functions and work: `__cxa_guard_acquire/release` — 3,094 of main's 3,118 ABI sites — are
plain functions with no unwinding, which is why static-local initialization is fine.

**Where it breaks is the last step, and it is the same step §1 already describes.** The chain, measured
(`build/audit/sec2_cxx.py`, `sec2_unwind.py`, `sec2_restore.py`):

```
__cxa_throw          0x700a4c9d60  builds the unwinder control block (the "GNUCC++" class,
                                    the type info, a resume address at +0x68)
  bl _Unwind_RaiseException from __cxa_throw+0x70 = 0x700a4c9dd0   (0x700a4ce680)
     → the libunwind walker (0x700a4ce760: phase 1 search, phase 2 cleanup and install)
        → __gxx_personality_v0 finds the catch and sets the landing pad with _Unwind_SetIP
           → 0x700a4cbc6c: b 0x700a4cee74     the one and only tail-branch into the restore routine
0x700a4cee74: ldp x2,x3,[x0,#0x10] … ldp x28,x29,[x0,#0xe0]   every callee-saved register
0x700a4ceeb0: ldr x1,[x0,#0xf8] ; mov sp, x1                  the caught frame's stack pointer
0x700a4ceeb4: ldp d0,d1 … ldr d31,[x0,#0x208]                 the whole SIMD file
0x700a4ceefc: ldp x0,x1,[x0] ; ret  @0x700a4cef00             x30 was loaded from [x0,#0x100]
```

That `ret` **is** the landing-pad jump: the unwinder put the address of the `catch` block in x30 and returns
into it. §1 measured that this port compiles `ret` as a host `return;` and never reads x30 — and this is one
of only two sites in the entire game where x30 arrives from a context rather than from the frame (the other
is `longjmp`). So the restore does happen (registers, `sp` and `d0-d31` all get their new values inside
`Cpu`), and then control **returns to the compiled caller** instead of to the pad: `_Unwind_RaiseException`
finishes, hands a reason code back to `__cxa_throw`, and `__cxa_throw` calls `std::terminate`.

**Census** — every call to an ABI function, direct or through the module's import thunk
(`build/audit/{main,subsdk0,sdk}_cxx.json`):

| module | ABI call sites | throws (`__cxa_throw`) | catches (`__cxa_begin_catch`) | `_Unwind_Resume` | `std::terminate` | other notable |
|---|---|---|---|---|---|---|
| main (the game) | 3,118 | **0** | 11 (`0x70000011b8`, `0x700000ac70`, `0x700000ac94`, `0x700000ed60`, …) | 0 | 1 | guards 3,094, `__cxa_demangle` 1, `__cxa_bad_typeid` 1 |
| subsdk0 (multimedia) | 12 | 0 | 0 | 0 | 0 | guards 12 |
| sdk (nn + libc++abi) | 2,392 | **155** | 133 | 603 | 119 | `__cxa_allocate_exception` 157, `__cxa_rethrow` 102, **`__throw_bad_alloc` 36**, `bad_alloc` ctor 7, `__cxa_call_unexpected` 21, `_Unwind_RaiseException` 4 |

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| **a thrown exception is never caught: it ends the process.** The restore routine at sdk `0x700a4cee74` loads the landing pad into x30 and `ret`s at `0x700a4cef00`, and `ret` here is a host return (§1) — so the `catch` body never runs, `__cxa_throw` falls through to `std::terminate`, and `abort()` lands in the port's own `SIGABRT` handler (`dispatch.c:272-274`) | the game dies with a fault report whose backtrace is the runtime's (`rt_fault_report`/`plat_terminate`; on Android the comment at `platform/android.c:4` notes the frames come from the host unwinder and the module is `libmain.so`). The report never says "exception", so the hunt begins with no clue — and the 11 `catch` blocks the game wrote never run | **medium-low, and unexercised**: 155 throw sites exist, all in the sdk, and the most ordinary triggers are `__throw_bad_alloc` (36 sites — the failure path of `new` and of the containers) and `__cxa_rethrow` (102). Across the 25 logs there is no `SIGABRT` report, no `terminate` line and no `no function at` line, so no recorded run ever took a throw; the OOM recorded in §5 was in the host NVN layer and does **not** imply a guest `bad_alloc` | two pieces, in order. **(a)** a counted `LOG` at `__cxa_throw` (`0x700a4c9d60`) printing the exception class and the thrower: one line, no behaviour change, and the first real throw becomes a named event instead of an anonymous abort (the runtime already maps guest names to addresses with `guest_sym()`, `dispatch.c:78`). **(b)** the repair: give `0x700a4cef00` a `PATCHES` entry (`gen.py:495-497`) that does `c->pc = c->x[30]; rt_dispatch(c);` — on its own that turns the anonymous abort into `FATAL: no function at <pad>`, which names the catch block — and make the pads dispatchable by adding the call-site landing pads of the `.gcc_except_table`/LSDA tables (the same tables the personality routine reads) to `start_set`, the way `eh_frame_functions()` already enumerates functions. With both, a throw is caught |
| **the game's own recovery code assumes the throw arrives**: main has 11 `__cxa_begin_catch` and 10 `__cxa_end_catch` sites and **no throw of its own** — it is catching what the sdk throws (its `nn::image`, filesystem and container calls). It also reads exception information for its own reporting: `GetExceptionLineNumber` (id `0x108`) is used at `main+0x5a7a00`, an id the port already knows from the map-jump handler (`runtime/hle/map_jump.c:355`) | the `catch` bodies — recovery for a failed decode, a missing file, a failed allocation — do not run: the paths that recover on the console reach `std::terminate` in the port | **medium-low**: the same events as the row above. That main only catches says its authors expected throws from the sdk, so "never thrown" across 25 runs is coverage luck, not a guarantee | nothing of its own: the fix above restores all 11 sites at once, which is the argument for doing (b) and not only (a) |
| **`std::terminate` has 119 call sites in the sdk**, plus `__cxa_call_unexpected` 21, `__cxa_pure_virtual`, `__cxa_bad_cast`, `__cxa_deleted_virtual` — all defined there and all ending in `abort()` | the same anonymous death, whether the cause is an uncaught exception, a pure-virtual call or a `noexcept` violation | **low** (each needs an exception or a vtable bug first; none fired in the logs) | the named-event log of (a) extended to the terminate entries gives the guest `lr` that reached terminate, which is where the real bug is |
| **the guards — 3,094 of main's 3,118 sites — are fine**: `__cxa_guard_acquire`/`release`/`abort` are ordinary sdk functions with no unwinding, and the logs show nothing about them | nothing | — | — |

**Is any of this a hit a normal playthrough would take?** No: no recorded run threw. It is in this audit
because the machinery is present in the game (11 catches), the failure is a process exit with a misleading
report, and the fix is two patches rather than a redesign.

### Method (section 2)

* `build/audit/sec2_cxx.py <module>` — every symbol matching `cxa|_Unwind|personality|__gxx|9terminatev|
  pure_virtual|bad_alloc`: its definition (and size), its import slot, the `adrp`+`ldr` thunk that reads the
  slot, and every `bl`/`b` site that reaches any of them. Output `build/audit/{main,subsdk0,sdk}_cxx.json`,
  which is what the census table quotes.
* `build/audit/sec2_unwind.py`, `sec2_restore.py`, `sec2_callers.py` — the body of `_Unwind_RaiseException`
  and its callee, the full disassembly of the restore routine at `0x700a4cee74`, and the single
  tail-branch into it, from `0x700a4cbc6c`.
* `build/audit/sec2_glue.py` — every site in the sdk where `sp` is replaced and control then leaves
  (10; the eight `std::num_put::do_put` ones are ordinary epilogues). libunwind's restore is found by
  `sec2_restore.py` instead, because its `mov sp, x1` is followed by the SIMD reload before the `ret`.
* Read: `runtime/dispatch.c:30-46` (the HLE impl table), `:70-76` (`hle_unimplemented` logs
  `[hle] UNIMPLEMENTED … -> returning 0`, and no such line names a `__cxa_*`), `:272-274` (SIGABRT →
  `abort()`), `runtime/platform/*.c` (`plat_terminate`, the SIGABRT handler), `runtime/hle/map_jump.c:355`,
  `tools/gen.py:495-497` (the `PATCHES` hook: one guest instruction → host code).
* Logs: over the 25 `game.log`, `grep -iE "cxa|_Unwind|terminate|bad_alloc|throw|SIGABRT"` → no hits.


## 3. Instruction census: what the port cannot lift, and what it would cost

Four paths decide the fate of a guest word (`tools/lifter.py`, `tools/gen.py:75-80`,
`runtime/dispatch.c:277-285`):

| the word is | what the generator emits | what happens when it runs |
|---|---|---|
| something the decoder knows | C statements (or `asm` for the SIMD helpers, `simd='asm'`) | runs |
| something it refuses (`Unsupported`) | `rt_udf(c, 0x…); /* reason */` and `stats['unsupported'] += 1` | `FATAL("undefined instruction / trap at %llx")` → `plat_fatal_notice()` → `abort()` |
| `udf` (the encoding itself) | `rt_udf(c, 0x…)` (`lifter.py:199`) | the same FATAL |
| `brk` | `rt_brk(c, imm, 0x…)` (`lifter.py:325-327`) | `FATAL("brk #%u at %llx")` → abort |
| `svc` | `rt_svc(c, imm, 0x…)` | the HLE syscall path (section 4) |

`Unsupported` is caught **per instruction**, so a refused word still lets its function be generated: the
trap only fires if that word is executed. Both traps are `noreturn` — there is no degraded mode, the
process ends.

Two censuses were run. **The shipped one** — the generated C the build produced on 2026-11-24
(`../recomp/generated/`, valid for this branch: `git diff --stat HEAD main -- tools/lifter.py
tools/gen.py tools/patches.py` is empty):

| module | chunks | lines of C | entries in the resolver table | `rt_svc` | `rt_brk` | `rt_udf` |
|---|---|---|---|---|---|---|
| main | 435 | 3,174,600 | 26,726 | 0 | 0 | 0 |
| subsdk0 | 160 | 1,181,612 | 13,595 | 0 | 0 | 0 |
| sdk | 171 | 1,831,902 | 34,987 | 61 | 0 | 0 |
| **total** | **766** | **6,188,114** | **75,308** | **61** | **0** | **0** |

**The potential one** — every word of the `.text` of the three modules, decoded with the port's own
lifter (`build/audit/sec3_decode_census.py`; Capstone runs alongside as a cross-check, not as the judge):

| module | `.text` words | liftable | refused | `udf` words | `brk` words |
|---|---|---|---|---|---|
| main | 2,499,120 | 2,459,587 | **0** | 39,533 (39,477 inside a function extent) | 0 |
| subsdk0 | 897,572 | 881,385 | **1** | 16,186 (2,672) | 0 |
| sdk | 1,376,796 | 1,337,723 | **0** | 39,012 (9,509) | 0 |
| **total** | **4,773,488** | **4,678,695** | **1** | **94,731** (51,658) | **0** |

The one refusal is `0x33e425af` at `0x700818eb54`, and it is not an instruction: it lies in the
16-byte alignment padding in the tail of `quantizeLines_v8` (`0x700818e9a0`, next resolver entry
`0x700818eb60`), immediately after a `ret`, it is an encoding the ARM spec leaves undefined (Capstone
refuses it too), no branch in the module targets it, it is not an entry of the resolver table — and the
generated code itself treats it as **data**: `LD32(0x700818eb54ull)` at
`generated/subsdk0/subsdk0_104.c:7164` and `:7299`. So on the pinned build the game's code asks for
nothing the lifter cannot do, in 4.77 M words and in the 36 distinct shapes the lifter refuses
(`extr`, `bitfield N`/`bitfield opc`, `movw hw`/`movw opc`, `logical imm N=1 32-bit`,
`ldst reg pac`, `ldst reg option`, `exclusive pair / CAS encoding`, `lse o3 opc`, `pair opc 3`,
`ldr simd literal opc 3`, `ldst multiple opcode`, `dp3 op54`, `mrs`/`msr <register>`,
`pstate/system`, `exception`, `scratch exhausted`, `reserved bitmask`, …).

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| **A refused word is the end of the game, not a visual glitch**: `rt_udf` → `FATAL` → `abort()` (`dispatch.c:277-285`, the handler at `:270-274`), and the same for `brk` | the port stops wherever the unknown word sits: a menu, a battle, mid-cutscene. On the console the equivalent situations are different — a `udf`/`brk` there raises a CPU exception the game's own crash handler turns into a report and a dialog, so "the game ends" is not the same event on both sides. The failure is not silent: the log line names the address, but the address alone does not say which function, which screen or which caller | **medium as a risk, zero today** — measured 0 refused words and 0 `brk` words in the 4.77 M words of the pinned build; the exposure is an update or a different subsdk that recompiles with other codegen (a `cas`, an `ldp` pair-exclusive, a PAC load, a new `MRS` register: the 36 shapes above are the list) | turn the generator's own counter into a gate: `gen.py:77` already counts `stats['unsupported']` per module — print it in `make gen` and **fail the build when it is not 0**, so a new shape is caught while compiling instead of during a playthrough; it costs one line in the Makefile and is free for a build that is clean today |
| **The refusal message is an address; the dump machinery is attached to the NVN path only**: `maxwell_fail_pc` + the cold probe (`translate.c:35, 2175`, `exec.c:1731-1746`) exist for shader failures, and `dispatch_lookup` builds a pseudo-backtrace when an *indirect call* misses (`dispatch.c:152-158`, fix 7) | an `rt_udf`/`rt_brk` says `undefined instruction / trap at 0x700…` and nothing else: no enclosing function, no caller, no register dump — the first question ("where was that from?") costs a manual address→symbol lookup | **medium** (it is the first thing that would be needed the day the row above fires) | reuse what already exists: `loader_symbol_at()` (used at `dispatch.c:155`) plus the same guest-stack scan that fix 7 added for missed indirect calls, from `rt_udf` and `rt_brk` as well |
| **The padding after `ret` is `udf`, and a bad landing therefore dies**: 94,731 `udf` words in the three `.text` sections, **51,658 of them inside a function extent** (39,477 main / 2,672 subsdk0 / 9,509 sdk) | section 1 measured that an indirect branch can carry something that is not a resolver entry (a vslot pointing at data, a saved context landing pad). When such a jump lands in the padding instead of executing garbage registers, the first word is a `udf` → `rt_udf` → abort. A landing in padding is thus a *process death* here, where the console would take the exception path and the game's crash handler | **medium-low** (the landings are real per section 1; none of the 25 recorded runs ended in `rt_udf`) | when the trap fires, look at the next three words: if they are `udf`/`nop` too, log "landed in the padding of <function> (return at <addr>), caller <symbol>" — it turns a confusing address into a diagnosis; optionally an `EOWRECOMP_UDF_SKIP=1` mode that skips the padding word and logs, for field debugging |
| **The resolver table is a superset of the ELF's own function list, so the remaining gap is not instruction-level**: 75,308 entries vs 62,968 functions named by `.eh_frame` + `STT_FUNC` (26,068 / 9,818 / 27,082) — **0 of those 62,968 is missing from the table**, and 12,340 entries are addresses the generator seeded itself (BL targets, `R_AARCH64_RELATIVE` addends, `ADRP`+`ADD` inside `.text`) | an indirect call that misses the table is `FATAL: no function at …` (`dispatch.c:120-158`); the measurement above says the miss cannot be "the game has functions we never emitted" — every metadata-named function is present, plus 12,340 unnamed ones. What is left is exactly section 1's problem: targets that are neither an entry nor an address taken anywhere in the image | **low** as an instruction-census concern (it is section 1's, where the sites are counted) | nothing here beyond what section 1 proposes; this row's job is to say which explanation the census rules out |
| **28 per-instruction patches, none of them for an unliftable word**: `tools/patches.py` registers 28 `PATCHES[addr]` entries (`_counter_patch`, `_step_patch`, `_gravity_patch`, `_trail_patch`, `_watch_patch`, `_speed_up`, `_speed_up_boots`, `_held_add`, `_boots_samples`, `_msec_patch`, `_lean`, `_dust_held`, `_cmp_held`, `_whole_patch`), each guarded by `expect(gen, a, word)` and documented as valid only for the pinned build (`docs/STATUS.md`) | they replace fixed-timestep and counter code (the loop-that-runs-one-step-per-frame family) rather than missing instructions. Because each one checks the original word, an update **fails generation loudly** instead of miscompiling — the good outcome — but 28 addresses have to be relocated by hand, and a patch that quietly changes behaviour is invisible in the picture | **medium** for an update, 0 for this build | keep the `expect()` discipline; group the addresses by the behaviour they patch (the file already comments them per family) and list them in `docs/` so an update has a checklist; nothing to fix for v0 |
| **`svc` exists only in `sdk`, 61 sites** (`rt_svc(c, 1, 0x700a0f2e78)`, `…2…`, `…3…` in `generated/sdk/sdk_024.c`) | the game reaches the kernel through the SDK's stubs, not from `main`/`subsdk0`: the syscall surface is narrow and it is the HLE table's problem, not the lifter's | — | covered in section 4 (services and HLE functions) |

### Method (section 3)

* `build/audit/sec3_census.py` over the shipped generated tree: per module, chunks / lines of C /
  function definitions, and the counts of `rt_udf`, `rt_brk`, `rt_svc`; the reason comments come from the
  `/* … */` that `gen.py:80` writes next to each trap (there were none, so the reason table is empty).
  The resolver-entry count is the `f_<addr>,` lines of each `*_table.c` (75,308 total)
* `build/audit/sec3_decode_census.py` → `build/audit/sec3_decode.out` + `sec3_decode.json`: the whole
  `.text` of `main`, `subsdk0`, `sdk` through `tools/lifter.py` (`Lifter(base,'asm').lift(word, pc)`),
  counting refusals by reason, `udf`/`brk` traps, `svc`, and the mnemonic histogram from Capstone.
  "Inside a function" uses the STT_FUNC sizes plus the `.eh_frame` starts tiled to the next start — a
  tiling, not an exact extent, which is why padding words count as inside their predecessor (that is
  where the compilers put them)
* A word counted as "liftable" is only *decodable*: literal pools and padding live in `.text` too and the
  lifter happily turns them into C. That is why the "refused" number, not the liftable one, is the
  interesting figure, and why the single refusal was traced by hand to `LD32(0x700818eb54ull)`
* Cross-checks: `subsdk0_branches.json` from section 1 (no branch targets the refused word), the
  generated `f_` names (it is not an entry), and Capstone (it does not decode it either)

<!-- S3 -->

## 4. Services, IPC commands and HLE functions

**How imports and services resolve** (`runtime/loader.c:136-146`): an import is bound to (1) the guest
code of the module that defines it, else (2) a host implementation registered by name, else (3) another
module's guest code, else (4) `0` for a weak symbol, else (5) an `UNIMPLEMENTED → returning 0` stub
(`runtime/dispatch.c:64-70`). Measured with `build/audit/sec4_imports.py` and confirmed by the boot log
(`relocated main (48 imports bound to host stubs)`):

| module | imports | → host HLE | → recompiled guest code | weak, pointer left NULL | hard stubs |
|---|---|---|---|---|---|
| main | 739 | 48 | 679 | 12 | 0 |
| subsdk0 | 644 | 1 | 639 | 4 | 0 |
| sdk | 13 | 0 | 8 | 5 | 0 |

So no SDK function the game asks for is a returning-0 stub today; the lies come from the **service
handlers**, not from missing symbols.

**The systemic mechanism** (`runtime/ipc.c:19-24`, `runtime/services/am.c:40`,
`runtime/services/misc.c:7-10`, `runtime/services/hid_set.c:82,101`): an unknown service answers every
command `result=0` with 0x40 zeroed bytes (`[ipc] STUB …`); an unknown command of a known interface
answers `result=0` with a zeroed reply (the reply buffer is zeroed at `runtime/ipc.c:275` before being
filled). A *setter* being ignored is invisible; a **getter** silently returns 0/false/NULL, and a command
that should hand back an object or a handle hands back **nothing** — the SDK then uses handle 0.

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| `am` never reports anything but a docked, focused, boosted console: `am.c:58` `GetOperationMode`→docked, `:59` `GetPerformanceMode`→boost, `:61` `GetCurrentFocusState`→in focus; the only message ever queued is one `FocusStateChanged` at boot (`am.c:18-32`). The game asks for the notifications and the port accepts them and never fires: `ISelfController` 11 `SetOperationModeChangedNotification`, 12 `SetPerformanceModeChangedNotification`, 13 `SetFocusHandlingMode`, 14 `SetRestartMessageEnabled`, 16 `SetOutOfFocusSuspendingEnabled` — 100/100/65/25/25 calls over the 25 logged runs | the port is permanently "TV mode": handheld-only presentation never appears and, on a handheld PC, the game runs the docked quality/resolution set with no way to ask for the other; alt-tab does not pause the game, so the world, the music and the timers keep running while the window is in the background (on console the game pauses and mutes) | **high** (every boot; all five calls measured) | answer `GetOperationMode`/`GetPerformanceMode` from the real window state (`settings` + SDL), and push the queued messages (10/11/12/13/14 families) when the window loses/regains focus or the monitor changes; the queue and event in `am.c:12-32` already support it |
| `am` `ISelfController cmd 0` = `Exit` → `exit(0)` (`am.c:75`) | quitting from the game's own menu kills the process on the spot: no `teardown()`, no renderer reset, no `settings_save()` from the game side (settings are saved by the overlay/launcher, not here) — an unclean end that also skips the reboot path the launcher uses | **medium** (only when the player quits from inside the game; not reached in the 25 runs — no `[am] application requested exit` line) | set a "quit requested" flag that `ui_run()`/`main.c` handles like the overlay's Quit (teardown → start screen), and keep `exit(0)` only for `EOWRECOMP_*` automated runs |
| Save: `fs.c:624` `case 11/12` (free/total space) always `0x40000000` (1 GiB) and `am.c:161` `EnsureSaveData` / `fs.c:655` `CreateSaveDataFileSystem` do nothing | the game can never see a full card, so the "not enough space to save" flow is unreachable; the real failure mode moves to the host, where `errno_result()` (`fs.c:470-474`) maps **everything** that is not ENOENT/EEXIST/ENOTEMPTY — ENOSPC, EACCES, EIO — to FS result `(2, 4000)`, a generic error, so the player gets a wrong/meaningless save-error message instead of "no space" | **medium** (needs a real host failure, but that is exactly the case the game designed its warning for) | report a bounded free space (host `statvfs` minus a budget, or a configurable cap) so the "no space" path is testable, and map `ENOSPC→(2,2101)` / `EACCES→(2,2300)`-style results per switchbrew |
| `hid`: only player 1's FullKey state is filled (`input.c:369` `if (id != 0) return;`, `:417` `IsConnected`), `hid_set.c:32` `GetSupportedNpadStyleSet`→0x1F, and `BindNpadStyleSetUpdateEvent` is signalled **once** at boot (`input.c:435-438`) | a second controller never appears (any 2-player or "press + to join" flow sees a pad that is always disconnected), and unplugging/switching pads while playing is invisible to the game — the style/connected state stays as it was at boot | **high** that the state is wrong for anything but one pad; **medium** for the visible effect (the recorded runs all play with one pad) | report per-player connection from SDL's device arrive/leave events, fill `id != 0` slots for attached pads, and signal the style-set event on every change (the event object is already per-id) |
| HD rumble is dropped: `hid_set.c:35` accepts vibration commands 201-209, `input.c:454-462` answers the vibration-info HLE calls, and there is **no** haptic output anywhere — 0 matches for `rumble\|haptic` in `runtime/` | every vibration the game requests is silently thrown away; tutorials or feedback that rely on the pad buzzing (hammer hits, the "Hand" grabbing) lose their cue with no log line at all | **high** that it happens (constant), **medium** for the player | route the HD-rumble amplitude/frequency envelope from `hid` 201 to `SDL_Haptic`/`SDL_GameControllerRumble` when the pad has one, and keep the current silent no-op otherwise, with a one-line log stating "no haptics on this device" |
| `prepo:u` (Play Online) has no implementation and answers OK+zeros: 25/25 runs log `no HLE implementation for service 'prepo:u'` and `[ipc] STUB prepo:u cmd 10103` (240 calls, ≈10 per boot). 40 of the services listed in `docs/GAP.md:45-103` are stubs of this kind (`acc:aa`, `acc:u1`, `appletAE`, `audin/audrec`, `bsd:u/s`, `ssl`, `btdrv`, `btm:u`, `caps:*`, `friend:a`, `fsp-ldr`, `fsp-pr`, `hidbus`, `irs`, `ldn:u`, `lr`, `mii:*`, `nfc/nfp:user`, `nifm:*`, `nsd:u`, `nvdrv`, `nvmemp`, `pl:u`, `set:cal`, `sfdnsres`, `tc`, `vi:m/s/u`, `mm:u`, `bcat:s`) | the game believes every one of those queries succeeded with an empty/zero answer; for `prepo:u` (the "how many players online" hint) that is exactly what the game wants to hear, so it is harmless today | **high** for `prepo:u` (measured, harmless); **low** for the rest — the ones that matter need a feature the game only opens in specific screens | keep the logging stub (it is the right shape) but move the names that are *known* to be asked about into small real handlers, and add the stub names to `docs/GAP.md` with the count of times each is called in a playthrough, so a new player-visible stub shows up in the diff |
| `am` `ISelfController cmd 91` = `GetAccumulatedSuspendedTickChangedEvent` (25/25 runs) is unhandled → the reply carries **no handle**, so the SDK's `SystemEventType` keeps handle 0 | any wait on that handle hits `kernel.c:597-598` (`handle_get(0)` → `R_INVALID_HANDLE`) and returns **immediately with an error**: a game loop waiting on it becomes a 100 % CPU spin rather than a hang; the suspended-tick count the game uses to know how long it slept is also always 0 | **medium** (measured to be called once per boot; no bad-handle line in the 25 logs, so nobody waits on it yet) | return a real (never-signalled) event pair from `am.c`'s `UNHANDLED` path for the `Get*Event` commands, and advance a suspended-tick counter whenever the window is minimised/unfocused |
| Library applets other than the three faked in `runtime/hle/applets.c` (user selector, controller support, offline web page): `am.c:98-102` `CreateLibraryApplet` logs the id and answers OK **without returning an object** | the SDK proxy ends up addressing domain object 0; `ipc.c:221-223` then answers `[ipc] domain object 0 missing` with result `0xE401`, which `nn::sf` turns into a failure of the applet call — the applet screen never opens and the game sees an error result. Not reached in the 25 runs (no `domain object 0 missing` line, no `CreateLibraryApplet` line) | **medium** (album / Mii editor / eShop / software keyboard-as-applet style screens, unverified) | make `CreateLibraryApplet` return a holder object that implements `ILibraryAppletHolder`/`Applet` with `RequestStart` completing immediately (like `applets.c` does by name), so unknown applets end as "the user cancelled" instead of an IPC error |
| The 12 weak undefined imports of main are left as **NULL**: 8 `glslc*` slots forming one function table at `main+0xcc3e58…0xcc3e90` (measured, `build/audit/sec4_amcmd.py`) and, in sdk, `nnosGetDefaultUserExceptionStackForApplication` | a call through one of those pointers is `blr` to 0 → `FATAL: no function at 0`; reading the exception-stack getter as NULL hands the SDK a NULL stack for the user exception handler (see §2). No `.text` site in main loads the glslc slots directly (measured with the ADRP+ADD/LDR scan), so the table is walked indirectly by whoever owns it | **low** (nothing calls it in the recorded runs) | implement `glslcGetVersion/Initialize/Compile/…` on top of the shaderc already linked for the renderer (they are 8 small functions), and give the exception-stack getter a real `hle_alloc` region |
| `audren:u` models only effect type 2 (AUX) and 4 (reverb); everything else is stored and ignored, and the splitter section is ignored (`audio.c:811,981` "splitter destinations not implemented" / "(ignored)"). Measured: the game configures **14 effects** per renderer (`[audren] renderer … 14 effects`) but only type 2 is ever enabled in the 25 runs (`effect type 2 used: slot 0`, no `(not implemented)` line) | the moment a chapter enables another type (limit, delay, harmonic, capture) the effect is silently absent — no log line after the first occurrence, because the warning is `seen_types`-gated per process | **medium** (unverified beyond type 2: the story tours did not enable another one) | keep the per-type warning but log it **per type and per session start** (it already is) and list in `docs/STATUS.md` which types the game enables anywhere in the RomFS: scan the `.bfgrp`/sound groups for effect types instead of waiting for play |
| `am.c:91-94` `generic_ok` answers `IAudioController`, `IDisplayController` and `IProcessWindingController` with OK + 16 zeroed bytes | fine for the setters the game uses (only 0/1/2 appear, and those take arguments), wrong for any *getter* on those interfaces (master volume, active layer) → the caller reads 0 | **low** today (measured: only cmds 0, 1, 2 in 25 runs) | implement `GetMasterVolume`/`GetMasterMute` from `settings`, or name the unhandled getters in the log line so the difference is visible |

**Player-visible checklist** (the scenarios asked for):

| scenario | what the port answers | what the player sees |
|---|---|---|
| saving | `save/save_<slot>` on the host (`fs.c:639-644` creates the directories), free space always 1 GiB | works; a full host disk shows the wrong error text |
| quitting / powering off | `ISelfController.Exit` → `exit(0)` | the window dies, no return to the launcher |
| handheld ⇄ docked | always docked, no mode-change event | docked quality on a handheld PC; nothing changes when the display changes |
| suspend / alt-tab | focus fixed, suspending enabled but never fired | game keeps running and sounding in the background |
| controller change / player 2 | one pad, events fired once at boot | a second pad never joins; hot-plug invisible |
| on-screen keyboard | `swkbd` HLE + the overlay keyboard (`runtime/hle/swkbd.c`, `runtime/ui/menu.mm:628`) — never exercised (no `[swkbd]` line in 25 runs) | untested; blocks the game thread in a host UI loop while it is open |
| language | `set.c:69` `GetLanguageCode` and `am.c:162` `GetDesiredLanguage` from the settings file | text language only changes with a reboot, not live |
| save with no space | unreachable (free space fixed) | the game's own warning never shows |
| amiibo | not used by the game: 0 `amiibo` strings in main/subsdk0, none in romfs | `nfp:user` being a stub costs nothing |

### Method (section 4)

* Stubs and their log text: `grep -rn -iE "STUB|unhandled|UNIMPLEMENTED|not implemented|unsupported|TODO|ignored" runtime/services runtime/ipc.c runtime/hle`
* What actually fires, per message, over 25 logs: `bash build/audit/logs_services.sh` and `build/audit/logs_services2.sh` (tallies by message; the numbers quoted above are those counts)
* Import classification identical to `loader.c:resolve()`: `build/audit/sec4_imports.py` (run with CWD the `tools/` folder of the build tree, venv python)
* am command id → SDK method name (validated against the already-implemented 5 `GetOperationMode`, 60 `GetDefaultDisplayResolution`, 21 `GetDesiredLanguage`): `build/audit/sec4d.py`
* glslc slots and their references in main: `build/audit/sec4_amcmd.py`
* Read: `runtime/ipc.c` (whole), `runtime/services/am.c` (whole), `hid_set.c` (whole), `misc.c` (whole), `acc.c`, `time.c`, `fs.c` (save, `errno_result`, `IFileSystem`), `audio.c:955-990`, `runtime/hle/input.c`, `runtime/hle/swkbd.c`, `runtime/hle/applets.c`, `runtime/loader.c:136-178`, `runtime/kernel.c:577-600`

## 5. NVN

**Entry points.** Every NVN call the game makes arrives by name through `nvnBootstrapLoader` /
`nvnDeviceGetProcAddress` (`runtime/hle/nvn_boot.c`), which returns `hle_register(name, hle_lookup_impl(name))`:
a name the runtime knows becomes a real stub, a name it does not know becomes the `UNIMPLEMENTED → returns 0`
handler (`runtime/dispatch.c:55-70`, logged 3 times). Measured with `build/audit/sec5_nvn.py` (names scanned as
strings in the three module images, registrations scanned in `runtime/`, macro `PLAIN`/`NOOP` expanded):

| | count |
|---|---|
| `nvn*` names present in the modules | 545 |
| `nvn*` entry points registered by the runtime | 517 |
| names present in **main** with no registration | **0** |
| names present only as strings in **sdk** with no registration | 28 (`nvnSync*NVX`, `nvnMemoryPool*Address*`, `nvnQueueSetTimeslice/Timeout`, `nvnDevtoolsBootstrap`, `nvnSetGLInteropNVX`, `nvn_no_vsync_capability` … — the SDK's own loader/telemetry table, the game never asks) |
| registered but **ignored** (`NOOP`, one log line each) | 36, of which **35 are referenced by main** |
| ignored entry points that actually ran in the 25 logs | **2** |

The 35 that main can call are grouped by feature (each would be a *silent* loss; only the first two are proven
to be called): transform feedback (7: `Begin/End/Pause/Resume/DrawTransformFeedback`, `BindTransformFeedbackBuffer(s)`),
tessellation (`SetPatchSize`, `SetInner/OuterTessellationLevels`), Z-cull (`Save/RestoreZCullData`,
`ResolveDepthBuffer`), tiled cache and downsample (`SetTiledCacheAction/TileSize`, `TiledDownsample`,
`TiledDownsampleTextureView`, `DiscardDepthStencil`), separate samplers (3), conservative raster (`SetConservativeRasterEnable/Dilate`),
`SetShaderScratchMemory`, `SetSubpixelPrecisionBias`, `SetStencilCullCriteria`, `SetViewportSwizzles`,
`SetProgramSubroutines`, `SetRenderEnableConditional`, `SetColorReduction*` (2), `MultiDraw*IndirectCount`,
`ReportValue`, `BindCoverageModulationTable`, `DrawTexture`.

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| **Transient memory ring can end the game**: `new_chunk()` (`vulkan/exec.c:650-668`) asks VMA for a 64 MB host-visible chunk; on failure it retries with `AUTO_PREFER_HOST` **inside `VK_CHECK`**. Recorded in a live run (`game.log:10430-10431`): `[vk] transient ring: no device memory (-2), using system memory` and then `FATAL: vmaCreateBuffer(…) failed: -2 (runtime/nvn/vulkan/exec.c:668)` — 1 of the 25 runs died there, during a normal race. The trim (`ring_retire()`, `exec.c:691-710`, keeps ≤256 MB, ≤2 chunks per submission, idle >300 submissions) only runs on a submission, so at the moment of exhaustion the idle chunks are still held | a load spike (scene change, the kart track) asks for a chunk, both heaps are full, and the process dies in the middle of gameplay instead of degrading | **high** — recorded, not theoretical | call `ring_retire()` from `new_chunk()` before growing, retry the allocation at half/quarter chunk size, and make the last failure non-fatal (log once, reuse the active chunk with an overwrite, drop that one upload) |
| **7 command opcodes are recorded and never executed**: `exec_list`'s switch ends in `default: break;` (`vulkan/exec.c:5776`), and these have no case in any executor file (neither `vulkan/exec.c` nor `renderer.m`, so both backends): `CMD_CLEAR_BUFFER` (`cmdbuf.c:366`), `CMD_DRAW_ARRAYS_INDIRECT` (`:417`), `CMD_DRAW_ELEMENTS_INDIRECT` (`:418`), `CMD_DISPATCH_INDIRECT` (`:424`), `CMD_WAIT_SYNC` (`:488`), `CMD_SIGNAL_EVENT` (`:490`), `CMD_WAIT_EVENT` (`:491`) — 60 opcodes are recorded, 53 handled | an indirect draw/dispatch makes whole batches **vanish** with no log line; `ClearBuffer` leaves a buffer (uniform/storage) with the previous frame's contents; `WaitSync`/`Signal/WaitEvent` drop the CPU↔GPU and pass↔pass synchronisation the game asked for → reading a target still being written (tearing, one-frame-old shadows) or the game reusing a command buffer the GPU has not finished | **medium** — silent, and the game uses indirect geometry for instanced fields (unverified which screen); not reached in the 25 logs | put a per-opcode name log in `default:` (first use, like the `NOOP` macro does) so a dropped command is visible in the log; then implement `ClearBuffer` (one `vkCmdClearBuffer*`), the two indirect draws (`vkCmdDraw[A]IndexedIndirect`, the count is already a guest address) and `WaitSync` as a fence wait on the queue |
| **Shader scratch is ignored and the modelled local memory is 1 KB with wraparound**: `nvnCommandBufferSetShaderScratchMemory` is a `NOOP` (`cmdbuf.c:320`) and fired in **25/25** runs; the translator models a program's local memory as `uint lmem[256]` (1 KB) indexed `(la >> 2) & 255` (`maxwell/translate.c:42, 1833-1845, 2445`) | a program that spills more than 1 KB per invocation wraps and reads back its own earlier spill instead of the saved value: wrong coordinates/colours on that mesh, no warning anywhere (the game's own scratch size never reaches the port) | **medium** — the call is certain every run; the damage needs a shader that spills > 1 KB (the heavy boss/fullscreen passes are the candidates) | keep the fixed `lmem` for the common case but compare the address against the real size first: log `LDC/STS out of the 1 KB window (addr …)` once per program, and if the game reports a bigger scratch size for that program, grow the array (a `#define` per program is enough: the size is known at translate time) |
| **Alpha test is only half there**: the compare function comes from the color state and anything but 0/8 is reported and dropped (`exec.c:4559-4561`, "alpha test func %d not implemented"), and the reference value op `CMD_SET_ALPHA_REF` is one of the six ops the executor admits it does not implement (`exec.c:5626-5637`) | a cutout drawn with alpha-to-mask (foliage, lace, dithered shadows) would be drawn as a solid quad — silhouettes where the leaves should be, and the reference would be lost even if the test were implemented | **medium** (neither line appears in the 25 logs, so the recorded screens never asked; the feature is exactly the kind that shows up in an unvisited chapter) | implement it in the generated fragment prologue (`if (!fract_alpha OP state.alpha_ref) discard;`), with `alpha_ref` added to the pipeline key; the state record already carries the value |
| **Conservative raster is ignored**: `nvnCommandBufferSetConservativeRasterEnable` fired in **25/25** runs (`[nvn] ignored:`), `SetConservativeRasterDilate` is in the same group (`cmdbuf.c:164`) | on Maxwell a covered-by-half pixel is kept; here the rasteriser follows Vulkan's rule, so thin geometry (1-pixel edges, the origami creases, hair-thin outlines) loses the pixels the game expected to keep — a consistently thinner edge rather than a bug with a message | **medium** (called every run; the amount of visible loss is unverified) | map it to `VK_EXT_conservative_rasterization` (widely supported, one pipeline creation flag) and add the flag to the pipeline key; on a GPU without the extension keep the current behaviour but say so once at boot |
| **Texture upload/read-back paths that are declared and do nothing**: `nvnTextureWriteTexels` with a partial region (`objects.c:508`), `nvnTextureWriteTexelsStrided` (`:511`), `nvnTextureReadTexels` (`:512`) — each logs once and returns | a texture updated through those entry points stays at its last full upload: a stale/blank texture (video sequences and the "album"/screenshots use read-back, which would come back black); nothing crashes | **medium** (none of the three lines appears in the 25 logs) | `WriteTexels` is the one worth doing: it is a staged copy into the image with the region and strides already in the arguments (the full-upload path exists in `vulkan/textures.c`); `ReadTexels` = a transfer back into the guest pointer |
| **The 3-component vertex format substitution keeps the stride**: `vertex_format_supported()` (`exec.c:1981-1990`) replaces `R8G8B8`→`R8G8B8A8` (and the 16-bit twins) when the device cannot use it as a vertex buffer, and the call site (`exec.c:4535`) leaves `k.stride[s]` as the game set it | an RGB8 attribute has a 3-byte stride: reading it as RGBA8 both crosses into the next vertex's first byte (wrong alpha) and breaks the Vulkan rule stride ≥ format size — a validation error and garbage on the strict drivers | **low** (the line never fired in the 25 runs; PTO's vertex data is 4-component or 16/32-bit) | when the substitution happens, force a stride of 4 for that attribute or route the stream through a converting copy (the CPU-side vertex import already re-reads the streams, so a float3 output is the smaller change) |
| **Enum conversions fall back to a valid-but-wrong value with no word said**: `blend_op` default → `VK_BLEND_OP_ADD` (`exec.c:2040`), `compare_fn` default → `ALWAYS` (`:2053`), `stencil_op` default → `KEEP` (`:2066`), `vertex_format` default → `R32G32B32A32_SFLOAT` (`:1976, 2001`) | a blend/compare/stencil value the translator does not know silently becomes "add", "always pass" or "keep": a glow that adds instead of multiplies, a depth test that never rejects, a stencil plane that stops masking — each with no log line to point at | **low** (all the values the game used in the 25 runs were in the tables) | return-value logging once per unseen value (the `NOOP` macro's `static bool said` pattern), and the NVN enums for the missing cases are documented: `MIN/MAX` blend exist already, the gap is the NVN-side numbering for `SRC1/SRC_ALPHA_SATURATE` factors and the `NVNfunc*` numbering beyond 7 |
| **The state op that *is* unimplemented and does fire is harmless today**: `CMD_SET_DEPTH_BOUNDS` (op 27) appears in **25/25** runs as `x0 0 f 0 1` = bounds 0…1, which is the full range and a no-op on real hardware too | nothing, right now; a screen that uses a real range would draw through a depth slice it should have clipped | **low** (measured value is the identity) | one line: `vkCmdSetDepthBounds` as dynamic state on the depth-tested pipelines |
| **Counters and conditional rendering**: `ReportCounter`/`ResetCounter` are recorded (`cmdbuf.c:492,494`) and `SetRenderEnableConditional` is a `NOOP` (`:306`) | the game's own profiling counters read zero and a conditional pass always runs — extra work, never a wrong picture | **low** | implement `ReportCounter` as a `vkCmdWriteTimestamp`/query pool pair if the game's own FPS/overlay numbers are ever wanted; leave conditional rendering until a screen needs it |

### Method (section 5)

* Name coverage: `build/audit/sec5_nvn.py` → `build/audit/nvn_names.json` (registrations include the `PLAIN`/`NOOP` macro expansions; the first pass without them was 39 names short and said `nvnCommandBufferBarrier` was missing, which is wrong)
* Opcodes: `build/audit/sec5_cmds.py` — `nvn.h` declares 64 `CMD_*`, `cmdbuf.c` records 60, and 7 of those appear in no executor file
* What actually fired: `grep -a -h "\[nvn\] ignored\|state not implemented\|first use\|WriteTexels\|ReadTexels\|vertex format\|alpha test\|transient ring\|no device memory"` over the 25 `game.log` (the counts in the table are those greps)
* Read in full or in the relevant range: `runtime/hle/nvn_boot.c`, `runtime/nvn/nvn.h:130-140`, `runtime/nvn/cmdbuf.c:155-500`, `runtime/nvn/vulkan/exec.c:630-730, 1975-2075, 4520-4570, 5500-5780`, `runtime/nvn/objects.c:500-515`, `runtime/nvn/maxwell/translate.c:42, 1818-1860`

## 6. The Maxwell translator: gaps and approximations

The corpus is the game's own compiled code: the 19 decompressed `.bfsha` archives under
`../recomp/build/census` (the set the shader census uses), walked the way `tools/census_shaders.c` walks it —
magic `0x12345678`/`0x12345679` at 0x100-aligned offsets, code at `+0x80` (`+0x100` for compute), instructions
at `i % 4 != 0`, the end found with `maxwell_translate()`'s own rule. That yields **3,391 programs and
1,095,979 instruction words** with exactly the per-file program counts the 2026-11-23 census recorded
(base 852, forward 966, grass 589, lighting 225, confetti 206 …) and the same stage mix:
**889 vertex + 2,502 fragment, no geometry, no compute**. Graphics-only is a real limit of this section:
every compute-exclusive opcode (`LDS/STS`, `ATOMS`, `VOTE`, `SHFL`, `SULD/SUST`, `RED`, `BAR`) has 0 sites
here because there is no compute in these archives, not because the game lacks compute — the lighting
compute and the "chain chomps" dispatch are live in play (fix 13, `translate.c:2168-2172`).

Two counts to keep apart: the translator has **52 `fail(c, …)` refusals**; **none of them fired** on these
programs (`build/census_resultado4.txt`, 2026-11-23: 3,391/3,391 translated, 0 failures — that census binary
predates 0.11.2-alfa `4f05699`, so the number is historical). And the refusal list is not the risk: the risk
is what the game *does* use, because that is where a variant can appear in an unvisited screen.

**What the game asks for** (`build/audit/sec6_hist.py` — it scrapes the 82 `(pattern, mask)` pairs and their
order out of `runtime/nvn/maxwell/translate.c` and replays the dispatch over the corpus):

| opcode (sites) | refused in the same branch | what a refusal costs |
|---|---|---|
| `FFMA` 279,701 · `FMUL` 257,839 · `FADD` 85,231 | — | — |
| `MUFU` 38,423 | `fail("mufu %d", fn)` for `fn` ∉ {0,1,2,3,4,5,8} | measured: the game uses only 0 cos 1,069 · 1 sin 1,323 · 2 exp2 3,204 · 3 log2 2,925 · 4 rcp 15,402 · 5 rsqrt 8,713 · 8 sqrt 5,787 → **0 unsupported sites**, the set is covered exactly |
| `IPA` 34,603 | `fail("ipa idx")` (`translate.c:1111`) | an interpolated input with an index register: the whole program is dropped |
| `LD attribute` 22,753 | `fail("indexed attribute load")` (`:312`, `:1125`) | same |
| `LD c[idx][reg+imm]` 22,761 | none | see the register-pair audit below |
| `F2I` 19,060 · `I2F` 5,687 | none (see the saturation row) | — |
| `DEPBAR / NOP / MEMBAR` 18,068 | none: the branch emits nothing | ordering, see below |
| `TEX` 21,484 · `TEXS` 15,434 | `bindless tex`, `texture used as two types`, `too many textures` (>31), `3d shadow`, `array lookup on a 3d texture` | the texture set is built per program, so these are all program-level drops |
| `SYNC` 6,122 | — | convergence, not a barrier (`:1091-1096`) |
| `TXQ` 168 | `fail("txq type %d")` (`:1197`) | a size query on a type the port does not model |
| `S2R` 3 | `fail("S2R unsupported 0x%02x")` (`:1595-1603`) | a system register the port does not name |
| `LDG / STG` 7,293 | none | bounds-guarded, see below |

`CSETP`, `CSET`, `P2R`, `R2P`, `PRMT`, `LDS/STS`, `ATOMS`, `VOTE`, `RED`, `BAR`: **0 sites** in this corpus,
so the refusals inside them (`cset`, `r2p cc`, `csetp test`, `atoms size/op`, `sust/suld dim/mask`,
`lds/sts outside compute`, `red size`) are unmeasured rather than harmless — for the compute ones the reason
is the missing corpus, and a flat 8-byte scan over the same blobs reports 5 `CSETP` and 7 `R2P` "sites"
which are constant-bank data words, not instructions (`sec6_flags.py` vs `sec6_scan.py`: the instruction
stream has none).

### The register-pair write family (the `LDC.64` bug and its siblings)

`9e6700f` ("maxwell: LDC.64 into its own index register reads both words with the old index") fixed
`translate.c:1138-1149`: a `.64` load from a constant bank writes `Rd` and `Rd+1`, the index is
`Ra`, and when `Ra == Rd` the second word was read *after* the first write had replaced the index —
the instanced grass of Toad Town read its last instance translation from nowhere (green strips across
the town, `4f05699`). The guard is `own = dyn && n == 2 && a == d`, which hoists the index into `li`.
Measured over the corpus (`build/audit/sec6_scan.py`):

| shape | sites | programs |
|---|---|---|
| `LD c[..]` total | 22,761 | — |
| `.32` (size 4, the shape the BRX-table peephole keys on) | 2,737 | — |
| `.64` (size 5) | 20,024 | — |
| `.64` with a **static** index (`a == RZ`) | **0** | all of them are dynamic, so `cbuf_size[idx]` is forced to 0x10000 and the bank is copied whole per submission (`exec.c:3245-3250`, clamped to the range the game bound) |
| `.64` with `a == d` — the fixed shape | **56** | 56 programs, **all of them in `grass.bfsha`** (the commit says 57 shaders; the site count is 56) |
| `.64` with `a == d+1` — the sibling | **0** | and it is already correct: each word's write evaluates its own right-hand side before assigning, so only `a == d` can be clobbered |

Every other place that writes more than one register per instruction was read and checked for the same
read-after-clobber ordering (`build/audit/sec6_scan.py` is the data; the list is the code):

| emitter | how it writes | ordering |
|---|---|---|
| `LD c[idx][reg+imm]` (`:1131-1149`) | loop `d … d+1`, index in the right-hand side | **was wrong for `a == d`**, now guarded by `li` |
| `LD/ST a[]` attributes (`:1121-1130`) | loop `d … d+3` | source is an attribute, no register read ✓ |
| `LDG/STG` (`:1671-1700`), `LDL/STL` (`:1818-1848`), `LDS/STS` (`:1849-1882`) | the address is hoisted first (`{ ulong ga = …; bool ok = …`, `{ uint la = …`, `{ uint sa = …`) and only then `d … d+3` are written ✓ |
| `TMML` (`:1030-1050`) | up to `d+1` by mask | the coordinates are captured in `cs[i]` and the writes read `tl` from the single `textureQueryLod` call ✓ |
| `TEX`/`TEXS` (`:940-1010`) | one destination vector | the coordinates are strings built before the write; the write only reads the call result ✓ |
| `ISCADD/IADD3/XMAD/LEA/LEA.HI` (`:1358, 1369, 1386, 1400, 1553, 1943, 1966`) | the sum/product is bound to a local (`sum`, `res`, `prod`) before `d` is written and before the carry flag is taken from it ✓ |
| `I2I` with `.CC` (`:1632-1652`) | one register, then the flag block | **the only open site of the family**: the flag block re-emits the *same expression string* `t` after `set_reg(c, d, t)` (`{ uint ccv = %s; ccz = …; ccs = … }`, `:1652`), so with `dst == source` and a non-idempotent conversion (`.NEG`/`.ABS` of a sub-word) the flags come from the value that was just written |

The `I2I` case cannot fire in this game, and that is measured too: `ccz`/`ccs` have exactly **one producer**
in the whole translator (`:1652`, gated by bit 47) and their consumers are `CSETP` with a zero/sign test
(`:2150-2156`) and `P2R.CC` (`:2123-2127`). Corpus: `I2I` 1,078 sites, **`.CC` set in 0 of them**; `CSETP`
**0** sites (5 apparent ones are data words), `P2R` 0, `R2P` 0, `CSET` 0. The zero/sign-flag path is dead
code for this title — which also means the wider version of the same gap is dead: the `.CC` bit on the
integer arithmetic branches only sets the **carry** (`cc`), never zero/sign, so a program that compares
against those flags after an `IADD3.CC` would branch on whatever the last `I2I` left. The carry itself is
modelled and used (`IADD32I` 25,084 sites, `X` bit 53).

### Approximations

| what / where | what would happen at runtime | likelihood | proposed fix |
|---|---|---|---|
| **`.FTZ` is not modelled**: `FRES()` only implements `.SAT` (`:269-276 (`NA`, `fresult`, `FRES`)`) and the string `ftz` appears **0 times** in `translate.c` — every float op is emitted with denormals preserved | a `.FTZ` multiply that should flush a denormal to zero keeps it, and the reverse: a value can end up denormal here where the console had 0. Only near-zero magnitudes (the tails of the bloom/blur passes, `log2` of a tiny factor); no effect on normals | **low** (it needs magnitudes below 1.2e-38) | read the `.FTZ` bit once per branch and wrap the operand in a helper (`x` → `(abs(x) < 1.18e-38f ? copysign(0.0f,x) : x)`) only for the programs that carry it — a corpus pass first to see how many set the bit |
| **`MUFU` becomes the driver's transcendental** (`:1202-1215`): `cos/sin/exp2/log2`, `1.0f/x`, `rsqrt`, `sqrt`; 38,423 sites | the guest's unit is table-based (≈22 mantissa bits) and the host's is implementation-dependent, usually *more* accurate: results differ in the last bits, so a value sitting on a quantisation boundary flips by one step of the output format — banding or a 1/255 colour step, never wrong geometry. `RRO` is lifted as a copy ("no-op for us", `:1217-1219`), which is sound for `sin/cos` (a reduction modulo 2π leaves them invariant) but drops the reduction's second output if a program ever reads it | **medium-low** (2,392 sin/cos sites; the direction of the error is known, its visibility is not) | pin the numbers: capture the console output of a pass that uses `MUFU.RSQ`/`EX2` heavily and compare the framebuffer; if it is within one step everywhere, close the row, and check the `RRO` pair question while at it |
| **Packed fp16 arithmetic is done in fp32 and repacked**: the half family unpacks with `hx()`/`unpack_h2` and writes back with `hpack()` → `packHalf2x16` (`:393, 407, 446, 2326-2328`) | one rounding more than the hardware's fused half op: values on a half-precision rounding boundary land one ulp of `half` away, which matters exactly where the result is compared, not where it is drawn — the same class as the bug already documented at `:2319-2325` (the hand-written `h2f()` exists because `unpackHalf2x16` let the NVIDIA driver run later fp32 math in native fp16 per shader, which put a depth pre-pass and its colour pass with an `EQUAL` test out of agreement: black slashes and flicker in the wind-animated foliage, notes/PLAN.md 2026-10-08) | **medium** (the mechanism bit the project once through a neighbouring path; the arith rounding itself is unverified) | for the two half ops that feed a depth or a compare, emit the exact half rounding (GLSL `packHalf2x16` after a `roundComponent`-style step is not enough; a bit-level `f2h` mirroring `h2f` is), and re-check the foliage and the depth pre-pass on an NVIDIA host |
| **`F2I` saturates at 0x7FFFFF00 / 0xFFFFFF00, not at INT_MAX/UINT_MAX** (`:1304-1309`: `clamp(x, -2147483648.0f, 2147483520.0f)` / `clamp(x, 0.0f, 4294967040.0f)`) | an out-of-range float converts to 2,147,483,520 / 4,294,967,040 — 256 below the extremes. Only visible if a program uses the saturated result as an index or a mask (a clamped 8-bit field after a shift would be off by one in the low byte) | **low**, and **the reference is unknown**: no Maxwell unit test exists in any branch (`tests/` holds `host_import`, `test_aux`, `test_fiber`, `test_sixaxis`, `test_uppool`; `git ls-tree` finds no `tests/maxwell.c` in `ui`, `main`, `mapa`, `fps60`, `ingles`, `historia`, `maxwell`) | capture a saturating `F2I`/`F2I.U32` on the console and pin the two bounds in a small unit test, then keep whichever the hardware gives |
| **Zero/sign flags have one producer** (`:1652`) while seven arithmetic branches produce only the carry | a program that sets `.CC` on an integer add/multiply and then tests zero/sign (`CSETP` test 1-6/9-14, `P2R.CC`) branches on the value left by the last `I2I` instead of its own result — a wrong branch, with no log | **low here, measured**: 0 `.CC` on `I2I`, 0 `CSETP`, 0 `P2R`, 0 `R2P`; medium for another title or a recompiled shader set | either emit `ccz/ccs` from every branch that has its `.CC` bit (the pattern is one line each), or `fail()` on the combination so it cannot pass silently |
| **The dispatch-loop cap is silent**: programs that keep the state machine run `for (guard < maxwell_loop_guard) { switch (pc) … }` with `maxwell_loop_guard = 100000` (`:28, 2454-2457`), and the `switch`'s `default:` also just exits | a loop the translator got wrong (or a genuinely long BRX walk) stops after 100k passes with the outputs left where they were; a `pc` that matches no block exits the same way. No log line, no flag — the symptom is a missing effect, indistinguishable from a translation bug | **medium** — 343 of the 3,391 programs keep the dispatch loop (2026-11-23 census) and the guard exists because the alternative is a hung GPU | count the exits: increment a counter when the guard is exhausted and when `default:` is taken, write it to the shader's `out` buffer, and log once per program (`[shader] %s: loop guard hit`); the cost is two instructions in a cold path |
| **Convergence is modelled scalar**: `SSY/PBK/PCNT` push and `SYNC/BRK/CONT` pop a per-invocation stack (`:1088-1102`), so all lanes are assumed to be on the same path; `BAR` becomes `memoryBarrierShared(); barrier();` in compute and only a comment in the graphics stages (`:2168-2172`, "fix 13: the control barrier alone does not order the writes to smem (a race window in the compact pixel list of the lighting compute)") | a barrier reached by only part of a workgroup is undefined in Vulkan while Maxwell's convergence machinery makes it well-defined, so a conditional barrier in the game's compute passes can order one pass and not the next — which is precisely the race that fix 13 patched with a blunt `memoryBarrierShared()` | **medium** (the game has compute with shared memory and a recorded race in it; the graphics stages cannot hit this) | when a `BAR` is inside a block the translator knows to be conditional, emit the SPIR-V `OpControlBarrier` with a *workgroup* scope only if the branch is uniform; otherwise lift it out or force the whole block onto the dispatch path and say so in the shader's own report |
| **`DEPBAR`/`MEMBAR` emit nothing** (the branch is shared with `NOP`, so the 18,068 sites are mostly `NOP`: the histogram cannot split them) (`:1103-1110`, 18,068 sites) | today: nothing, because the port has no asynchronous path — `LDG` is a plain read, so there is no outstanding copy to wait for. The day the game uses an `LDGSTS`/TMA-style copy, the wait disappears with it and the consumer reads a half-written buffer | **low** (the sites are mostly `NOP`; what a real `DEPBAR` waits for is not modelled) | keep the empty branch but count the sites per program in `ShaderInfo`, so a future async implementation knows which programs to convert first |
| **Global memory is guarded, and a miss is silent**: `ulong ga = addr - HEAP_BASE; bool ok = ga < HEAP_MAX;` (`:1681, 2081`, `maxwell_gmem_base/size` set at `exec.c:1793`); atomics are `memory_order_relaxed` (`:2103-2105`) | an access outside the heap window is dropped with no log: on hardware the same address yields whatever the mapping gives, so a game bug would show as a missing write here and as garbage there. `relaxed` also means an atomic used to *publish* data has no ordering with the plain stores around it — visible only where a shader publishes a pointer/index for another warp to follow | **low** (7,293 `LDG/STG` sites, all inside the heap in the recorded runs; no evidence of an ordering-dependent pass) | log the first dropped address per program (`[shader] LDG out of heap: %llx`), and if a compute pass ever needs it, make the publishing atomic `release` — the `ok` guard already isolates the site |
| **The compute heap fast path is a staging copy**: for compute, the dispatch's storage buffers are copied to a device-local `gfast_` with an address map and copied back (the comment at `:1688-1690`, `exec.c` `gfast_prepare`/`gmap`, the lookup `gfind()` at `:2085-2090`), because the guest heap is host memory across PCIe — measured in the code's own comment: the little chain chomps in Madam MeowMeow's house crawled at ~4 ms a dispatch with the heap stores, ~0.07 ms without | a store whose address `gfind()` cannot map silently takes the slow host path: correct result, ~50× slower for that access; if two registered ranges ever overlap, the copy-back order decides which write survives | **medium** for frame time, low for correctness (the 4 ms case is recorded) | log the number of unmapped accesses per dispatch (a counter next to `gfind`), and validate at `gfast_prepare` that the registered ranges do not overlap |
| **Texture slot types are inferred**: `tex_weak[64]` — "slot type only guessed (from a size query): the next sample decides" (`:84`), and three of the refusals live in the same machinery (`texture %u used as two types` `:561`, `too many textures` `:568`, `3d shadow`/`array lookup on a 3d texture` `:664-666`) | a program that queries a slot (`TXQ`, 168 sites) before sampling it, or samples the same slot through two shapes, is dropped whole: the mesh using it disappears with one log line naming the reason | **medium-low** (the query path is exercised; the two-type path is not) | when the first access is a size query, keep the slot `weak` and re-derive the type at the first real sample *without* failing: the key already carries the sampler list, so the fix is to widen the inference, not to report it |
| **The BRX table is recovered by pattern matching**: `translate.c:130-210` walks up to 24 words back looking for `LDC Ra, c[1][R+off]` (size 4) → `SHL Ra, Ra, 2` → `IMNMX Ra, Rx, N` to learn the table's base and the index bound; otherwise the table is resolved at runtime from the stage's constant bank `c1` (bound per stage, `exec.c:1595, 3237-3242`; a failing program is dumped with it to `build/shader_fail/<pc>_c1.bin`, `exec.c:1745-1746`) | the pattern is a *specific* compiler idiom (the comment records "the game's 461 BRX use sz=4"). A patch that changes the idiom — a different scale instruction, the clamp folded into an `IMAD` — makes the bound unknown: the table stays a runtime lookup, the shader gets the dispatch loop instead of a `switch`, and the cost is the register pressure the comment at `:2543` already measured (~4.5 ms a draw for the main ground material on an Iris Xe) | **medium** for an update, not for v0 (the shape is stable in every blob measured) | accept the alternative shapes (an `IMAD` scale, a `IMNMX` with the bound in a register) and, when none is found, log `BRX table: bound unknown` once per program so a codegen change is visible in the log instead of in the frame time |
| **Structural: the GLSL text is MSL text run through a rewriter** (`:2202` renames `saturate`/`mulhi`/`clz`/`popcount` to the `mw_` helpers, `:2242-2248` parses `as_type<T>()`, `:2271` rejects a register above 255) and the NDC convention is patched in the vertex epilogue from the pipeline key (`flip_y`, `flip_x`, `depth_minus_one`, `:2465-2468`) | an MSL construct the rewriter does not recognise fails the program (the failure is a translation failure, not a wrong image), and the NDC flags apply per key rather than per program, so two programs under one key always share the convention | **low** (both are compile-time-visible; the key split already works for the recorded screens) | nothing for v0; if a third convention appears, move the three flags from the key to the program record |

**Not contradicted, but worth knowing:** replaying the translator's own dispatch table over a *blob-level*
walk leaves 107 of the 1,095,979 words (0.0098 %) with no matching branch — the values are
`0xbd9e8391…`, `0x500000004f0`, `0x18f8000018e0`, which are driver metadata and constant tails, not code.
The runtime never decodes them because it passes the program's recorded size (`p->cmax[stage]`,
`exec.c:1798-1801`; compute: `ss->const_offset`, `:4250`), while the census and these scripts have to guess
the end from the next magic. Any blob-level census must discount that tail; it is not a translator gap.

### Method (section 6)

* Corpus and shapes: `build/audit/sec6_scan.py` (programs, `LD c[..]` sizes and the `a == d` / `a == d+1`
  shapes, `I2I`, `CSETP`, `P2R`, `R2P`, `CSET` on the instruction stream) and `build/audit/sec6_ldc.py`,
  `sec6_flags.py` — the latter two scan every 8-byte word and are kept as the counter-example: they report
  23,916 `LDC` (1,155 more than the instruction stream), 5 `CSETP` and 7 `R2P` that are not instructions
* Opcode coverage: `build/audit/sec6_hist.py` → `build/audit/sec6_hist.txt` (82 branches scraped in source
  order; total classified 1,095,979 − 107, and the five branches that carry a refusal are named with their
  site counts)
* MUFU function numbers, the `I2I .CC` bit and the `LDC` size mix: the same walk, printed inline (0
  unsupported MUFU sites, 0 `I2I` with bit 47, 2,737 `.32` / 20,024 `.64`)
* Cross-checks against the census of record: `../recomp/build/census_resultado4.txt` (2026-11-23) — the
  program totals, the per-file counts and the 889 vertex / 2,502 fragment / 0 geometry / 0 compute mix
  match this walk exactly, which is what makes the 56-site `a == d` figure trustworthy
* Read in full or in the relevant range: `runtime/nvn/maxwell/translate.c:84-96, 130-210, 269-280, 300-320,
  340-410, 440-450, 550-580, 640-710, 940-1060, 1104-1215, 1290-1350, 1354-1400, 1518-1560, 1595-1660,
  1671-1700, 1818-1882, 1883-1910, 1936-1975, 2028-2067, 2081-2130, 2144-2181, 2202-2340, 2440-2470,
  2505-2560, 2640-2710`; `runtime/nvn/maxwell/shader.h:7-117`; `runtime/nvn/vulkan/exec.c:1595, 1731-1801,
  3225-3250, 4250`; git: `9e6700f` (the `LDC.64` fix), `7382ac1` (fix 9, the BRX table), `4f05699` (0.11.2)

<!-- S6 -->
