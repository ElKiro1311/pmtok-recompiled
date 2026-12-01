# Environment variables

Every variable the runtime reads carries the `EOWRECOMP_` prefix. There is no central registry: each one is
read with `getenv()` at the place that uses it, usually once and cached in a `static` (the `ENV()` macro in
`runtime/hle.h` does exactly that), or re-read on every call for the few that are toggled at run time.

* **Presence only**: the variable counts as *on* when it exists at all — `EOWRECOMP_X=0` is also *on*. The
  tables say so where it matters; the rest are parsed with `atoi`/`atof` and mean what their value says.
* **No bounds checks**: `atoi`/`atof` results reach sizes, thread counts and loop limits unchecked in most
  cases. A wrong value is a test tool's problem, not a supported configuration.
* **Where to set them**: the shell on PC; on Android there is no shell around the app, so the runtime reads
  `env.txt` in the data folder (`runtime/main.c:200`, `KEY=VALUE` per line, `#` comments) and exports it before
  anything else runs.

Kind: **user** = part of a normal player setup, **test** = drives a scenario or a screenshot, **debug** =
diagnostics that cost time or log volume, **internal** = set by the program itself.

`EOWRECOMP_FPS60` and `EOWRECOMP_VERSION` are not environment variables: they are `-D` build defines
(`Makefile`, `CHANGELOG.es.txt`).

---

## 1. Data folder, game files, settings

The data root is where the game files, saves, settings and the log live; `rt_paths_init()` (`runtime/paths.c`)
resolves it and `chdir`s into it, so every relative path below is relative to that folder.

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_DATA_ROOT` | `runtime/paths.c:120`, `runtime/platform/linux.c:87` | Data root, verbatim; must be writable. Everything else (game files, `save/`, `pmtok-recomp.ini`, stderr log, `cache/`, `build/`) hangs off it. | Source checkout: the folder the process started in, if it contains `extracted/`. Windows: the executable's folder. Linux: `$XDG_DATA_HOME/pmtok-recomp` or `~/.local/share/pmtok-recomp`. macOS: `~/Library/Application Support/<bundle id>`. Android: the app's external storage. | user |
| `EOWRECOMP_GAME_DIR` | `runtime/main.c:224` | Folder holding `exefs/` and `romfs/` (the extracted game), relative to the data root or absolute. | `extracted` (in the data root); `play.cmd` passes it | user |
| `EOWRECOMP_SETTINGS` | `runtime/settings.c:15` | Path of the settings file (`pmtok-recomp.ini` format). Used for both loading and saving, so a test run never touches the player's file. | `pmtok-recomp.ini` in the data root | test |
| `EOWRECOMP_SAVE_DIR` | `runtime/services/fs.c:633` | Folder the `fs` service serves as save data. Set once, on the first `open_host_fs`. | `<data root>/save` (a mod folder gets its own `save/`) | test |
| `EOWRECOMP_GAME_LIB` | `runtime/gamelib.c:45`, `:104` | Path of the library with the recompiled game code (`eowgame.dll` / `.so` / `.dylib`). First candidate searched; the others are the game folder, the exe folder and (Android) the copy packed in the APK. Without any, the start screen offers to build it. | the first of the built-in locations that loads | user |
| `EOWRECOMP_NO_LAUNCHER` | `runtime/main.c:226`, `:241` | Boot straight into the game, skipping the start screen. `EOWRECOMP_INPUT` implies it. | off | test |
| `EOWRECOMP_REEXEC` | `runtime/main.c:62`, `:70` | Internal: how many times the process has re-executed itself to find the guest address window free (`main.c` reserves 12.5 GB at `0x7000000000` and the alias region at `0x6000000000`). The program increments it and re-executes; at 20 it gives up. | 0 | internal |
| `EOWRECOMP_REBOOT_AT` | `runtime/main.c:91-101` | `"<frame>:<game\|title>[,<frame>:<game\|title>…]"`: at those presented frames, reboot the game in place (a fresh boot, or back to the start screen) without leaving the process. Frame numbers keep counting across reboots. | off | test |
| `EOWRECOMP_FIBER_TEST` | `runtime/main.c:41` | Runs the in-process fibre self-test (`runtime/hle/fiber_test.c`) before the other modules' constructors, then continues booting. | off | test |
| `EOWRECOMP_LOG_RUMBLE` | `input.c` | Logs what is sent to the two motors of the controller (even without one). | off | debug |
| `EOWRECOMP_LOG_APPEND` | `runtime/platform/windows.c:152`, `runtime/platform/linux.c:97` | When stderr is not a terminal it is redirected to `pmtok-recomp.log` (next to the executable on Windows, in the data root elsewhere); with this the file is appended to instead of truncated. The variable is then exported as `1`, so the start screen's re-executed game process appends to the same file. | truncate (and already append in children by itself) | debug |
| `EOWRECOMP_GEN` | `runtime/gamebuild.c:235` | Generator used when the start screen has to compile the game code: an `pmtokgen` executable, or a Python that runs `tools/gen.py`. | auto-detected (`pmtokgen` next to the exe, else the venv's Python) | debug |
| `EOWRECOMP_CC` | `runtime/gamebuild.c:241` | C compiler for that build: `zig cc` when bundled, else `clang`. | bundled zig, else clang | debug |
| `EOWRECOMP_BUILD_JOBS` | `runtime/gamebuild.c:530` | Parallel compiler processes for that build, clamped to 1..64. | from the settings / core count | debug |
| `EOWRECOMP_ONDEVICE_DIR` | `runtime/gamebuild.c:440` | Android only: an unpacked `ondevice.zip` to take the generator and compiler from, instead of the copy the app unpacks itself. | the app's own build tools | test |

## 2. Start screen and interface

The start screen (`runtime/ui/launcher.mm`), the in-game menu (`menu.mm`), the settings rows
(`option_rows.mm`) and the on-screen keyboard (`osk.mm`) share these hooks. All of them are test hooks: they
drive one screen, dump one image and exit.

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_NO_UPDATE_CHECK` | `runtime/ui/launcher.mm:917` | Do not ask GitHub for newer releases at startup. | checks once per run | user |
| `EOWRECOMP_UPDATE_TAGS` | `runtime/ui/launcher.mm:133` | `"beta_2,v1.0.0"`: pretend those releases exist, without a network call (exercises the update path). | off | test |
| `EOWRECOMP_LAUNCHER_EXTRACT` | `runtime/ui/launcher.mm:1012` | `<folder>`: run the start screen's "Set up" on that game folder, log the result and exit. | off | test |
| `EOWRECOMP_LAUNCHER_SETUP` | `runtime/ui/launcher.mm:1019` | `<folder>`: same, but through the Set up button of the start screen. | off | test |
| `EOWRECOMP_LAUNCHER_DELETE` | `runtime/ui/launcher.mm:1027` | Runs "DELETE GAME FILES", logs what it did, returns to the start screen. | off | test |
| `EOWRECOMP_LAUNCHER_SHOT` | `runtime/ui/launcher.mm:993`, `:998`, `:1450` | `"<frame>"` or `"<frame>:<page>"` (`:extracting` shows the busy state): at that start-screen frame, save the window and exit. | off | test |
| `EOWRECOMP_LAUNCHER_AUTOPLAY` | `runtime/ui/launcher.mm:1009` | Presses PLAY as soon as the start screen can. | off | test |
| `EOWRECOMP_LAUNCHER_FONT` | `runtime/ui/launcher.mm:954`, `:1513` | Typeface path for the start screen instead of the bundled Baloo 2 / DejaVu (logs which one it used). | bundled fonts | test |
| `EOWRECOMP_SHOT_PATH` | `runtime/ui/launcher.mm:1584`, `:1590`; `runtime/nvn/vulkan/device.c:780`; `runtime/nvn/metal.m:1074` | Where the window screenshot goes. | `build/launcher.png` on the start screen, `build/window.png` in game | test |
| `EOWRECOMP_TOUCH_PREVIEW` | `runtime/ui/launcher.mm:1565` | Draws the touch controls overlay on the start screen instead of the normal layout (look test). | off | test |
| `EOWRECOMP_MENU_AT` | `runtime/nvn/vulkan/device.c:774`, `runtime/nvn/metal.m:1048` | Opens the in-game menu at that presented frame. | off | test |
| `EOWRECOMP_MENU_TAB` | `runtime/ui/menu.mm:65` | Index of the tab the menu opens on (0 Game, 1 Graphics, …), for screenshots of a given page. | 0 | test |
| `EOWRECOMP_MENU_FONT` | `runtime/ui/menu.mm:342-343` | Typeface for the in-game menu. | bundled Baloo 2 | test |
| `EOWRECOMP_MENU_SCROLL` | `runtime/ui/menu.mm:739` | Page scroll position 0..1 in the menu (screenshot of a long page). | off | test |
| `EOWRECOMP_OPT_SCROLL` | `runtime/ui/option_rows.mm:223` | Scroll 0..1 of the option-rows panel, same purpose. | off | test |
| `EOWRECOMP_KBD_AUTO` | `runtime/ui/menu.mm:633` | `"<text>"`: the on-screen keyboard answers with that text at once, without input. | off | test |
| `EOWRECOMP_FIELD_FOCUS` | `runtime/ui/osk.mm:45`, `:68` | `"<label>:<n>[:edit]"`: the n-th time a labelled text field is drawn it takes the navigation cursor; `:edit` starts typing in it. Logs the field's contents. | off | test |
| `EOWRECOMP_FONT` | `runtime/hle/pl.c:113` | `pl` system font file (`.ttf`/`.otf`/`.ttc` face 0/`.bfttf`). The game's own fonts are Nintendo files, so this is how a dump from the user's console or a substitute face gets in. | `fonts/` dump from the console, else a Japanese gothic / system face | user |
| `EOWRECOMP_DISPLAY_W` | `runtime/services/am.c:64` | Width reported by `GetDefaultDisplayResolution` (always `x1080` tall). Widens the game's idea of the screen for aspect-ratio experiments. | 1920 | debug |
| `EOWRECOMP_HIDDEN` | `runtime/nvn/vulkan/device.c:969`, `runtime/nvn/metal.m:1151` | The window opens hidden (SDL_WINDOW_HIDDEN); disables the automatic fullscreen switch. | off | test |

