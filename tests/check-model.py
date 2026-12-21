"""Integration checks against the compiled NS-3 6-router (1/2/3 branches) Open Jackson Network."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument(
    "--binary",
    default="~/ns3/ns-3.47/build/scratch/multipath-queue/ns3.47-multipath-queue-default",
    type=Path,
)
args = parser.parse_args()
binary = args.binary.expanduser().resolve()
env = dict(os.environ)
lib_dir = next((p / "lib" for p in binary.parents if (p / "lib").is_dir()), binary.parent.parent / "lib")
env["LD_LIBRARY_PATH"] = str(lib_dir) + ":" + env.get("LD_LIBRARY_PATH", "")


def run(name, **options):
    params = dict(
        queueMode="mm1",
        totalGamma=800,
        duration=8,
        drainTime=1,
        warmup=1,
        animation=0,
        webAnim=0,
        pcap=0,
        RngRun=1,
    )
    params.update(options)
    with tempfile.TemporaryDirectory(prefix="queue-model-") as directory:
        cmd = [str(binary)] + [f"--{k}={v}" for k, v in params.items()]
        process = subprocess.run(
            cmd, cwd=directory, env=env, text=True, capture_output=True, timeout=60
        )
        assert process.returncode == 0, f"{name}: {process.stdout}\n{process.stderr}"
        root = Path(directory)

        def rows(filename, key):
            with (root / "results" / filename).open() as stream:
                return {row[key]: row for row in csv.DictReader(stream)}

        with (root / "results" / "network-summary.csv").open() as stream:
            summary = next(csv.DictReader(stream))

        result = dict(
            summary=summary,
            source=rows("source-results.csv", "sourceId"),
            queues=rows("queue-results.csv", "queue"),
            links=rows("link-results.csv", "link"),
        )
        if params["webAnim"]:
            result["trace"] = json.loads((root / "results/anim-trace.json").read_text())
        if params["animation"]:
            xml_name = params.get("xmlFile", f"sim-{params['queueMode']}.xml")
            result["xml"] = ET.parse(root / xml_name).getroot()
        return result


# 1. M/M/1 low load: exact packet conservation across all 6 routers (1/2/3 branches), 0% loss
mm1_low = run("M/M/1 low load", queueMode="mm1", totalGamma=800, animation=1, webAnim=1)
assert int(mm1_low["summary"]["lostPackets"]) == 0
for row in mm1_low["source"].values():
    assert int(row["txPackets"]) > 0
    assert int(row["rxPackets"]) == int(row["txPackets"])

links = mm1_low["links"]
tx = lambda name: int(links[name]["txPackets"])
assert tx("pc1_input") == tx("pc1_to_R1") + tx("pc1_to_R2_v")
assert tx("pc2_input") == tx("pc2_to_R4") + tx("pc2_to_R2_v")
assert tx("R1_service") == tx("pc1_to_R1")
assert tx("R2_service") == tx("pc1_to_R2_h") + tx("pc2_to_R2_h")
assert tx("R2_service") == tx("R2_to_R3") + tx("R2_to_R5_v")
assert tx("R4_service") == tx("pc2_to_R4")
assert tx("R5_service") == tx("R4_service") + tx("R2_to_R5_h")
assert tx("R5_service") == tx("R5_to_R6") + tx("R5_to_R3_v")
assert tx("R3_service") == tx("R2_to_R3") + tx("R5_to_R3_h")
assert tx("R6_service") == tx("R5_to_R6")
assert tx("to_server") == tx("R1_service") + tx("R3_service") + tx("R6_service")
assert tx("to_server") == sum(int(r["rxPackets"]) for r in mm1_low["source"].values())

trace = mm1_low["trace"]
assert sum(n["kind"] == 0 for n in trace["nodes"]) == 6
assert sum(n["kind"] == 1 for n in trace["nodes"]) == 2
assert sum(n["kind"] == 2 for n in trace["nodes"]) == 1
descriptions = {e.get("descr") for e in mm1_low["xml"].iter("nu") if e.get("p") == "d"}
assert {"PC1", "PC2", "R1", "R2", "R3", "R4", "R5", "R6", "Server"} <= descriptions

t_flow = float(mm1_low["summary"]["meanDelayFlowMonMs"])
t_theory = float(mm1_low["summary"]["meanDelayMM1TheoryMs"])
assert abs(t_flow - t_theory) / t_theory < 0.25, f"Low-load delay mismatch: {t_flow} vs {t_theory}"
print(
    f"PASS [1/5]: M/M/1 low load (6 routers: 1/2/3) — exact conservation, 0% loss, "
    f"T_sim={t_flow:.2f}ms vs T_theory={t_theory:.2f}ms, valid NetAnim XML/JSON"
)

# 2. DropTail under overload (Gamma=5200 > Gamma_crit ~= 4045 pps): drops only by overflow
dt_over = run("DropTail overload", queueMode="droptail", queueSize="20p", totalGamma=5200, duration=10)
assert int(dt_over["summary"]["windowOverflowDrops"]) > 0
assert int(dt_over["summary"]["windowEarlyDrops"]) == 0
assert float(dt_over["summary"]["lossPercent"]) > 10.0
for qname, qrow in dt_over["queues"].items():
    assert int(qrow["maxQ"]) <= 21, f"{qname} exceeded K+1: {qrow['maxQ']}"
print(
    f"PASS [2/5]: DropTail overload — buffer-overflow drops={dt_over['summary']['windowOverflowDrops']}, "
    f"loss={float(dt_over['summary']['lossPercent']):.2f}%, delay={float(dt_over['summary']['meanDelayFlowMonMs']):.2f}ms"
)

# 3. RED under overload: triggers early drops and keeps delay & bottleneck R5 Lq strictly below DropTail
red_over = run(
    "RED overload",
    queueMode="red",
    queueSize="20p",
    redMinTh=5,
    redMaxTh=15,
    redMaxP=0.1,
    totalGamma=5200,
    duration=10,
)
assert int(red_over["summary"]["windowEarlyDrops"]) > 0
dt_delay = float(dt_over["summary"]["meanDelayFlowMonMs"])
red_delay = float(red_over["summary"]["meanDelayFlowMonMs"])
assert red_delay < dt_delay, f"Expected RED delay ({red_delay}) < DropTail delay ({dt_delay})"
assert float(red_over["queues"]["R5"]["lqMeas"]) < float(dt_over["queues"]["R5"]["lqMeas"])
print(
    f"PASS [3/5]: RED overload — earlyDrops={red_over['summary']['windowEarlyDrops']}, "
    f"RED delay={red_delay:.2f}ms < DropTail delay={dt_delay:.2f}ms, "
    f"R5 Lq={float(red_over['queues']['R5']['lqMeas']):.2f} < {float(dt_over['queues']['R5']['lqMeas']):.2f}"
)

# 4. RED proactive early drop at high stable load (rho_R5 ~= 0.94, Gamma=3800 pps)
dt_hi = run("DropTail high", queueMode="droptail", queueSize="20p", totalGamma=3800, duration=12)
red_hi = run("RED high", queueMode="red", queueSize="20p", totalGamma=3800, duration=12)
assert int(red_hi["summary"]["windowEarlyDrops"]) > 0
assert float(red_hi["summary"]["meanDelayFlowMonMs"]) < float(dt_hi["summary"]["meanDelayFlowMonMs"])
print(
    f"PASS [4/5]: High load (rho_R5~=0.94) — RED earlyDrops={red_hi['summary']['windowEarlyDrops']}, "
    f"RED delay={float(red_hi['summary']['meanDelayFlowMonMs']):.2f}ms < "
    f"DropTail delay={float(dt_hi['summary']['meanDelayFlowMonMs']):.2f}ms"
)

# 5. Asymmetric load (gamma1=1600, gamma2=3000): PC2 routes 85% through R5 vs PC1's 35%
dt_asym = run(
    "DropTail asymmetric",
    queueMode="droptail",
    queueSize="20p",
    totalGamma=0,
    gamma1=1600,
    gamma2=3000,
    duration=10,
)
red_asym = run(
    "RED asymmetric",
    queueMode="red",
    queueSize="20p",
    redMinTh=5,
    redMaxTh=15,
    redMaxP=0.1,
    totalGamma=0,
    gamma1=1600,
    gamma2=3000,
    duration=10,
)
dt_pc1_d = float(dt_asym["source"]["1"]["meanDelayMs"])
dt_pc2_d = float(dt_asym["source"]["2"]["meanDelayMs"])
dt_pc1_l = float(dt_asym["source"]["1"]["lossPercent"])
dt_pc2_l = float(dt_asym["source"]["2"]["lossPercent"])
red_pc2_d = float(red_asym["source"]["2"]["meanDelayMs"])
assert dt_pc2_d > dt_pc1_d, f"Expected PC2 delay ({dt_pc2_d}) > PC1 delay ({dt_pc1_d})"
assert dt_pc2_l > dt_pc1_l, f"Expected PC2 loss ({dt_pc2_l}) > PC1 loss ({dt_pc1_l})"
assert red_pc2_d < dt_pc2_d, f"Expected RED PC2 delay ({red_pc2_d}) < DT PC2 delay ({dt_pc2_d})"
print(
    f"PASS [5/5]: Asymmetric load (gamma1=1600, gamma2=3000) — "
    f"PC2 delay={dt_pc2_d:.2f}ms > PC1={dt_pc1_d:.2f}ms, "
    f"PC2 loss={dt_pc2_l:.2f}% > PC1={dt_pc1_l:.2f}%, "
    f"RED PC2 delay={red_pc2_d:.2f}ms < DT={dt_pc2_d:.2f}ms"
)
print("ALL CHECKS PASSED.")
