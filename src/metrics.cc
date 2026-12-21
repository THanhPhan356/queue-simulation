#include "metrics.h"

#include "ns3/point-to-point-module.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>

using namespace ns3;

void
QueueMetricsTracker::AttachToQueueDisc(const LinkInfo& link,
                                       Ptr<QueueDisc> qdisc,
                                       const std::string& name,
                                       double startSec,
                                       double endSec)
{
    stageName = name;
    rateBps = static_cast<double>(DataRate(link.dataRate).GetBitRate());
    measureStartSec = startSec;
    measureEndSec = endSec;
    m_lastUpdateSec = startSec;

    auto dev = DynamicCast<PointToPointNetDevice>(link.devices.Get(0));
    qdisc->TraceConnectWithoutContext("Enqueue",
                                      MakeCallback(&QueueMetricsTracker::OnQDiscEnqueue, this));
    qdisc->TraceConnectWithoutContext(
        "DropBeforeEnqueue",
        MakeCallback(&QueueMetricsTracker::OnQDiscDropBeforeEnqueue, this));
    dev->TraceConnectWithoutContext("PhyTxBegin",
                                    MakeCallback(&QueueMetricsTracker::OnPhyTxBegin, this));
}

void
QueueMetricsTracker::Finalize(double endSec)
{
    AdvanceArea(endSec);
}

double
QueueMetricsTracker::AvgQueueLen() const
{
    const double span = std::max(1e-9, measureEndSec - measureStartSec);
    return qAreaSec / span;
}

double
QueueMetricsTracker::AvgWaitMs() const
{
    return dequeued ? (1000.0 * waitTimeSumSec / dequeued) : 0.0;
}

double
QueueMetricsTracker::AvgServiceMs() const
{
    return served ? (1000.0 * serviceTimeSumSec / served) : 0.0;
}

double
QueueMetricsTracker::AvgSojournMs() const
{
    return AvgWaitMs() + AvgServiceMs();
}

double
QueueMetricsTracker::MeasuredLambdaInPps() const
{
    const double span = std::max(1e-9, measureEndSec - measureStartSec);
    return static_cast<double>(arrivals + queueDrops) / span;
}

double
QueueMetricsTracker::MeasuredLambdaAcceptedPps() const
{
    const double span = std::max(1e-9, measureEndSec - measureStartSec);
    return static_cast<double>(arrivals) / span;
}

double
QueueMetricsTracker::MeasuredRho() const
{
    const double span = std::max(1e-9, measureEndSec - measureStartSec);
    return serviceTimeSumSec / span;
}

double
QueueMetricsTracker::DropRatePercent() const
{
    const uint64_t total = arrivals + queueDrops;
    return total ? (100.0 * static_cast<double>(queueDrops) / static_cast<double>(total)) : 0.0;
}

void
QueueMetricsTracker::AdvanceArea(double nowSec)
{
    const double clamped = std::clamp(nowSec, measureStartSec, measureEndSec);
    if (clamped > m_lastUpdateSec)
    {
        qAreaSec += static_cast<double>(m_currentQ) * (clamped - m_lastUpdateSec);
        m_lastUpdateSec = clamped;
    }
}

void
QueueMetricsTracker::OnQDiscEnqueue(Ptr<const QueueDiscItem> item)
{
    const double nowSec = Simulator::Now().GetSeconds();
    AdvanceArea(nowSec);
    ++m_currentQ;
    if (nowSec >= measureStartSec && nowSec <= measureEndSec)
    {
        ++arrivals;
        if (m_currentQ > maxQueueLen)
        {
            maxQueueLen = m_currentQ;
        }
    }
    const uint64_t uid = (item && item->GetPacket()) ? item->GetPacket()->GetUid() : 0;
    m_enqTimes.emplace_back(uid, nowSec);
}

