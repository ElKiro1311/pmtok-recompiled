# PMTOK Recomp

**English** · [Español](README.es.md)

<a href="https://recomplauncher.com/game/pmtok-recompiled"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

An unofficial port of **Paper Mario: The Origami King** (Nintendo Switch, 2020, version 1.0.0) to **Windows** through
static recompilation: the game's program is translated to C, compiled for your PC's processor and runs on top of the
[LAS Recomp](https://github.com/peiikai/LASRecomp) runtime (system services, kernel and NVN → Vulkan). It is not an
emulator.

> **Legal notice.** This is a non-profit fan project, **not affiliated with or endorsed by Nintendo or Intelligent
> Systems**. *Paper Mario* is a trademark of Nintendo; the game is © Nintendo / Intelligent Systems. Neither this
> repository nor its releases contain any of the game's files, code, graphics, music or text. To play you need the
> files of **your own copy** of the game, already extracted (`exefs` and `romfs` of version 1.0.0); there are no
> instructions here on how to obtain them. Don't share your installation: the game's files belong to the game.

## Status

Alpha, and the first public version. The whole game has been walked through map by map and battle by battle: 313 of
313 maps and 78 battles (bosses included) draw like the original and run at the game's own 30 frames per second, or at
60, 90, 120, 144 or 240 with the game at the same speed (the Video tab of the program's menu). A playthrough from start
to finish is in progress: 114 of the 136 rows of the story route are done.

Long sessions have been measured (20 minutes of map jumps: memory rises in steps to a floor of about 7.3 GB by
the end, with peaks up to about 10.8 GB depending on the map, and it has not been shown to level off) and an image
regression test compares three scenes — the title, the opening cutscene,
Toad Town — against reference statistics on every change that touches the renderer. The internal resolution goes from the Switch's 900p to 1440p and 4K, with SMAA and AMD FSR 1
upscaling.

What changed in each version: [`CHANGELOG.md`](CHANGELOG.md) (English) and [`CHANGELOG.es.txt`](CHANGELOG.es.txt)
(Spanish); what each release was built from: [`docs/RELEASES.md`](docs/RELEASES.md).

## Playing

**The release package.** Download `PMTOK-Recomp-<version>-Windows-x64.zip` from the
[latest release](https://github.com/ElKiro1311/pmtok-recompiled/releases/latest) and unzip it anywhere you can write
to (not Program Files). Double-click **`play.cmd`**: it opens the start screen, where you pick the folder with your
extracted game files. The first time, it builds the game's code for your PC — 10 to 30 minutes on a recent 8-core PC,
longer on older ones, once. Free disk space where you unzip it: about 8 GB the first time, and about 7.5 GB stays in
use after that, with your copy of the game on the same drive (its files are linked, not copied); from another drive,
about 15 GB the first time and 14 GB after, because its files are copied too. It needs
64-bit Windows 10 or 11, a CPU with AVX2 (2013 or newer) and a graphics card with Vulkan 1.3.

`play-with-options.cmd` starts the game directly once the files are ready. You only need to give it the **`exefs` and
`romfs` folders of version 1.0.0** (or the folder that holds them); a `romfs.bin` on its own works too.

**With RecompLauncher.** Or install it with RecompLauncher: it downloads the release, asks for the same extracted
folder and builds the game's code for you.

**From source.** See [Building](#building).

## Controls and settings

In the game, **F1 or Esc** (the Home button, or Minus + Plus on a controller) opens the menu: controls, motion,
interface language (English / Spanish), the game's own text language, fullscreen, internal resolution, anti-aliasing,
volume and reverb. The frame rate (30 / 60 / 90 / 120 / 144 / 240, always at the game's own speed) is on its Video tab.

| | Keyboard | Controller |
|---|---|---|
| Move | W A S D | left stick |
| A / B / X / Y | K / J / L / I | by position, as on the Switch |
| L / R, ZL / ZR | Q / E, 1 / 3 | shoulders and triggers |
| Grab (both arms) | 1 + 3 at once | ZL + ZR |
| Plus / Minus | Enter / Backspace | Start / Back |
| The 1000-Fold Arms (motion) | numpad 8 5 4 6 | the pad's gyroscope; without one, the right stick: up stretches the arms, pressing the stick shakes them |
| Fullscreen | F11 or Alt + Enter | |

Every button can be changed in the menu. A connected controller's rumble follows the game's vibration. Saves and
settings are kept next to the program.

## Known issues

- Alpha. Every map and battle has been walked and checked on its own; a playthrough from start to finish is still in
  progress.
- Some maps expect the story's own setup and can fall if they are entered without it, for example `W6C2_MainHall` and
  `W6C2_GrowRoom` from a save that is still early in the game.
- The game files have to be **v1.0.0 (1.0.0)**: the version is checked when they are set up and every patch checks
  the instruction it replaces, so a different build is refused.
- Only Windows with Vulkan has been played. The base project's macOS, Linux and Android paths exist here too, but
  this game has not been walked through them yet.
- Without a gyroscope (Xbox pads, keyboard) the right stick stands in for the motion sensor; the game's own menu can
  also turn motion controls off.

## Building

[MSYS2](https://www.msys2.org/) with the UCRT64 toolchain (clang, lld, make, SDL3, FFmpeg, shaderc, SPIRV-Tools,
Vulkan headers and loader) and Python 3.12 or newer; `tools/setup_windows.ps1` installs all of it on a clean Windows
machine. Put your extracted game in `extracted/` (or point `EOWRECOMP_GAME_DIR` at it) and, from the repository
folder, in an MSYS2 UCRT64 shell:

```bash
make gen      # translates your extracted exefs to C, in generated/
make -j8      # build/eowgame.dll (the game's code) and build/pmtok-recomp.exe (the runtime)
```

The start screen can also set the game files up by itself, as in the release package: run `build/pmtok-recomp.exe`.

`tools/regression.py` plays three scenes and compares them with reference statistics; nothing that touches
`runtime/nvn` or `runtime/hle` is accepted without it.

`make dist` (or `tools/package_windows.sh`) builds the player package into `build/dist/`: the release executable
without a console window, the MSYS2 DLLs it needs, `data/`, the fonts, the game-code generator, zig, the two `.cmd`
launchers and the licenses. [`docs/CONTRIBUTING.md`](docs/CONTRIBUTING.md) has the details, the tests and the rules
for contributions.

## How it works

- **The recompiler** (`tools/gen.py`, `tools/lifter.py`) reads the game's ARM64 modules from `exefs/`, finds every
  function (`.eh_frame`, symbols, relocations, call targets and computed addresses) and translates each instruction
  to C, chunk by chunk, resolving jump tables with a one-off emulation. The result is compiled by your own C
  compiler into `eowgame.dll`: the game's code as native code, not a CPU being interpreted.
- **The runtime** (`runtime/`) replaces the Switch's operating system: kernel objects and threads, IPC services
  (filesystem, audio, controllers, time, application manager), and NVN, the graphics API, which is recorded from the
  game's command buffers and executed as Vulkan. [ARCHITECTURE.md](docs/ARCHITECTURE.md) describes all of it.
- **The Maxwell shader translator** (`runtime/nvn/maxwell/translate.c`) turns the Switch's shader binaries into GLSL,
  compiled to SPIR-V with shaderc and cached. `data/pipe_keys3.bin` is the table of shader and pipeline fingerprints
  the runtime prewarms the pipelines from, so the first play starts with fewer stutters: hashes and addresses only,
  no content of the game, and the runtime rewrites it as you play.
- **The test tools** (`tools/`) drive the game from outside: live control (`live.py`), a visit to every map and every
  battle with a screenshot each (`map_tour.py`, `battle_tour.py`), frame-pace measurement (`pacing.py`), memory
  (`memcmp.py`, `stress.py`) and the image regression (`regression.py`).

## Layout

| | |
|---|---|
| `runtime/` | the runtime: NVN to Vulkan, services, audio, input, menu |
| `tools/` | the recompiler and the test tools (live control, map and battle tours, regression) |
| `data/` | hashes of the graphics pipelines the game uses, to compile them before they are needed |
| `docs/` | architecture, measurements, environment variables, release records |

## Credits and licenses

- **[LAS Recomp](https://github.com/peiikai/LASRecomp)** by Peiikai and its contributors, and
  **[EoWRecomp](https://github.com/Nycolazs/EoWRecomp)**: the base of this project (MIT). The recompiler, the Horizon
  runtime, the NVN implementation, the Maxwell shader translator and the Vulkan renderer started there.
- [SDL 3](https://libsdl.org) (zlib), [FFmpeg](https://ffmpeg.org) (LGPL 2.1+, linked dynamically),
  [Opus](https://www.opus-codec.org) (BSD, through libopus: the game's music and cutscene audio),
  [Dear ImGui](https://github.com/ocornut/imgui) (MIT), the [Vulkan loader](https://github.com/KhronosGroup/Vulkan-Loader)
  (Apache 2.0), [volk](https://github.com/zeux/volk) (MIT),
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (MIT),
  [shaderc](https://github.com/google/shaderc) (Apache 2.0), [SMAA](https://github.com/iryoku/smaa) (MIT),
  [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (MIT),
  [Baloo 2](https://github.com/EkType/Baloo2) (SIL OFL 1.1) and [DejaVu Sans](https://dejavu-fonts.github.io) fonts
  (the two fonts stand in for the game's own, which are Nintendo's) and [zig](https://ziglang.org) (MIT: the compiler
  the package builds the game code with).
- Build-time tools: [Capstone](https://www.capstone-engine.org) (BSD) and [Unicorn](https://www.unicorn-engine.org)
  (GPL 2.0; Python bindings BSD), [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) (Apache 2.0: shader
  validation in the tests), [zstandard](https://github.com/facebook/zstd) (BSD: the `.zst` files the game stores) and
  [nasm](https://www.nasm.us) (for FFmpeg's VP9 assembly). Documentation:
  [Switchbrew](https://switchbrew.org) and [envytools](https://github.com/envytools/envytools).

The release package carries each of them with its license in `licenses/`, as `LICENSES.txt` lists, and the source of
the (L)GPL parts (FFmpeg, Unicorn, libiconv and GCC's runtime) is attached to every release. MIT license for the
project's own code (see [LICENSE](LICENSE)); the components in `third_party/` keep their own licenses. It covers none
of Nintendo's property: *Paper Mario* and everything in the game belong to Nintendo and Intelligent Systems; this is a
fan project, not affiliated with them.

## Bugs and suggestions

Open an [issue here](https://github.com/ElKiro1311/pmtok-recompiled/issues) and attach `pmtok-recomp.log` from the
game's folder (the log the program writes next to itself). Please don't report them to LAS Recomp or EoWRecomp: this
port isn't theirs.