## 2026-12-26 - 0.12.2-alpha: settings files with Windows line endings, and keys with no value

- **Trailing blanks come off every value** (`runtime/settings.c`): Windows opens the file in binary mode, so a CRLF
  `pmtok-recomp.ini` left `\r` in the value and every setting written as a word fell back to its default (`language`,
  `ui_lang`, `upscaler`, `antialias`, `gyro`, `prompts`, rebound buttons and keys).
- **`key =` with no value keeps the default** for `volume`, `reverb`, `movie_audio` and `fullscreen`. Before, the
  value buffer was not initialised, so the line took what an earlier line had left there.
- **Package**: same generator, zig, DLLs and license texts as 0.12.1 (identical sha256). Only `pmtok-recomp.exe`,
  `recomplauncher.json` (the setup time in its label), `LICENSES.txt` (the version) and `pmtok-recomp.dll.a` (member
  names carry the version) differ. `GAMELIB_ID` is still `f80028d8ef16fe08`: updating does not rebuild the game code.
- **Known, there since 0.12.1, not fixed**: `rt_prepare_mode()` (`runtime/paths.c`) misses `--prepare` when the
  argument itself arrives in quotes. The step's progress then goes to `{data}/pmtok-recomp.log` instead of the pipe.
  A launcher that quotes only the arguments that need it, as Rust's standard library does, is not affected.

## 2026-12-24 - 0.12.1-alpha: RecompLauncher, the Windows language, and threads that take turns

- **`--prepare [--game=<folder>]`** and **`--play <folder>`** (`runtime/main.c`): the Launcher's setup step and start.
  `runtime/ui/launcher.mm` does the setup work once for both the start screen's button and the headless run
  (`setup_work`): check the copy, copy exefs and romfs into `extracted/` (hard links on the same volume), build
  `romfs.bin`, build the game code. The step reports `progress <0..1> <text>` on stdout (never back, a line every 2 s
  and one at the end: `progress 1 Done` or `progress 1 Already built`), and when it fails its last line says why in
  words a player can act on. `extracted/.prepare` records the game code's id and the copy (build id, `exefs/main`
  bytes, romfs bytes, `romfs.bin` bytes) only once a run has finished, and is removed before a run starts writing.
- **`RECOMPLAUNCHER_DATA`** is rule 0 of the data root (`runtime/paths.c`): extracted game files, saves, settings,
  caches and the log go there. Nothing of the program uses the registry.
- **No self-update under `RECOMPLAUNCHER=1`** (`launcher.mm`): the update thread never starts, and the line where its
  result would go says "RecompLauncher keeps this up to date" (also in Spanish). The update check was the program's
  only network use.
- **Compilers get an empty stdin, not an invalid handle** (`platform/windows.c: plat_spawn`): the Launcher runs the
  step with no window and an empty stdin. An earlier attempt to run the same step that way died half way through the
  game's code; it was the console the testing harness had started it from being closed under the child compilers,
  not the build.