void
QueueMetricsTracker::OnQDiscDropBeforeEnqueue(Ptr<const QueueDiscItem>, const char* reason)
{
    const double nowSec = Simulator::Now().GetSeconds();
    if (nowSec >= measureStartSec && nowSec <= measureEndSec)
    {
        ++queueDrops;
        if (reason && (std::strstr(reason, "Unforced") != nullptr ||
                       std::strstr(reason, "Forced") != nullptr))
        {
            ++earlyDrops;
        }
        else
        {
            ++overflowDrops;
        }
    }
}

void
QueueMetricsTracker::OnPhyTxBegin(Ptr<const Packet> p)
{
    const double nowSec = Simulator::Now().GetSeconds();
    AdvanceArea(nowSec);
    if (m_currentQ > 0)
    {
        --m_currentQ;
    }
    if (!m_enqTimes.empty())
    {
        const uint64_t uid = p ? p->GetUid() : 0;
        double enqT = m_enqTimes.front().second;
        if (m_enqTimes.front().first == uid || uid == 0)
        {
            m_enqTimes.pop_front();
        }
        else
        {
            auto it = std::find_if(m_enqTimes.begin(),
                                   m_enqTimes.end(),
                                   [uid](const auto& kv) { return kv.first == uid; });
            if (it != m_enqTimes.end())
            {
                enqT = it->second;
                m_enqTimes.erase(it);
            }
            else
            {
                m_enqTimes.pop_front();
            }
        }
        if (enqT >= measureStartSec && enqT <= measureEndSec)
        {
            waitTimeSumSec += std::max(0.0, nowSec - enqT);
            ++dequeued;
        }
    }
    if (nowSec >= measureStartSec && nowSec <= measureEndSec && rateBps > 0.0)
    {
        const uint32_t frameBytes = p ? p->GetSize() : 0u;
        serviceTimeSumSec += (static_cast<double>(frameBytes) * 8.0) / rateBps;
        ++served;
    }
}

JacksonTheoryResult
ComputeJacksonTheory(const SimConfig& cfg, const NetworkTopology& topo)
{
    JacksonTheoryResult res;
    const double lamR1 = cfg.gamma1 * cfg.pc1ToR1;
    const double lamR2 = cfg.gamma1 * cfg.pc1ToR2 + cfg.gamma2 * cfg.pc2ToR2;
    const double lamR4 = cfg.gamma2 * cfg.pc2ToR4;
    const double lamR5 = lamR4 + lamR2 * cfg.r2ToR5;
    const double lamR3 = lamR2 * cfg.r2ToR3 + lamR5 * cfg.r5ToR3;
    const double lamR6 = lamR5 * cfg.r5ToR6;

    res.lamTheory[0] = lamR1;
    res.lamTheory[1] = lamR2;
    res.lamTheory[2] = lamR3;
    res.lamTheory[3] = lamR4;
    res.lamTheory[4] = lamR5;
    res.lamTheory[5] = lamR6;

    res.allStable = true;
    res.rhoMaxTheory = 0.0;
    res.totalNTheory = 0.0;

    const double accessTxSec =
        cfg.meanFrameBits / static_cast<double>(DataRate(cfg.ethRate).GetBitRate());
    const double accessPropSec = Time(cfg.ethDelay).GetSeconds();
    double expectedPropSec = accessPropSec + accessTxSec;

    for (size_t i = 0; i < kNumRouters; ++i)
    {
        const double rateBps = static_cast<double>(DataRate(cfg.routerRates[i]).GetBitRate());
        res.muTheory[i] = rateBps / cfg.meanFrameBits;
        res.rhoTheory[i] = res.lamTheory[i] / res.muTheory[i];
        res.rhoMaxTheory = std::max(res.rhoMaxTheory, res.rhoTheory[i]);
        expectedPropSec += (res.lamTheory[i] / cfg.gammaTotal) * topo.stageLinks[i].delaySeconds;
        if (res.rhoTheory[i] < 1.0)
        {
            res.nTheory[i] = res.rhoTheory[i] / (1.0 - res.rhoTheory[i]);
            res.lqTheory[i] = res.rhoTheory[i] * res.rhoTheory[i] / (1.0 - res.rhoTheory[i]);
            res.wqTheoryMs[i] =
                1000.0 * res.rhoTheory[i] / (res.muTheory[i] * (1.0 - res.rhoTheory[i]));
            res.tTheoryMs[i] = 1000.0 / (res.muTheory[i] - res.lamTheory[i]);
            res.totalNTheory += res.nTheory[i];
        }
        else
        {
            res.allStable = false;
            res.nTheory[i] = -1.0;
            res.lqTheory[i] = -1.0;
            res.wqTheoryMs[i] = -1.0;
            res.tTheoryMs[i] = -1.0;
        }
    }

    res.expectedFixedMs = 1000.0 * expectedPropSec;
    res.totalQueueDelayTheoryMs =
        res.allStable ? (1000.0 * res.totalNTheory / cfg.gammaTotal) : -1.0;
    res.totalDelayTheoryMs =
        res.allStable ? (res.totalQueueDelayTheoryMs + res.expectedFixedMs) : -1.0;

    return res;
}

