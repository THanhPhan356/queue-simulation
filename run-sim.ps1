param(
    [string]$SimArgs = "",
    [string]$Distro = "Ubuntu-24.04",
    [string]$Ns3Dir = '$HOME/ns3/ns-3.47',
    [switch]$OpenBrowser
)

$ErrorActionPreference = "Stop"
$WorkDirWin = Split-Path -Parent $MyInvocation.MyCommand.Path

$BashCmd = @'
set -e
WIN_DIR="$(wslpath -a "$1")"
NS3_DIR="$(eval echo "$2")"
SIM_ARGS="$3"

if [ ! -x "$NS3_DIR/ns3" ]; then
    echo "Khong tim thay $NS3_DIR/ns3. Hay truyen dung -Ns3Dir." >&2
    exit 1
fi

rm -f "$NS3_DIR/scratch/multipath-queue.cc"
rm -rf "$NS3_DIR/scratch/multipath-queue"
mkdir -p "$NS3_DIR/scratch/multipath-queue"
cp -f "$WIN_DIR/src/"*.h "$WIN_DIR/src/"*.cc "$NS3_DIR/scratch/multipath-queue/"
if [ -d "$WIN_DIR/netanim-icons" ]; then
    mkdir -p "$NS3_DIR/netanim-icons"
    cp -f "$WIN_DIR/netanim-icons/"*.png "$NS3_DIR/netanim-icons/" 2>/dev/null || true
fi

cd "$NS3_DIR"
./ns3 run "multipath-queue $SIM_ARGS"

mkdir -p "$WIN_DIR/results"
cp -f results/network-summary.csv results/flow-results.csv results/source-results.csv results/queue-results.csv results/link-results.csv results/flowmon.xml "$WIN_DIR/results/" 2>/dev/null || true
cp -f results/anim-trace.json results/anim-data.js "$WIN_DIR/results/" 2>/dev/null || true
cp -f sim-*.xml multipath-queue.xml multipath-routes.xml "$WIN_DIR/" 2>/dev/null || true
'@

$PrevEncoding = $OutputEncoding
$OutputEncoding = [System.Text.UTF8Encoding]::new($false)
try {
    $BashCmdUnix = $BashCmd -replace "`r`n", "`n"
    $BashCmdUnix | wsl -d $Distro -- bash -s -- $WorkDirWin $Ns3Dir $SimArgs
    if ($LASTEXITCODE -ne 0) {
        throw "WSL ns-3 simulation failed with exit code $LASTEXITCODE"
    }
}
finally {
    $OutputEncoding = $PrevEncoding
}

if ($OpenBrowser) {
    Start-Process (Join-Path $WorkDirWin "animation.html")
}
