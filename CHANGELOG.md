# Changelog

## [0.12.2-alpha] - 2026-12-26

**Settings saved with Windows line endings keep their values, and a blank line no longer mutes the game**

- **Fixed: a `pmtok-recomp.ini` with Windows line endings** (a file made in Notepad has them), or with a trailing space,
  lost the settings written as words: the game's and the menu's language (it fell back to Auto), upscaling and
  anti-aliasing, motion controls, button icons and any rebound buttons and keys. They are now read as written.
- **Fixed: a line with no value**, such as `volume =`, now takes the default. Before, it could leave the game mute; the
  same went for reverb, the videos' sound and fullscreen.
- **Measured figures**: the start screen's error messages give the free space setup really needs (about 8 GB where the
  program is, about 15 GB if your game copy is on another drive; they used to ask for 12 or 13 GB), and RecompLauncher
  now says setup takes 10 to 30 minutes on a recent 8-core PC (it said about 5). The project page reports what long
  sessions measured: memory rises in steps to about 7.3 GB, with peaks around 10.8 GB.
- **The log says more about memory**: the `[mem]` line of `pmtok-recomp.log` now also shows what the graphics programs,
  the ring buffer, the shadow copies and the memory blocks take. Useful when reporting a memory problem.

## [0.12.1-alpha] - 2026-12-24

**Installs from RecompLauncher, the game in your Windows language, and a setup step that survives a cancel**

- **The game starts in your Windows language**: with the game's language on Auto (the default), it now takes the first language in
  Windows' own list that the game has text for, with its regional variant (Chinese: simplified or traditional as Windows
  names it). Before, Auto was always English on Windows. To keep English, pick it in the menu (F1 or Esc).
- **The game's threads take turns as on the console**: among threads of the same priority, the one that has waited
  longest now goes first.
- **The guides match the menu**: they no longer announce the aspect ratio option (removed in 0.9.6) and say where the
  frame rate, the volume and the languages are.
- **Every license text is in the package**: the ones that were missing are now in `licenses/`, and `LICENSES.txt` names
  each one.
- **RecompLauncher**: the release carries `recomplauncher.json`, so the Launcher downloads and installs the game, asks
  once for that same extracted folder (`exefs` and `romfs` of version 1.0.0), builds the game's code on the player's PC
  and starts the game itself, with the game's own settings on its page. Under the Launcher the program no longer looks
  for a newer release (the Launcher installs it), and the corner of the start screen says so instead of offering a
  download.
- **Fixed: the program that RecompLauncher or a script starts now lasts as long as the game**, and ending it from
  outside ends the game too. Before, on some starts (about one in fifteen) the first process left at once and the game
  went on by itself.
- **`play-with-options.cmd` opens the start screen when the game files need setting up**: the first time, after an
  update that brings new game code (this one does) or when the setup was cut short. Before, after an update, it did
  nothing.
- **The guides in the package give the real disk space**: with your copy of the game on the same drive, about 8 GB the
  first time and 7.5 GB after; from another drive, about 15 GB and 14 GB.
