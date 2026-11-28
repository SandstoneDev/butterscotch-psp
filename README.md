<!-- butterscotch-psp root README (generated from release templates) -->
# butterscotch-psp

A fork of [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch) — the open-source
re-implementation of the GameMaker: Studio runner — that adds a **Sony PSP backend** and a build
pipeline. It runs GameMaker Studio 1.4 bytecode (WAD16) on a real PSP-3000 with a native GE renderer,
60 Hz game logic with frame skipping, PSP audio, analog controls and a RAM-buffered profiler.

The PSP port lives in [`psp/`](psp/). Everything else in this repository is upstream Butterscotch; its
original README is kept as [BUTTERSCOTCH_README.md](BUTTERSCOTCH_README.md).

**Compatibility:** developed and tested with a community GameMaker Studio 1.4 project of
*Hotline Miami* (2012). One room (the Metro station, downstairs) is playable end to end.
This project is not affiliated with or endorsed by Dennaton Games, Devolver Digital, YoYo Games or Sony.
It contains **no game code and no game assets**; you build them on your own machine from your own copy.

[Русская версия](README.ru.md)

## Status

Work in progress, not a full game yet.

| Works on PSP-3000 | Not done yet |
|---|---|
| Tiles, player, enemies, doors, melee/guns, death, restart (SELECT) | Other rooms, room-to-room progression, menus, story |
| Exact source collision masks (8836 masks verified pixel by pixel) | `game_save`/`game_load` checkpoints, persistent settings |
| Camera, effects, blood/bodies, music and sound effects, temporary HUD | Surfaces/render targets, full fonts, the full sound set |
| 60 Hz logic with frame skipping, RAM log saved on START | A stable 30 FPS (currently ~16-38 FPS, see below) |

Latest build **B23** fixes enemies walking through walls and losing a nearby player (the path-finding
grid was empty because `mp_grid_add_rectangle` treated room coordinates as cell indices). B23 is verified
on host tests and PPSSPP; a PSP-3000 run is pending.

## What you need

- A PSP that can run homebrew (we test on a PSP-3000). This repository does not provide or link
  firmware, keys or tools for that.
