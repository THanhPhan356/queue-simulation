#!/usr/bin/env bash
set -euo pipefail

NETANIM_DIR="${1:-$HOME/ns3/netanim}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PATCH_FILE="$SCRIPT_DIR/netanim-envelope.patch"

if [ ! -f "$NETANIM_DIR/src/animpacket.cpp" ]; then
    echo "Error: cannot find $NETANIM_DIR/src/animpacket.cpp"
    echo "Usage: $0 /path/to/netanim"
    exit 1
fi

if [ ! -f "$NETANIM_DIR/src/animpacket.cpp.orig" ]; then
    cp "$NETANIM_DIR/src/animpacket.cpp" "$NETANIM_DIR/src/animpacket.cpp.orig"
fi

cd "$NETANIM_DIR"
if patch -p1 --dry-run --silent -N < "$PATCH_FILE" >/dev/null 2>&1; then
    patch -p1 -N < "$PATCH_FILE"
    echo "Applied netanim-envelope.patch"
else
    echo "Patch already applied (or animpacket.cpp differs); skipping patch step."
fi

mkdir -p build
cd build
cmake ..
cmake --build . -j"$(nproc)"
echo "Done. Binary: $NETANIM_DIR/build/netanim"
