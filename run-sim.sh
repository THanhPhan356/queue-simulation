#!/usr/bin/env bash
set -euo pipefail

NS3_DIR="${NS3_DIR:-$HOME/ns3/ns-3.47}"
REPO_DIR="$(pwd)"
SIM_ARGS="${*:-}"

rm -f "$NS3_DIR/scratch/multipath-queue.cc"
rm -rf "$NS3_DIR/scratch/multipath-queue"
mkdir -p "$NS3_DIR/scratch/multipath-queue"
cp -f "$REPO_DIR/src/"*.h "$REPO_DIR/src/"*.cc "$NS3_DIR/scratch/multipath-queue/"
if [ -d "$REPO_DIR/netanim-icons" ]; then
    mkdir -p "$NS3_DIR/netanim-icons"
    cp -f "$REPO_DIR/netanim-icons/"*.png "$NS3_DIR/netanim-icons/" 2>/dev/null || true
fi

cd "$NS3_DIR"
./ns3 run "multipath-queue $SIM_ARGS"

mkdir -p "$REPO_DIR/results"
cp -f results/network-summary.csv results/flow-results.csv results/source-results.csv \
      results/queue-results.csv results/link-results.csv results/flowmon.xml \
      results/anim-trace.json results/anim-data.js "$REPO_DIR/results/" 2>/dev/null || true
cp -f sim-*.xml multipath-queue.xml multipath-routes.xml "$REPO_DIR/" 2>/dev/null || true
