# Contributing

This is a fan recompilation project: the game's ARM64 code is translated to C at build time and the runtime
replaces Horizon and NVN. There is no emulated CPU and no Nintendo file in the repository. Before writing
anything, read, in this order:

| File | What it tells you |
|---|---|
| `AGENTS.md` | the permanent rules of the project (the short version of this document, and what is enforced) |
| `docs/BASE.md` | provenance: which base project this comes from and at which commit |
| `docs/STATUS.md` | where the project stands, what works, what is broken and what the next step is |
| `docs/ARCHITECTURE.md` | how the recompiler and the runtime work, with the files that matter |
| `docs/ENVIRONMENT.md` | every `EOWRECOMP_*` environment variable: what reads it and its default |

## Ground rules

* **Nintendo files stay local.** `extracted/`, `generated/`, `input/`, saves, the game's own fonts, audio,
  textures and any other asset live on this machine only; `.gitignore` covers them. Check with `git ls-files` and
  `git check-ignore` before committing. The game is the player's own copy, already extracted: the program copies
  it into `extracted/` read-only and never asks for anything else.
* **Generated code is never edited.** `generated/` is output: changes go in `tools/lifter.py`, `tools/gen.py`
  or `tools/patches.py`.
* **A patch proves its address.** Every entry in `tools/patches.py` calls `expect()` with the original
  instruction word first. If it does not match, the build is for another game version: stop, do not force it.
* **Find the root cause.** Capstone, the logs, Switchbrew, envytools and the Atmosphere source are the tools;
  working around a symptom gets reverted. A missing NVN feature or Maxwell instruction is implemented properly,
  with a test (`test_lift`, `test_simd`, `test_translate`, `test_shaders`).
* **Comment the why.** What the game does, what an address is, which log or test revealed the problem. Match the
  surrounding style; the density of these comments is deliberate.
* **One source of truth for settings.** Tunables read `fps_cfg()` / `g_settings`, never `getenv` at the point of
  use. Debug variables are `<PREFIX>_…` (`EOWRECOMP_…`) and are documented in `docs/ENVIRONMENT.md`.
* **Language.** Code, comments, log lines, tool output and documents are in English. What a player reads also
  exists in Spanish: `README.es.md`, `README-installed.es.txt`, `CHANGELOG.es.txt` and the Spanish half of
  `runtime/i18n.c`. Every text passed to `tr()` in the UI needs its line there.
* **Nothing personal in the tree.** No absolute paths from your machine, no account names, no build logs.

## Building (Windows)