## 3. Kernel, dispatcher, IPC and the service layer

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_HLE_SKIP` | `runtime/dispatch.c:40` | Substring: any registered HLE implementation whose mangled name contains it is ignored, so the guest's own code for that symbol runs. For A/B-testing one implementation. | off | debug |
| `EOWRECOMP_TRACE_SVC` | `runtime/kernel.c:672` | Logs every `svc` with its four arguments, results and guest PC. | off | debug |
| `EOWRECOMP_PROF_SVC` | `runtime/kernel.c:639`, `:919`, `:997` | Times every `svc` per thread (`[svcprof]` every 2 s), logs `svc`s slower than 10 ms and the long one (`0x18` waits), and logs every event pair the kernel creates (guest or HLE). | off | debug |
| `EOWRECOMP_TRACE_ARB` | `runtime/kernel.c:497` | Logs every address-arbiter wait and signal with address, type, value and result (`[arb]`). | off | debug |
| `EOWRECOMP_VSYNC_BT` | `runtime/kernel.c:583` | On the first two `WaitSynchronization` calls that include the display's vsync event, logs the guest `lr` and a host backtrace: who waits for the display. | off | debug |
| `EOWRECOMP_LOG_PHYS` | `runtime/kernel.c:153` | Logs each `MapPhysicalMemory`/`UnmapPhysicalMemory` range that changes state (`[phys]`). | off | debug |
| `EOWRECOMP_TICK_SCALE` | `runtime/kernel.c:83` | Multiplies the host nanoseconds before converting to the 19.2 MHz system tick (`svcGetSystemTick`), i.e. makes the guest's clock run fast or slow. The `scale` is cached on first use. | 1.0 | debug |
| `EOWRECOMP_WATCH` | `runtime/kernel.c:1075` | Host watchdog: every N seconds it samples every guest thread's PC, logs the frames and, for a thread stuck on the same PC, its registers, the memory its registers point at, its stack and the function profile. For "the game hangs and says nothing". | off | debug |
| `EOWRECOMP_TRACE_IPC` | `runtime/ipc.c:129`, `:178`, `:227` | Logs IPC requests/responses (three sites: plain, `x10`-wrapped, and the tipc form). | off | debug |
| `EOWRECOMP_LOG_FILES` | `runtime/services/fs.c:409` | Logs every file the game reads through `fs` (`[fs] read <path>`). | off | debug |
| `EOWRECOMP_IO_TRACE` | `runtime/services/fs.c:395` | Substring of a RomFS path: logs reads of matching files with offset, size, destination and result, plus the first bytes. | off | debug |
| `EOWRECOMP_FNPROF` | `runtime/fnprof.c:109`, `:141` | `"<from>:<to>"`: counts every guest function entry between those presented frames, then dumps the counts (most called first). Diffing two runs shows which game functions a change brings in. | off | debug |
| `EOWRECOMP_FNPROF_OUT` | `runtime/fnprof.c:89` | Dump path; repeated dumps (watchdog) get `.1`, `.2`… suffixes so the first one survives. | `build/fnprof.txt` | debug |
| `EOWRECOMP_FNPROF_BT` | `runtime/fnprof.c:32` | Comma-separated guest addresses (hex): the first time each is entered inside the window, print a host backtrace — who calls it. | off | debug |
| `EOWRECOMP_WP` | `runtime/fnprof.c:143` | Comma-separated guest addresses (hex) to watch for stores; generated stores go through the `WST*` helpers, which report the first hits with the guest PC and thread id. Parsed in every build, so it also works on a library built without `EOW_WP`. | off | debug |
| `EOWRECOMP_LIVE` | `runtime/hle/live.c:231`, `runtime/hle/map_jump.c:197`, `runtime/dispatch.c:254` | Directory the live control (`tools/live.py`) writes commands into: input, screenshots, warps, dumps, quit. Also installs the map/script hooks (`GamePlayUpdate`, `wait_msec`) and turns the fatal trace into a disassembly dump. | off | test |
| `EOWRECOMP_LIVE_SEG` | `runtime/hle/live.c:205` | Session length in seconds: the process exits (`_exit`) when it is over. | 0 (no limit) | test |
| `EOWRECOMP_MEMMAP` | `runtime/nvn/vulkan/exec.c:5624` | Seconds between `[mmap]` lines: RSS, private and mapped bytes, plus the current renderer counters. | off | debug |
| `EOWRECOMP_VK_PROF` | `runtime/nvn/vulkan/exec.c:1029` | Render-thread time per category in the `[fps]` line (whole command lists, `draw()`, descriptor sets, vertex scans, submits, GPU timestamps) plus the `[hitch]` breakdown of slow frames. | off | debug |

## 4. Frame pacing, input and movies

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_FRAMEPACE` | `runtime/hle/framepace.c:23` | Hands the game's frame timer the number of vsyncs that really elapsed since the last frame instead of the value it reads (the world then advances by the time that passed). Off by default: measured, gameplay is a true fixed step per frame, so this only helps the timer's other consumers. | off | debug |
| `EOWRECOMP_FRAME_STEPS_MAX` | `runtime/hle/framepace.c:25` | Cap of those steps per frame, so a long stall does not jump the game ahead. | 4 (min 1) | debug |
| `EOWRECOMP_FORCE_STEPS` | `runtime/hle/framepace.c:28` | Always returns this many steps, whatever the vsyncs. | 0 (off) | debug |
| `EOWRECOMP_LOG_FRAMEPACE` | `runtime/hle/framepace.c:32` | Logs the timer's interval and vsync count every 120 calls. | off | debug |
| `EOWRECOMP_INPUT` | `runtime/hle/input.c:101`, `:318`; `runtime/nvn/vulkan/device.c:976`; `runtime/nvn/metal.m` | Scripted input: `"frame:BUTTON:frames,…"` with `A,B,X,Y,L,R,ZL,ZR,PLUS,MINUS,LEFT,UP,RIGHT,DOWN,STICK_UP/DOWN/LEFT/RIGHT, STICK_<degrees>, RSTICK_*`; each entry holds from `frame` for `frames` frames. Setting it also skips the start screen and ignores the user's own input. | off | test |
| `EOWRECOMP_HOST_INPUT` | `runtime/hle/input.c:101`, `:247` | Scripted input through the *bindings*, as if a player pressed: `"frame:key:<SDL key name>:frames"`, `"frame:pad:<button>:frames"`, `"frame:lstick:<x>/<y>:frames"`, `"frame:type:<text>"`, `"frame:sdlkey:<key>:frames"`, `"frame:sdlpad:<button>:frames"`, `"frame:shot:<name>"`. Also makes the run ignore real controllers. | off | test |
| `EOWRECOMP_BIND_TEST` | `runtime/hle/input.c:101`, `:247` | `"frame:pad\|key:<input>:<host>"`: starts a rebind capture at that frame and presses `<host>` 90 frames later (`esc` cancels, `wait` times out); `"frame:reset:pad\|key"` restores defaults. | off | test |
| `EOWRECOMP_NO_USER_INPUT` | `runtime/hle/input.c:100`, `runtime/nvn/vulkan/device.c:975` | Keyboard, mouse and controllers ignored (a test drive should not be disturbed). On by default whenever `EOWRECOMP_INPUT`, `HOST_INPUT`, `BIND_TEST`, `DOORJUMP_TEST` or `PLACE` is set; `=0` lets the user's input through again. Also keeps the window from taking focus. | off, or on for scripted runs | test |
| `EOWRECOMP_PAD_TYPE` | `runtime/hle/input.c:136` | `xbox` / `playstation` (or `ps`) / `nintendo`: pretends that controller family is attached, which picks the button glyphs. | the attached pad's real type | test |
| `EOWRECOMP_WATCH_PAD` | `runtime/hle/input.c:372` | `"<lo>,<hi>"` (hex offsets from the controller object): arms the data watchpoint over that range of the game's controller state, so writes to it are attributed to a host function. | off | debug |
| `EOWRECOMP_DOORJUMP_TEST`, `EOWRECOMP_PLACE` | `runtime/hle/input.c:101`, `runtime/nvn/vulkan/device.c:976` | Legacy scenario markers: they only still switch on the scripted-run mode (user input ignored, `EOWRECOMP_INPUT` parsing enabled). No dedicated code reads them any more. | off | test |
| `EOWRECOMP_NO_MOVIE_AUDIO` | `runtime/hle/movie.c:241`, `:327` | Movies play silent: their audio stream is not opened/decoded (overrides the `movie_audio` setting). | off | debug |
| `EOWRECOMP_MOVIE_DUMP` | `runtime/hle/movie.c:822` | Prefix for dumping the first three video packets of each movie (`<prefix>_<n>_<size>_<time>.bin`) to compare byte-for-byte against a reference decode. | off | debug |

