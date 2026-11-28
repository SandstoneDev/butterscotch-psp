# Roadmap

Goal: the whole game with its original visuals and gameplay on a PSP-3000, at a stable 30 shown FPS
with 60 Hz logic (frame skipping allowed, slow motion not). Not there yet.

## Now: correctness in Metro downstairs

- [x] Enemy movement through walls and chasing enemies losing a nearby player: `mp_grid_add_rectangle`
      treated room coordinates as cell indices, so the path-finding grid was empty (B23,
      `metro-mpgrid-b23.patch`). Verified on host tests and PPSSPP; **PSP-3000 run pending**.
- [ ] Move `psp/patches/` from the pinned Butterscotch revision onto this fork's own runner tree
      (newer upstream; most patches apply, a few hunks in `vm.c` / `collision.h` need manual merging),
      then build from the repository root instead of a downloaded archive. Re-test on hardware.
- [ ] Hardware run of the body cache in check mode (`body_cache_check.flag`) to compare every hit with
      the uncached check on a real PSP.
- [ ] Stable 30 FPS: profile AI line-of-sight (`scrLook`/`scrChargeSearch`) and exact-mask queries on
      hardware first, then optimise with exact-match guards. No visual or rule simplifications.

## Next: the full Metro chapter

1. Import both station rooms, original room order and `persistent`; carry the single player between rooms.
2. Real `game_save` / `game_load` checkpoints (independent copy of instances, variables, arrays, DS,
   paths, grids, alarms, cameras, persistent rooms). Butterscotch's saved-room state moves ownership and
   is not a checkpoint.
3. Restore the original `objEffector` / `objTransitioner` flow; remove the test spawn.
4. Atlas pages and frames for the briefcase, train and car sequences; check memory on hardware.
5. Train wave (`objTrain`, `objSubwayDoor`) and the exit to the next area.

## Later: the rest of the game

- Persistent settings, scores and unlocks (the file system is RAM-only today).
- Surfaces / render targets with correct lifetime; colour accuracy (RGB565 framebuffer today; evaluate RGB8888 cost).
- General `draw_text` and all fonts; all sounds and streamed music.
- Sprites and backgrounds larger than the PSP texture limit (split without changing pixels).
- Original start, mask selection, story sequences, all rooms and endings — tested by playing routes.
- Replace `mp_grid_add_rectangle` bounding boxes in path-finding setup by exact `mp_grid_add_instances`
  semantics once non-rectangular solids appear.