- **Maxwell FMUL** (`f6eb817`'s `translate.c` part): the power-of-two scale of bits 41-43 multiplies the first
  operand before the product, so it is rounded once, as Ryujinx's `EmitFmul` does.
- **A step cut short leaves nothing broken** (`runtime/romfs_build.c`, `runtime/ui/launcher.mm`, `runtime/main.c`): the
  image is written to `romfs.bin.part` and only renamed once `fclose` says it is whole, so a cancel during "Building
  the game data image..." leaves no image at all instead of a short one; `romfs_image_complete()` reads its header
  (`0x50`, then the offset and size of each of the four tables) and is what the start screen and `--play` ask,
  `--play` exiting 3 when it is not whole. The copy writes `extracted/.copy-ok` once both trees are in, and a stored
  copy only counts with that marker or with a whole image (an installation 0.12.0 made). A copy that is already there
  and is the same one is reused: after a cancel the next run rebuilds only the image (and the code if it was never
  built), and a library already built from this generator is not compiled again.
- **UTF-8 as the process's ANSI code page** (`runtime/platform/manifest.rc`, `utf8.manifest`, `Makefile`): the exe
  carries a manifest with `<activeCodePage>UTF-8</activeCodePage>`, so `argv`, `getenv`, `GetModuleFileNameA` and
  `fopen` agree with the SDL dialog and `plat_spawn`; `plat_init` logs `GetACP()` (65001 with the manifest).
- **The log under `{data}`** (`runtime/platform/windows.c`): with `RECOMPLAUNCHER_DATA` set and this not being the setup
  step, everything goes to `{data}/pmtok-recomp.log`, whether stderr is a pipe or not.
- **The package's shader keys load from next to the exe** (`runtime/nvn/vulkan/exec.c`): `data/pipe_keys3.bin` is
  opened through `rt_resource`, not by a path relative to the working directory, which under the Launcher is `{data}`.
- **No message boxes in the windowless step** (`runtime/paths.c`, `runtime/platform/windows.c`): with `--prepare` on
  the command line, the CPU check and the data-folder failure print their reason as the step's last line and exit 1.
- **Folder search and drive roots** (`runtime/ui/launcher.mm`): `find_game` never picks anything inside the data root,
  and a `--game` of `E:\` keeps its separator.
- **The game's language on Auto follows Windows** (`runtime/host_language.c`, `runtime/settings.c`): the first language
  of the system's preferred list that the game has text for, with its regional variant; before, Auto was always English
  on Windows. For Chinese, a script in the name wins over the country (`zh-Hans-HK` is `zh-CN`).
- **Threads of the same priority are woken first come, first served** (`runtime/kernel.c`), as on the console, and
  `CancelSynchronization` ends only `WaitSynchronization`.
- **Every license text is in the package** and the four guides match the menu; packaging stops if a text that
  `LICENSES.txt` names is missing.
- **The process that was started lasts as long as the game** (`runtime/platform/windows.c: plat_exec`). When the guest
  address range is taken, the program starts itself again (6-7 % of starts on the test PC); the first process used to
  leave at once with code 0 while the game ran on, so a launcher took the game for closed. It now waits and exits with
  the new process's code, and the new process is in a job that closes with the first one
  (`KILL_ON_JOB_CLOSE`, with `SILENT_BREAKAWAY_OK` so that a browser or folder window the game opens stays), so ending
  only the first from outside ends the game too. `tests/test_relaunch.py` forces the second start: exit codes come
  through, inside another job or not, and nothing is left behind (with the executable of the day before, one process
  was).
- **`--ready <folder>`** (`runtime/platform/windows.c`): exit 0 when the game files there are ready for this version,
  3 when they need setting up. `play-with-options.cmd` asks it and opens the start screen on 3; before, it only looked
  for `romfs.bin`, so after an update with new game code it started `--play`, which left without a window.
- **Disk space in the installed guides** (`README-installed*.txt`): about 8 GB the first time and 7.5 GB after with
  the player's copy on the same drive (hard links); about 15 and 14 GB from another one.
- Measured on 2026-12-23, the way the Launcher runs it (no window, empty stdin, `PATH` = System32 + Windows,
  `RECOMPLAUNCHER_DATA` set), with 4 processor threads shared with other builds: setup from the player's copy 4830 s
  the first time (about 73 s to copy and build the image, the rest the game code); the same command again
  `Already built` in 0.2 s; the step ended while copying, while building the image and while compiling is not taken as
  done by any of the three (`--play` exits 3); 300 starts of `--play` on a cut installation all exit 3, 19 of them
  through a second process, and none leaves one behind.
- Update on the same day, the 0.12.1 files copied over a 0.12.0 install with a save: the save is left as it was,
  `romfs.bin` is not rebuilt, the start screen asks for **Set up game files**, and the new game code compiles once
  (2036 s with 2 processor threads); after that `--prepare` answers `Already built`.
- Played on that install and on the package's own, hidden and muted: title, the opening up to freeing Olivia, the
  first ring battle to its end (from the 0.12.0 save, taken to the basement with a developer jump), save, close,
  reopen and continue. `tools/regression.py` on the installed package: OK, all three scenes.
- On 2026-12-24, one sitting of a new player on the final package, hidden and muted, the first start forced through a
  second process: title, the castle, Olivia and Bowser freed, the first save block, save, close (exit 0, nothing left
  running), open again and continue at that block. No crash or hang; the median frame rate was 30.
- Setup measured again that day with the build at 8 jobs and low priority on a busy PC: exit 0, 2055 s compiling and
  about a minute before it; at most 7.3 GiB of new disk space, 6.5 GiB when it ends.
- `tools/live.py` and `tools/regression.py` now follow the process that really is the game, also after the second
  start, and read the process list from Windows itself instead of PowerShell, so an install path with an accent or `ñ`
  works (`tests/test_live_pid.py`).
- Memory, `tools/stress.py 2 12 20 1` on the package: 123 map jumps, 0 failures, 3,219 MB at the title, median 6,663,
  maximum 10,806 (W5C3_RoomD). The floor did not stay flat as on 30 November: about 6.1 GB, then 6.6, 7.0 and 7.3 by
  the end of the run.
- Against the published 0.12.0 with the same shader table and graphics cache, 10 minutes and 43 jumps each: no
  difference that stands out from run-to-run noise (same map, 0.12.1 minus 0.12.0: median +96 MB, not growing;
  369 MB less at the title). Past 10 minutes the two were not compared.

## 2026-11-30 - Memory over 20 minutes: a plateau the map decides, and 0.11.5 arrives at the same one

- **The question** left by f9d953b: 3,026 MB at the title, 5,517-7,674 MB touring maps and 5,810 MB at the end of a
  10-minute run — a plateau that follows the map, or a curve that grows with time? And is the 0.11.5 executable the same?
- **The runs**: `tools/stress.py 2 8 20 1` twice, the same map jumps of seed 1 in both, with `build/ui` (b962bd0) and
  with the executable rebuilt from `2bd9aa8` (an older build folder; GAMELIB_ID `efceed49f5691b9a` in both, so the same game
  code library served the two). `tools/stress.py` now reads the private memory itself (c9340ec: one line per jump in
  `<LIVE_DIR>/stress/mem.tsv` — number, seconds, map, MB, outcome) with `GetProcessMemoryInfo`, the same figure the
  earlier notes quoted from `Get-Process` every 20 s.

| private MB, first process (112 jumps) | 0.11.5 (2bd9aa8) | current (b962bd0) |
|---|---|---|
| at the title | 3,180 | 2,995 |
| median of the jumps | 5,900 | 6,047 |
| maximum | 11,004 | 10,915 |
| slope, every jump | +10.4 MB/jump | +10.0 MB/jump |
| slope, second half (56 jumps) | +2.1 MB/jump | −5.6 MB/jump |
| median of the last 25 jumps | 6,349 | 6,276 |

- **Plateau, not a curve.** Both climb from 4,628 / 4,452 MB at the first jump to ~6.0-6.3 GB while the content of the
  first ~30 maps is cached, and then stop: the last 15 jumps of the current build read 6,270 → 6,276 MB (its maps that
  are not big ones), 6,338 → 6,349 in 0.11.5, and the second-half slope is +2.1 and −5.6 MB per jump — 0.1 % of the
  figure, opposite signs. What moves the number is the map: the peaks are W3G2_Desert 10,915 / 11,004 MB,
  W2G2_LongHouseB 7,868 / 7,424, W1G1_KinokoTownEndingAfterCredits 7,603 / 7,390 and W6C2_ThroneRoom 7,568 / 7,216
  (current / 0.11.5), and the figure is back at baseline on the jump after each.
- **The same map, 1st and last visit** (process 1, the maps that come back): 0.11.5 +20 (WakeUp), +23
  (CourageEntrance), +172 (HouseE), +226 (HouseE), +691 (CourageLevel1), +913 (ForceLevel1), +1209 (ThirdFloor), −251
  (Oasis); current +20, +223, +426, +429, +813, +908, −253, −255 in the same order, and +5,683 on Desert (its first
  visit, jump 2, lands in the climb). A late revisit reads higher in both, by the caches of the maps seen in between:
  the growth is in what has been visited, not in the run.
- **The current build is not worse.** It settles ~40 jumps earlier, so it reads ~350 MB higher in jumps 21-60 (window
  medians 6,008 against 5,654), but it ends 73 MB lower and both arrive at ~6.3 GB: same shape, same maximum within
  1 %, same end. Nothing to bisect, nothing to fix.
- **The new LOG line of b962bd0 never came**: «a list was sent after the sweep freed its shadow» is absent from both
  logs (0 in 126 and 127 jumps). The sweep ran once in 20 minutes — «1 unused for 600 s freed (0 MB of guest chunks)» —
  so no list was sent late. No `dead_pipes full` line either.
- **The jump that killed both**: W6C2_MainHall (Bero_01), jump 113, `*** exception c0000005 accessing 0x30` at guest
  `f_7000391700+177`, same sp and lr in both builds — the map or the save, like W6C2_GrowRoom, and the reason both runs
  restart there (the 13-14 jumps after it belong to a second process and are out of the table: 4,485 MB at its first
  map, 5,029 / 5,306 at its last).
- **Next**: a longer run or a full map tour to see the ceiling the content puts on it. W6C2_MainHall is now in
  `BAD`: the third crash came in the later 20-minute memory measurement, jump 113.

## 2026-11-30 - Rows 2-10: the three fixes of the review, re-tested on the final executable

- **9bc6512, `build/ui`**, this order: `EOWRECOMP_CMD_SHADOW_TTL=5` + `tools/battle.py 0` → «OK: forest loaded and the game is still alive» (exit 0, 6,960 draws in the last window, 0 skipped, 2 sweeps, no crash, no exception in the log); and `tools/stress.py 2 8 10` with the default TTL → **62 map jumps, 0 crashes**, private memory 3,026 MB at the title → 4,447 after the first map → 5,517-7,674 MB while touring (median 5,681) → **5,810 MB at the last sample**.

## 2026-11-30 - Long sessions: rows 1-10 closed

- **Row 1 was already fixed in 0.11.5** (5e97635, merged into `ui` as 2bd9aa8): `fs.c` sets `on_close` on IFile and
  IDirectory, so the host fd, the `DIR *` and their structs go when the game closes the session.
- **Rows 2-10, one commit each**: kernel objects freed with their last handle (058d294: a `destruct` hook per
  object type, a `session_destroy` that drops the service and the `Domain`, `service_release` frees the Service;
  all of it outside `g_klock`), bounded table probes and slot reuse when prog/pipe/same are full (a102cf6),
  command-chunk shadows with a holder count and a 10-minute sweep that also runs at a reboot (5738f46), samplers
  cached by their description — 16 distinct ones serve title/kart/Toad Town (87ba8c5), the dead-pipeline list
  grows instead of leaking (1f25149), the audren renderer stops with its service (3ff38dd), one logging stub per
  unimplemented name (05574e5), events with one handle and an optional runtime reference (0ab21d1).
- **Row 9 is not a defect**: vprogs/vpipes are 216 B and ~800 B per variant and converge with content coverage
  (99/185 → 297/767 in a 10-minute tour, then flat). Measured, no code change (ae586c3).
- **Verified**: `tools/regression.py` (EOWRECOMP_EXE=build/ui, REG_DIR=build/ui/reg) OK after every row and at
  about 120-130 s each, ten times in a row. One run with `EOWRECOMP_CMD_SHADOW_TTL=30` freed 29 shadows /
  1 MB mid-run with the image intact.
- **Stress**: `tools/stress.py 2 8 10` (game on CPUs 8-9, 10 minutes of random map jumps) with the `build/ui`
  executable: **61 and 62 jumps, 0 crashes** in two runs. Private memory (Get-Process by PID, every 20 s):
  **3,019 MB at the title**, 4,439 after the first map, then 5,506-7,092 MB while touring (median 5,617) and
  6,190 MB at the last sample — the swing follows the size of the map visited, no upward trend. `W6C2_GrowRoom`
  joins the maps the tour cannot jump to: it crashes 3/3 from an early save with the 0.11.5 executable too (same
  exception `c0000005` at 0x30, same guest `lr`), so it is the map and the save, not the runtime (01bda45).
- **Next**: the same stress run on the previous executable to compare the memory curve row by row, and the
  playthrough that the 20 h figures need.

## 2026-11-25 - Long-session audit (docs only)

- **docs/LONG_SESSIONS.md**: a static read of `runtime/` (everything but `renderer.m`/`metal.m`)
  for what can still fill up or grow over 20 hours: the IFile fd/HostFile leak (fs.c:692 + the
  IFile default case at fs.c:508), objects never reaped on handle close (kernel.c:60), the
  unguarded full-table `while` in prog/pipe insert (exec.c:1903/2182), shadows never freed
  (cmdbuf.c:39-76), samplers never destroyed (textures.c:1240), the `dead_pipes` leak path,
  the IAudioRenderer close gap, stub services per miss (ipc.c:38), the PMP3 tables and the
  one-ended event pairs - each with file:line, the growth driver, the limit, what empties it
  and the fix. Nothing changed in code; the files not read in time are listed at the end.

## 2026-11-25 - The frame-step hunt (static analysis)

- **The hunt** was a static sweep of main (Capstone): it finds `field = field (op) y` accumulators whose y is not time -
  fixed steps, decays, lerps, counters - and ranks them by RTTI class, vtable slot and callers.
- **Closed: the review left nothing pending.** Its hits were re-checked by hand one by one; what was real (Overview 0x453ec4/0x453ec8,
  SugorokuSelectCmd 0x6a4c9c/0x6a4ca8, MoveDispos 0x6c6ce0/0x6c6cec, TearOff 0x78a008) is in `tools/patches.py`; the rest were
  battle-dt paced, once-per-event or unread fields.

## 2026-11-25 - Above 30 FPS, everything at the speed of the console (0.11.0-alfa)

- **Loading screens that never ended (0.10.6): fixed.** Importing host memory makes the driver read the first byte of every
  page and write it back, so a byte the game stored in between was lost; the 64 MB pieces were imported while the game filled
  them. `backend_guest_map` (exec.c) imports each piece before the kernel hands out its first mapping, and the device is
  created before the game boots. 60 of 60 new games at 120 FPS; before, about one in ten hung.
- **The interface counted frames.** Timers (`if (n) n--`) and the interpolators of every `ui::*` class (`cur += 1.0` per frame)
  ran at double speed at 60 FPS, and the menu was updated at 30 Hz to hide it. `_COUNTERS` (held: `dt_count`) and `_STEPS`
  (scaled: `dt_step`) in `tools/patches.py`; `fps60_menu.c` is gone and the menu runs at the full frame rate. How they were
  found: every "load, ±1, store" of main 1.0.0 classified by shape and class (RTTI), a build that counts which ones run on
  consecutive frames, and the durations of the states of a dialogue box at 30, 60 and 120.
- **Scripts**: `wait_frame` (main+0x5c5f50, taken before for `wait_msec`) and `wait_msec` (main+0x5c6400) end on the 30 Hz grid
  like `next_frame`.
- **Above 60 FPS**: fractional frame times (gravity, whole-unit timers, "while (dt > 0)" loops): `runtime/dtstep.h`,
  `docs/ABOVE_60_FPS.md`. Menu: 30, 60, 90, 120, 144, 240.
- The game code library has a new id (its sources include `runtime/dtstep.h`): it is rebuilt.
- Measured: trip by kart from the first dialogue to the end of the second scene 30.97 s at 30 FPS, 29.44 at 60, 29.47 at 120
  (before: 28.98 and 27.90; what is left is waits rounded to 1/30 s); jumps 3.75 high and 0.45 s at 30/60/120; the guides of a
  player who stands still 6.0 s at 30, 5.7 at 60 (before: 4.9). Regression OK at 30, 60 and 120.
- Next: the durations of everything else at 30/60/120/240 (`tools/timing.py`, in progress), a whole playthrough.

## 2026-11-25 - Spanish identifiers, messages and outputs translated (0.10.3-alfa)

- runtime/: comments, C identifiers (`mapa_*` → `map_*`, `fps60_objetivo` → `fps60_target`,
  `poner_jmp` → `put_jmp`, `salto` → `jmp_bytes`, …) and log labels (`[mapa]` → `[map]`,
  `[sixaxis] estilo/muestreo` → `style/sampling`, `[fiber] fibra borrada, vivas` →
  `fibre reaped, alive`, `[tex] texturas evictadas` → `textures evicted`) are now English.
  The live orders (MAP/BTL/EVTS/SETVAR, …) and the live protocol files (`done.txt`, `game.log`,
  `live.pid`) keep their names.
- tests/: comments, messages and names translated (`Anillo` → `Ring`, `cpu_lee` → `cpu_read`,
  `vuelta` → `round`, `dormir` → `doze`, …). Compiled and run by hand (clang, UCRT64):
  test_aux, test_fiber and test_uppool OK; test_sixaxis fails the same 4 checks it already
  failed before this change (verified against the pre-change tree), so it is a pre-existing
  failure, not a regression from the translation.
- tools/: messages, functions, variables, CSV keys and dict keys translated (`enlaces` → `links`,
  `mejor_enlace` → `best_link`, `vive` → `alive`, `CAIDA` → `CRASH`, `carga sin fin` →
  `endless load`, …). Output files renamed (`resultados.csv` → `results.csv`, `recorrido/` →
  `tour/`, `combates/` → `battles/`, `muestreo.txt` → `sampler.txt`, `caida_*.txt` →
  `crash_*.txt`, `hoja_NN.png` → `sheet_NN.png`). `status` is a new alias of `estado`;
  `--sheets`/`--all`/`--hitches`/`--pending`/`--wait` are new aliases of the Spanish flags.
  regression.py screenshot names keep their own (`reg_*`): the references on disk are named that way.
- Verified: `ast.parse` + `py_compile` of all 55 tools/*.py; `live.py status` ≡ `estado` ≡
  `vivo.py estado`; `map_tour.py --hojas`/`--sheets` exit 0; `battles.py` lists 1250 sets;
  the exe builds (build_en, GAMELIB_ID e94792113ddf7c24). Mapping in `docs/CONTRIBUTING.md`.

## 2026-11-24 - Tools renamed to English (0.10.0-alpha)

- Every Spanish-named file in `tools/` and `runtime/hle/mapa.c` now has an English name
  (recorrido.py → map_tour.py, vivo.py → live.py, regression.py → regression.py, censo_* →
  census_*, mapa.c → map_jump.c, …): the full old → new mapping is `docs/CONTRIBUTING.md`. All
  references were updated (imports, module-attribute uses, docs in English and Spanish, README,
  CONTRIBUTING, AGENTS.md, runtime comments); nothing but file names changed.
- Seven old names stay as minimal launchers for scripts in flight (vivo.py, regression.py, ir.py,
  mapa.py, recorrido.py, recorrido_combates.py, claves.py): each executes the new file and
  re-exports its names when imported. Environment variables (`LIVE_*`, `REG_DIR`, `EOWRECOMP_*`),
  CLI arguments and output paths (`build/live/`, `regression.log`, …) keep their names.
- Verified: `ast.parse` of all 55 tools/*.py, `live.py estado` ≡ `vivo.py estado`, `map_tour.py
  --hojas` and `battles.py` (list, read-only) run, `regression.py` imports, the exe builds
  (build_en, GAMELIB_ID e94792113ddf7c24). NOTE: with `extracted/` junctioned into a worktree,
  `regression.py --help` no longer stops at the data check — any argument runs the regression
  (it starts the game).

## 2026-11-24 - Prewarm by content (0.9.0-alpha)
- The prewarm stops being indexed by code address (PMP2: it failed with the load order and was not
  valid between machines) and becomes indexed by CONTENT: a 64-bit h64 fingerprint per stage computed in
  set_shaders (objects.c) over all the code up to const_offset + c1 data (8 B/step hash with a 1024-entry memo
  and a mutex). Real cost: ~6,000 fingerprints in 4.7 ms (budget 150 ms, no thread).
- PMP3 format in cache/pipe_keys3.bin + data/pipe_keys3.bin (data/pipe_keys3.bin is new, 99 programs and
  181 pipelines): program record {h_vs, h_fs, vkey, fkey} and pipeline record {…, kbytes} with dedupe by
  hash; the old pipe_keys.bin is ignored and stops being written. The file grows during play
  (new variants) and converges: the 3rd pass and the cold-salt ones add nothing.
- Trigger in SetShaders through nvn_program_set_hook: if (h_vs,h_fs) is in the table, the variant is
  MATERIALISED and its translation queued at registration time (during the loading screen; the 2nd
  version that waited for the per-frame pump lost the advantage in areas without presents and left 291
  skips in minute 2 — diagnosis and fix). The per-frame pump (vk_prewarm_pump) links the
  recorded pipelines once the Prog is ready and also runs BEFORE the draws in backend_execute.
- Priority queues: draw > prewarm in workers and translator (run_translatep(fn, arg, hi)).
  Commit note: point 4 cannot be separated from 3 (the trigger uses run_translatep); it travels in
  commit c873a47. Memory (point 5): compiling frees msl ("" string) and spv; spv_path computed
  with the live source so that the hung-pipeline dump recovers the SPIR-V from cache/spirv.
- Measurements (regression.py, 128 s): 1st pass (empty table) skips t=122: prog 491 / pipe 423.
  2nd pass with what was recorded (hook materialises): prog 0 / pipe 93, 0 "translate failed". Truly cold
  (a new EOWRECOMP_SHADER_SALT wipes cache/spirv and the driver's): without a recording 719 prog / 1,803 pipe,
  max 1,424 ms; with a recording 0 prog / 184 pipe (≈1 frame per new pipeline, the 6 ms wait budget
  of 31 A), max 2,626 ms (Toad Town load window, dominated by 2.2 GB of uploads — the worst max
  worse than without a recording, same window). Memory [mem] t=121: with prewarm rss 3.52 / priv 15.24 GB
  vs without prewarm 3.11 / 15.18 GB; spv 0.0 MB with 100-151 progs.
- GPL is still OFF by default (5eb873a); not touched.
- Commits: c873a47 (points 1-3 + queues of 4), c53bd32 (points 5-6). Regression OK on both intermediate
  versions and on HEAD (0.89/0.88/0.86, 0 % blacks).

## 2026-11-24 - Grouped pipelines (GPL) fully implemented but off by default (B wip)
- wip: extensions + lib_pr/lib_fs + vi_lib/fo_lib + fast link on the first draw, all behind g_vk.gpl. OFF by default: with the extensions enabled the driver falls over on the first frame ("read invalid 0x13f800000") and restarts the GPU (6/6 with GPL=1, 3/10 also with GPL=0: an out-of-range read of ours that the memory map change uncovers; one run dropped the player's save -> do NOT relaunch configs that fail).
- validation (Khronos layer EOWRECOMP_VK_VALIDATION=1, title->kart): cut by the same fault in kart; 2 VUIDs: VkDeviceCreateInfo-pNext-06532 (f13 together with loose feature structures in the chain: a real spec violation to review) and VkImageCreateInfo-imageCreateMaxMipLevels-02251 (informative, from the layer).
- pending: hunt the out-of-range read by analysis (indices/copies/imported heap/ubo_span) before re-enabling GPL.
- `tools/battle.py`: forest test (run it by hand from the save).

- **Executable and library rebuilt; ready for the image test.** The first battle is
  solved (0.8.8-alpha) and test D found no new crash. ONE known bug is left, NOT
  blocking and older than 28: in W0C1_FoldRoom (Bowser's room under Peach's Castle) a floor object
  (4 vertices, no textures, the bluish stain in front of the crate) stays invisible: its program
  fails the translate because the code pointer points to an ACTIVE heap of the game (different garbage
  on each run, it is not Maxwell code) — diagnosis in `[skip] STILL vs=6f94ccb200 fs=6f94f65100
  error="unknown instruction df5800812ff70406 at 0x30" rt=1600x900 fmt=0x3f vertices=4 topology=5
  textures=` (the same suspect pair as an earlier test). 27-A did not catch it because the
  `[skip] STILL` line required `pend` and real failures have pend=0: fixed (failed ones emit the
  line). The fingerprint re-check (26-B) was extended to real failures WITH a cap of 4 retries (without
  a cap the heap changes every frame and the requeueing saturates the translation thread). Regression OK
  all three (0.95/0.88/0.86, 0 % blacks, clean screenshots) after the changes.

- **Jump tables of the first battle (gen.py), 0.8.8-alpha.** The crash
  "FATAL: no function at 7000041e58 (lr=7000591524)" was the generator's: the battle's switch
  (main f_7000041dd0: cmp/b.hi/adrp/ldrsw/add/mov v8.16b/br) was emitted as rt_dispatch.
  1. **Bug 1 (emulation window):** the window started before the cmp and an `ldr x8,[x20,#0x430]`
     with a fake pointer to zero blew up with UcError → None. Now `emu()` installs a hook
     `UC_HOOK_MEM_READ_UNMAPPED|WRITE_UNMAPPED`: the unmapped page is mapped on the fly and filled
     with the fake pointer (SCRATCH_MEM+0x80000): the load chains end in the mapped zone
     and the index reaches the cmp.
  2. **Bug 2 (computed_target):** the `mov v8.16b,v0.16b` (SIMD, same Rd field as the br's x8)
     was taken for a write to x8 and cut the search → False. Now computed_target ignores
     SIMD/FP ((w>>25)&7==7), SIMD loads/stores (bit 26), STR/STP, CMP/TST (Rd=31) and b.cond, and
     keeps looking.
  3. **Wider recogniser windows** (guard 16→48 instructions, cmp 8→24, block 12→40,
     computed_target 64): sdk's f_700a35b910 has ~20 SIMD movs between the add and the br.
  4. **Census verified:** the 16 census tables are resolved — main
     0x4154c/0x4171c/0x418e8/0x41c7c/**0x41e4c (the battle: 8 targets, among them 0x41e58)**/
     0x42018/0x423ac/0x4257c/0x42748 (8 each) and sdk 0x35bb64 (10). Full gen WITHOUT error:
     jumptables 587/333/527 (main/subsdk0/sdk); the brs left as rt_dispatch load their
     register from memory (vtables, AngelScript, threads) and carry a comment in gen.py; a br whose
     target is formed with a nearby ADD/ADR that stays unresolved is now a fatal ERROR at generation
     (br_add_pending), with the addresses.
  5. **tools/test_lift.py --tables [nso] [base]:** the real block 0x41e04-0x41e4c resolves 8
     targets; synthetic variant with no game files (the mov v8.16b between the add and the br does not
     cut computed_target).
  6. **tools/regression.py: OK all three** (title 0.96 / kart 0.88 / toad 0.86, screenshots seen,
     no blacks and no stripes). Two test adjustments: (a) **own EOWRECOMP_DATA_ROOT
     (build/reg/data, extracted as a junction)**: the player's advanced save was overwriting the
     reference scenes and the regression OVERWROTE the player's save/save_0 — restored from
     build/partida_m6 (60639 B, intact) and the regression never touches it again (it deletes ITS save on every
     run); (b) the sequence starts with a new game as in 23.
  7. DLL and exe rebuilt in build/ with the new generation + the 27 wips.

- **Skipped draws and program keys (27), done but not tested in game** (wip d9acc71 A + 214cefe B; an earlier run has
  build/pmtok-recomp.exe, so the game was NOT opened: the image regression and the live check are left for when the review says):
  1. **A — object that is not drawn (eternal pend):** the 1st translation failure is not logged and, with
     26-B's fingerprint retry (100 ms), code that never changes was never re-translated.
     Now the draw makes **ONE second attempt 200 ms after the first failure** if the fingerprint is still
     the same; if it fails again with the same fingerprint, translate_program takes it as a real failure ("[shader] translate failed" line + dump to build/shader_fail). And a program that KEEPS being skipped
     at 2 s emits a line: `[skip] STILL vs=… fs=… error="…" rt=<width>x<height> fmt=… vertices=…
     topology=… textures=<n: width x height fmt…>` (once per program, with what was bound in that
     draw). **tools/census_failures.py** (new, with tools/census_failures.c): translates a loose dump
     from build/shader_fail with the same default keys as the census and shows the error WITHOUT opening
     the game (tested: the old dump 605a26e000_vs.bin gives "unknown instruction 0000… at 0x8" = zeros,
     correct). If the failure depends on the key, it accepts --attrs/--rts/--flip_y/--depth_minus_one.
  2. **B — program key by content:** `shader_code_fp` (0x30 header + 256 B of code +
     length, < 1 µs) is computed in SetShaders (objects.c) and in the pump (from the SAME guest blob,
     so that its lookups match) and enters prog_hash: when the game reloads a shader file per area at the SAME address, the key changes and get_program creates a new Prog
     instead of serving the old shader. The cost per draw is 2 more u64s in the hash (the fp is already
     computed).
  3. **Tests:** test_uppool OK. test_sixaxis: 4 PRE-EXISTING SK failures (reproduced by building a clean
     HEAD a58733e, without touching sixaxis.c): 24d left SK without data (only FullKey wired in
     dock) and the test's SK block (sa_shake and deadline, from the original 24) expects SK data; the
     real-controller checks (3 axes) and the rest OK. SK test fix pending (separate).
  4. 26 is still open: leak +0.0 MB/min verified; D/E (pacing.py + view optimisations) are still
     PARKED until opening the game is authorised (pacing.py ready, not run; for
     the % >36 ms build/ will have to be rebuilt with the histogram from wip a58733e).
- **26 closed: 0.8.7-alpha (839e921); ready for the image test.** A translate_program leak
  (maxwell_free of vi/fi on every retry + msl=NULL on late failures) verified with leak.py:
  +0.0 MB/min in 4 min of title (1.97 GB flat) and 4 of Toad Town (2.92 GB flat, threshold < 3). B
  draw retries without a long backoff (zeros per frame with pend_zero, fingerprint every 100 ms;
  long backoff only in the pump). Regression OK on all three scenes, screenshots reviewed.
- **Skipped-draw diagnostics (25), done but not tested in game then (wip acb7cc1 A+B, e92bff7 C, 33dd044 D,
  e438b95 E), built in build/dev (build/ untouchable by an earlier run):**
  1. **A+B (acb7cc1):** draws that were skipped in silence ("program compiling" with no explanation):
     translate_program kept `bool era_pend = p->pend;` BEFORE clearing it — two attempts with the
     same code fingerprint (16 KB per stage, not 64 B) are a REAL failure: it logs
     `[shader] VS|FS translate failed: <err> (code <addr>, cmax, c1 <addr>/<bytes>)` once per
     program and per error text, and dumps the guest code and its c1 once to
     build/shader_fail/<addr>_vs.bin/_fs.bin/_c1.bin (build/ already ignored). The [vk] line lists (max.
     4) the skipped programs the first time they appear: `[skip] program compiling vs=… fs=…
     estado=… pend=… inflight=…`. And prewarm pumping: exponential backoff per program
     (250 ms, 0.5, 1, 2, 4, 8 s) in the pump AND in the draw; real failures are only re-checked if
     the fingerprint changes (at most once per second) — "BRX without a table" comes out ONCE per program
     (maxwell_quiet on retries, translate.c). (26-B lowered the draw's backoff.)
  2. **C (e92bff7):** real controller: pad_step stored inj_vel in nn order (X, Y, Z) but push_sample
     reads it as (pitch, yaw, roll) — roll and yaw arrived swapped. Now inj_vel = {wx, wz, wy}/(2π).
     test_sixaxis checks the three axes with sa_pad_feed (gyro X→pitch index 0 only; -Z SDL
     (Y nn) →roll index 1 only; Y SDL (Z nn) →yaw index 2 only). test_sixaxis OK, test_uppool OK.
  3. **D (33dd044):** leak tool `EOWRECOMP_MEMMAP=<sec>` (device.c next to [mem]):
     every N seconds VirtualQuery over the space, sum MEM_COMMIT per AllocationBase (type,
     protection, size), and list the 12 reservations that grew most or are new, labelled
     heap (GetProcessHeaps/HeapWalk summary) / ring / VMA / guest. Exercised on the leak.
  4. **E (e438b95):** docs/LOADING.md, THE PLAN ONLY: t=109.6 frame 3175 = 1539 ms uploading 0.5 MB
     (the game decompresses zstd and parses the bfres ON THE MAIN THREAD: our [fs] read is only
     IO) and t=112.1 frame 3198 = 1444 ms uploading 2,303.9 MB in ONE frame (first real upload of
     the map's textures). Plan: (1) our own ms counters in fs read/maps/waits to separate
     their cost from ours and (2) pre-decode on the 7 threads when the game registers the texture
     (nvnTexture initialize / texture pool), result in its own memory and validated with
     vk_pages_changed on first use — the rule "never draw without the first upload" does not change.
- **Six axis live in game (24d), verified — ready for the image test with docs/LIVE.md**
  (the launch is done outside the tools):
  1. The root bug: NOBODY injected the clock into the sixaxis module (only the test called
     sa_set_clock) — sa_advance came out with clock_ns NULL and GetSixAxisSensorStates returned 0 ALWAYS.
     input.c injects plat_now_ns() on the first read. Style FullKey ALWAYS (the [sixaxis] log
     says the style of the handle it draws) and NpadState: only the FullKey vector reports
     IsConnected=1 (dock) — before, the game started up and read sixaxis from JoyDual.
  2. Handles: the game asks for n = 8; sa_make_handles writes and returns only the real ones (1 FullKey,
     1 Handheld, 2 JoyDual) — before we returned 8 identical sensors. Axes: nn angular_velocity =
     (X, Y, Z) = (pitch, roll, yaw) — the injection had indices 1 and 2 swapped. Acceleration:
     with the pad source, acceleration is the MEASURED one (-ax, az, -ay)/9.80665 (GodHand shakes), not the
     computed gravity.
  3. Live (docs/LIVE.md): "SK <ms>" shakes the controller (6 Hz wave: ±2.5 g on X/Z, ±1.5 turns/s on X,
     the orientation swings ±15 degrees); it does not block, it stops by itself.
  4. VERIFIED IN GAME (title, 40 s, no controller): log "estilo FullKey … conectado 1" and with
     "GH 0 0 30" → "roll 30.0 accel (0.50, -0.00, -0.87) g" (exact projected gravity). test_sixaxis
     OK with the new one (no controller: FullKey 16 connected / Handheld 0; n 1/1/2; axes separately —
     G roll 30 gives velocity only on index 1—; SK with 2.5 g and 1.5 turns/s peaks); regression OK
     (title inter 0.89, 0 % blacks, hf 2.20/6; toad inter 0.86, hf 2.26/6).
- **Six axis + live control + memory (24), verified — ready for the image test with
  docs/LIVE.md** (the launch is done outside the tools):
  1. Six axis rebuilt (`runtime/hle/sixaxis.c` new + wiring in input.c) with the REAL nn::hid state
     of 0x60 B (from disassembling main): sample 0 = the newest,
     ring of 16 at 200 Hz, attributes bit 0 = IsConnected (without it the game ignores everything: that is why
     the arms did not move), angle in turns, rest = identity + (0,0,-1) g, different handles
     per (style, id). `tests/test_sixaxis.c` (new): recovers the SDK's quaternion
     (sdk+0x355dc0) from direction and compares it with qy(15°)/qx(15°)/qz(45°) for
     roll/pitch/yaw — complete OK.
  2. Live control: S2 fixed (it matched as "S 2 …") and orders that are HELD so as to tilt
     and press at the same time: BH/BU, SH/S2H, GH (released with GH 0 0 0); QUIT and --seg release everything.
     docs/LIVE.md updated (G axes, positive to the right).
  3. Memory: the transient ring (64 MB/chunk) never freed — peak measured 41 chunks
     (~2.8 GB) when loading Toad Town. ring_retire: max 2 chunks per submit, idle >300 submits,
     while it is over 256 MB. Measured: 2752 MB → 256 MB in the 3 regressions ("[vk] ring trim").
  4. Battery: regression ×3 OK (title inter 0.89 hf 2.17-2.19/6; toad inter 0.86 hf 2.25-2.28/6;
     0 % blacks), test_uppool OK (200000 batches, each chunk exactly once), test_sixaxis OK.
  5. New rule for AGENTS.md (wip commit before experiments; forbidden checkout --/restore/
     stash drop/reset with uncommitted changes): pending approval (protected write); the
     text stays in tools/patches.py (fix 24) and CHANGELOG.es.txt.
- **The 0.8.3 black screen:**
  - Permanent rules (also in AGENTS.md): (1) NEVER draw with a texture whose first
    upload is not done; (2) nothing that touches runtime/nvn or runtime/hle is taken for granted without running
    `tools/regression.py` (image test title/kart/Toad Town, 32x18 grid, threshold, <90 s) and noting here "regression: OK <time>" before every runtime commit.
  1. Budget 22.4 REMOVED (cause of the black screen: it was spent by every upload_texture and
     the pending textures were never uploaded). upload_texture as in 613e0a7 except the 22.3 LRU.
  2. Loads parallelised WITHOUT deferring anything: pool of 7 workers + the game thread (pthread,
     created once) inside the SAME upload: ASTC decode by block rows
     (`astc_decode_ldr_rows`) and deswizzle of levels > 128 KB (`tegra_deswizzle_rows`); the game
     thread helps and waits. Per-load log `[sub] MB in ms`; `EOWRECOMP_DECODE_THREADS=1` to
     compare; `EOWRECOMP_DECODE_HASH=1` prints the hash of each first upload (measured:
     identical byte for byte 1 vs 8 threads). The first upload is still COMPLETE before drawing.
  3. `tools/regression.py` (automatic image test, <90 s, exit 1 on FAIL). Validated against the
     BROKEN executable: FAIL on the title (diff 166.24) and kart (diff 78.75) in 87 s — the test detects the
     bug. On the fixed executable: **regression: OK three times in a row** —
     kart inter 0.97-0.99 hf 2.18-2.23/6, toad inter 0.85-0.86 hf 2.27-2.30/6, 0 % blacks (2 tests).
  4. LRU 22.3 STAYS. Audit of paths without vk_tex: alias (alias_valid compares handles and falls back if the image is re-created; alias_make requires !null; alias_read/alias_drop), exec.c reads the
     backend only after vk_view/alias_read or with a guard, and the cached views are invalidated with
     views_forget → vk_view_gen++ on every destroy_image (the view memo is per frame and
     carries gen). Video/renderer_upload_rgba: gpu_owned, never evicted. There is no path that uses an
     evicted image without going through vk_tex (which re-creates and re-uploads it).
  5. **Closed (2026-11-24):** full battery OK — `tests/test_uppool.exe` (pool mutex): OK 200000
     batches, 4,093,479 chunks, each chunk exactly once; test 159 (DECODE_HASH): ALL EQUAL
     (38 tests, byte for byte 1 vs 8 threads); `tools/regression.py` ×3 OK. Version committed,
     screenshots looked at — **ready for the image test**. Host memory leak in Toad Town (~30 MB/min
     of private, flat rss): NOT solved — churn of `blocks` faked with scratch TLS (no improvement,
     reverted); static pool without reservation; it stays under investigation (tool: `tools/memcmp.py`).
- **audren AUX (type 2): PARKED (fix 20), OFF by default (`EOWRECOMP_AUX=1` enables it).**
- **LIVE CONTROL**: `EOWRECOMP_LIVE=<folder>` (runtime/hle/live.c) + `tools/live.py` (start/cmd/
  shot/estado/fps/stop/mark) + **docs/LIVE.md**. Orders B/S/W/SHOT/MARK/QUIT through numbered atomic
  files; done.txt with the number; the Windows rename EACCES trap solved.
- **SAVING**: the game mounts `save/save_0` (host: <root>/save/save_0 — NOT the user's
  folder); no autosave reached yet; accesses logged as `[save] read/write`.
- Debugging: `EOWRECOMP_DECODE_THREADS/HASH` (23.2), `EOWRECOMP_LOG_TEXINFO=5`,
  `EOWRECOMP_CS_DBG=<code>:<pc>:<reg>`, `EOWRECOMP_LOG_GFAST=<code>`, `EOWRECOMP_LOG_POOLS=1`,
  `EOWRECOMP_LOG_PHYS=1`, `EOWRECOMP_VK_NO_POOLS=1`, `EOWRECOMP_VK_PROF=1`, `EOWRECOMP_AUDIO_LOG=1`,
  `EOWRECOMP_AUDIO_WAV=<path>`, `EOWRECOMP_RECORD_KEYS=0`, `EOWRECOMP_PIPE_PREWARM=0`,
  `EOWRECOMP_SHADER_SALT`, `EOWRECOMP_PIPE_CACHE`.
- Scripted tests: `tools/try_run.py <s> --log pruebaNNN --fotos N --input "..."`; live: `tools/live.py`.
  Measure black/green: `build/tmp/est.py build/frames/pruebaNNN/frame_XXXXX.png`.
- Detail with measurements: CHANGELOG.es.txt (0.8.0, 0.7.0, 0.6.0, 0.5.5, 0.5.2 and 0.5.1).

## Pinned game build (the ONLY build patch/HLE addresses are valid for)

| | |
|---|---|
| Title | Paper Mario: The Origami King |
| Title ID | 0100A3900C3E2000 |
| Version | v0 (display 1.0.0) |
| SDK | 8.3.1 (program NCA strings: NintendoSDK_gfx/NintendoWare_Atk/G3d/Vfx-8_3_1, NVN-8_3_1) |

Full module build IDs (from `extracted/paquete.json`, NSO0 only):

| Module | Build ID | File size | Guest base (modules.h) |
|---|---|---|---|
| main | `bdd6dc7da7a69290b443db41243319d6547c3d24000000000000000000000000` | 6,662,788 | 0x7000000000 |
| subsdk0 | `a4b620d9c140a4ac6e010251afd5cb110feefc1400000000000000000000000` | 3,534,441 | 0x7008000000 |
| sdk | `86a2afd863c99062d666226a9e7aa764b653ecec000000000000000000000000` | 5,368,007 | 0x700A000000 |
| rtld | `b3a9ec8c848106ca724f7893825e387d9122c591000000000000000000000000` | 7,435 | (not loaded) |

RomFS: 12,611 files, 6,830,752,607 bytes — tree extracted in `extracted/romfs/`. Roots: character, data, effect, font, gobj, graphics, item, lobj, map, mobj, movie, msg, script, shaders, sobj, sound, ui. Engine: native (`.csb.zst` UI, `.bfres.zst` graphics, `.opus` audio, `.elf.zst` level scripts).

## Base adaptations (copied from EoW, reviewed before M1)

- `runtime/modules.h`: module list adapted to main+subsdk0+sdk (PMToK has no subsdk1), `GAME_NMODULES` 4→3, sdk base 0x700C000000→0x700A000000. Images measured in GAP.md fit (main 0x1875000 < 128 MB; sdk 0xcfd000 and subsdk0 0x714000 < 32 MB).
- `runtime/kernel.c:758`: GetInfo type 18 (program id) → `0x0100A3900C3E2000ull`.
- `runtime/ui/launcher.mm`: `BUILD_ID[8]` → first 8 bytes of PMToK's main build ID; the tid check on line 394 → PMToK's TID. (launcher.mm is the macOS UI; it plays no part on Windows — adapted anyway for consistency; the "Echoes of Wisdom" display strings are still pending, cosmetic.)
- `tools/patches.py`: `PATCHES = {}` — no inherited patches; every future patch will bind build ID + `expect()`.
- `EOWRECOMP_`/`EOW_*` prefixes (Makefile, EOW_RUNTIME/EOW_METAL): they stay, they are only variable/macro names.

## Current milestone

M3 under way: the game's allocator (HeapMgr, FIXED 256 MiB memory) returns NULL for 28 MiB; see Now.

## Milestones

- [x] M1 — 3 modules generated (434+159+170 chunks) and compiled/linked exit 0; "unsupported" = only intended traps (udf/poison), see Now.
- [x] M2 — the runtime links and boots into the game (`nn::init::Start`, init callbacks) — re-proven with the Step 0 map (prueba_probe032.log: 64 RomFS reads without hanging)
- [ ] M3 — first frame presented
- [ ] M4 — first correct image (screenshot-proven)
- [ ] M5 — title screen, audio, input, first playable scene
- [ ] M6 — playable start to finish, saves round-trip
- [ ] M7 — PC features: resolution, free aspect, unlocked fps, remapping, button icons

## Works (each item verified — screenshot / log / test, not "should work")

- Extraction verified by the extractor itself ("the hashes match the check", exit 0), 2026-11-16.
- `make gen && make -j8` exit 0 → exe+gamelib; smoke start of the exe prints the Vulkan GPU (RX 9070 XT), 2026-11-16.
- scan/emit synchronisation verified with `tools/probe2.py`: "DANGLING: none, RESULT: OK".

## Fixed in this stretch of work (each with the root cause found in game/SDK code)

- `tools/gen.py`: gotos to undeclared labels ("use of undeclared label"). Root cause: `scan()` and `emit_function()` disagree about which words to lift (data pools after terminators). Fix: `scan()` records `visited` with a fixpoint iteration; `emit_function()` skips exactly what was not visited.
- `Makefile` `dlltool` rule: "Cannot create temporary file in C:\WINDOWS\" + Error 127. Root cause: the MSYS sh rewrites `TMP=/tmp` and the native binutils do not understand it. Fix: native TMP inside the recipe through `cygpath -aw` + selection with `$(wildcard $(ZIG))`.
- `runtime/services/fs.c`: `mkdir` without a shim on MinGW → include `platform.h`.
- `tools/test_harness.c`: `sys/mman.h` does not exist on Windows → `VirtualAlloc` under `#ifdef _WIN32`.
- Full regeneration after the fix: 0 compilation errors in the 763 chunks.

## Open problems (priority order)

1. M2: `main` has 12 unresolved imports (8 expected `__rel_*` + **glslc\*** ×6) — decide whether the generator resolves them against HLE or a glslc (shaderc) stub is needed before the first frame.
1b. sdk@0x700a0cd138 `0x00b793d0`: `bl`→data idiom literal (only non-poison case). Lift it as data+fallthrough if the runtime census shows it reached.
2. NVN: 21 NVX entries not implemented in the base (GAP.md) — audit which ones main really imports before M3.

## How to test

- `<PREFIX>` env vars (`EOWRECOMP_*`): `_SHOT_AT`, `_INPUT`, `_WATCHDOG`, `_SAVE_DIR`, `_HIDDEN`, `_NO_AUDIO`.
- `tools/run.sh` — timed run, log `build/run.log` (confirm availability on Windows before using it).
- Tests: `test_lift.py` (vs Unicorn; `--synth` with no game files), `test_translate.sh`, `test_simd.py`.

## How to build

- `tools/venv` (capstone, unicorn, lz4, cryptography, pillow) already installed.
- No make/clang in this terminal's PATH: `cd ~/pmtok-recomp/recomp && export PATH="/c/msys64/ucrt64/bin:/c/msys64/usr/bin:$PATH" && make gen` and then `make -j8` (in the background). Guide: `~/.cache/recomp/bases/EoWRecomp-dd9c79d6c01d/docs/BUILD-windows.md`.
- To launch the game: only `/c/msys64/ucrt64/bin` in front of the PATH, without MSYS's `timeout`.

## Next step

- M2: launch `build/pmtok-recomp.exe` with the project's RomFS/ExeFS (see `tools/run.sh` / the path config that `[paths]` prints), observe where the boot stops (`nn::init::Start`, unresolved imports, traps that fire). Backend tested so far: Vulkan/Windows only in a startup smoke test.

## 2026-11-24 - Per-frame wait budget + tables (A)
- regression: OK (title/kart/toad, build/dev, with a 6 ms budget and tables 32768/65536)

## 2026-11-24 - Interface (ui branch, main+mapa merge)
- regression: OK (title 0.96/kart 0.95/toad 0.74; REG_DIR in build/reg)

## 2026-11-30 - Public prep (publico branch)
- [vk] device log line translated to English (subgroups/stages); regression: OK [128 s] (title 0.96 / kart 0.85 / toad 0.73, build/pmtok-recomp.exe)
- Comments that cited the sources of a GPL emulator were reworded: the BRX and TMML comments in
  translate.c stand on their own, the audio.c work-buffer formula is credited to Ryujinx alone (Ryujinx is MIT and
  the citation is real); all other Ryujinx/envytools mentions stay. Comments only, no code change; regression: OK
  [128 s] (title 0.95 / kart 0.84 / toad 0.73, build/rel/pmtok-recomp.exe)
- Regression also run against the exe installed by the 0.12.0-alpha package (with the game code the launcher built on the player's machine): regression: OK [128 s] (title 0.94 / kart 0.84 / toad 0.83)
- Note: a runtime change can move the game-code id (device.c is a module of eowgame.dll), so after changing runtime files the launcher's setup has to run again or the game dies with "eowgame.dll was built for another version"