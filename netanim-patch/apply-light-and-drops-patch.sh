#!/usr/bin/env bash
set -euo pipefail

NETANIM_DIR="${1:-$HOME/ns3/netanim}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PATCH_FILE="$SCRIPT_DIR/netanim-light-and-drops.patch"

if [ ! -f "$NETANIM_DIR/src/main.cpp" ]; then
    echo "Error: cannot find $NETANIM_DIR/src/main.cpp" >&2
    exit 1
fi

cd "$NETANIM_DIR"
if patch -p1 --dry-run --silent --forward < "$PATCH_FILE" >/dev/null 2>&1; then
    patch -p1 --forward < "$PATCH_FILE"
    echo "Applied netanim-light-and-drops.patch"
elif patch -p1 --dry-run --silent --reverse < "$PATCH_FILE" >/dev/null 2>&1; then
    echo "Light theme & drop-visuals patch already applied."
else
    echo "Error: NetAnim source differs; patch was not applied." >&2
    exit 1
fi

cmake -S . -B build
cmake --build build --target netanim -j"$(nproc)"
echo "Done. Binary: $NETANIM_DIR/build/netanim (default light theme + red drop envelopes)"
