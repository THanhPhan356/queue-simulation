#ifndef MULTIPATH_QUEUE_METRICS_H
#define MULTIPATH_QUEUE_METRICS_H

#include "animation.h"
#include "sim-config.h"
#include "topology.h"

#include "ns3/core-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/network-module.h"
#include "ns3/traffic-control-module.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Exact Queue Metrics Tracker (time-averaged Lq, Wq, S, T, rho, early/overflow drops)
// ---------------------------------------------------------------------------
class QueueMetricsTracker
{
  public:
    std::string stageName;
    double rateBps{0.0};
    double measureStartSec{1.0};
    double measureEndSec{15.0};

    uint64_t arrivals{0};
    uint64_t dequeued{0};
    uint64_t served{0};
    uint64_t queueDrops{0};
    uint64_t earlyDrops{0};
    uint64_t overflowDrops{0};
    uint32_t maxQueueLen{0};
    double waitTimeSumSec{0.0};
    double serviceTimeSumSec{0.0};
    double qAreaSec{0.0};

    void AttachToQueueDisc(const LinkInfo& link,
                           ns3::Ptr<ns3::QueueDisc> qdisc,
                           const std::string& name,
                           double startSec,
                           double endSec);

    void Finalize(double endSec);

    double AvgQueueLen() const;
    double AvgWaitMs() const;
    double AvgServiceMs() const;
    double AvgSojournMs() const;
    double MeasuredLambdaInPps() const;
    double MeasuredLambdaAcceptedPps() const;
    double MeasuredRho() const;
    double DropRatePercent() const;

  private:
    void AdvanceArea(double nowSec);
    void OnQDiscEnqueue(ns3::Ptr<const ns3::QueueDiscItem> item);
    void OnQDiscDropBeforeEnqueue(ns3::Ptr<const ns3::QueueDiscItem> item, const char* reason);
    void OnPhyTxBegin(ns3::Ptr<const ns3::Packet> p);

    uint32_t m_currentQ{0};
    double m_lastUpdateSec{1.0};
    std::deque<std::pair<uint64_t, double>> m_enqTimes;
};

struct JacksonTheoryResult
{
    double lamTheory[kNumRouters]{};
    double muTheory[kNumRouters]{};
    double rhoTheory[kNumRouters]{};
    double nTheory[kNumRouters]{};
    double lqTheory[kNumRouters]{};
    double wqTheoryMs[kNumRouters]{};
    double tTheoryMs[kNumRouters]{};

    bool allStable{true};
    double rhoMaxTheory{0.0};
    double totalNTheory{0.0};
    double expectedFixedMs{0.0};
    double totalQueueDelayTheoryMs{0.0};
    double totalDelayTheoryMs{0.0};
};

JacksonTheoryResult ComputeJacksonTheory(const SimConfig& cfg, const NetworkTopology& topo);

void PrintRunHeader(const SimConfig& cfg, const JacksonTheoryResult& theory);

std::vector<SourceSummaryRow> ExportSimulationResults(
    const SimConfig& cfg,
    const NetworkTopology& topo,
    const JacksonTheoryResult& theory,
    const std::vector<std::unique_ptr<QueueMetricsTracker>>& qTrackers,
    const AnimRecorder& recorder,
    ns3::FlowMonitorHelper& flowHelper,
    ns3::Ptr<ns3::FlowMonitor> monitor);

#endif // MULTIPATH_QUEUE_METRICS_H