[MSYS2](https://www.msys2.org/) with the UCRT64 toolchain: clang, lld, make, SDL3, FFmpeg, shaderc, the Vulkan
headers and loader, and Python 3.12 or newer. From the repository folder, in an MSYS2 UCRT64 shell:

```bash
make gen      # translates your extracted exefs to C, in generated/
make -j8      # build/eowgame.dll (the game's code) and build/pmtok-recomp.exe (the runtime)
```

The translation needs `extracted/exefs/` (see `README.md` for what the app expects: the `exefs` and `romfs`
folders of version 1.0.0, already extracted). Useful variants:

```bash
make -j8 B=build_en      # separate build directory, keeps build/ intact
make -j8 GAMELIB_ID=e94792113ddf7c24   # pin the game-library id (several worktrees, same generated code)
```

`GAMELIB_ID` defaults to a hash of the generator and its flags. The runtime refuses a game library built from a
different generator, so pin it only while the generator is the same. `make -j8` alone is enough for day-to-day
work; after changing the Makefile, remove the build directory (`build/` by default, or the one given in `B=`).

`make dist` (or `tools/package_windows.sh`) also rebuilds the slim zig toolchain with `tools/zig_slim.sh`. It
works in a neutral folder, `ZIG_WORK` (default `C:/pmtok-build`), because zig bakes the real paths of its `lib/`
folder and of its cache into the runtime libraries it builds, and no build-machine layout belongs inside the
shipped files. It needs no spaces and nothing from this tree; the output (`build/zig-slim`) may stay where it is.

The package carries `recomplauncher.json` at its top, next to `pmtok-recomp.exe`: it is what RecompLauncher reads to
set the game up, start it and show its settings, and `tools/release.py` refuses a package whose copy differs from the
repository's. Its setup step is `pmtok-recomp.exe --prepare --game=<folder>`, the start screen's own work with no
window: progress as `progress <0..1> <text>` lines on stdout, `progress 1 Already built` in seconds when the build is
current, and the reason in words a player understands as its last line when it fails (run it with
`RECOMPLAUNCHER_DATA=<folder>` to keep the game's files there). Its `start` is `pmtok-recomp.exe --play <data>/extracted`,
which exits with 3 and a message when the game files or their code are missing.

## Building (macOS, Linux, Android)

* **macOS**: `tools/build_deps_macos.sh` once, then `make -j8`; `make app` produces the self-contained `.app`
  (`tools/bundle_macos.sh` checks that no game file goes inside). MoltenVK comes from the bundle.
* **Linux**: `tools/linux/build_deps.sh` (or `dev_deps.sh` against system packages), `make -j8`;
  `tools/linux/package.sh` builds the AppImage and `tools/linux/smoketest.sh` checks it in four launches.
* **Android**: `tools/android/build_deps.sh`, then the Gradle project; the game code is built **on the device**
  by `runtime/gamebuild.c` with the bundled generator and `zig cc`, which is what the start screen's *Set up* does.

## Testing

The order that matters: unit tests are cheap, `try_run.py` is a minute, `regression.py` is the gate.

| Tool | What it checks |
|---|---|
| `tools/test_lift.py`, `test_simd.py` | every instruction word of a module through the lifter; the portable FP/SIMD lowering against Unicorn |
| `tools/test_patches.py` | every frame-rate patch of `patches.py`: the patched code against the original instruction bit for bit on 1000 random states at 30 FPS (would have caught the 0.11.0 bug of reading the wrong register in the HUD timers), and one game second at 30-240 FPS paced like at 30 |
| `tools/test_translate.sh` | the Maxwell translator against its MSL reference and every GLSL output through shaderc + SPIRV-Tools (`tools/test_shaders.c` for the shader stack) |
| `tools/test_astc.sh`, `test_vk_pipelines.sh`, `test_moltenvk.sh` | ASTC decoding, pipeline creation, MoltenVK |
| `tests/test_aux.c`, `test_fiber.c`, `test_sixaxis.c`, `test_uppool.c` | the pure host logic: AUX ring protocol, fibre scheduler, sensor filter, upload pool |
| `tools/run.sh` | a plain run: N seconds, silent and hidden, then the end of the log and a symbolized guest backtrace on a crash |
| `tools/try_run.py` | one measured run: frames presented, mean / worst 1% / worst frame, `FATAL` and unimplemented lines, per-screenshot statistics |
| `tools/regression.py` | **the image gate**: three scenes (title, kart, Toad Town) compared against reference statistics |
| `tools/live.py` | live control: buttons, sticks, gyro, screenshots and markers over the running game, orders in `docs/LIVE.md` |
| `tools/map_tour.py`, `battle_tour.py` | every map (and every battle) of the RomFS through the live `MAP` order, timing and screenshots into a CSV |
| `tools/pacing.py`, `tools/memcmp.py`, `tools/leak.py` | frame pacing over a fixed route; memory growth between two builds; frame-time leak hunting |

Two rules are permanent and are not negotiable:

1. **Nothing that touches `runtime/nvn` or `runtime/hle` is done without passing `tools/regression.py`**, and the
   result is noted in `docs/STATUS.md` as `regression: OK`.
2. **The regression test must be able to fail.** When you change it, validate it once against a build with the
   bug (it must report FAIL). A gate that always passes is worse than no gate.

A draw never sees a texture whose first upload is not complete: budgets and deferred queues may not leave a
texture empty for its first draw, at any internal resolution. If you touch the shared renderer, say which
backend you tested (Vulkan, Metal).

## Commits

Small and descriptive, **one subject per commit**. Commit messages are in English; keep that style
("input: rumble (the game's HD vibration drives the two motors of a PC controller)"). Say what
was measured and what changed, not how long it took. A commit that changes a string some tool reads updates the
tool in the same commit.

Before every commit:

```bash
git status --short          # only what you mean to commit
git ls-files | wc -l        # nothing unexpected appeared
python -m py_compile tools/*.py
make -j8                    # it still builds
```

## Before publishing

`git grep -n -I -E 'C:[\\/]+Users|D:[\\/]|@gmail|@outlook' -- ':!third_party'` must return nothing, `git ls-files`
must hold no game file, no generated code and no dump, and the largest blobs must be third-party sources with
their licenses. The release package is built by `tools/package_windows.sh`, which also scans what it packs.

## End of session

Update `docs/STATUS.md`: current milestone, what works, what broke, the next step and what the user should test
or watch for. `CHANGELOG.md` gets the release entry in English and `CHANGELOG.es.txt` in Spanish.