- **Setting the game up without a window**: `pmtok-recomp.exe --prepare [--game=<folder>]` does what the start screen's
  button does (checks the copy, copies it, builds the data image and the game's code) and prints its progress, which is
  what the Launcher runs. Run again, it answers "Already built" in seconds; if it fails, its last line says why in words
  a player can act on. Without the new arguments nothing changes.
- **Everything it writes goes in one folder**: with `RECOMPLAUNCHER_DATA` set, the game's files, saves, settings, caches
  and log go there instead of next to the program.
- **Fixed: the shader translator's FMUL applied its scale to the product** instead of to the first operand before the
  multiply, which is what the hardware does. The shaders that hit that case now match the hardware's rounding.
- **Cancelling half way no longer leaves a broken installation**: the data image is written to a file of its own and
  only takes its name once it is complete, and the copy of the game leaves a marker when it finishes. If the setup is
  cut short, the next run redoes only what is missing, and it does not copy your folder's 6.8 GB again if they are
  already there.
- **Folders and users with accents or non-Latin letters**: the program declares the UTF-8 code page, so a folder such
  as "Juegos ñ" or an account with an accent no longer reach the setup step or the start mangled.
- **The log stays where the Launcher looks for it**: with `RECOMPLAUNCHER_DATA` set, `pmtok-recomp.log` goes in that
  folder instead of next to the program.
- **No extra stutters under the Launcher the first time**: the shader fingerprints the package carries are loaded from
  where the program is, not from the data folder.
- **The windowless step's errors come out as one line, with no message boxes**: if the CPU has no AVX2 or the data
  folder cannot be written, the step says so in its last line and exits 1.
- The package is now `PMTOK-Recomp-<version>-Windows-x64.zip` (the name the Launcher expects of a 64-bit Windows build),
  and the `LICENSE` inside it is the plain MIT text.
- The game code library has to be rebuilt (the start screen does it, or the Launcher when it installs this version).

## [0.12.0-alpha] - 2026-11-30

**The first public version: PMTOK Recomp**

- The program is called **PMTOK Recomp** now, and its executable is `pmtok-recomp.exe`; the window title, the start
  screen and the first line of the log say so.
- **Your own copy of the game, already extracted**: the start screen takes a folder with the `exefs` and `romfs`
  folders of version 1.0.0 (or a `romfs.bin` on its own) and nothing else. It no longer reads a game package: that
  path, and everything that went with it, is gone. The version check stays: the main module's build id has to be
  1.0.0.
- **A package for players** (`make dist`): `PMTOK-Recomp-<version>-windows-x64.zip` with the release executable, the
  MSYS2 libraries it needs, its licenses, the game-code generator and zig, so the start screen builds the game's code
  on the player's own PC, plus `play.cmd` and `play-with-options.cmd` and a short guide for each language
  (`README-installed.txt` and `README-installed.es.txt`).
- Everything is in English: code, comments, log lines, tools, documents and the release notes. What a player reads
  also exists in Spanish (`README.es.md`, the Spanish half of the interface and of the release notes).
- The tools lost their Spanish file names and options: `live.py`, `map_tour.py`, `battle_tour.py`, `regression.py`,
  with `--wait`, `--skip`, `--all`, `--sheets` and `status`; the live protocol writes `done.txt` and `game.log`, and
  its own folder is `build/live/`.
- `data/pipe_keys3.bin` stays, with its format documented: fingerprints of shader programs and pipeline state, not
  content of the game.
- Every version before this one was developed privately; their notes are kept below as they were written, and the commit
  hashes the documents quote (STATUS, RELEASES and the rest) point to that private history.

## [0.11.6-alpha] - 2026-11-30

**Long sessions: the ten things that could still grow or fill up, closed and measured**

- `docs/LONG_SESSIONS.md` is closed. Closed kernel objects (menus, movies, audio, sessions, events) are freed with their last handle; the program and pipeline table searches are bounded and a full table reuses its oldest slot instead of hanging; command-list shadows are freed after 10 idle minutes and at a reboot; samplers go by their description (16 distinct ones in a normal run); the dead-pipeline list grows instead of leaking the extra pipelines; the audio renderer stops with its service; one stub service per unknown name; one handle per event.
- Reviewing those rows found and fixed three faults: a domain's slot 1 service had no reference of its own, a request could be served without a reference on its session, and a command list sent after the sweep had freed its shadow was walked over freed memory (now skipped, with one line in the log).
- Measured over a 20-minute stress run (112 map jumps, the same seed) against the 0.11.5 executable: private memory is a plateau that follows the map being visited, and the same one in both - 2,995 MB at the title (3,180), a median of 6,047 (5,900), a maximum of 10,915 (11,004), a flat second half (-5.6 and +2.1 MB per jump) and 6,276 MB over the last 25 jumps (6,349).
- `tools/stress.py` notes the private memory of every jump, so the curve is fitted instead of read by eye.
- The game code library is unchanged (efceed49f5691b9a).

## [0.11.5-alpha] - 2026-11-25

**Long sessions, resolution up to 4K, and a first run with nothing missing**

- Memory no longer grows while playing: shader programs are known by their content instead of by where the game loaded them, threads give back what they used and command lists take memory as they are written. The same 16 maps twelve times over stay at 4 GB; they took 0.3 GB more every time round.
- "Scene resolution" in the menu: 900p (the console's), 1440p and 4K, where the engine's own 3840 x 2160 mode draws the whole picture, the interface included.
- The very first run: what is on screen compiles before the rest, and compute programs are waited for. 16 maps from empty caches: 9 draws skipped at the title and 108 in the maps, 2778 and 750 before.
- Above 30 fps: the battle camera that moves back until everything is in view, and one of the steps of tearing paper off, at the speed of the console.
- The game's files are closed when the game closes them: the saved file could not be deleted or renamed while the game ran (erasing a save from its own menu failed).
- The table of shaders made before they are needed knows compute programs.
- `docs/LONG_SESSIONS.md`: what can still grow or fill up in a session of 20 hours.
- The game code library has to be rebuilt (the start screen does it).

## [0.11.4-alpha] - 2026-11-25

**The ship at the speed of the console, and saves that survive a power cut**

- The ship of the Great Sea went twice as fast at 60 fps and four times at 120.
- Saved data is journaled, as on the console: what is half written when the game is cut never replaces the save, and the save before the last one is kept (`save_0.bak`).
- Out of video memory, the game waits and tries again instead of closing; the texture cache takes at most half of the card.
- More pipelines are compiled before they are needed (1340 programs and 2627 pipelines known).
- `docs/AUDIT.md`: what the game can ask for that the port does not do. The README and every message are up to date and in English.
- The game code library has to be rebuilt (the start screen does it).

## [0.11.3-alpha] - 2026-11-25

**The 1000-Fold Arms without a gyroscope, and rumble**

- Without a motion sensor (Xbox controllers, keyboard) the right stick stands in for it, and it was broken: it stayed at its first tilt for ever, with its axes swapped, and the keyboard's right stick did nothing. Now up stretches the arms and left / right move them; pressing the stick is a shake. (The game's own menu can also turn motion controls off.)
- A controller with a gyroscope unplugged left its last turn going on.
- Rumble: the game's vibration drives the two motors of the controller.
- Vulkan: a whole pass with the validation layer, synchronization included (11 maps): its only error, storage usage on sRGB images, is fixed.

## [0.11.2-alpha] - 2026-11-25

**Fixed: green strips across Toad Town, black items, and crashes when saving**

- The grass of Toad Town was stretched across the whole town (a double load into its own index register in 57 vertex shaders).
- Items that Mario holds up (the stamp card of Shangri-Spa...) were black and see-through things were not lit: the drawing shaders could not read storage buffers.
- The game could close when it saved, and in 14 maps of the story: `setjmp` / `longjmp` were not recompiled (the picture of a saved game is compressed again, smaller, until it fits).
- Live order `DBG` and `EOWRECOMP_GLSL_DIR` to look into a frame; `tools/test_patches.py` checks every patch against the instruction it replaces.
- The game code library has to be rebuilt (the start screen does it).

## [0.11.1-alpha] - 2026-11-25

**Important fix: there was no time to line up the enemies in battles (0.11.0 only)**

- The clock of the ring phase of a battle ran out in its first frame, at any frame rate. It counts down one second per second again.
- Above 30 fps: Mario starts to walk as on the console (it took half the time at 60), and so do the speed he loses in the air, the sound fades, the boots he rides, three of the 1000-Fold Arms and the HP gauge.
- What event scripts move during a number of milliseconds takes the same time at any frame rate (up to 14 % longer at 144 fps).
- Live order `SETUP <id>` (the developers' own preparations of every point of the story) and `tools/story_tour.py`.
- The game code library has to be rebuilt (the start screen does it).

## [0.11.0-alpha] - 2026-11-25

**90, 120, 144 and 240 fps; at any frame rate, everything at the speed of the console**

- Options, Video, Frames per second: 30, 60, 90, 120, 144 or 240.
- The game's interface counts frames (dialogue boxes, notices, captions, the help of a player who stands still) and its animations advance a fixed step per frame: at 60 fps they ran at double speed. They go by time now, and the menu, which was updated 30 times a second to hide it, runs at the chosen frame rate.
- People, enemies and Toads that fall (their gravity had the 1/30 s of the console as a constant), the battle camera and the 1000-Fold Arms: the same.
- Scripts that wait a number of frames or milliseconds end on the same 30 Hz grid as the rest.
- Above 60 fps the time of a frame is a fraction of the game's unit: jumps and gravity, timers in whole units and "while there is time left" loops are exact at any frame rate. The stopwatch that ran at double speed at 60 fps is fixed. At 30 fps the code is the original.
- The game code library has to be rebuilt (the start screen does it).

## [0.10.6-alpha] - 2026-11-25

**Fixed: loading screens that never ended, and corrupted game data**

- The game's memory is shared with the GPU in 64 MB pieces. Pinning a piece makes the driver read the first byte of every page and write it back, so a byte the game stored at that very moment was lost. Pieces were pinned in the background while the game was filling them: now and then a byte of a file being unpacked reverted, its checksum did not match, and the game unpacked the same block for ever (about one new game in ten at 120 fps). A piece is now pinned before the game gets any of its memory. 60 new games at 120 fps without a hang.
- Two threads touching the same untouched memory at once could be taken for a crash.

## [0.10.5-alpha] - 2026-11-25

**60 fps: event scripts always at their own speed**

- The gate that keeps scripts at 30 steps a second read its time from the wrong bits: after the first 50 seconds, scripts ran at double speed for about 45 seconds out of every 224. They are now exactly on 30 steps a second at any frame rate. (30 fps was not affected.)

## [0.10.4-alpha] - 2026-11-25

**The last of the Spanish out of the code**

- Comments, function names, log labels, tests and tools are in English; the old live orders and command-line arguments still work.

## [0.10.3-alpha] - 2026-11-24

**No more waiting for the GPU on every frame**

- The game reads back one pixel of its picture every frame. The port waited for the GPU to deliver it (3.3 ms a frame in Toad Town); now it arrives when the GPU is done, as on the console. Toad Town without a limit: from 85 to 150 fps.
- Live orders `EVTS` and `EVT <function>` list and start the script events of a map; `tools/event_tour.py` photographs them.

## [0.10.2-alpha] - 2026-11-24

**The repository in English**

- Comments, log messages, documentation and tool names are in English; the Spanish documentation is in `docs/es`.
- New: `docs/ENVIRONMENT.md` (every `EOWRECOMP_*` variable), `docs/ARCHITECTURE.md` and `docs/CONTRIBUTING.md`.
- 18 minutes of random play with the game pinned to two CPUs: no crash.

## [0.10.1-alpha] - 2026-11-24

**Four threading fixes and a stress test**

- Pipeline key tables, the shader program table and finalized textures were touched by two threads at once; each is now owned or locked. The GLSL text of every compiled program (about 190 KB each) is freed.
- `tools/stress.py` jumps between random maps with the game pinned to one to three CPUs: 151 map changes on two CPUs without a crash, at a constant 30 fps. 25 minutes of random play at 60 fps: no crash, stable memory.

## [0.10.0-alpha] - 2026-11-24

**60 frames per second (optional), at the game's own speed**

- Menu > Video > Frames per second: 30 (default, as on the Switch) or 60. It applies the next time the game starts.
- The world, the menus and the event scripts keep their speed: the game's clock advances by real frames, menus and scripts still step 30 times a second.
- Measured at a constant 60.0 fps: title, kart ride, Toad Town, eight more maps and four boss battles. Ring timers, dialogue and movies run at the same speed as at 30.

## [0.9.7-alpha] - 2026-11-24

**No more 4 GB/s of texture hashing**

- Every texture ended up marked as "changes every frame" and was hashed whole on every frame (12,667 hashes a second in Toad Town, 5 ms of CPU per frame). Textures are now checked through the system's page write tracking: about 100 hashes a second.
- `tools/vigia.py`: a hardware watchpoint on the running game.

## [0.9.6-alpha] - 2026-11-24

**All 313 maps checked, one more stutter gone, and no menu option that breaks the picture**

- Every map of the game loads and draws correctly when entered as the story does (right door, right companion).
- The last battles that had not been photographed (ice bear, rubber bands, hole punch) are fine too.
- Buffers that cross from one 64 MB piece of memory into the next no longer stall the first draw of a battle (28 ms).
- The menu no longer offers aspect ratio and internal resolution: the game's cameras are 16:9 and its lighting works at 1920x1080. Other window shapes show bars.
- Accented capitals and On/Off are right in the Spanish menu.

## [0.9.5-alpha] - 2026-11-24

**An interface of its own: double-click to play, menu in English and Spanish**

- `play.cmd` opens the start screen, where the game files are set up; `play-with-options.cmd` goes straight into the game once they are ready. Both say what is missing, if anything.
- Start screen, in-game menu, error messages and window title carry this game's name, in English and Spanish (following the system, or chosen in the menu).
- Motion is automatic by default: the controller's sensors when it has them, the right stick otherwise.
- The button that deleted the game files is gone.
- README in English and Spanish.

## [0.9.4-alpha] - 2026-11-24

**First-draw stutters gone, real silhouettes, and the whole game photographed**

- The game's memory is imported into the GPU in 64 MB pieces by a background thread instead of block by block while drawing: no more 15-28 ms hitches in battles and on map entry.
- Textures are uploaded in each frame's spare time as soon as the game loads them: the first frame of a battle drops from 293 ms to 124 ms.
- Occlusion counters return real results, so Mario's silhouette behind objects behaves like on the console.
- When video memory runs out, the game carries on in system memory instead of closing.
- The bundled pipeline table covers all 313 maps and 70 battles (991 programs, 2,097 pipelines).

## [0.9.3-alpha] - 2026-11-24

**Reverb, and 10 GB less committed memory**

- The audio renderer's auxiliary effect now follows the console's protocol, so the game's own reverb and master effects work (they were disabled because they muted the game).
- Guest thread stacks are reserved instead of committed: private memory on the title screen drops from 13 GB to 2.5 GB.
- Running out of memory while a video plays no longer crashes the game.

## [0.9.2-alpha] - 2026-11-24

**Shadows from off-screen walls, zero skipped draws on replays, and any battle on demand**

- Depth clamp is now honoured: the invisible walls and ceilings of every room cast shadows again, so interiors are no longer overexposed (checked against the original game).
- Pipelines recorded in a previous session are built ahead of time even when the game reloads the same shader at another address: 0 skipped draws on the second run (22 on a fully cold one).
- NVN calls the renderer ignores are logged the first time the game uses them.
- New test command that starts any of the game's 1,250 battles, plus a tour that photographs them.

## [0.9.1-alpha] - 2026-11-24

**Ambient light fixed on every map, plus an automatic tour of the whole game**

- The light-probe volumes of every map were read with the wrong block layout: ambient light is now correct (checked against the original game).
- Textures the game destroys while they are still registered no longer leave dangling references behind.
- New test commands jump to any map through the game's own scene manager, set story variables and walk Mario to a point.
- The tour of all 313 maps runs at a steady 30 fps; 294 load cleanly and 19 need a companion that is missing in the test save.
- Crash reports now name the game script that was running.

## [0.9.0-alpha] - 2026-11-24

**Content-based shader prewarming (PMP3): first-use shader stalls eliminated on replays**

- The prewarm table is now indexed by a 64-bit content fingerprint of each shader stage (guest code up to const_offset plus its constant data), computed once in SetShaders, instead of by code addresses. Load-order changes no longer produce hundreds of garbage "translate failed" translations, and the table works across machines. Cost measured: ~6,000 fingerprints in 4.7 ms (budget 150 ms).
- New cache format PMP3 in cache/pipe_keys3.bin records program variants {h_vs, h_fs, vkey, fkey} and pipelines {…, PipeKey without the pointer}, appended at compile/build time with hash-based dedupe; the old pipe_keys.bin format is ignored and no longer written.
- SetShaders fires a hook that materializes recorded variants and queues their translation right at registration — during loading screens, on a low-priority queue — and builds each recorded pipeline as soon as its program is ready. A second run with the recorded table shows 0 "program compiling" skips and 0 "translate failed" (previously 491 and 423 per session).
- Draw-requested work always precedes prewarm work: separate high/low queues in the worker threads and in the translator.
- Compiled programs release their GLSL text and SPIR-V (~190 KB per stage each); hung-pipeline dumps recover the SPIR-V from cache/spirv. Session log gains a [prewarm] status line every 10 s and cumulative "compiling" skip counters in the 60 s [vk] line.
- Cold start with a fresh shader salt (driver caches invalidated): 719 program and 1,803 pipeline skips without the table vs 0 and 184 with it; the remainder is about one frame per new pipeline inside the 6 ms per-frame wait budget.

## [0.8.10-alpha] - 2026-11-24

**Frame pacing fixed: no more lost vsyncs on heavy frames**

- Heavy frames waited two extra vsyncs because lateness was measured against the previous frame's vsync; the target is now that vsync plus the interval.
- Presentation now sleeps until the exact vsync moment instead of nudging forward in 2 ms steps.
- Toad Town, the heaviest view at about 1,400 draws per frame, goes from 22.9 to a steady 30.0 fps.
- New performance tools measure frame rhythm and profile the game's threads by sampling.

## [0.8.9-alpha] - 2026-11-24

**Fiber context switching emulated with host fibers**

- The game's fiber dispatcher is now emulated by address with real Windows fibers, so fiber-based game code runs on the host.
- Each host thread keeps its own fiber identity through thread-local storage, matching the console's switching semantics.
- Includes a built-in self-test that performs 200 thread-to-fiber switches with the console SDK's own fiber calls.

## [0.8.8-alpha] - 2026-11-24

**First battle unblocked: jump tables resolved at build time**

- The battle code's switch statements are now resolved by the code generator, fixing a fatal "no function" crash when combat starts.
- Computed-jump detection no longer trips on SIMD, store or compare instructions, and unmapped table pages are filled in on the fly.
- All sixteen battle jump tables now resolve to their eight destinations each.
- Automated regression runs use an isolated data root, so testing no longer touches the game's save.

## [0.8.7-alpha] - 2026-11-24

**Shader translation leak fixed and retries without long stalls**

- Shader translation retries leaked about 30 MB per minute of gameplay; the previous translation is now freed before retrying.
- Missing shaders are retried as soon as their code appears (checked every frame) instead of after delays of up to eight seconds.
- Real translation failures are logged once per program with a dump, ending thousands of repeated error lines per frame.
- Controller-driven pitch, yaw and roll now arrive in the axis order the game expects.

## [0.8.6-alpha] - 2026-11-24

**Six-axis data finally reaches the game**

- Root cause of dead motion controls found: the sensor clock was never injected, so the game received zero samples; motion-controlled arms now work.
- The controller always reports as FullKey with only the real sensor handles connected, so the game reads the active style.
- Angular-velocity axes are reordered to match the game's pitch, yaw and roll convention.
- Adds a live shake gesture and one-line-per-second sensor logging.

## [0.8.5-alpha] - 2026-11-24

**Six-axis state rebuilt; transient staging memory trimmed**

- Rebuilt the six-axis sample layout to the game's expected size and field order, including the connected flag the game requires before reading motion.
- Samples arrive newest-first at up to 200 Hz, with angles in revolutions and gyro in degrees per second.
- New live commands hold buttons, sticks and tilt simultaneously and release everything on quit.
- Transient memory chunks from zone loads are recycled: the ring shrinks from a 2.8 GB peak back to 256 MB.
- Known issue: the game still received zero samples because the sensor clock was never fed; fixed in 0.8.6.

## [0.8.4-alpha] - 2026-11-23

**Black screen fixed: texture uploads un-budgeted and parallelized**

- Removes the per-frame upload budget that starved texture uploads and left the screen black from the title.
- Texture uploads run on eight threads with row-based ASTC decoding, about 4.6x faster; the largest load drops to under a second.
- A permanent rule is added: nothing draws with a texture whose first upload has not completed.

## [0.8.3-alpha] - 2026-11-23

**Texture memory cap and upload pacing**

- Textures now cap at 3 GB: least-used images are evicted and transparently re-created on reuse, so memory stops climbing in long sessions.
- Texture uploads get a 4 ms per-frame budget; uploads that do not fit are deferred to the next draw that uses them.
- Known issue: the budget left a black screen from the title because first uploads never happened; fixed in 0.8.4.
- New periodic log line tracks memory use, live textures and shader caches.

## [0.8.2-alpha] - 2026-11-23

**Six-axis sensor (gyroscope) emulation in HID**

- Implements the six-axis calls the game's tutorial needs: handles, start and stop, drift mode, and state queries at about 200 Hz.
- Input sources are configurable: a real controller's sensors, the right stick tilted as a fallback, or a flat profile.
- Adds live commands for tilt and right-stick motion, on top of the existing control hooks.

## [0.8.1-alpha] - 2026-11-23

**End of shader spam for not-yet-loaded programs**

- Programs translated before the game loads their code no longer fail forever; they stay pending and are retried on draw.
- A failure only counts when the code is unchanged between attempts, and is then logged once per program.
- Restores clean rendering where hundreds of thousands of error lines and skipped draws flooded every frame.

## [0.8.0-alpha] - 2026-11-23

**Faster file reads and a rebuilt shader key cache**

- The reads the game makes while it loads go through the CPU's AES instructions on x86, with a startup self-check: load-time reads speed up about tenfold to roughly 1 GB/s.
- The shader key cache records inputs exactly as the game passes them (new format), so cached shaders are found instead of retranslated.
- Programs whose code is not yet resident are retried in small budgeted rounds; cold starts go from 1,421 skipped draws to 96.
- An experimental audio side-channel ring is included but disabled by default.

## [0.7.0-alpha] - 2026-11-23

**Pipeline warm-up at boot: far fewer skipped draws on first visit**

- Finished shaders and pipelines record their input keys, and a background thread re-translates them at boot from the game's own memory.
- A cold start now skips 105 draws instead of 1,421; the Toad Town load drops from 554 to about 3.
- A draw whose pipeline is still building waits up to 15 ms before being skipped.

## [0.6.0-alpha] - 2026-11-23

**Live control: scripted input and screenshots while the game runs**

- A live-control thread reads simple command files during play: press buttons, move sticks, wait, take screenshots, and mark or end the session.
- A companion Python tool drives full sessions with FPS reporting and clean shutdown.
- Located where the game writes its save; save reads and writes are now logged.

## [0.5.5-alpha] - 2026-11-23

**Performance goal met in the city; audio service parked**

- City gameplay holds 30 fps with a 36 ms worst frame and no hitches over 40 ms; first texture uploads skip the full hash.
- Story progress reaches the first town and the first cave area with zero fatal errors.
- Adds an Opus audio service; parked after measurement showed the game ignores it and audio works without it.

## [0.5.4-alpha] - 2026-11-23

**Honest frame timing and a color-tint diagnosis**

- Frame-time measurement no longer counts screenshot saving (about 320 ms) as a frame: the worst frame falls from 356 to 37 ms.
- Remaining hitches are confined to scene-change loading, spent on disk reads and new pipelines.
- The dark tint is diagnosed: environment probes carry sky-blue irradiance from the game's own data, and the light mask works as designed.

## [0.5.3-alpha] - 2026-11-23

**LEA shader instruction fixed: zero skipped draws**

- Fixed LEA decoding, whose register form never matched and failed as unknown opcode; all addressing forms now translate, with carry output.
- The shader census passes 3,391 of 3,391 programs, and the city renders with zero skipped draws, previously 60 failed programs per second.
- New debug logging dumps format, size and swizzle for every texture a frame uses.

## [0.5.2-alpha] - 2026-11-23

**GPU pools outside the heap imported: the world lights up**

- Game memory pools outside the main heap are imported into Vulkan as zero-copy host memory, so lighting compute and vertex data read real content.
- Black-screen coverage in the city drops from 84.5% to 0.8% at a steady 30 fps.
- Vertex and index buffers are read in place instead of being copied on every draw.

## [0.5.1-alpha] - 2026-11-23

**Compute shaders gain subgroups, atomics and barriers**

- Implements subgroup intrinsics (lane id, ballot masks, vote, shuffle) with an enforced 32-lane subgroup for compute shaders that need them.
- Adds shared-memory load/store and atomic operations plus barriers, used by the lighting compute shader.
- Diagnosed why lights still read zero: game pools live outside the imported heap (fixed in 0.5.2).

## [0.5.0-alpha] - 2026-11-23

**The scene becomes visible: storage-image coordinates fixed**

- Storage-image coordinates were rounded to zero, funneling every write into one pixel and leaving the screen black; the world finally renders.
- Adds shader instruction coverage: register and immediate LEA, immediate IADD3, and texture gather.
- Storage images always render at native scale, and render-pass dumps now capture the correct target.

## [0.4.3-alpha] - 2026-11-23

**Indirect branch tables resolved: no more minute-long compiles**

- Indirect branches in shaders now read their jump tables from constant data and emit direct branches instead of a generic dispatch loop.
- Pipeline builds that took over 100 seconds on the GPU driver finish in about 2 ms.
- If a table or instruction pattern does not match, translation fails safely rather than guessing.

## [0.4.2-alpha] - 2026-11-23

**Loop workaround dropped; pipeline cache tooling**

- Removes the loop workaround from the shader translator: the real culprit is indirect branching, solved in the next release.
- Pipeline cache experiments can run cold without wiping the good cache, and cold compiles use a cache salt.
- The pipeline cache is saved periodically and atomically so a crash keeps valid data.

## [0.4.1-alpha] - 2026-11-23

**Menu crash fixed: hand-written returns recognized**

- The generator now treats a bare branch to the link register as a function return, fixing a fatal crash when opening the + menu.
- The SDK's one longjmp-style branch keeps its dispatch behavior.
- Verified in game: the user selector passes with zero fatal errors.

## [0.4.0-alpha] - 2026-11-23

**Full 3D title screen; system applets emulated**

- Emulates the system applets the game blocks on (user selector, controller support, offline HTML pages), unblocking the menu.
- The full title renders in 3D at 30 fps: castle, plaza, characters and logo.
- A watchdog dumps shader source for pipelines stuck compiling, and fatal errors now include a guest-side backtrace.
- New shader census tool catalogs translation failures across the game's shader archives.

## [0.3.5-alpha] - 2026-11-23

**Frame pacing cleanups**

- Fixes the pacing clamp so a behind-schedule frame presents immediately instead of accumulating wait debt.
- Disables the borrowed 30/60 fps trick by default: the game sets its own interval through NVN, and falsified timings only confused it.

## [0.3.4-alpha] - 2026-11-23

**Intro movie ends and the game continues**

- The movie now signals end-of-stream correctly; a zero return made the decoder retry forever with its lock held, freezing the last frame.
- Fixes teardown leaks around the movie's IO buffers and packets.
- Test captures now land in per-run folders with automatic contact sheets.

## [0.3.3-alpha] - 2026-11-23

**The intro movie plays**

- Fixed in-memory stream seeking: a size query was treated as a reposition, corrupting video packets; game and file packets now match byte for byte.
- The video decoder runs single-threaded to avoid a two-packet delay deadlock with the game's feeding.
- The opening movie renders on screen for the first time.

## [0.3.2-alpha] - 2026-11-23

**Shader image load/store wired through to Vulkan**

- Implements image load and store in the shader translator, with Vulkan storage-image bindings and handles resolved by a fail-closed backward scan.
- Storage views use non-sRGB formats, and image writes mark textures as GPU-owned so they are not re-uploaded as zeros.
- Verified in game that the lighting compute binds its images every frame; the black screen narrows to the first color pass.

## [0.3.1-alpha] - 2026-11-23

**More shader instructions and true 30 fps pacing**

- Adds texture gather with offsets, shared load/store, and shared-memory atomics, removing another class of failed shader translations.
- The game now waits for its own vsync interval: a real 30 fps instead of running eight times too fast.
- Fuzzing uncovers three latent translator bugs (buffer overflow, out-of-bounds read, missing return), all fixed with guards.

## [0.3.0-alpha] - 2026-11-23

**First frame on screen**

- The audio renderer's work-buffer size is computed from the game's request instead of a fixed 16 MiB, letting its sound heap allocate.
- The intro movie's data source is read from the game's memory buffer instead of a file path.
- Milestone reached: thousands of frames presented with no fatal errors; color and pacing still broken at this point.

## [0.2.1-alpha] - 2026-11-23

**Page-based physical memory mapping**

- Physical memory map and unmap now work per 4 KiB page: re-mapping overlapping ranges keeps written data, and freed pages return zeroed like on console.
- Heap diagnostics pair allocations with their free path, revealing which blocks stay alive when the sound allocation fails.
- Identified the early failure: the intro movie holds over 200 MiB, exceeding the game's own 256 MiB heap budget.

## [0.2.0-alpha] - 2026-11-23

**Rebuilt guest memory map; clean boot without workarounds**

- The guest address map is re-planned so every pointer fits the IPC descriptors' 39 bits, fixing the startup hang at the root.
- All symptom patches from previous releases are removed; memory-range merging, queries and reservations now match console behavior.
- A new test-runner tool launches the game headless with logs and captures; boot completes with zero fatal errors.

## [0.1.5-alpha] - 2026-11-18

**Startup hang diagnosed: unsignaled light events**

- Confirms all key system imports resolve to real console SDK code rather than null stubs.
- Root-causes the startup hang: light events are never signaled because the system services they depend on do not exist on PC.
- Temporary diagnostic pulsing lets the game reach shader loading before hitting the next issue.

## [0.1.4-alpha] - 2026-11-18

**Diagnostic tooling: watchdog and traces**

- Adds opt-in diagnostics: a thread watchdog dumping stuck threads, arbiter, IPC and file-IO traces, exception logging, and function profiling on Windows.
- No behavior change unless the new switches are enabled.

## [0.1.3-alpha] - 2026-11-18

**RomFS reads moved out of the guest window**

- File reads now use buffers outside the guest address window, fixing boot-time read failures reported as Windows error 998.
- Startup proceeds past the reads that previously failed.

## [0.1.2-alpha] - 2026-11-18

**Boot reaches the graphics layer**

- Startup now runs through system initialization into the graphics stack: the init call takes its full four arguments.
- A guest memory map is laid out for the game's virtual-memory manager.

## [0.1.1-alpha] - 2026-11-17

**Physical memory mapping no longer clears memory**

- Mapping physical memory no longer zeroes the range, fixing an early abort in the game's file-data cache.
- Startup proceeds past the cache initialization that previously aborted.

## [0.1.0-alpha] - 2026-11-16

**First full translation and linked executable**

- The game's code is fully translated for the first time: 763 chunks generated, compiled and linked into an executable that starts with Vulkan.
- Code generation iterates to a fixed point, and all patch hooks verify against the original game code (10/10).

## [0.0.1-alpha] - 2026-11-16

**Project bootstrap**

- Repository set up from the base recompilation project, with build metadata adapted to this game.
- Game content extracted locally and a gap inventory written to plan the port.
