"""Build the gameplay WAD16 from YOUR GMX checkout (Windows, Linux or macOS).

    python3 scripts/build_data.py "/path/to/HotlineMiami.gmx/Source/GameMaker Studio 1.4"

Steps: copy + prepare the project (prepare_metro_gmx.py), pack the atlas,
build the .NET importer, compile the WAD, verify every collision mask against
the source PNGs. Output goes to out/data/ and is game data: keep it private.
Requires Python 3.10+ with Pillow, the .NET 8 SDK and scripts/setup_deps.sh.
"""

from argparse import ArgumentParser
from pathlib import Path
import json
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"


def run(*cmd):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True)


def empty_mask_allowlist(gmx, work):
    """Keep only allowlisted frames whose PNG really is empty in this checkout.

    Some local checkouts carry two zero-byte frame PNGs; a clean clone has valid
    ones. The importer rejects unused allowlist entries, so pass only true ones.
    """
    wanted = json.loads((TOOLS / "metro-b19-empty-mask-allowlist.json").read_text(encoding="utf-8"))
    empty = []
    for entry in wanted:
        sprite, frame = entry.rsplit(":", 1)
        png = gmx / "sprites" / "images" / f"{sprite}_{frame}.png"
        if not png.exists() or png.stat().st_size == 0:
            empty.append(entry)
    if not empty:
        return []
    path = work / "empty-mask-allowlist.json"
    path.write_text(json.dumps(empty, indent=2), encoding="utf-8")
    print(f"Empty source frames kept as explicit unknown masks: {', '.join(empty)}")
    return ["--empty-mask-allowlist", path]


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("gmx", type=Path, help='"Source/GameMaker Studio 1.4" folder of the GMX checkout')
    parser.add_argument("--out", type=Path, default=ROOT / "out" / "data")
    parser.add_argument("--utmt", type=Path, default=ROOT / "external" / "UndertaleModTool")
    args = parser.parse_args()

    gmx = args.gmx.resolve()
    if not (gmx / "HotlineMiami.project.gmx").is_file():
        sys.exit(f"No HotlineMiami.project.gmx in {gmx}")
    if not (args.utmt / "UndertaleModLib").is_dir():
        sys.exit(f"UndertaleModTool not found at {args.utmt}; run scripts/setup_deps.sh")

    out = args.out.resolve()
    work = out / "work"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    py = sys.executable

    prepared = work / "gmx"
    run(py, "-X", "utf8", TOOLS / "prepare_metro_gmx.py", gmx, prepared)
    project = prepared / "HotlineMiami.project.gmx"
    atlas = work / "atlas"
    run(py, "-X", "utf8", TOOLS / "pack_metro_atlas.py", project, atlas)

    csproj = TOOLS / "gmx-compiler" / "MetroGmx.csproj"
    run("dotnet", "build", csproj, "-c", "Release", f"-p:UndertaleModToolDir={args.utmt.resolve()}")
    compiler = TOOLS / "gmx-compiler" / "bin" / "Release" / "net8.0" / "MetroGmx.dll"
    wad = out / "metro.win"
    run("dotnet", compiler, project, atlas / "atlas.json", wad, *empty_mask_allowlist(gmx, work))
    run(py, "-X", "utf8", TOOLS / "verify_gmx_masks.py", wad, project)
    print(f"WAD ready: {wad}  (game data - personal use only, do not share)")


if __name__ == "__main__":
    main()
