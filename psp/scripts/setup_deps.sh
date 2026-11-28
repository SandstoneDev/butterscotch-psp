#!/usr/bin/env bash
# Fetch the pinned third-party sources into ./external (never committed).
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
mkdir -p "$root/external"

utmt_rev=6bfb619ee96bcdf9ac4b9d54f79b96d1681e0aed
utmt="$root/external/UndertaleModTool"
if [[ ! -d "$utmt/.git" ]]; then
    git clone --filter=blob:none https://github.com/UnderminersTeam/UndertaleModTool.git "$utmt"
fi
git -C "$utmt" fetch --quiet origin "$utmt_rev" || true
git -C "$utmt" -c advice.detachedHead=false checkout --quiet "$utmt_rev"
# UndertaleModLib needs the Underanalyzer submodule (IGMVariable, IGMCode, ...).
git -C "$utmt" submodule update --init --recursive
echo "UndertaleModTool at $(git -C "$utmt" rev-parse HEAD)"

bs_rev=0c94bfb05e3cb4b8946a38f8085747035dd37f94
archive="$root/external/butterscotch-${bs_rev:0:7}.tar.gz"
if [[ ! -f "$archive" ]]; then
    curl -fsSL --retry 2 -o "$archive" "https://codeload.github.com/ButterscotchRunner/Butterscotch/tar.gz/$bs_rev"
fi
echo "fd026d97e17a07bef5340adfc3d18c7d44d68c87028e20aa8bec1a693b3c4364  $archive" | sha256sum -c -