void
PrintRunHeader(const SimConfig& cfg, const JacksonTheoryResult& theory)
{
    std::cout
        << "\n=== Open Jackson Network (6 Routers: 1/2/3 Branches | M/M/1 vs DropTail vs RED) ===\n"
        << "queueMode=" << cfg.queueMode;
    if (cfg.queueMode == "mm1")
    {
        std::cout << " (K = inf)";
    }
    else if (cfg.queueMode == "droptail")
    {
        std::cout << " (FifoQueueDisc MaxSize=" << cfg.queueSize << ")";
    }
    else
    {
        std::cout << " (RedQueueDisc MaxSize=" << cfg.queueSize << ", min_th=" << cfg.redMinTh
                  << ", max_th=" << cfg.redMaxTh << ", max_p=" << cfg.redMaxP
                  << ", qw=" << cfg.redQw << ", gentle=" << (cfg.redGentle ? "true" : "false")
                  << ")";
    }
    std::cout << "\nGamma=" << std::fixed << std::setprecision(1) << cfg.gammaTotal
              << " pps (PC1=" << cfg.gamma1 << " pps, PC2=" << cfg.gamma2 << " pps), "
              << "L_payload=" << cfg.meanPacketSize << " B (L_frame=" << cfg.meanFrameBytes
              << " B), "
              << "rho_max_theory=" << std::setprecision(3) << theory.rhoMaxTheory
              << (theory.allStable ? " [STABLE]" : " [OVERLOAD rho>=1]") << "\n"
              << "Router links: R1=" << cfg.routerRates[0] << "(" << cfg.routerMedia[0] << "), "
              << "R2=" << cfg.routerRates[1] << "(" << cfg.routerMedia[1] << "), "
              << "R3=" << cfg.routerRates[2] << "(" << cfg.routerMedia[2] << "), "
              << "R4=" << cfg.routerRates[3] << "(" << cfg.routerMedia[3] << "), "
              << "R5=" << cfg.routerRates[4] << "(" << cfg.routerMedia[4] << "), "
              << "R6=" << cfg.routerRates[5] << "(" << cfg.routerMedia[5] << ")\n";
}

