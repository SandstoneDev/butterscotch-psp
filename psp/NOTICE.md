# Notice: licences, third parties, credits

Not legal advice. This file explains what is in this repository, under which terms, and what is
deliberately not in it.

## What this repository contains

This repository is a fork of [Butterscotch](https://github.com/ButterscotchRunner/Butterscotch).
Paths below are relative to the repository root.

| Path | Content | Licence |
|---|---|---|
| everything outside `psp/`, except the root files named in the next row | The upstream Butterscotch runner, unmodified (its README is kept as `BUTTERSCOTCH_README.md`) | AGPL-3.0 (`LICENSE`) |
| `psp/src/`, `psp/tools/`, `psp/scripts/`, `psp/docs/`, `psp/*` files, root `README*`, `CONTRIBUTING.md`, `AGENTS.md` | Our own code and documentation | MIT (`psp/LICENSE`) |
| `psp/patches/` | Our modifications of the Butterscotch runner source | AGPL-3.0 (`LICENSE`) |
| `psp/tools/gmx-compiler/` | Our importer source; builds against UndertaleModLib | MIT source; built binaries are GPL-3.0 |

The PSP build currently applies `psp/patches/` to the pinned Butterscotch revision `0c94bfb05e3cb4b8946a38f8085747035dd37f94`
(downloaded and SHA-256 checked by `psp/build.sh`), not to the newer runner source at the root of this
fork. Moving the patches onto the fork's own tree is planned (see `psp/docs/ROADMAP.md`).

A PSP EBOOT built from this repository statically links Butterscotch and the patches, so the binary as
a whole is covered by AGPL-3.0: if you distribute such a runner, you must offer its complete
corresponding source.

## What this repository does NOT contain

- No game code (GML), no game assets (sprites, rooms, sounds, fonts), no compiled game WAD, no built
  package. They are generated locally by `psp/scripts/build_data.py` and `psp/build.sh` from the user's own
  checkout of the game project, and must not be redistributed.
- No PSP firmware, keys, official SDK material, or links to them.

Game-specific *facts* are present as plain identifiers and numbers: object/sprite/script names used to
select rooms and assets, SHA-1 digests and operand offsets of a few bytecode functions (used to verify
that a native fast path matches the exact stock code before it is enabled), sizes and hashes.

**Open point [lawyer]:** `psp/patches/metro-collision-b17.patch`, `psp/patches/metro-enemy-draw-b18.patch` and
`psp/patches/metro-draw-hot.patch` contain small native C equivalents of a few generic game routines
(line-sampled collision helpers, an enemy draw routine, a sprite-state predicate). They are enabled only
when the stock bytecode matches the recorded digest and fall back to the bytecode otherwise. If a
rightholder objects to them, they will be removed; the runner then executes the original bytecode.

## Trademarks

"Hotline Miami" is a trademark of its owners (Dennaton Games / Devolver Digital). "GameMaker" is a
trademark of YoYo Games. "PSP" and "PlayStation" are trademarks of Sony Interactive Entertainment.
They are used only to describe compatibility. This project is not affiliated with or endorsed by any of them.

## Non-commercial

This project is free and non-commercial. No donations, paid builds, early access or ads are connected
with it. Do not sell builds or charge for work on it.

## Third-party components and credits

| Component | Use here | Source | Licence |
|---|---|---|---|
| Butterscotch (MrPowerGamerBR and contributors) | The runner: VM, events, collisions, rooms | https://github.com/ButterscotchRunner/Butterscotch, revision `0c94bfb05e3cb4b8946a38f8085747035dd37f94` (downloaded at build time, SHA-256 checked) | AGPL-3.0 |
| Libraries vendored inside Butterscotch (stb, miniz, md5, sha1, base64) | Linked through Butterscotch | Butterscotch `vendor/` | Their own licences, see the Butterscotch tree |
| UndertaleModTool / UndertaleModLib (UnderminersTeam) | GML compiler and WAD writer for the importer | https://github.com/UnderminersTeam/UndertaleModTool, revision `6bfb619ee96bcdf9ac4b9d54f79b96d1681e0aed` (cloned by `psp/scripts/setup_deps.sh`) | GPL-3.0 |
| HotlineMiami.gmx (Pi0h1 and contributors) | Input game project, supplied by the user | https://github.com/Pi0h1/HotlineMiami.gmx, revision `d7dc51008f3cfe7e9dcf4def6b7b9e809a0a9362` | Not open source; code © Dennaton Games; informal non-commercial permission only |
| Hotline Miami (Dennaton Games, 2012) | The original game | — | Proprietary |
| pspdev toolchain and PSPSDK | Compiler, SDK headers and libraries | https://github.com/pspdev | GPL toolchain; PSPSDK BSD-style |
| GameMaker HTML5 runner (YoYo Games) | Read as a behavioural reference for runner semantics; no code copied | https://github.com/YoYoGames/GameMaker-HTML5 | © YoYo Games, all rights reserved |
| PPSSPP | Functional testing only; not distributed | https://github.com/hrydgard/ppsspp | GPL-2.0+ |
| FFmpeg | Audio conversion at build time; not distributed | https://ffmpeg.org | LGPL/GPL |
| Pillow | Image processing in the tools | https://python-pillow.org | MIT-CMU |

PSP development knowledge base used while writing this port:
[SandstoneDev/psp-developer](https://github.com/SandstoneDev/psp-developer).

## Takedown

If you are a rightholder and object to any file here, open an issue or contact the maintainer through
GitHub. Named files will be removed promptly.
