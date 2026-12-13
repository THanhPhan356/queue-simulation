#!/usr/bin/env bash
set -euo pipefail

NETANIM_DIR="${1:-$HOME/ns3/netanim}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PATCH_FILE="$SCRIPT_DIR/netanim-link-contrast.patch"

if [ ! -f "$NETANIM_DIR/src/animlink.cpp" ]; then
    echo "Error: cannot find $NETANIM_DIR/src/animlink.cpp" >&2
    exit 1
fi

cd "$NETANIM_DIR"
if patch -p1 --dry-run --silent --forward < "$PATCH_FILE" >/dev/null 2>&1; then
    patch -p1 --forward < "$PATCH_FILE"
elif patch -p1 --dry-run --silent --reverse < "$PATCH_FILE" >/dev/null 2>&1; then
    echo "Link contrast patch already applied."
else
    echo "Error: animlink.cpp differs; patch was not applied." >&2
    exit 1
fi

cmake -S . -B build
cmake --build build --target netanim -j"$(nproc)"
echo "Done. Restart NetAnim to show opaque blue links (2.2 px)."