std::vector<SourceSummaryRow>
ExportSimulationResults(const SimConfig& cfg,
                        const NetworkTopology& topo,
                        const JacksonTheoryResult& theory,
                        const std::vector<std::unique_ptr<QueueMetricsTracker>>& qTrackers,
                        const AnimRecorder& recorder,
                        FlowMonitorHelper& flowHelper,
                        Ptr<FlowMonitor> monitor)
{
    monitor->CheckForLostPackets(Seconds(0));
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    auto stats = monitor->GetFlowStats();

    std::vector<SourceSummaryRow> summaryRows(2);
    summaryRows[0].branch = 1;
    summaryRows[1].branch = 2;

    auto sourceId = [&](const Ipv4FlowClassifier::FiveTuple& tuple) -> uint32_t {
        if (tuple.protocol != 17 || tuple.destinationPort != kDataPort)
        {
            return 0;
        }
        if (tuple.sourceAddress == topo.pc1In.interfaces.GetAddress(0))
            return 1;
        if (tuple.sourceAddress == topo.pc2In.interfaces.GetAddress(0))
            return 2;
        return 0;
    };

    std::ofstream csv("results/flow-results.csv");
    csv << "flowId,sourceId,source,destination,txPackets,rxPackets,lostPackets,"
           "lossPercent,measuredLambdaPps,goodputMbps,meanDelayMs\n";
    for (const auto& item : stats)
    {
        const auto tuple = classifier->FindFlow(item.first);
        const auto source = sourceId(tuple);
        if (!source)
            continue;
        const auto& s = item.second;
        const auto lost = s.txPackets - s.rxPackets;
        const double loss = s.txPackets ? 100.0 * lost / s.txPackets : 0.0;
        const double delay = s.rxPackets ? 1000.0 * s.delaySum.GetSeconds() / s.rxPackets : 0.0;
        const uint64_t headerTotal =
            static_cast<uint64_t>(kIpUdpHeaderBytes) * static_cast<uint64_t>(s.rxPackets);
        const uint64_t payloadBytes = (s.rxBytes > headerTotal) ? (s.rxBytes - headerTotal) : 0;
        const double goodputMbps = payloadBytes * 8.0 / cfg.activeTime / 1e6;

        csv << item.first << "," << source << "," << tuple.sourceAddress << ","
            << tuple.destinationAddress << "," << s.txPackets << "," << s.rxPackets << "," << lost
            << "," << loss << "," << s.txPackets / cfg.activeTime << "," << goodputMbps << ","
            << delay << "\n";

        auto& row = summaryRows[source - 1];
        row.txPackets += s.txPackets;
        row.rxPackets += s.rxPackets;
        row.rxBytes += s.rxBytes;
        row.rxPayloadBytes += payloadBytes;
        row.delaySeconds += s.delaySum.GetSeconds();
    }
    csv.close();

    uint64_t netTxPkts = 0;
    uint64_t netRxPkts = 0;
    uint64_t netRxPayloadBytes = 0;
    double netDelaySecSum = 0.0;

    std::ofstream sourceCsv("results/source-results.csv");
    sourceCsv << "sourceId,txPackets,rxPackets,lostPackets,lossPercent,"
                 "measuredLambdaPps,goodputPps,goodputMbps,meanDelayMs\n";
    for (auto& row : summaryRows)
    {
        row.lostPackets = row.txPackets - row.rxPackets;
        row.lossPercent = row.txPackets ? 100.0 * row.lostPackets / row.txPackets : 0.0;
        row.measuredLambdaPps = row.txPackets / cfg.activeTime;
        row.goodputPps = row.rxPackets / cfg.activeTime;
        row.goodputMbps = row.rxPayloadBytes * 8.0 / cfg.activeTime / 1e6;
        row.meanDelayMs = row.rxPackets ? 1000.0 * row.delaySeconds / row.rxPackets : 0.0;

        netTxPkts += row.txPackets;
        netRxPkts += row.rxPackets;
        netRxPayloadBytes += row.rxPayloadBytes;
        netDelaySecSum += row.delaySeconds;

        sourceCsv << row.branch << "," << row.txPackets << "," << row.rxPackets << ","
                  << row.lostPackets << "," << row.lossPercent << "," << row.measuredLambdaPps
                  << "," << row.goodputPps << "," << row.goodputMbps << "," << row.meanDelayMs
                  << "\n";
        std::cout << "PC" << row.branch << ": TX=" << row.txPackets << ", RX=" << row.rxPackets
                  << ", lost=" << row.lostPackets << " (" << std::fixed << std::setprecision(2)
                  << row.lossPercent << "%), goodput=" << row.goodputMbps
                  << " Mbps, delay=" << row.meanDelayMs << " ms\n";
    }
    sourceCsv.close();

    const uint64_t netLostPkts = netTxPkts - netRxPkts;
    const double netLossPercent = netTxPkts ? 100.0 * netLostPkts / netTxPkts : 0.0;
    const double netMeanDelayMs = netRxPkts ? 1000.0 * netDelaySecSum / netRxPkts : 0.0;
    const double netGoodputMbps = netRxPayloadBytes * 8.0 / cfg.activeTime / 1e6;
    const double netGoodputPps = netRxPkts / cfg.activeTime;
    const double netOfferedMbps = cfg.gammaTotal * cfg.meanPacketSize * 8.0 / 1e6;

    // ---- Per-router queue metrics CSV (R1..R6) ----------------------------
    std::ofstream queueCsv("results/queue-results.csv");
    queueCsv << "queue,rateMbps,lambdaTheoryPps,lambdaInMeasPps,lambdaAccMeasPps,muTheoryPps,"
                "rhoTheory,rhoMeas,nTheory,nMeas,lqTheory,lqMeas,wqTheoryMs,wqMeasMs,"
                "tTheoryMs,tMeasMs,maxQ,queueDrops,earlyDrops,overflowDrops,dropPercent\n";

    std::cout << "\n--- Per-Router Queue Metrics (R1..R6, steady window [" << cfg.statsStart
              << "s, " << cfg.activeEnd << "s]) ---\n"
              << std::left << std::setw(5) << "Node" << std::right << std::setw(8) << "Rate"
              << std::setw(9) << "lam_th" << std::setw(9) << "lam_in" << std::setw(8) << "rho_th"
              << std::setw(8) << "rho_sim" << std::setw(8) << "Lq_th" << std::setw(8) << "Lq_sim"
              << std::setw(9) << "T_th(ms)" << std::setw(9) << "T_sim" << std::setw(8) << "qDrops"
              << std::setw(8) << "earlyD" << std::setw(8) << "ovflwD" << "\n";

    uint64_t totalQueueDropsWindow = 0;
    uint64_t totalEarlyDropsWindow = 0;
    uint64_t totalOverflowDropsWindow = 0;
    double totalNMeas = 0.0;

    for (size_t i = 0; i < kNumRouters; ++i)
    {
        const auto& qt = *qTrackers[i];
        const double rateMbps =
            static_cast<double>(DataRate(cfg.routerRates[i]).GetBitRate()) / 1e6;
        const double nMeas = qt.AvgQueueLen() + qt.MeasuredRho();
        totalNMeas += nMeas;
        totalQueueDropsWindow += qt.queueDrops;
        totalEarlyDropsWindow += qt.earlyDrops;
        totalOverflowDropsWindow += qt.overflowDrops;

        queueCsv << topo.stageNames[i] << "," << rateMbps << "," << theory.lamTheory[i] << ","
                 << qt.MeasuredLambdaInPps() << "," << qt.MeasuredLambdaAcceptedPps() << ","
                 << theory.muTheory[i] << "," << theory.rhoTheory[i] << "," << qt.MeasuredRho()
                 << "," << theory.nTheory[i] << "," << nMeas << "," << theory.lqTheory[i] << ","
                 << qt.AvgQueueLen() << "," << theory.wqTheoryMs[i] << "," << qt.AvgWaitMs() << ","
                 << theory.tTheoryMs[i] << "," << qt.AvgSojournMs() << "," << qt.maxQueueLen << ","
                 << qt.queueDrops << "," << qt.earlyDrops << "," << qt.overflowDrops << ","
                 << qt.DropRatePercent() << "\n";

        std::cout << std::left << std::setw(5) << topo.stageNames[i] << std::right << std::fixed
                  << std::setprecision(1) << std::setw(8) << rateMbps << std::setw(9)
                  << theory.lamTheory[i] << std::setw(9) << qt.MeasuredLambdaInPps()
                  << std::setprecision(3) << std::setw(8) << theory.rhoTheory[i] << std::setw(8)
                  << qt.MeasuredRho() << std::setprecision(2) << std::setw(8) << theory.lqTheory[i]
                  << std::setw(8) << qt.AvgQueueLen() << std::setprecision(3) << std::setw(9)
                  << theory.tTheoryMs[i] << std::setw(9) << qt.AvgSojournMs() << std::setw(8)
                  << qt.queueDrops << std::setw(8) << qt.earlyDrops << std::setw(8)
                  << qt.overflowDrops << "\n";
    }
    queueCsv.close();

    const double littleDelayMeasMs =
        netGoodputPps > 0.0 ? (1000.0 * totalNMeas / netGoodputPps) : 0.0;
    std::ofstream netCsv("results/network-summary.csv");
    netCsv << "queueMode,queueCap,redMinTh,redMaxTh,redMaxP,gammaTotalPps,offeredMbps,"
              "rhoMaxTheory,allStable,txPackets,rxPackets,lostPackets,lossPercent,"
              "goodputPps,goodputMbps,meanDelayFlowMonMs,meanDelayLittleMs,"
              "meanDelayMM1TheoryMs,meanQueueDelayMM1TheoryMs,expectedPropMs,"
              "totalNTheory,totalNMeas,windowQueueDrops,windowEarlyDrops,windowOverflowDrops\n";
    netCsv << cfg.queueMode << "," << (cfg.queueMode == "mm1" ? 0u : cfg.queueCap) << ","
           << cfg.redMinTh << "," << cfg.redMaxTh << "," << cfg.redMaxP << "," << cfg.gammaTotal
           << "," << netOfferedMbps << "," << theory.rhoMaxTheory << ","
           << (theory.allStable ? 1 : 0) << "," << netTxPkts << "," << netRxPkts << ","
           << netLostPkts << "," << netLossPercent << "," << netGoodputPps << "," << netGoodputMbps
           << "," << netMeanDelayMs << "," << littleDelayMeasMs << "," << theory.totalDelayTheoryMs
           << "," << theory.totalQueueDelayTheoryMs << "," << theory.expectedFixedMs << ","
           << (theory.allStable ? theory.totalNTheory : -1.0) << "," << totalNMeas << ","
           << totalQueueDropsWindow << "," << totalEarlyDropsWindow << ","
           << totalOverflowDropsWindow << "\n";
    netCsv.close();

    std::cout << "\n=== Network-Wide Summary ===\n"
              << "  M/M/1 Theory : T_total="
              << (theory.allStable
                      ? (std::to_string(theory.totalDelayTheoryMs) + " ms (queue=" +
                         std::to_string(theory.totalQueueDelayTheoryMs) + " + prop/access=" +
                         std::to_string(theory.expectedFixedMs) + " ms)")
                      : std::string("INF"))
              << ", Loss=0.00%, Offered=" << std::setprecision(2) << netOfferedMbps << " Mbps\n"
              << "  Measured     : T_flowmon=" << std::setprecision(3) << netMeanDelayMs
              << " ms (Little queue=" << littleDelayMeasMs << " ms), Loss=" << std::setprecision(2)
              << netLossPercent << "%, Goodput=" << netGoodputMbps << " Mbps ("
              << std::setprecision(1) << netGoodputPps << " pps)\n"
              << "  Window Drops : total=" << totalQueueDropsWindow
              << " (RED early=" << totalEarlyDropsWindow
              << ", buffer overflow=" << totalOverflowDropsWindow << ")\n";

    std::ofstream linkCsv("results/link-results.csv");
    linkCsv << "link,type,from,to,dataRate,txPackets,rxPackets,queueDrops,earlyDrops,overflowDrops\n";
    for (size_t i = 0; i < topo.allLinks.size(); ++i)
    {
        const auto& l = topo.allLinks[i];
        const auto& h = recorder.hooks[i];
        linkCsv << l.name << "," << l.type << "," << l.a->GetId() << "," << l.b->GetId() << ","
                << l.dataRate << "," << h->txPkts << "," << h->rxPkts << "," << h->qDropPkts << ","
                << h->earlyDropPkts << "," << h->overflowDropPkts << "\n";
    }
    linkCsv.close();

    monitor->SerializeToXmlFile("results/flowmon.xml", true, true);

    return summaryRows;
}
