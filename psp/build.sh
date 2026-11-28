#!/usr/bin/env bash
# Build the Butterscotch PSP runner, run the host tests and (optionally)
# package an EBOOT folder for a GameMaker Studio 1.4 WAD16 you built yourself.
#
#   GMX_DIR=/path/to/gmx ./build.sh                 # runner + host tests only
#   GMX_DIR=/path/to/gmx ./build.sh out/data/metro.win   # + PSP package
#
# Environment:
#   GMX_DIR    "Source/GameMaker Studio 1.4" folder of your GMX project checkout (required)
#   PSPDEV     pspdev toolchain prefix (default: $HOME/pspdev)
#   BUILD_DIR  derived build folder (default: $HOME/.cache/butterscotch-psp-build)
#   OUT_DIR    package output folder (default: ./out)
#   FFMPEG     ffmpeg executable used to convert audio (default: ffmpeg in PATH)
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
build_dir="${BUILD_DIR:-$HOME/.cache/butterscotch-psp-build}"
out_dir="${OUT_DIR:-$root/out}"
export PSPDEV="${PSPDEV:-$HOME/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
: "${GMX_DIR:?Set GMX_DIR to the 'Source/GameMaker Studio 1.4' folder of your GMX checkout}"
[[ -f "$GMX_DIR/HotlineMiami.project.gmx" ]] || { echo "GMX_DIR has no project file: $GMX_DIR" >&2; exit 2; }
command -v psp-gcc >/dev/null || { echo "psp-gcc not found; install pspdev and set PSPDEV" >&2; exit 2; }

revision=0c94bfb05e3cb4b8946a38f8085747035dd37f94
archive="$root/external/butterscotch-${revision:0:7}.tar.gz"
mkdir -p "$root/external"
if [[ ! -f "$archive" ]]; then
    curl -fsSL --retry 2 -o "$archive" \
        "https://codeload.github.com/ButterscotchRunner/Butterscotch/tar.gz/$revision"
fi
echo "fd026d97e17a07bef5340adfc3d18c7d44d68c87028e20aa8bec1a693b3c4364  $archive" | sha256sum -c -

patches=(
    finite-camera-projection.patch
    metro-profile-vm.patch
    metro-views.patch
    metro-collision.patch
    metro-tile-culling.patch
    metro-draw-hot.patch
    metro-collision-b16.patch
    metro-collision-b17.patch
    metro-enemy-draw-b18.patch
    metro-primitives-b19.patch
    metro-step-b20.patch
    metro-body-cache-b22.patch
    metro-mpgrid-b23.patch
)

rm -rf "$build_dir/upstream"
mkdir -p "$build_dir/upstream" "$build_dir/host"
tar -xzf "$archive" --strip-components=1 -C "$build_dir/upstream"
for p in "${patches[@]}"; do
    patch --batch --forward -s -d "$build_dir/upstream" -p1 < "$root/patches/$p"
done
cp "$root"/src/* "$build_dir/"
python3 "$root/tools/make_fixture.py" "$build_dir/host/data.win"
python3 "$root/tools/make_metro.py" "$GMX_DIR" "$build_dir/host/metro.win"

# Keep the local build path (and user name) out of binaries; makes builds reproducible.
prefix_map="-ffile-prefix-map=$build_dir=."

cmake -S "$build_dir" -B "$build_dir/host" -G Ninja \
    -DBUTTERSCOTCH_SOURCE="$build_dir/upstream" -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS="$prefix_map"
cmake --build "$build_dir/host"
ctest --test-dir "$build_dir/host" --output-on-failure

cmake -S "$build_dir" -B "$build_dir/psp" -G Ninja \
    -DBUTTERSCOTCH_SOURCE="$build_dir/upstream" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake" \
    -DCMAKE_C_FLAGS="$prefix_map"
cmake --build "$build_dir/psp" 2>&1 | tee "$build_dir/psp/build.log"
if grep -qi 'stubs out of order' "$build_dir/psp/build.log"; then
    echo "PSP import stubs out of order" >&2
    exit 1
fi

if [[ $# -eq 0 ]]; then
    echo "Runner built: $build_dir/psp/EBOOT.PBP (no WAD given, nothing packaged)"
    exit 0
fi
wad="$1"
[[ -f "$wad" ]] || { echo "WAD not found: $wad" >&2; exit 2; }

"$build_dir/host/metro_playable_smoke" "$wad"
if [[ -x "$build_dir/host/metro_grid_test" ]]; then
    "$build_dir/host/metro_grid_test" "$wad"    # path-finding grid vs. GameMaker semantics
fi

ffmpeg="${FFMPEG:-ffmpeg}"
command -v "$ffmpeg" >/dev/null || { echo "ffmpeg not found; set FFMPEG" >&2; exit 2; }

package="$out_dir/BUTTERSCOTCH_METRO_B23"
mkdir -p "$package"
cp "$build_dir/psp/EBOOT.PBP" "$package/"
cp "$wad" "$package/metro.win"
if [[ -f "$wad.masks.json" ]]; then
    cp "$wad.masks.json" "$package/metro.win.masks.json"
fi
python3 "$root/tools/pack_metro_t8.py" "$package/metro.win" "$package/metro.t8"
python3 "$root/tools/pack_metro_ui.py" "$GMX_DIR/fonts" "$package/metro-ui.dat"
python3 "$root/tools/pack_metro_audio.py" "$GMX_DIR" "$package/metro.audio" --ffmpeg "$ffmpeg"
echo "Package ready: $package (personal use only - do not share it, it contains game data)"
