# Architecture

## Data path

```text
GMX project (user's checkout, read-only)
  -> tools/prepare_metro_gmx.py   copy + bootstrap straight into the test room
  -> tools/pack_metro_atlas.py    sprite frames + room tiles on 512x512 PNG pages + atlas.json
  -> tools/gmx-compiler           GMX XML + GML -> GameMaker Studio 1 bytecode (WAD16) via UndertaleModLib,
                                  exact per-frame collision masks built from the source PNGs
  -> metro.win                    gameplay WAD
  -> tools/pack_metro_t8.py       lossless swizzled 8-bit paletted (T8) GE texture pages
  -> tools/pack_metro_ui.py       glyph bank for the temporary HUD
  -> tools/pack_metro_audio.py    PCM sound/music bank (FFmpeg)
Butterscotch (pinned) + patches/ + src/  -> EBOOT.PBP
```

The runner never reads PNGs at run time: textures come from the T8 bank, masks from the WAD.

## Runtime (PSP)

- `psp_main.c` boots, parses the WAD chunk by chunk (logging each phase), creates the Butterscotch
  `Runner`, then runs a fixed **60 Hz logic scheduler**: it executes every Step tick on time and skips
  drawing when it falls behind, so the game never slows down. Draw goes through the GE renderer.
- `metro_ge_renderer.c` implements Butterscotch's renderer interface on sceGu: batched sprites from T8
  pages with CLUTs, lines/triangles/circles (`draw_circle_color` light pools in one GE pass), blend modes.
- `metro_controls.c` maps the analog stick to the original eight-direction keys and a continuous aim
  angle; L locks the mouse target to an on-screen enemy by instance ID (re-validated every Step/Draw).
- `metro_profile.c` records pace, Step/Draw/GE timing, sampled per-tick breakdowns, peaks, memory and
  cache counters into a 1 MiB RAM buffer, written to `play.log` on START.

## Runner patches (in apply order)

| Patch | Purpose |
|---|---|
| `finite-camera-projection` | Keep a finite projection for views without a viewport yet |
| `metro-profile-vm` | Profiler hooks around VM/script/AI intervals |
| `metro-views` | Room-space aim target independent of the camera; WAD16 CodeLocals parsing fix |
| `metro-collision` | Solid scans that read live geometry; bbox cache keyed on sprite bounds/origin |
| `metro-tile-culling` | Skip per-tile layer lookups in untouched rooms |
| `metro-draw-hot` | Verified native path for the stock solid/wall Draw events (exact bytecode match) |
| `metro-collision-b16` | Spatial-grid candidate enumeration for collision queries, profile counters |
| `metro-collision-b17` | Bounding-box cache, point probes, native line-collision helpers (exact bytecode match) |
| `metro-enemy-draw-b18` | Verified native path for melee enemy Draw events |
| `metro-primitives-b19` | Missing primitives (triangles/lines) |
| `metro-step-b20` | Per-tick Step profiling and peak capture |
| `metro-body-cache-b22` | Hook for the exact motionless-corpse pair cache (`src/metro_body_cache.c`) |
| later patches | See the list in `build.sh` and the comments added inside each patch |

**Native fast paths** (draw-hot, b17, b18) only replace a bytecode function when its name, length and
SHA-1 match the stock code exactly, and they must be observably identical (same side effects, order,
restored state). Otherwise the VM runs the bytecode. Correctness oracle for runner semantics:
GameMaker's own behaviour (the open GameMaker HTML5 runner is the reference Butterscotch follows), not
just "same as the previous build".

## Memory and timing facts (PSP-3000, measured)

- Heap peak ~9.1 MB in Metro, minimum free user memory ~11.6 MB; static tables, GE lists and stacks are
  outside `mallinfo`. Do not treat 64 MB as free heap for the whole game.
- Metro is Step-bound: ~8.6 ms per logic tick average with spikes from AI line-of-sight and exact-mask
  queries; Draw preparation ~10.7 ms per shown frame.
