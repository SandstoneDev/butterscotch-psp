# Developing butterscotch-psp

Everything you need to continue the port after `git clone`. All commands below run from the `psp/`
folder of the repository; the repository root is the upstream Butterscotch runner. Read [ARCHITECTURE.md](ARCHITECTURE.md)
for the big picture and [ROADMAP.md](ROADMAP.md) for open work.

## 1. One-time setup

| Tool | Tested version | Notes |
|---|---|---|
| pspdev (psp-gcc, PSPSDK, `pspdev.cmake`) | GCC 15.2.0 | Install from https://github.com/pspdev/pspdev; `export PSPDEV=...` |
| CMake / Ninja | 3.31 / 1.12 | 3.16+ works |
| Python + Pillow | 3.13 | Tools and the data pipeline |
| .NET SDK | 8 or 9 (targets net8.0) | GMX importer; works on Windows, Linux, macOS |
| FFmpeg | any recent | Audio bank conversion |
| PPSSPP | 1.20.x | Optional, functional checks only |

On Windows, run `build.sh` inside WSL and `scripts/build_data.py` either in WSL (with .NET for Linux)
or in Windows Python; both read the same checkout.

```bash
scripts/setup_deps.sh               # external/UndertaleModTool + pinned Butterscotch archive
export GMX_DIR=".../HotlineMiami.gmx/Source/GameMaker Studio 1.4"
python3 scripts/build_data.py "$GMX_DIR"     # -> out/data/metro.win (+ .masks.json)
./build.sh out/data/metro.win                # -> out/<PACKAGE>/
```

## 2. Where things live

| Path | What |
|---|---|
| `patches/*.patch` | All changes to Butterscotch, applied in the order listed in `build.sh` |
| `src/psp_main.c` | PSP entry: boot, WAD load, 60 Hz scheduler with draw skipping, input, RAM log |
| `src/metro_ge*.c`, `metro_ge.h` | GE renderer: sprite batching, T8 texture pages, primitives |
| `src/metro_controls.*` | Analog stick → original 8-way keys, aim angle, L lock-on |
| `src/metro_audio.*` | PSP audio mixer for the packed sound bank |
| `src/metro_hud.*` | Temporary HUD (score/combo/banners) until general `draw_text` exists |
| `src/metro_profile.*` | Profiler and `play.log` writer |
| `src/metro_body_cache.*` | Exact cache for repeated collision pairs with motionless corpses |
| `src/vm_smoke.c`, `metro_playable_smoke.c`, `*_test.c` | Host tests (built by CMake, run by CTest / build.sh) |
| `tools/prepare_metro_gmx.py` | Copies the GMX project and applies the test-room bootstrap (see §6) |
| `tools/pack_metro_*.py` | Atlas pages, T8 textures, UI font bank, audio bank |
| `tools/gmx-compiler/` | C# importer: GMX → WAD16 with exact collision masks via UndertaleModLib |
| `tools/verify_gmx_masks.py`, `test_*.py` | Mask verification against the source PNGs, profiler tests |

`build.sh` creates a derived build folder (`$BUILD_DIR`, default `~/.cache/butterscotch-psp-build`):
`upstream/` (Butterscotch with patches applied), `host/` (host CMake build + tests), `psp/`
(EBOOT, PRX, linker map). It is recreated on every run - **never keep your only copy of a change there.**

## 3. Changing the runner (patch workflow)

```bash
B=${BUILD_DIR:-$HOME/.cache/butterscotch-psp-build}
./build.sh                                   # fresh upstream/ with all patches applied
cp -a "$B/upstream" "$B/upstream.before"     # snapshot before your edit
$EDITOR "$B/upstream/src/vm_builtins.c"      # edit, rebuild incrementally:
cmake --build "$B/host" && ctest --test-dir "$B/host" --output-on-failure
cmake --build "$B/psp"
# Save the change as a NEW patch and append it to the list in build.sh
(cd "$B" && diff -ruN upstream.before upstream) > patches/my-change.patch   # applies with -p1
```

