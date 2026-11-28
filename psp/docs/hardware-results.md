# Hardware results (PSP-3000)

All figures come from `play.log` of free-play runs on a physical PSP-3000 at CPU 333 MHz / bus 166 MHz,
realtime 60 Hz logic with draw skipping. Routes, number of deaths and bodies differ between runs, so no
row is a controlled A/B comparison with another. PPSSPP figures are never used here.

| Build | Change | Run, s | Shown frames / ticks | Shown FPS | Ticks/s | Skipped draws | Restarts |
|---|---|---:|---:|---:|---:|---:|---:|
| B17 | Collision bbox cache, native line helpers | — | — | 19.31 | — | 67.79% | — |
| B19 | Exact source masks restored, primitives, RAM log | 29.136 | 679 / 1748 | 23.30 | 59.99 | 61.16% | — |
| B20 | Per-tick Step profiler | 47.465 | 912 / 2847 | 19.21 | 59.98 | 67.97% | 23 |
| B21 | Analog stick + L lock-on controls | 42.202 | 745 / 2526 | 17.65 | 59.86 | 70.51% | 2 |
| B22 | Exact cache for motionless-corpse collision pairs | 31.190 | 803 / 1871 | 25.75 | 59.99 | 57.08% | 4 |

## B22 detail

- FPS per profiler window: 15.98 – 37.65 (no stable 30 yet). Max logic lag 74.9 ms, longest shown
  frame 216.9 ms.
- Step: 8.64 ms per logic tick on average. Longest tick 38.9 ms (a restart tick; the restart handler
  alone 35.6 ms). Largest single exact-mask pair: 2.52 ms (corpse vs. locker, 187 cells).
- Draw preparation/submit ~10.67 ms per shown frame; GE wait tail ~0.084 ms (a small tail does not mean
  the GE is free).
- Body cache: 3994 lookups, 2968 eligible, 2949 reused, 19 misses, 4 resets; run in exact mode
  (not hardware-verified against the uncached check — use `body_cache_check.flag` for that).
- Memory: measured heap peak 9,124,440 B; minimum free user memory 11,577,088 B.
- RAM log saved completely on START (106,635 B, 0 dropped).

## Earlier findings that drive the work

- B20 attack peak (no restart): one tick Step 48.8 ms, AI 44.4 ms inclusive, collision queries 26.0 ms,
  exact masks 9.9 ms; one stationary melee enemy issued 238 `place_free` calls in that tick.
- B21: long drops to 5–7 FPS with many corpses next to furniture; `place_free` of motionless bodies
  dominated collision time — this led to the B22 cache.
