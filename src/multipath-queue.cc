// multipath-queue.cc
//
// Open Jackson Queueing Network (2 Poisson sources, 6 routers in 3 branches of 1/2/3 routers,
// 1 Cloud Server) with physical Ethernet / Microwave / Fiber link speeds and delays,
// comparing three queue management regimes:
//   - mm1      : Ideal M/M/1 unlimited FIFO (FifoQueueDisc MaxSize = 1000000p)
//   - droptail : Finite-buffer DropTail (FifoQueueDisc MaxSize = K, default 20p)
//   - red      : Random Early Detection (RedQueueDisc MaxSize = K, MinTh, MaxTh, MaxP)
//
// Clean Planar Orthogonal Topology (6 routers: Branch 1 = 1, Branch 2 = 2, Branch 3 = 3):
//   Sources (100 Mbps Ethernet, 200 m -> 1 us):
//     PC1 -> R1 (30%), R2 (70%)
//     PC2 -> R2 (30%), R4 (70%)
//   Branch 1 (1 router — Express Fiber):
//     R1  --[1 Gbps Fiber, 100 km -> 0.5 ms]--> Server (100%)
//   Branch 2 (2 routers — Ethernet + Microwave):
//     R2  --[100 Mbps Ethernet, 200 m -> 1 us]--> R3 (50%), R5 (50%)
//     R3  --[20 Mbps Microwave, 25 km -> 83.33 us]--> Server (100%)
//   Branch 3 (3 routers — Ethernet + Microwave Backhaul):
//     R4  --[100 Mbps Ethernet, 200 m -> 1 us]--> R5 (100%)
//     R5  --[20 Mbps Microwave, 25 km -> 83.33 us]--> R6 (80%), R3 (20%)  [Bottleneck 1]
//     R6  --[20 Mbps Microwave, 25 km -> 83.33 us]--> Server (100%)       [Bottleneck 2]
//
// Flow balance for gamma1 = gamma2 = Gamma/2 (L_payload = 1000 B, L_frame = 1030 B):
//   lambda1 = 0.15*Gamma (Fiber 1G)     lambda4 = 0.35*Gamma (Eth 100M)
//   lambda2 = 0.50*Gamma (Eth 100M)     lambda5 = 0.60*Gamma (MW 20M -> Gamma_crit ~= 4045 pps)
//   lambda3 = 0.37*Gamma (MW 20M)       lambda6 = 0.48*Gamma (MW 20M)

#include "animation.h"
#include "metrics.h"
#include "sim-config.h"
#include "topology.h"
#include "traffic.h"

#include "ns3/core-module.h"
#include "ns3/flow-monitor-module.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>
#include <vector>

using namespace ns3;

int
main(int argc, char* argv[])
{
    const SimConfig cfg = ParseAndValidateArgs(argc, argv);
    std::filesystem::create_directories("results");

    NetworkTopology topo = BuildTopology(cfg);

    // ---- Per-Router Queue Metrics Trackers (R1..R6) -----------------------
    std::vector<std::unique_ptr<QueueMetricsTracker>> qTrackers(kNumRouters);
    for (size_t i = 0; i < kNumRouters; ++i)
    {
        qTrackers[i] = std::make_unique<QueueMetricsTracker>();
        qTrackers[i]->AttachToQueueDisc(topo.stageLinks[i],
                                        topo.stageQDiscs[i],
                                        topo.stageNames[i],
                                        cfg.statsStart,
                                        cfg.activeEnd);
    }

    InstallTrafficApps(cfg, topo.pc1, topo.pc2, topo.server, topo.destinations);

    // ---- Trace & Animation Recorders --------------------------------------
    std::vector<double> effectiveDelaysSec;
    effectiveDelaysSec.reserve(topo.allLinks.size());
    for (const auto& l : topo.allLinks)
    {
        effectiveDelaysSec.push_back(l.delaySeconds);
    }

    AnimRecorder recorder;
    recorder.captureEvents = cfg.webAnim;
    recorder.sampleMs = std::max(5.0, cfg.animSampleMs);
    recorder.winStartSec = std::clamp(cfg.animWindowStart, 0.0, cfg.duration);
    recorder.winEndSec =
        std::clamp(cfg.animWindowStart + std::max(0.05, cfg.animWindow), 0.0, cfg.duration);
    recorder.durationSec = cfg.duration;
    recorder.maxEvents = cfg.animMaxEvents;
    recorder.Attach(topo.allLinks, effectiveDelaysSec, topo.sources, topo.server);

    if (cfg.webAnim)
    {
        Simulator::Schedule(Seconds(0), &AnimRecorder::SampleNow, &recorder);
    }

    NetAnimSession netAnim;
    netAnim.Setup(cfg, topo, recorder);

    const JacksonTheoryResult theory = ComputeJacksonTheory(cfg, topo);

    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    PrintRunHeader(cfg, theory);

    Simulator::Stop(Seconds(cfg.duration));
    Simulator::Run();

    for (auto& qt : qTrackers)
    {
        qt->Finalize(cfg.activeEnd);
    }

    const std::vector<SourceSummaryRow> summaryRows =
        ExportSimulationResults(cfg, topo, theory, qTrackers, recorder, flowHelper, monitor);

    if (cfg.webAnim)
    {
        WriteWebAnimTrace(cfg, topo, recorder, summaryRows);
    }

    std::cout << "\nWrote results/{network-summary,flow-results,source-results,queue-results,"
                 "link-results}.csv, results/flowmon.xml";
    if (cfg.animation)
    {
        std::cout << ", " << cfg.effectiveXmlFile << ", multipath-routes.xml";
    }
    if (cfg.webAnim)
    {
        std::cout << ", results/anim-trace.json, results/anim-data.js";
    }
    std::cout << "\n";

    netAnim.FinalizeAndInjectDrops(cfg);

    Simulator::Destroy();
    return 0;
}
