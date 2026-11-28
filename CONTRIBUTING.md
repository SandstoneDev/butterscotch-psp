# Contributing

Thanks for helping. Start with [docs/DEVELOPING.md](psp/docs/DEVELOPING.md) (setup, workflow, tests) and
[docs/ARCHITECTURE.md](psp/docs/ARCHITECTURE.md) (how the pieces fit). Open work is in
[docs/ROADMAP.md](psp/docs/ROADMAP.md) and the issue tracker.

## Hard rules

1. **No game material, ever.** Do not commit, attach or link: GML from the game project, sprites,
   rooms, sounds, fonts, compiled `.win` files, built packages (`EBOOT.PBP` + data), screenshots or
   videos made of game assets, memory dumps. Issues: attach `play.log` only.
2. **No decompiler output** and nothing written by mirroring decompiled code of any commercial binary.
3. **No console SDK material, firmware, keys** or links to them. Say "a PSP that runs homebrew".
4. **No money.** No donation links, paid builds or ads in this repository, its issues or its releases.
5. **Keep the original game behaviour.** Optimisations must produce the same result as the stock
   bytecode: do not remove bodies, blood or effects, do not simplify collision masks, do not change AI
   rules to hide a bug. Every native fast path needs an exact-match guard and a bytecode fallback.
6. **Performance claims come from a real PSP.** PPSSPP is fine for "does it run / is the output
   correct", never for milliseconds, FPS or memory.

## Pull requests

- One topic per PR. Describe the change, how you tested it (host tests, PPSSPP functional run, PSP
  hardware run with `play.log` figures) and what you could not test.
- Changes to the runner go into `psp/patches/`: either a new patch appended to the list in `psp/build.sh`,
  or a regenerated existing patch (see DEVELOPING.md). Keep patches applying cleanly to the pinned
  Butterscotch revision.
- Run `psp/build.sh` (tests) before pushing. Add a host test for every behaviour you fix.
- By contributing you agree that your code in `psp/src/`, `psp/tools/`, `psp/scripts/`, `psp/docs/` is MIT and your
  changes in `psp/patches/` and in the upstream runner tree are AGPL-3.0.

## Reporting bugs

Include: build number (first line of `play.log`), console model, what you did, what you expected,
what happened, and the `play.log` from the EBOOT folder. Do not attach game files.
