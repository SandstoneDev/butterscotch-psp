# Notes for coding agents

Read `README.md`, `CONTRIBUTING.md`, `psp/docs/DEVELOPING.md` and `psp/docs/ARCHITECTURE.md` before changing code.

- Never add game material (GML, sprites, rooms, sounds, built WADs/packages, screenshots of game art) or
  decompiler output to the repository. Generated data lives in `psp/out/` and `psp/external/`, both ignored.
- Runner changes go into `psp/patches/` (AGPL-3.0). Do not leave the only copy of a change in the derived
  build folder: `psp/build.sh` recreates it. The upstream runner at the repository root is not
  what the PSP build compiles yet (it uses the pinned revision + `psp/patches/`).
- Preserve original gameplay and visuals. No removal of bodies/effects, no simplified masks, no AI rule
  changes to hide bugs. Native fast paths need an exact bytecode guard and a fallback.
- Find the root cause first; check GameMaker semantics (the open GameMaker HTML5 runner is the usual
  reference), then write a failing host test, then fix.
- Emulator output is a yes/no signal only. Timing, FPS and memory claims require a PSP `play.log`.
  When asking a human for a hardware run, give a numbered list: what to press, where to go, how long,
  which file to bring back, what success looks like on screen.
- PSP development reference: https://github.com/SandstoneDev/psp-developer