Rules: keep one topic per patch, name it after what it does, and make it apply with
`patch -p1 --forward` on top of the previous ones. If you must edit an existing patch, regenerate it
from a tree that has only the patches before it applied, then re-run the whole `./build.sh`.

## 4. Tests

| Test | What it checks |
|---|---|
| `synthetic_room` (CTest) | VM/events/collisions on a generated fixture WAD (`host/data.win`) |
| `metro_room` (CTest) | Loads `host/metro.win`, a **small synthetic fixture** built from the room tiles — not the gameplay WAD |
| `body_cache` (CTest) and `body_cache_test <real metro.win>` | Cache vs. the uncached narrow phase, synthetic and with real masks |
| `metro_playable_smoke <real metro.win> [off]` | Gameplay: move + camera, death by enemy, restart, attack, room-clear gate; `off` disables the body cache |
| `tools/test_gmx_masks.py`, `test_gmx_real_masks.py`, `verify_gmx_masks.py` | Importer masks equal the source PNG pixels |
| `tools/test_b20_profile.py` | Profiler arithmetic with a fake clock |

Pass the **real gameplay WAD** (`out/data/metro.win`) to the real-mask and smoke tests; `host/metro.win`
does not contain the gameplay objects. Test new behaviour with a failing test first, and check a test
by breaking the code on purpose (it must go red).

## 5. Running

**PPSSPP** (functional only): load `out/<PACKAGE>/EBOOT.PBP`. Use it to answer yes/no questions: boots,
no crash, expected log lines, correct pixels with the software renderer. Its timings, FPS, memory and
counters are not hardware results.

**Real PSP**: copy `out/<PACKAGE>/` to `ms0:/PSP/GAME/`. Play, then press START: the RAM log is written
to `play.log` next to the EBOOT (a power-off loses it). Optional empty files next to the EBOOT:
`profile.flag` (detailed passes), `body_cache_off.flag`, `body_cache_check.flag` (re-run the original
check on every cache hit and count mismatches). Never add per-frame file writes: card I/O stalls the game.

Reading `play.log`:

- `pace` lines: duration / ticks / presented / skipped. Compute FPS from the sums, not by averaging averages.
- `step_window.total_us / ticks` is Step time per logic tick; older `perf.step_avg_us` is per shown
  frame and may include several catch-up ticks.
- `step_peak kind=all` is the longest real tick; `sampled` ticks carry the nested breakdown (about 1/4
  of ticks); `restart` is the room-restart handler. Nested AI/query/mask times overlap — never add them
  up. Fields that were not sampled are `-1`, which means unknown, not zero.
- `prof_collision_pair` / `step_mask_peak` are top-N samples, not a full log of every query.

## 6. Deliberate test-room changes (remember them for the full game)

`tools/prepare_metro_gmx.py` edits a *copy* of the project so it boots straight into the Metro
downstairs room:

- A bootstrap object initialises the globals the menus normally set; surfaces are disabled.
- A reduced `objEffector` (input/retry without desktop DLLs or `game_save`).
- The player Create event no longer expects a carried-over player.
- The exit sets `global.metro_complete` instead of loading the next room.
- Path-finding setup marks solid instances with `mp_grid_add_rectangle` over their bounding boxes
  instead of `mp_grid_add_instances(...,1)`; correct only for rectangular masks — revisit when other rooms come in.
- Gore is drawn per object while surfaces are disabled.

Two frame PNGs (`sprBoss2ThrowKnife` frame 6, `sprPKillDart` frame 10) were empty in one local checkout;
`build_data.py` passes them to the importer as explicit unknown masks only when they really are empty
in yours. Do not widen that list to make a build pass.

## 7. Hard-won PSP rules for this codebase

- Measure on hardware before choosing an optimisation; Metro is currently Step-bound (AI + collision
  queries + exact masks), not GE-bound, but verify that for every new scene.
- Keep the log in RAM; write once at exit.
- No allocation in per-query hot paths; static tables sized up front.
- Every native fast path is guarded by name + length + SHA-1 of the exact stock bytecode and falls back
  to the VM when it does not match.
- More PSP-specific lessons: https://github.com/SandstoneDev/psp-developer
