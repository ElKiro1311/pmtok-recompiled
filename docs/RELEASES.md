# Releases

Record of every version: what each one was built from and what it left behind. Written by `tools/release.py`;
the notes are in `CHANGELOG.md` (English) and `CHANGELOG.es.txt` (Spanish). Tags keep the Spanish suffix of the
private history (`0.8.10-alfa`) up to the first public version.

The commits in the column, up to 0.12.0-alpha included, belong to the private development history, which is
not published; the public history starts at the tag `0.12.0-alpha`.

| Version | Date | Commit | Summary | Archived files (sha256) |
|---|---|---|---|---|
| 0.12.2-alpha | 2026-12-26 | `5953588` | Settings saved with Windows line endings keep their values, and a blank line no longer mutes the game | PMTOK-Recomp-0.12.2-alpha-Windows-x64.zip `fb6f3266e9ee`; ffmpeg-9.0.2.tar.xz `8c3850283eb2`; ffmpeg-build.txt `1b183e791a95`; unicorn-2.1.4.tar.gz `00567a70e323`; mingw-w64-gcc-16.2.0-7.src.tar.zst `bdd1b2cd820c`; mingw-w64-libiconv-1.19.1-1.src.tar.zst `ed46bb1b524a` |
| 0.12.1-alpha | 2026-12-24 | `8078c2b` | Installs from RecompLauncher, the game in your Windows language, and a setup step that survives a cancel | PMTOK-Recomp-0.12.1-alpha-Windows-x64.zip `6ac820e04d90`; ffmpeg-9.0.2.tar.xz `8c3850283eb2`; ffmpeg-build.txt `1b183e791a95`; unicorn-2.1.4.tar.gz `00567a70e323`; mingw-w64-gcc-16.2.0-7.src.tar.zst `bdd1b2cd820c`; mingw-w64-libiconv-1.19.1-1.src.tar.zst `ed46bb1b524a` |
| 0.12.0-alpha | 2026-11-30 | `f5ebd41` | The first public version: PMTOK Recomp | PMTOK-Recomp-0.12.0-alpha-windows-x64.zip `20cd189878fd`; ffmpeg-9.0.2.tar.xz `8c3850283eb2`; ffmpeg-build.txt `1b183e791a95`; mingw-w64-gcc-16.2.0-7.src.tar.zst `bdd1b2cd820c`; mingw-w64-libiconv-1.19.1-1.src.tar.zst `ed46bb1b524a`; notes.es.txt `cc680964c1aa`; notes.md `6f1256334bec`; pmtok-recomp-0.12.0-alpha-source.zip `de251636a772`; pmtok-recomp.exe `aeaeda8b65ad`; unicorn-2.1.4.tar.gz `00567a70e323` |
| 0.11.6-alpha | 2026-11-30 | `ea3b15f` | Long sessions: the ten things that could still grow or fill up, closed and measured | eowrecomp.exe `afabf4cfbf96`; notes.es.txt `1dc0916ea1b8`; notes.md `716a1ea19daf`; pmtok-recomp-0.11.6-alpha-source.zip `7033fe780df1` |
| 0.11.5-alpha | 2026-11-25 | `3d78068` | Long sessions, resolution up to 4K, and a first run with nothing missing | eowrecomp.exe `53a175380c52`; notes.es.txt `95f5d5503266`; notes.md `d17dcec14477`; pmtok-recomp-0.11.5-alpha-source.zip `c585426a24b5` |
| 0.11.4-alpha | 2026-11-25 | `c365b44` | The ship at the speed of the console, and saves that survive a power cut | eowrecomp.exe `642dd11c98c0`; notes.es.txt `dda6af0244b8`; notes.md `8270eb7bc228`; pmtok-recomp-0.11.4-alpha-source.zip `8e3747f74f2b` |
| 0.11.3-alpha | 2026-11-25 | `4e9fb68` | The 1000-Fold Arms without a gyroscope, and rumble | eowrecomp.exe `81932363f449`; notes.es.txt `c632a4a3b4fc`; notes.md `e058337a5149`; pmtok-recomp-0.11.3-alpha-source.zip `0fc2f4e1c946` |
| 0.11.2-alpha | 2026-11-25 | `4f05699` | Fixed: green strips across Toad Town, black items, and crashes when saving | eowrecomp.exe `f982a9cacb6f`; notes.es.txt `ba56a65d1c34`; notes.md `946ee2d82ac5`; pmtok-recomp-0.11.2-alpha-source.zip `5eae292cd0b0` |
| 0.11.1-alpha | 2026-11-25 | `71d1b48` | Important fix: there was no time to line up the enemies in battles (0.11.0 only) | eowrecomp.exe `ee5dd0c3aeba`; notes.es.txt `a26174983842`; notes.md `4af091e316cc`; pmtok-recomp-0.11.1-alpha-source.zip `fc9c4ddbf766` |
| 0.11.0-alpha | 2026-11-25 | `61e2641` | 90, 120, 144 and 240 fps; at any frame rate, everything at the speed of the console | eowrecomp.exe `f2f580b587ea`; notes.es.txt `40b71c5c073e`; notes.md `18d6e94bd044`; pmtok-recomp-0.11.0-alpha-source.zip `1b57f0130e6a` |
| 0.10.6-alpha | 2026-11-25 | `d674cb7` | Fixed: loading screens that never ended, and corrupted game data | eowrecomp.exe `e7283458f292`; notes.es.txt `4cea55e0a0e6`; notes.md `232bbc963726`; pmtok-recomp-0.10.6-alpha-source.zip `47c5ed9a15de` |
| 0.10.5-alpha | 2026-11-25 | `7bea880` | 60 fps: event scripts always at their own speed | eowrecomp.exe `bf05e332e626`; notes.es.txt `612907d7902b`; notes.md `12213985d109`; pmtok-recomp-0.10.5-alpha-source.zip `471e99ede174` |
| 0.10.4-alpha | 2026-11-25 | `884f5ca` | The last of the Spanish out of the code | eowrecomp.exe `3e03592f1a73`; notes.es.txt `3dfcc826ba35`; notes.md `f38d9fbf711d`; pmtok-recomp-0.10.4-alpha-source.zip `b6e6dc6b5e16` |
| 0.10.3-alpha | 2026-11-24 | `f98f526` | No more waiting for the GPU on every frame | eowrecomp.exe `7b3f689a6865`; notes.es.txt `03a84ba07343`; notes.md `e2e69a6c0072`; pmtok-recomp-0.10.3-alpha-source.zip `5ac3a54e05c7` |
| 0.10.2-alpha | 2026-11-24 | `000ab5f` | The repository in English | eowrecomp.exe `11f0f02cb4a3`; notes.es.txt `560a486d9fbc`; notes.md `8bed5aa478bb`; pmtok-recomp-0.10.2-alpha-source.zip `7a991322c857` |
| 0.10.1-alpha | 2026-11-24 | `b12d749` | Four threading fixes and a stress test | eowrecomp.exe `25afc552ba6b`; notes.es.txt `4bdd0f02ab1c`; notes.md `c2e37af13b2e`; pmtok-recomp-0.10.1-alpha-source.zip `9c8570246cb3` |
| 0.10.0-alpha | 2026-11-24 | `48c9f8e` | 60 frames per second (optional), at the game's own speed | eowrecomp.exe `fe5576605503`; notes.es.txt `0a914bbcc013`; notes.md `4c554b2ab01d`; pmtok-recomp-0.10.0-alpha-source.zip `a3d829a67f43` |
| 0.9.7-alpha | 2026-11-24 | `1a51989` | No more 4 GB/s of texture hashing | eowrecomp.exe `ca3aa9d3f148`; notes.es.txt `5110da519f34`; notes.md `1346d4fee200`; pmtok-recomp-0.9.7-alpha-source.zip `9d8c194a3798` |
| 0.9.6-alpha | 2026-11-24 | `371c06e` | All 313 maps checked, one more stutter gone, and no menu option that breaks the picture | eowrecomp.exe `b6519a2340ca`; notes.es.txt `168909f45c21`; notes.md `8c49a5e80d41`; pmtok-recomp-0.9.6-alpha-source.zip `f9cfcd8522ca` |
| 0.9.5-alpha | 2026-11-24 | `0a75047` | An interface of its own: double-click to play, menu in English and Spanish | eowrecomp.exe `bf71bb9a713a`; notes.es.txt `2e9a6590c812`; notes.md `667d45629a0a`; pmtok-recomp-0.9.5-alpha-source.zip `30a965f0c4a9` |
| 0.9.4-alpha | 2026-11-24 | `ceda9da` | First-draw stutters gone, real silhouettes, and the whole game photographed | eowrecomp.exe `20cd6c06caf3`; notes.es.txt `e130897b5f46`; notes.md `bf02fbeeb951`; pmtok-recomp-0.9.4-alpha-source.zip `494c8cae4f68` |
| 0.9.3-alpha | 2026-11-24 | `2296d6e` | Reverb, and 10 GB less committed memory | eowrecomp.exe `7b356d427719`; notes.es.txt `91cf21c43899`; notes.md `6ed20d124266`; pmtok-recomp-0.9.3-alpha-source.zip `b4af9833a7b8` |
| 0.9.2-alpha | 2026-11-24 | `db4748a` | Shadows from off-screen walls, zero skipped draws on replays, and any battle on demand | eowrecomp.exe `8e1a2c68e5aa`; notes.es.txt `48cfa19a5e14`; notes.md `424a2998578d`; pmtok-recomp-0.9.2-alpha-source.zip `ad194c8b881f` |
| 0.9.1-alpha | 2026-11-24 | `3087ed8` | Ambient light fixed on every map, plus an automatic tour of the whole game | eowrecomp.exe `a882374ed017`; notes.es.txt `935827199d3a`; notes.md `30fecfee11cb`; pmtok-recomp-0.9.1-alpha-source.zip `2ea6ce6f6cb8` |
| 0.9.0-alpha | 2026-11-24 | `0d0d327` | Content-based shader prewarming (PMP3): first-use shader stalls eliminated on replays | source only (tag) |
| 0.8.10-alpha | 2026-11-24 | `fd12afa` | Frame pacing fixed: no more lost vsyncs on heavy frames | eowrecomp.exe `1d84e7955d89`; notes.es.txt `6fa690abebac`; notes.md `6b226ad4846b`; pmtok-recomp-0.8.10-alpha-source.zip `d9d7cba42efb` |
| 0.8.9-alpha | 2026-11-24 | `c787329` | Fiber context switching emulated with host fibers | source only (tag) |
| 0.8.8-alpha | 2026-11-24 | `3d2d8f8` | First battle unblocked: jump tables resolved at build time | source only (tag) |
| 0.8.7-alpha | 2026-11-24 | `58d8664` | Shader translation leak fixed and retries without long stalls | source only (tag) |
| 0.8.6-alpha | 2026-11-24 | `a9ef545` | Six-axis data finally reaches the game | source only (tag) |
| 0.8.5-alpha | 2026-11-24 | `73d0fb0` | Six-axis state rebuilt; transient staging memory trimmed | source only (tag) |
| 0.8.4-alpha | 2026-11-23 | `209f013` | Black screen fixed: texture uploads un-budgeted and parallelized | source only (tag) |
| 0.8.3-alpha | 2026-11-23 | `71e9782` | Texture memory cap and upload pacing | source only (tag) |
| 0.8.2-alpha | 2026-11-23 | `613e0a7` | Six-axis sensor (gyroscope) emulation in HID | source only (tag) |
| 0.8.1-alpha | 2026-11-23 | `47cd19b` | End of shader spam for not-yet-loaded programs | source only (tag) |
| 0.8.0-alpha | 2026-11-23 | `1348131` | Faster file reads and a rebuilt shader key cache | source only (tag) |
| 0.7.0-alpha | 2026-11-23 | `ab28408` | Pipeline warm-up at boot: far fewer skipped draws on first visit | source only (tag) |
| 0.6.0-alpha | 2026-11-23 | `f590ff9` | Live control: scripted input and screenshots while the game runs | source only (tag) |
| 0.5.5-alpha | 2026-11-23 | `6c17850` | Performance goal met in the city; audio service parked | source only (tag) |
| 0.5.4-alpha | 2026-11-23 | `65b01ce` | Honest frame timing and a color-tint diagnosis | source only (tag) |
| 0.5.3-alpha | 2026-11-23 | `e9222d0` | LEA shader instruction fixed: zero skipped draws | source only (tag) |
| 0.5.2-alpha | 2026-11-23 | `c5633f8` | GPU pools outside the heap imported: the world lights up | source only (tag) |
| 0.5.1-alpha | 2026-11-23 | `b633894` | Compute shaders gain subgroups, atomics and barriers | source only (tag) |
| 0.5.0-alpha | 2026-11-23 | `dc514c4` | The scene becomes visible: storage-image coordinates fixed | source only (tag) |
| 0.4.3-alpha | 2026-11-23 | `7382ac1` | Indirect branch tables resolved: no more minute-long compiles | source only (tag) |
| 0.4.2-alpha | 2026-11-23 | `13e3636` | Loop workaround dropped; pipeline cache tooling | source only (tag) |
| 0.4.1-alpha | 2026-11-23 | `9102ae8` | Menu crash fixed: hand-written returns recognized | source only (tag) |
| 0.4.0-alpha | 2026-11-23 | `6cd9834` | Full 3D title screen; system applets emulated | source only (tag) |
| 0.3.5-alpha | 2026-11-23 | `d861b75` | Frame pacing cleanups | source only (tag) |
| 0.3.4-alpha | 2026-11-23 | `980b64a` | Intro movie ends and the game continues | source only (tag) |
| 0.3.3-alpha | 2026-11-23 | `c46b2d4` | The intro movie plays | source only (tag) |
| 0.3.2-alpha | 2026-11-23 | `3e28cc0` | Shader image load/store wired through to Vulkan | source only (tag) |
| 0.3.1-alpha | 2026-11-23 | `4073f17` | More shader instructions and true 30 fps pacing | source only (tag) |
| 0.3.0-alpha | 2026-11-23 | `0f7fa4b` | First frame on screen | source only (tag) |
| 0.2.1-alpha | 2026-11-23 | `d04764c` | Page-based physical memory mapping | source only (tag) |
| 0.2.0-alpha | 2026-11-23 | `b903e22` | Rebuilt guest memory map; clean boot without workarounds | source only (tag) |
| 0.1.5-alpha | 2026-11-18 | `e6a67fe` | Startup hang diagnosed: unsignaled light events | source only (tag) |
| 0.1.4-alpha | 2026-11-18 | `ba7eda0` | Diagnostic tooling: watchdog and traces | source only (tag) |
| 0.1.3-alpha | 2026-11-18 | `eded695` | RomFS reads moved out of the guest window | source only (tag) |
| 0.1.2-alpha | 2026-11-18 | `382a5a9` | Boot reaches the graphics layer | source only (tag) |
| 0.1.1-alpha | 2026-11-17 | `1a278ef` | Physical memory mapping no longer clears memory | source only (tag) |
| 0.1.0-alpha | 2026-11-16 | `70edb2b` | First full translation and linked executable | source only (tag) |
| 0.0.1-alpha | 2026-11-16 | `461d9c0` | Project bootstrap | source only (tag) |
