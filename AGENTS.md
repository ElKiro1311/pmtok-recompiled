# Notes for agents and contributors

- **What this is.** PMTOK Recomp: an unofficial port of *Paper Mario: The Origami King* (Switch, 2020, v1.0.0 only) to
  Windows, built on the [LAS Recomp](https://github.com/peiikai/LASRecomp) runtime by way of
  [EoWRecomp](https://github.com/Nycolazs/EoWRecomp), which statically recompiles the Switch release of *Echoes of
  Wisdom*. Read [docs/STATUS.md](docs/STATUS.md) and [CHANGELOG.md](CHANGELOG.md) before changing anything, then the
  document of the area you are working in ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md),
  [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md), [docs/ENVIRONMENT.md](docs/ENVIRONMENT.md)).
  - `tools/gen.py` turns the game's executables into C, which is built on the player's own machine from their own
    extracted game files.
  - A host stands in for the Switch OS and services (`runtime/kernel.c`, `loader.c`, `services/`).
  - The game's NVN graphics are drawn with Metal on macOS and Vulkan on Windows and Linux (`runtime/nvn/`).
  - Features that sit above the kernel (input, sensors, movies, fonts, live control, frame pacing) live in
    `runtime/hle/`; the menus in `runtime/ui/`.
  - [README.md](README.md) is the player-facing page; [README.es.md](README.es.md) is the same in Spanish.

- **No game files, ever.**
  - Never commit, attach or paste game files, extracted data, generated code (`generated/`), fonts, assets, dumps,
    textures or quotes of the game's text and dialogues.
  - The game is the player's own extracted copy (`exefs/` and `romfs/` of version 1.0.0) and stays outside the
    repository, opened read-only.
  - Do not add code, documentation or comments about obtaining the game, its keys or its packages, and nothing that
    decrypts anything: the program takes the game already extracted, and that is the whole of it.
  - `data/pipe_keys3.bin` is the one file derived from the game that belongs here: fingerprints and addresses of
    shader programs and pipeline state, its format documented where it is read (`runtime/nvn/vulkan/exec.c`), so the
    first play does not stutter. No content of the game goes into it.

- **Addresses and patches.**
  - Pinned version: **title 0100A3900C3E2000, v0 (1.0.0)** — build IDs in `docs/STATUS.md`. Patch and HLE addresses are
    valid only for that build.
  - Every patch in `tools/patches.py` checks the original instruction word first (`expect()`); a mismatch means the
    wrong build or address and must fail loudly, never be forced.
  - Generated code (`generated/`) is never edited by hand: changes go in `tools/lifter.py`, `tools/gen.py` or
    `tools/patches.py`.

- **Fix the cause, not the symptom.** Find the faulting instruction, the value that went wrong and who wrote it, and
  fix that place. A stub, a skip, a clamp or a longer timeout is a workaround: use one only when the cause is known
  and cannot be fixed where it lies, and say so in a comment.

- **Verification.**
  - **Permanent rule: never draw with a texture whose first upload is not done.** No budget or deferred queue may
    leave a texture without its content on its first draw.
  - **Nothing that touches `runtime/nvn` or `runtime/hle` is done until `tools/regression.py` passes** (image test:
    title, opening cutscene, Toad Town). Run it BEFORE every commit that touches the runtime and note
    "regression: OK". The test catches the fault: it was validated against a broken executable (FAIL).
  - A fix is verified only once it is *seen* working (screenshot, log or test), never from "it should work".
  - A change in the renderer: say which backend was tested (Vulkan / Metal).
  - Measure instead of estimating: run the tools (`tools/nso.py`, `tools/analyze.py`, `tools/regression.py`,
    `tools/pacing.py`).

- **Testing.**
  - Run the unit tests the area has (`tools/test_lift.py`, `test_simd.py`, `test_translate.sh`, `test_shaders.sh`,
    `test_astc.sh`, `test_vk_pipelines.sh`, `tests/`), and the live tools with the game hidden and without audio.
  - Use a scratch data root (`EOWRECOMP_DATA_ROOT`, `REG_DIR`, `LIVE_DATA`) so the player's saves and settings are not
    touched.
  - One copy of the game at a time, and only the one this run started: close it by its PID (`live.py stop`,
    `regression.py` does it on the way out). Never close or restart a copy somebody else is playing.

- **Language.**
  - Everything is written in English: code, comments, log messages, commits, documents, tool output.
  - What a player reads also exists in Spanish: `README.es.md`, `README-installed.es.txt`, the Spanish part of the
    release notes (`CHANGELOG.es.txt`) and the Spanish half of `runtime/i18n.c`. Every text given to `tr()` in the
    UI needs its line there.
  - Comments explain why (what the game does, which address, which measurement showed the problem), not what the
    next line does. Match the surrounding style.

- **Git.**
  - Small, descriptive commits, one subject per commit, in English.
  - No personal paths, names, e-mail addresses or machine layouts in code, comments, commits or documents.
  - The README states the project is a fan project, not affiliated with Nintendo, ships no game files and needs the
    player's own legal copy; keep it that way.