- Linux or WSL with: [pspdev](https://github.com/pspdev/pspdev) (tested with GCC 15.2), CMake 3.16+,
  Ninja, Python 3.10+ with Pillow, `patch`, `curl`, `git`, FFmpeg.
- The .NET 8 SDK (Windows, Linux or macOS) for the GMX importer.
- The game project: [Pi0h1/HotlineMiami.gmx](https://github.com/Pi0h1/HotlineMiami.gmx), tested at
  revision `d7dc51008f3cfe7e9dcf4def6b7b9e809a0a9362`. It is a community-maintained project; its README
  states it is **not open source**, the game code is © Dennaton Games, and only free, non-commercial use is
  informally allowed. Respect those terms. Nothing from it is stored in this repository.

## Build

```bash
git clone https://github.com/SandstoneDev/butterscotch-psp.git
cd butterscotch-psp/psp
scripts/setup_deps.sh                       # pinned Butterscotch archive + UndertaleModTool

# 1. Your game project (outside this repository)
git clone https://github.com/Pi0h1/HotlineMiami.gmx.git ../../HotlineMiami.gmx
git -C ../../HotlineMiami.gmx checkout d7dc51008f3cfe7e9dcf4def6b7b9e809a0a9362
export GMX_DIR="$(realpath ../../HotlineMiami.gmx)/Source/GameMaker Studio 1.4"

# 2. Game data -> psp/out/data/metro.win (stays on your machine)
python3 scripts/build_data.py "$GMX_DIR"

# 3. Runner, host tests, PSP EBOOT and package
./build.sh out/data/metro.win
```

`psp/build.sh` downloads the pinned Butterscotch revision `0c94bfb05e3cb4b8946a38f8085747035dd37f94`, checks its SHA-256,
applies `psp/patches/` in order, builds and runs the host tests (CTest, a gameplay smoke test and the
path-finding grid test), builds the PSP EBOOT and packages `psp/out/BUTTERSCOTCH_METRO_B23/` (EBOOT.PBP, metro.win,
T8 textures, UI font bank, audio bank). Without an argument it only builds the runner and runs the tests.
Variables: `PSPDEV`, `BUILD_DIR`, `OUT_DIR`, `FFMPEG` (see the header of `psp/build.sh`).

The public pipeline reproduces our gameplay WAD byte for byte (SHA-256 `c252cdf4…` at the tested GMX revision).

Copy `psp/out/BUTTERSCOTCH_METRO_B23` to `ms0:/PSP/GAME/` on the memory stick. The package contains game data
generated from your copy: **do not share it.** On exit (START) the runner writes `play.log` next to
the EBOOT.

Optional diagnostic flags (empty files next to the EBOOT): `profile.flag` (detailed profile),
`body_cache_off.flag` / `body_cache_check.flag` (disable / verify the collision cache).

## Controls

| Input | Action |
|---|---|
| Analog stick | Walk (eight original directions) and aim direction |
| Hold L | Lock on to the enemy nearest to the aim; release to unlock |
| R | Attack / shoot |
| Square | Pick up / throw weapon |
| Cross (or D-pad up) | Finish / use |
| SELECT | Restart |
| START | Quit and save `play.log` |

## Performance on a real PSP-3000

Free-play runs at 333/166 MHz, 60 Hz logic with frame skipping. Different routes in each run, so this is
not a controlled A/B comparison. Emulator numbers are never used for performance claims.

| Build | Run, s | Shown FPS | Logic ticks/s | Skipped draws | FPS range (windows) |
|---|---:|---:|---:|---:|---|
| B17 | — | 19.31 | — | 67.79% | — |
| B19 | 29.1 | 23.30 | 59.99 | 61.16% | 7.6–33.5 |
| B20 | 47.5 | 19.21 | 59.98 | 67.97% | — |
| B21 | 42.2 | 17.65 | 59.86 | 70.51% | — |
| B22 | 31.2 | 25.75 | 59.99 | 57.08% | 16.0–37.7 |

B22 detail: Step 8.64 ms per logic tick on average, Draw preparation ~10.7 ms per shown frame, GE wait
tail ~0.08 ms, measured heap peak 9.1 MB, minimum free user memory 11.6 MB. More in
[psp/docs/hardware-results.md](psp/docs/hardware-results.md).

## How it works

```text
GMX project (yours)  -> psp/tools/prepare_metro_gmx.py  (local copy, boots straight into the test room)
                     -> psp/tools/pack_metro_atlas.py   (PSP-sized texture pages)
                     -> psp/tools/gmx-compiler          (GML -> GMS1 bytecode via UndertaleModLib, exact masks)
                     -> metro.win + T8 / UI / audio banks
Butterscotch (pinned) + psp/patches/ + psp/src/ (PSP backend)  -> EBOOT.PBP
```

| Path | What |
|---|---|
| `psp/src/` | PSP frontend (`psp_main.c`), GE renderer, audio, controls, HUD, profiler, collision cache, host tests |
| `psp/patches/` | Changes to the pinned Butterscotch source, applied in the order listed in `psp/build.sh` |
| `psp/tools/` | Python asset packers and checks, the .NET GMX importer |
| `psp/scripts/` | Dependency setup and the data pipeline |
| `psp/docs/` | [Developing](psp/docs/DEVELOPING.md), [Architecture](psp/docs/ARCHITECTURE.md), [Roadmap](psp/docs/ROADMAP.md), [Hardware results](psp/docs/hardware-results.md) |

## Licence

- Upstream Butterscotch (everything outside `psp/`) and `psp/patches/`: **AGPL-3.0** (`LICENSE`).
  Any EBOOT built from this repository contains Butterscotch and is distributed under AGPL-3.0 as a whole.
- Our own files in `psp/` (except `psp/patches/`) and the root README/CONTRIBUTING/AGENTS: **MIT**
  (`psp/LICENSE`).
- The GMX importer links UndertaleModLib (GPL-3.0); binaries of it are GPL-3.0.
- No licence here covers game code or assets. Details and credits: [psp/NOTICE.md](psp/NOTICE.md).

This is a free, non-commercial project: no donations, no paid builds, no ads.

## Credits

See [psp/NOTICE.md](psp/NOTICE.md). In short: Butterscotch (MrPowerGamerBR and contributors),
UndertaleModTool (UnderminersTeam), the HotlineMiami.gmx community project (Pi0h1 and contributors),
Dennaton Games for the original game, the pspdev/PSPSDK developers, PPSSPP (testing), FFmpeg (audio conversion).

PSP development notes we used and keep improving:
[SandstoneDev/psp-developer](https://github.com/SandstoneDev/psp-developer).

## Contributing

Forks and pull requests are welcome — read [CONTRIBUTING.md](CONTRIBUTING.md) and
[psp/docs/DEVELOPING.md](psp/docs/DEVELOPING.md) first. Never attach game files, built packages or
decompiled code to issues or pull requests.