## 5. Window, presentation, resolution and screenshots

The Vulkan backend (`runtime/nvn/vulkan/`) and the Metal one (`runtime/nvn/metal.m`, `renderer.m`) read the
same names unless noted; where both exist the table gives both sites.

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_WINDOW` | `device.c:967`, `metal.m:1148` | `"<width>x<height>"` initial window size; also disables the automatic fullscreen switch. | 1280x720 (then fullscreen per settings) | user |
| `EOWRECOMP_GPU` | `device.c:163` | Index (as printed in the log's `[vk] gpu N:` lines) of the Vulkan physical device to use; an explicit index always wins. Otherwise the best of discrete (3) > integrated (2) > other (1); devices below Vulkan 1.3 are skipped. | discrete GPU | user |
| `EOWRECOMP_VK_PRESENT` | `device.c:425` | `mailbox` (default, no tearing), `immediate` (no vsync), `fifo` (hard vsync). | mailbox | debug |
| `EOWRECOMP_PRETRANSFORM` | `device.c:457` | When the surface is rotated 90/270 (Android), the renderer applies the transform itself instead of letting the system compositor do it every present. `=0` hands it back to the system. | on | debug |
| `EOWRECOMP_VK_VALIDATION` | `device.c:107` | Enables the Khronos validation layer (`VK_LAYER_KHRONOS_validation`); if it is missing it continues without it. `sync`: its synchronization validation too. The log has the first two messages of each kind and how many there have been. | off | debug |
| `EOWRECOMP_VK_ADDR` | `device.c:108`, `:263`, `:792` | Tracks every GPU address range the driver binds (`VK_EXT_device_address_binding_report`) and reports, on a fault, which object lived there (or which one had just been freed). | off | debug |
| `EOWRECOMP_VK_TRACE` | `device.c:599`, `:928` | Logs frame begin/present with swapchain sizes. | off | debug |
| `EOWRECOMP_VK_DEVLOST_TRACE` | `exec.c:437` | `1`: records a timeline of what was in flight so a device-lost/Vulkan error dump explains itself. | 0 | debug |
| `EOWRECOMP_VK_COUNTER` | `exec.c:155` | How the game's GPU timers are answered: `cpu` (host clock), `frozen` (one value per frame), `legacy` (host ns, reproduces the old locked 30 fps), anything else = real GPU timestamps, falling back to `cpu` when the device has none. | GPU timestamps | debug |
| `EOWRECOMP_LOG_COUNTER` | `exec.c:310` | Logs the provisional host time and the resolved GPU time of each counter. | off | debug |
| `EOWRECOMP_VK_READBACK` | `exec.c` | `sync`: small texture-to-buffer copies wait for the GPU on the spot, as they did before 0.10.3 (they land in guest memory when their submission is done). | off | debug |
| `EOWRECOMP_LOG_READBACK` | `exec.c` | One in 30 texture-to-buffer copies: texture, position, destination and the first word that arrived (`[readback]`). | off | debug |
| `EOWRECOMP_PACE` | `exec.c:185` | Older pacing workaround (fake 20 ms counter values to keep the game at its target). Off: the presentation interval the game asks NVN for is what decides. | off | debug |
| `EOWRECOMP_LOG_PACE` | `exec.c:200` | Per frame: period, time blocked and busy time (`[pace]`). | off | debug |
| `EOWRECOMP_FPS_INTERVAL` | `device.c:884`, `metal.m:1117` | Seconds between `[fps]` lines (and the HUD update). | 2.0 | debug |
| `EOWRECOMP_SLOW_FRAME_MS` | `device.c:802`, `metal.m:1086` | Adds that many milliseconds to each presented frame after frame 2600 (frame-pacing recovery tests). | 0 | test |
| `EOWRECOMP_SLOW_FRAME_UNTIL` | `device.c:804` | Frame at which that artificial stall stops. | 0 (never) | test |
| `EOWRECOMP_TEST_COUNTER_DELAY_MS` | `exec.c:5480` | Stalls the host after a frame's first GPU counter — a slow CPU with a fast GPU. | 0 | test |
| `EOWRECOMP_SCREENSHOT_EVERY` | `device.c:813`, `metal.m:1097` | Saves the game image every N presented frames into `build/frames/`. | off | test |
| `EOWRECOMP_SCREENSHOT_FROM` | `device.c:853`, `metal.m:1107` | First frame for that series. | 0 | test |
| `EOWRECOMP_SHOT_AT` | `device.c:838` | Comma-separated ascending frame numbers: save the game image of each into `build/frames/frame_<n>.png`. | off | test |
| `EOWRECOMP_WINDOW_SHOT` | `device.c:778`, `metal.m:1052` | Frame at which the whole window (game + menus) is saved; also makes the swapchain readable on the Metal backend. | off | test |
| `EOWRECOMP_EXIT_AFTER_SHOT` | `device.c:781`, `:876`, `metal.m:1075`, `:1113` | Exits (`_exit`) right after that screenshot (or the first one of the series). | off | test |
| `EOWRECOMP_DEBUG_FRAME` | `device.c:816`, `metal.m:1100` | Frame whose passes are dumped as images and logged in detail (same as pressing F9). | off | test |
| `EOWRECOMP_DEBUG_FRAMES` | `device.c:821`, `exec.c:1230` | How many consecutive frames to dump (at least 1). | 1 | test |
| `EOWRECOMP_GPUPROF_AT` | `device.c:827` | Comma-separated frames whose per-pass GPU times are collected and reported (`[gpuprof]`). | off | debug |
| `EOWRECOMP_SCALE` | `runtime/nvn/output_scale.c:63` | Forces the internal resolution scale (1 = 1080 lines) instead of the adaptive one. Tests pin it at 1 because compute dispatches and storage-image writes use game coordinates. | 0 (adaptive/settings) | debug |
| `EOWRECOMP_RES_SCALE` | `runtime/settings.c` (`res_cfg_init`) | The size the game draws its scene at, times the console's 1600 x 900 (0.25 to 2.4): the game makes its own render targets with it (`tools/patches.py`, `res_scale`). 1.6 = 1440 lines; 2.4 = 3840 x 2160, where the engine's own 4K mode draws the whole picture at that size. | the menu's "Scene resolution" (1) | test |
| `EOWRECOMP_WIDE_TEST` | `runtime/nvn/output_scale.c:64` | Pretends the window aspect is that multiple of 16:9 when deciding the render target shape. | 0 (real aspect) | debug |
| `EOWRECOMP_NO_SCALE` | `runtime/nvn/vulkan/textures.c:183`, `metal.m:220` | No texture is treated as resolution-scalable (render targets keep their own size instead of following the output resolution). | off | debug |
| `EOWRECOMP_ASPECT_TEST` | `runtime/nvn/metal.m:590` | Metal: overwrites the game's 16:9 aspect constant with the given float (and logs it). | off | debug |
| `EOWRECOMP_CHUNK_PASSES` | `runtime/nvn/renderer.m:449` | Metal: how many render passes share one command buffer before it is submitted (0 = one buffer per frame). | 8 | debug |

## 6. Shaders and pipelines

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_SHADER_SALT` | `runtime/nvn/vulkan/shaders.c:127`, `:181`, `runtime/nvn/metal.m:865` | Number mixed into every shader's cache key, so a change to the translator/compiler produces a clean cache (`cache/spirv`, the driver's pipeline cache) instead of warm-but-stale entries. | 0 | debug |
| `EOWRECOMP_VK_NO_SPIRV_CACHE` | `shaders.c:146` | Never read or write the SPIR-V cache, always compile (`cache/spirv`). | off | debug |
| `EOWRECOMP_VK_OPT` | `shaders.c:153` | Compiles GLSL with shaderc's performance optimization level instead of `-O0`. | off (O0, fast compiles) | debug |
| `EOWRECOMP_DUMP_SHADERS` | `runtime/nvn/renderer.m:589` | Metal: writes every generated MSL source to `build/` for inspection. | off | debug |
| `EOWRECOMP_SAVE_MSL` | `exec.c:1577`, `:3951`, `metal.m` path in `translate.c:2579`, `renderer.m:938` | Writes the translated shader source of every program (MSL, or GLSL on the Vulkan backend) under `build/`; also annotates the translation with the Maxwell instructions. | off | debug |
| `EOWRECOMP_GLSL_DIR` | `exec.c` (`edited_glsl`) | Folder with edited copies of what `EOWRECOMP_SAVE_MSL` writes (`<code addr>_fs.glsl`): those stages are compiled from them instead of the translation, to look at a register or try a change (Vulkan). | off | debug |
| `EOWRECOMP_NO_SHADER_WARM` | `runtime/nvn/renderer.m:829` | Metal: skips warming/compiling shaders ahead of the first draw. | off | debug |
| `EOWRECOMP_SYNC_SHADERS` | `runtime/nvn/vulkan/exec.c:777`, `runtime/nvn/renderer.m:854` | Compiles/links shaders synchronously instead of on the worker threads: removes "pipeline compiling" frame skips at the cost of hitches. | off | debug |
| `EOWRECOMP_DBG_FS` | `runtime/nvn/renderer.m:913` | `"<fs code addr hex>:<pc hex>:<reg>"`: dumps that fragment shader's register as it stands after instruction `<pc>` at each draw (Metal). | off | debug |
| `EOWRECOMP_DBG_VS` | `runtime/nvn/renderer.m:917` | Same for a vertex shader, by code address. | off | debug |
| `EOWRECOMP_CS_DBG` | `exec.c:4023` | `"<compute code addr hex>:<pc hex>:<reg>"`: that compute shader writes the register into its images instead of rendering (`+1000`/`+2000`: f16 low/high half). | off | debug |
| `EOWRECOMP_SKIP_CS` | `exec.c:4086` | Code address (hex) of a compute shader whose dispatches are skipped, to see what it produces. | off | debug |
| `EOWRECOMP_LOG_CS_SBUF` | `exec.c:4089` | Logs the storage buffers bound to gmem-using compute dispatches. | off | debug |
| `EOWRECOMP_SKIP_FSHASH` | `exec.c:4271`, `renderer.m:1653` | Comma-separated fragment shader hashes (hex, up to 16): draws with those hashes are skipped. | off | debug |
| `EOWRECOMP_LOG_FSHASH` | `exec.c:4277`, `renderer.m:1646` | Debug frame only: logs each draw's fragment shader address and hash. | off | debug |
| `EOWRECOMP_LOG_INDOOR` | `runtime/nvn/renderer.m:1667` | Logs draws of one specific fragment shader hash (the indoor/outdoor variant under investigation). | off | debug |
| `EOWRECOMP_LOG_RT` | `runtime/nvn/renderer.m:1680` | `"<w>x<h>"`: logs render passes whose target is that size. | off | debug |
| `EOWRECOMP_LOG_RT_ADDR` | `runtime/nvn/renderer.m:1682` | Guest address (hex) of a render target: logs every pass that renders into it. | off | debug |
| `EOWRECOMP_DUMP_UBO` | `runtime/nvn/renderer.m:1496` | Fragment shader code address (hex): dumps that shader's uniform buffers (the first floats of each) at each debug-frame draw. | off | debug |
| `EOWRECOMP_DUMP_VSUBO` | `runtime/nvn/renderer.m:1507` | Dumps every vertex-stage uniform buffer (first 48 floats) of debug-frame draws. | off | debug |
| `EOWRECOMP_CBUF_BASE`, `EOWRECOMP_TEX_BASE` | `runtime/nvn/renderer.m:1609-1611` | Override the constant-buffer / texture address bases used to classify a draw's bindings (Metal; a diagnostic for a game build whose mapped bases differ). | built-in bases | debug |
| `EOWRECOMP_DEBUG_DATA` | `exec.c:4681` | Dumps the attributes, the first floats of vertex streams 0-1 and of the constant buffers of both stages, and the textures, of debug-frame draws. | off | debug |
| `EOWRECOMP_DEBUG_VERTS` | `exec.c:4901` | With the above, for instanced draws: the whole first vertex stream (hexadecimal) and up to 12288 floats of each vertex constant buffer. | off | debug |
| `EOWRECOMP_POT_PROBE` | `runtime/nvn/renderer.m:1985` | Metal: logs the data of bush/pot draws (a specific uniform block) to see why some props vanish. | off | debug |
| `EOWRECOMP_TRACE_CS` | `runtime/nvn/renderer.m:1369` | Logs every compute dispatch of the Metal backend. | off | debug |
| `EOWRECOMP_LOG_UI` | `runtime/nvn/renderer.m:1950` | Debug frame: logs the UI/overlay draws (those inside the game's interface pass). | off | debug |
| `EOWRECOMP_LOG_VIEWS` | `runtime/nvn/renderer.m:379` | Metal: logs up to 20 texture views whose pixel format differs from the base image's. | off | debug |
| `EOWRECOMP_LOG_VIEWCREATE` | `runtime/nvn/renderer.m:347`, `:350` | Threshold: once the presented-frame count exceeds it, logs up to 400 view creations (the "views pile up" soak). | off | debug |
| `EOWRECOMP_LOG_BIAS` | `renderer.m:981`, `:1879` | Metal: logs LOD-bias applications and the first three polygon-offset (depth-bias) states. | off | debug |
| `EOWRECOMP_LOG_SAMPLERS` | `runtime/nvn/renderer.m:989` | Metal: logs every sampler state created (filters, LOD clamps, anisotropy, wrap modes). | off | debug |
| `EOWRECOMP_SHADER_GUARD` | `exec.c:1706` | Instruction budget of the Maxwell loop guard (a runaway shader loop breaks instead of hanging the GPU). | the translator's default | debug |
| `EOWRECOMP_NO_DISCARD` | `runtime/nvn/maxwell/translate.c:1075` | `KIL` (alpha test/discard) is translated to nothing. | off | debug |
| `EOWRECOMP_NO_FWD_SHADERS` | `translate.c:2599` | Disables the forward-declaration form used for branching shaders (translation-style A/B). | off | debug |

## 7. Pipelines, descriptor state, memory pools and buffers

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_PIPE_CACHE` | `device.c:222` | Path of the Vulkan pipeline cache file, so a measurement can start from cold without touching the real one. | `cache/vk_pipelines.bin` | debug |
| `EOWRECOMP_GPL` | `device.c:245` | Graphics pipeline libraries (programs compiled as libraries when translating, so a new pipeline is a link of ~1 ms instead of a 40-97 ms LLPC compile). Only `=1` enables it: with the extensions the driver faults on the first frame, so it stays off pending investigation. | off | debug |
| `EOWRECOMP_RECORD_KEYS` | `exec.c:1036` | Records each (vs, fs) program and pipeline variant used into `cache/pipe_keys3.bin` so the next run can prewarm them. `=0` stops recording. | on | debug |
| `EOWRECOMP_PIPE_PREWARM` | `exec.c:1037` | At boot, materialises and links the pipelines recorded in `data/pipe_keys3.bin` (during the loading screen) instead of at the first draw. `=0` disables. | on | debug |
| `EOWRECOMP_VK_STATE_FILTER` | `exec.c:1096` | Only issue dynamic-state commands whose value changed (the per-draw state filter). `=0` sets everything every draw. | on | debug |
| `EOWRECOMP_VK_PASS_RESTART` | `exec.c:5322` | Always restart the render pass when the render target changes, instead of only when it differs from the previous draw's. | off | debug |
| `EOWRECOMP_LOG_CLEARS` | `exec.c:5377`, `renderer.m:2523` | Logs every render-target clear with index, size and format. | off | debug |
| `EOWRECOMP_LOG_FILLS` | `runtime/nvn/renderer.m:1937` | Metal: logs every full-screen untextured fill (shader hash, colour buffer, composite decision). | off | debug |
| `EOWRECOMP_LOG_OCCL` | `exec.c:294` | Logs every occlusion-query result (`[occl]`). | off | debug |
| `EOWRECOMP_VK_NO_GMEM` | `exec.c:3196`, `:3279`, `:3360` | Do not import the guest heap as a GPU buffer (`gmem`); compute/vertex reads go through copies instead. Also implied when the device cannot import host memory. | off | debug |
| `EOWRECOMP_VK_GMEM_FAST` | `exec.c:3426` | Use bind-less "fast" paths on the imported heap: `1`/`0`, or unset = only on discrete GPUs (unified memory already *is* the GPU's memory). | discrete GPUs only | debug |
| `EOWRECOMP_LOG_GFAST` | `exec.c:3433`, `:3481` | Code address (hex) of a compute shader: logs its bound storage buffers and first tables, wherever they are. | off | debug |
| `EOWRECOMP_POOL_PIECES` | `exec.c:3278` | Import guest memory pools as separate VkBuffers in a background thread ("pieces and bridges"). `=0` disables. | on | debug |
| `EOWRECOMP_VK_NO_POOLS` | `exec.c:3279`, `:3360` | No pool import at all: every read is copied. | off | debug |
| `EOWRECOMP_LOG_POOLS` | `exec.c:3267`, `:3345`, `:3388`, `runtime/nvn/objects.c:204` | Logs pool creation/import (size, address, time) and every `nvnMemoryPool` construction with its flags. | off | debug |
| `EOWRECOMP_VK_RING_SYSMEM` | `exec.c:600` | Allocates the transitory ring buffer in host-visible system memory (test for GPUs without resizable BAR). | device-local | debug |
| `EOWRECOMP_VK_VCACHE` | `exec.c:3617` | Vertex-buffer cache: identical guest vertex ranges reuse one GPU buffer. `=0` disables. | on | debug |
| `EOWRECOMP_VK_COPY_VERTICES` | `exec.c:3729` | Always copy vertex data instead of reading guest memory directly where the driver allows it. | off | debug |
| `EOWRECOMP_VK_COPY_OPT` | `exec.c:2915` | Texture/buffer copy fast paths (format-compatible blits instead of shader copies). `=0` disables. | on | debug |
| `EOWRECOMP_COPY_TRACE` | `exec.c:2863` | Frame number: logs that frame's attachments, sampled textures, copies and snapshots (`[ct]`). | off | debug |
| `EOWRECOMP_VK_NO_TEX_MEMO` | `exec.c:3801` | Disables the per-draw texture-view memo (the small cache in front of the view creation). | off | debug |
| `EOWRECOMP_LOG_TEXINFO` | `exec.c:3815` | Debug frame: logs each sampled texture's format, swizzles, size and view (stage 5, or the given stage number). | off | debug |
| `EOWRECOMP_LOG_PACKAGED` | `runtime/nvn/objects.c:353` | Logs the packaged/linear texture layout parameters (block height, format) for the first 4000 textures. | off | debug |
| `EOWRECOMP_NO_FEEDBACK` | `exec.c:3047`, `renderer.m:1116` | No feedback-loop handling: a texture sampled and rendered to in the same pass is not snapshotted/copied. | off | debug |
| `EOWRECOMP_NO_SNAPSHOT_REUSE` | `exec.c:3058`, `renderer.m:1130` | One snapshot per feedback texture per draw instead of reusing identical ones within a frame. | off | debug |
| `EOWRECOMP_LOG_FEEDBACK` | `renderer.m:1144` | Metal: logs feedback snapshot decisions. | off | debug |
| `EOWRECOMP_LOG_READBACK` | `renderer.m:2273` | Metal: logs every texture readback beyond the first twelve. | off | debug |
| `EOWRECOMP_KEEP_DISCARD` | `runtime/nvn/cmdbuf.c:372` | `nvnCommandBufferDiscardColor` becomes a no-op again; by default a discard is treated as a clear to (0,0,0,0), which is what makes the screen not go black there. | off | debug |
| `EOWRECOMP_TRACE_COUNT` | `runtime/nvn/cmdbuf.c:389` | Index count: logs the guest call chain of indexed draws with exactly that many indices. | off | debug |
| `EOWRECOMP_CMD_SHADOW_TTL` | `runtime/nvn/cmdbuf.c:62` | Seconds a command-chunk shadow may sit untouched before the sweep frees it; `0` turns the sweep off. | 600 | debug |
| `EOWRECOMP_SYNC_FLUSH` | `runtime/nvn/objects.c:156` | `nvnSyncWait` flushes (submits) the pending command buffer before waiting. | off | debug |
| `EOWRECOMP_SYNC_ALL` | `runtime/nvn/objects.c:159` | `nvnSyncWait` waits for *all* submitted work (the old behaviour) instead of the newest submission. | off | debug |
| `EOWRECOMP_SYNC_SUBMIT` | `exec.c:5529`, `renderer.m:2697` | Every command list submit flushes the GPU immediately (serialized submission) instead of batching until the game waits. | off | debug |
| `EOWRECOMP_FENCE_FLUSH` | `exec.c:5450`, `renderer.m:2622` | Submits the open command buffer as soon as a fence sync appears, rather than at the next wait. | off | debug |
| `EOWRECOMP_LOG_SYNC` | `runtime/nvn/objects.c:157` | Logs every 60th `nvnSyncWait`. | off | debug |
| `EOWRECOMP_LOG_FENCES` | `runtime/nvn/renderer.m:278` | Metal: how far behind the newest submission the waited fence is (per wait). | off | debug |

## 8. Textures and uploads

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_TEX_CACHE_MB` | `textures.c:546`, `:873` | Ceiling of the live texture-image cache in MB, above which unused textures are evicted. | 3072 (3 GiB) | user |
| `EOWRECOMP_TEX_PRELOAD` | `textures.c:858` | Decodes and uploads textures ahead of their first draw (`backend_texture_hint`). `=0` disables. | on | debug |
| `EOWRECOMP_TEX_FULLHASH` | `textures.c:638`, `metal.m:454` | Hashes the whole texture content on every check instead of the tracked/changed pages only (slower, safer). | off | debug |
| `EOWRECOMP_VK_TEX_WATCH` | `textures.c:648` | Uses page write tracking to hash only what the guest wrote. `=0` falls back to hashing the range every time. | on | debug |
| `EOWRECOMP_DECODE_THREADS` | `textures.c:697` | Number of worker threads decoding textures; `1` decodes everything inline on the game thread. | 8 | debug |
| `EOWRECOMP_DECODE_HASH` | `textures.c:699` | Verifies every decoded texture against its hash (correctness test for the decoders). | off | debug |
| `EOWRECOMP_VK_D24` | `textures.c:33` | Depth format: `D24_UNORM_S8_UINT` (half the bytes of `D32_SFLOAT_S8_UINT` for every depth test, clear and copy) when the device supports it as attachment, sampled image, blit and transfer source/destination. `=0` forces `D32_SFLOAT_S8_UINT` (what AMD needs). | queried; D24 where supported | debug |
| `EOWRECOMP_BC5_UNORM` | `textures.c:111`, `metal.m:99` | Decodes format `0x4C` (signed RGTC2) as unsigned BC5. | off (signed) | debug |
| `EOWRECOMP_LOD_MIN` | `textures.c:1182`, `renderer.m:984` | Minimum LOD raised to this value for mipped samplers (blurriness experiment). | 0 | debug |
| `EOWRECOMP_SAMPLER_TEST` | `textures.c:1185`, `renderer.m:987` | Forces full mip range, anisotropy 16 and no LOD clamp on every mipped sampler. | off | debug |
| `EOWRECOMP_NO_SHADOW` | `textures.c:1189`, `renderer.m:992` | Comparison samplers always pass (`COMPARE_OP_ALWAYS`): shadows off. | off | debug |
| `EOWRECOMP_COPY_RAW_SRGB` | `renderer.m:2224` | Metal: copies the texture without sRGB conversion when formats differ only in encoding. | off | debug |
| `EOWRECOMP_DEBUG_DEPTHCOPY` | `renderer.m:2389` | Metal: logs the scaled depth copies of the depth pyramid. | off | debug |
| `EOWRECOMP_NO_DEPTH_SCALE` | `renderer.m:2336` | Metal: never does the scaled depth copy (the game builds its depth pyramid that way); a plain copy is used instead. | off | debug |

## 9. Depth, culling and level state

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_NO_DEPTH_TEST` | `exec.c:4410`, `renderer.m:1839` | Depth test disabled on every draw. | off | debug |
| `EOWRECOMP_NO_DEPTH_BIAS` | `exec.c:4463`, `renderer.m:1876` | Polygon offset (depth bias) never applied. | off | debug |
| `EOWRECOMP_VK_EQUAL_TOL` | `exec.c:4422` | `COMPARE_OP_EQUAL` becomes `LESS_OR_EQUAL`, so a few ulps of depth noise do not lose the fragment. | off | debug |
| `EOWRECOMP_VK_FLIP_WINDING` | `exec.c:4452` | Inverts the front-face mapping (Vulkan vs Metal A/B test). | off | debug |
| `EOWRECOMP_NO_FRAME_CLEAR` | `textures.c:204`, `metal.m:259` | The render target is not cleared at the start of a frame (its previous content stays). | off | debug |
| `EOWRECOMP_KEEP_TARGETS` | `textures.c:215`, `metal.m:269` | Render targets keep their contents across level changes instead of being regenerated. | off | debug |
| `EOWRECOMP_CLEAR_ALL_LEVELS` | `metal.m:250` | Metal: treats every level change as one that invalidates cached targets (not just `TelephoneBox`). | off | debug |
| `EOWRECOMP_LOG_LEVELCLEAR` | `metal.m:275` | Metal: logs each level-change invalidation and what it dropped. | off | debug |
| `EOWRECOMP_LOG_SCALABLE` | `metal.m:328` | Metal: logs which 1920x1080 textures are treated as scalable. | off | debug |
| `EOWRECOMP_LOG_BC5` | `metal.m:493` | Metal: logs the first dozen BC5 (format 0x4B/0x4C) level-0 uploads. | off | debug |

## 10. Audio (`audren:u` and `audout:u`)

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_NO_AUDIO` | `runtime/services/audio.c:1027`, `:1342` | No SDL audio device is opened; the mixers still run and the event/timing protocol still answers (so the game does not notice). Any value except `0` disables sound. | off | user |
| `EOWRECOMP_AUDIO_GAIN` | `audio.c:699`, `:1032`, `:1346` | Gain multiplied by the menu volume, applied live. | 1.0 | user |
| `EOWRECOMP_AUDIO_WAV` | `audio.c:1023-1025` | Writes the final audren mix to that WAV file (48 kHz, float stereo) as it plays. | off | debug |
| `EOWRECOMP_AUDOUT_WAV` | `audio.c:1341` | Same for `audout` (PCM16 at the stream's rate/channels). | off | debug |
| `EOWRECOMP_NO_REVERB` | `audio.c:552` | The reverb effect (audren type 4) is bypassed (input copied to output). | off | debug |
| `EOWRECOMP_REVERB_TOGGLE` | `audio.c:554` | `N`: the reverb is alternatively on and off every N rendered frames (audible A/B). | 0 (off) | debug |
| `EOWRECOMP_NO_AUX` | `audio.c:527` | The AUX effect (audren type 2: the rings shared with the CPU) is not fed; input is copied to output. | off | debug |
| `EOWRECOMP_AUX_PROBE` | `audio.c:450` | Every ~200 frames logs the AUX ring counters and the peak levels going in and coming back. | off | debug |
| `EOWRECOMP_AUDIO_LOG` | `audio.c:508`, `:798`, `:854`, `:968`, `:1266`, `:1279`, `:1305` | Logs the audren/audout protocol in detail: reverb parameters, biquads, every new wave buffer with its format/rate/pitch/volume/loop, effect parameters, `audout` commands and released buffers. | off | debug |
| `EOWRECOMP_AUDIO_DUMP` | `audio.c:908` | Dumps the audren `RequestUpdate` input at calls 300, 2000, 6000 and 12000 to `build/audren_in_<n>.bin` (byte-for-byte comparison with a reference). | off | debug |
| `EOWRECOMP_AUDIO_DUMPWB` | `audio.c:837` | Dumps the first large ADPCM wave buffer (`build/wb_dump.bin`: header, coefficients, context, data) for an offline decode comparison. | off | debug |
| `EOWRECOMP_AUDIO_SOLO` | `audio.c:626` | Voice index: only that voice is mixed (isolate one sound). | -1 (all) | debug |
| `EOWRECOMP_AUDIO_HF` | `audio.c:567` | Every ~200 frames measures and logs the high-frequency (≈19.6 kHz) energy per voice — the aliasing/biquad check. | off | debug |

## 11. Platform details

| Variable | Read at | Effect | Default | Kind |
|---|---|---|---|---|
| `EOWRECOMP_WRITE_TRACKING` | `runtime/platform/android.c:64` | Page write tracking for the guest heap (the renderer's vertex cache and texture checks). `=0` makes every range count as written (more hashing, less faulting); needs 4 KiB pages either way. | on | debug |
| `EOWRECOMP_AFFINITY` | `runtime/platform/android.c:370`, `:352` | How the phone's cores are assigned: default puts the GPU-submitting thread on the single fastest core and the game's main thread on the next-fastest group; `main` swaps them; `big` puts both on any big core; `=0` leaves scheduling to Android. Does nothing without a single fastest core. | on (default mode) | debug |
| `EOWRECOMP_PERF_HINT` | `runtime/platform/android.c:439` | Asks Android for a sustained-performance session (fixed CPU/GPU clocks while playing). `=0` disables. | on | user |
| `EOWRECOMP_DISPLAY_W` | see §2 | `am` service's reported display width. | 1920 | debug |

## 12. Names that are not read by the runtime

These appear in the test scripts under `tools/`; the runtime never looks them up. They are either tool-local
knobs or leftovers from the base project — worth cleaning up, but harmless.

| Variable | Where | Status |
|---|---|---|
| `EOWRECOMP_EXE` | `tools/regression.py:25`, `tools/pacing.py:17` | tool input: which executable to test |
| `EOWRECOMP_MIN_FREE_GB`, `EOWRECOMP_SLOT_DIR` | `tools/game_slot.sh:4-6` | tool-local: free-space floor and where the test slots live |
| `EOWRECOMP_SMOKE_SAVE` | `tools/linux/smoketest.sh:21` | tool-local: save folder the smoke test uses |
| `EOWRECOMP_WARP_ON_LOAD`, `EOWRECOMP_WARP_AT`, `EOWRECOMP_RANDO_GEN_TEST`, `EOWRECOMP_RANDO_GEN_SHOTS` | `tools/linux/smoketest.sh:115-151` | stale: no code reads them (they belong to the base project's randomizer build) |

`tools/live.py`, `tools/map_tour.py` and the rest of the live-control tooling use their own `LIVE_*` variables
(`LIVE_EXE`, `LIVE_DIR`, `LIVE_DATA`, `LIVE_TOOLS`), which are not part of this list.