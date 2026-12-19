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

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/internet-module.h"
#include "ns3/ipv4-l3-protocol.h"
#include "ns3/ipv4-routing-protocol.h"
#include "ns3/netanim-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace ns3;

// ---------------------------------------------------------------------------
// NetAnim icon lookup: ./netanim-icons/<name> or ./<name>; empty string if missing
// ---------------------------------------------------------------------------
static std::string
FindIcon(const std::string& name)
{
    const std::filesystem::path candidates[2] = {std::filesystem::path("netanim-icons") / name,
                                                 std::filesystem::path(name)};
    for (const auto& c : candidates)
    {
        if (std::filesystem::exists(c))
        {
            return std::filesystem::absolute(c).string();
        }
    }
    return std::string();
}

// ---------------------------------------------------------------------------
// Packet tag identifying the original source (1 = PC1, 2 = PC2).
// ---------------------------------------------------------------------------
class BranchTag : public Tag
{
  public:
    BranchTag() = default;
    explicit BranchTag(uint8_t branch) : m_branch(branch) {}

    static TypeId GetTypeId()
    {
        static TypeId tid =
            TypeId("ns3::BranchTag").SetParent<Tag>().AddConstructor<BranchTag>();
        return tid;
    }

    TypeId GetInstanceTypeId() const override { return GetTypeId(); }
    uint32_t GetSerializedSize() const override { return 1; }
    void Serialize(TagBuffer i) const override { i.WriteU8(m_branch); }
    void Deserialize(TagBuffer i) override { m_branch = i.ReadU8(); }
    void Print(std::ostream& os) const override { os << "branch=" << +m_branch; }

    uint8_t GetBranch() const { return m_branch; }

  private:
    uint8_t m_branch{0};
};

NS_OBJECT_ENSURE_REGISTERED(BranchTag);

static uint8_t
ExtractBranch(Ptr<const Packet> p)
{
    if (!p)
    {
        return 0;
    }
    BranchTag tag;
    return p->PeekPacketTag(tag) ? tag.GetBranch() : 0;
}

static std::string
JsonEscape(const std::string& s)
{
    std::ostringstream out;
    for (char c : s)
    {
        switch (c)
        {
        case '"':
            out << "\\\"";
            break;
        case '\\':
            out << "\\\\";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            out << c;
            break;
        }
    }
    return out.str();
}

// ---------------------------------------------------------------------------
// Poisson / exponential UDP source
//   inter-arrival time ~ Exp(mean = 1/lambda)      -> Poisson arrival process
//   payload size       ~ Exp(mean = meanPayload)   -> exponential service time
// ---------------------------------------------------------------------------
class PoissonUdpSource : public Application
{
  public:
    PoissonUdpSource() = default;
    ~PoissonUdpSource() override = default;

    void Setup(const std::vector<Address>& peers,
               const std::vector<double>& weights,
               double lambdaPps,
               double meanPayloadBytes,
               uint32_t maxPayloadBytes,
               uint8_t branchId = 0)
    {
        NS_ABORT_MSG_IF(peers.empty() || peers.size() != weights.size(), "Invalid source routes");
        m_peers = peers;
        m_cumulative.clear();
        double cumulative = 0.0;
        for (double weight : weights)
        {
            NS_ABORT_MSG_IF(weight < -1e-12, "Negative route weight");
            cumulative += std::max(0.0, weight);
            m_cumulative.push_back(cumulative);
        }
        NS_ABORT_MSG_IF(std::abs(cumulative - 1.0) > 1e-6, "Route weights must sum to one");
        m_cumulative.back() = 1.0;

        m_choice = CreateObject<UniformRandomVariable>();
        m_branchId = branchId;
        m_gap = CreateObject<ExponentialRandomVariable>();
        m_gap->SetAttribute("Mean", DoubleValue(1.0 / lambdaPps));
        m_size = CreateObject<ExponentialRandomVariable>();
        m_size->SetAttribute("Mean", DoubleValue(meanPayloadBytes));
        m_size->SetAttribute("Bound", DoubleValue(static_cast<double>(maxPayloadBytes)));
    }

  private:
    void StartApplication() override
    {
        m_socket = Socket::CreateSocket(GetNode(), UdpSocketFactory::GetTypeId());
        m_socket->Bind();
        ScheduleNext();
    }

    void StopApplication() override
    {
        if (m_event.IsPending())
        {
            Simulator::Cancel(m_event);
        }
        if (m_socket)
        {
            m_socket->Close();
        }
    }

    void ScheduleNext()
    {
        m_event = Simulator::Schedule(Seconds(m_gap->GetValue()),
                                      &PoissonUdpSource::SendPacket,
                                      this);
    }

    void SendPacket()
    {
        const uint32_t size =
            std::max<uint32_t>(1, static_cast<uint32_t>(std::llround(m_size->GetValue())));
        Ptr<Packet> pkt = Create<Packet>(size);
        if (m_branchId > 0)
        {
            pkt->AddPacketTag(BranchTag(m_branchId));
        }
        const double choice = m_choice->GetValue();
        size_t route = 0;
        while (route + 1 < m_peers.size() && choice >= m_cumulative[route])
        {
            ++route;
        }
        m_socket->SendTo(pkt, 0, m_peers[route]);
        ScheduleNext();
    }

    Ptr<Socket> m_socket;
    std::vector<Address> m_peers;
    std::vector<double> m_cumulative;
    Ptr<UniformRandomVariable> m_choice;
    uint8_t m_branchId{0};
    Ptr<ExponentialRandomVariable> m_gap;
    Ptr<ExponentialRandomVariable> m_size;
    EventId m_event;
};

// ---------------------------------------------------------------------------
// Links & Queue Helpers
// ---------------------------------------------------------------------------
struct LinkInfo
{
    std::string name;
    std::string type; // ETH / MW / FIBER / TRANSIT
    Ptr<Node> a;
    Ptr<Node> b;
    NetDeviceContainer devices;
    Ipv4InterfaceContainer interfaces;
    std::string dataRate;
    std::string delay;
    double delaySeconds;
};

static uint32_t g_subnetCounter = 1;
static constexpr const char* kInfiniteQueueStr = "1000000p";

static LinkInfo
MakeLink(Ptr<Node> a,
         Ptr<Node> b,
         const std::string& name,
         const std::string& type,
         const std::string& dataRate,
         const std::string& delay,
         const std::string& devQueueSize,
         bool enableFlowControl,
         bool enablePcap)
{
    PointToPointHelper p2p;
    if (!enableFlowControl)
    {
        p2p.DisableFlowControl();
    }
    p2p.SetDeviceAttribute("DataRate", StringValue(dataRate));
    // Large MTU so exponentially distributed packet sizes are never fragmented.
    p2p.SetDeviceAttribute("Mtu", UintegerValue(65000));
    p2p.SetChannelAttribute("Delay", StringValue(delay));
    p2p.SetQueue("ns3::DropTailQueue<Packet>",
                 "MaxSize",
                 QueueSizeValue(QueueSize(devQueueSize)));

    NodeContainer pair(a, b);
    NetDeviceContainer devices = p2p.Install(pair);

    std::ostringstream network;
    network << "10.1." << g_subnetCounter << ".0";
    Ipv4AddressHelper address;
    address.SetBase(Ipv4Address(network.str().c_str()), Ipv4Mask("255.255.255.252"));
    Ipv4InterfaceContainer interfaces = address.Assign(devices);
    ++g_subnetCounter;

    if (enablePcap)
    {
        std::filesystem::create_directories("pcap");
        p2p.EnablePcap("pcap/" + name, devices.Get(0), true);
        p2p.EnablePcap("pcap/" + name, devices.Get(1), true);
    }

    return {name, type, a, b, devices, interfaces, dataRate, delay, Time(delay).GetSeconds()};
}

static void
InstallPathRoutes(const std::vector<LinkInfo>& path, Ipv4Address destination)
{
    for (const LinkInfo& link : path)
    {
        Ptr<Ipv4> ipv4 = link.a->GetObject<Ipv4>();
        const int32_t outIf = ipv4->GetInterfaceForDevice(link.devices.Get(0));
        NS_ABORT_MSG_IF(outIf < 0, "Missing outgoing interface while installing route");
        Ipv4StaticRoutingHelper helper;
        Ptr<Ipv4StaticRouting> routing = helper.GetStaticRouting(ipv4);
        routing->AddHostRouteTo(destination,
                                link.interfaces.GetAddress(1),
                                static_cast<uint32_t>(outIf));
    }
}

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

    void Finalize(double endSec) { AdvanceArea(endSec); }

    double AvgQueueLen() const
    {
        const double span = std::max(1e-9, measureEndSec - measureStartSec);
        return qAreaSec / span;
    }
    double AvgWaitMs() const { return dequeued ? (1000.0 * waitTimeSumSec / dequeued) : 0.0; }
    double AvgServiceMs() const { return served ? (1000.0 * serviceTimeSumSec / served) : 0.0; }
    double AvgSojournMs() const { return AvgWaitMs() + AvgServiceMs(); }
    double MeasuredLambdaInPps() const
    {
        const double span = std::max(1e-9, measureEndSec - measureStartSec);
        return static_cast<double>(arrivals + queueDrops) / span;
    }
    double MeasuredLambdaAcceptedPps() const
    {
        const double span = std::max(1e-9, measureEndSec - measureStartSec);
        return static_cast<double>(arrivals) / span;
    }
    double MeasuredRho() const
    {
        const double span = std::max(1e-9, measureEndSec - measureStartSec);
        return serviceTimeSumSec / span;
    }
    double DropRatePercent() const
    {
        const uint64_t total = arrivals + queueDrops;
        return total ? (100.0 * static_cast<double>(queueDrops) / static_cast<double>(total)) : 0.0;
    }

  private:
    void AdvanceArea(double nowSec)
    {
        const double clamped = std::clamp(nowSec, measureStartSec, measureEndSec);
        if (clamped > m_lastUpdateSec)
        {
            qAreaSec += static_cast<double>(m_currentQ) * (clamped - m_lastUpdateSec);
            m_lastUpdateSec = clamped;
        }
    }

    void OnQDiscEnqueue(Ptr<const QueueDiscItem> item)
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

    void OnQDiscDropBeforeEnqueue(Ptr<const QueueDiscItem>, const char* reason)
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

    void OnPhyTxBegin(Ptr<const Packet> p)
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

    uint32_t m_currentQ{0};
    double m_lastUpdateSec{1.0};
    std::deque<std::pair<uint64_t, double>> m_enqTimes;
};

// ---------------------------------------------------------------------------
// Animation & Link Trace Recorder
// ---------------------------------------------------------------------------
struct AnimRecorder
{
    struct PacketEvent
    {
        double tMs;
        uint32_t linkIdx;
        uint8_t branch;
        uint32_t sizeBytes;
        double txDurMs;
        double propDelayMs;
        uint8_t status; // 0 = delivered, 1 = queue drop
    };

    struct Snapshot
    {
        double tMs;
        std::vector<uint32_t> qLen;
        std::vector<double> txMbps;
        std::vector<uint64_t> qDrop;
        uint64_t brTx[3]{0, 0, 0};
        uint64_t brRx[3]{0, 0, 0};
        double brMbps[3]{0.0, 0.0, 0.0};
    };

    struct LinkHook
    {
        AnimRecorder* rec{nullptr};
        uint32_t linkIdx{0};
        double rateBps{0.0};
        double effectiveDelaySec{0.0};
        bool isFromPc{false};
        bool isToServer{false};
        Ptr<PointToPointNetDevice> devTx;
        Ptr<PointToPointNetDevice> devRx;
        Ptr<Queue<Packet>> devQueue;
        Ptr<QueueDisc> rootQDisc;
        uint64_t txPkts{0};
        uint64_t rxPkts{0};
        uint64_t qDropPkts{0};
        uint64_t earlyDropPkts{0};
        uint64_t overflowDropPkts{0};
        uint64_t windowTxBytes{0};

        void OnPhyTxBegin(Ptr<const Packet> p)
        {
            ++txPkts;
            const uint32_t sz = p ? p->GetSize() : 0;
            windowTxBytes += sz;
            const uint8_t br = ExtractBranch(p);
            if (isFromPc && br >= 1 && br <= 3)
            {
                ++rec->brTxPkts[br - 1];
            }
            const double nowSec = Simulator::Now().GetSeconds();
            if (rec->captureEvents && nowSec >= rec->winStartSec && nowSec <= rec->winEndSec &&
                rec->events.size() < rec->maxEvents && br > 0)
            {
                const double txDurMs = (rateBps > 0.0) ? (sz * 8.0 / rateBps) * 1000.0 : 0.0;
                const double propMs = effectiveDelaySec * 1000.0;
                rec->events.push_back({nowSec * 1000.0, linkIdx, br, sz, txDurMs, propMs, 0});
            }
        }

        void OnPhyRxEnd(Ptr<const Packet> p)
        {
            ++rxPkts;
            if (isToServer)
            {
                const uint8_t br = ExtractBranch(p);
                if (br >= 1 && br <= 3)
                {
                    ++rec->brRxPkts[br - 1];
                    rec->brWindowRxBytes[br - 1] += (p ? p->GetSize() : 0);
                }
            }
        }

        void RecordQueueDrop(Ptr<const Packet> p, const char* reason = nullptr)
        {
            ++qDropPkts;
            if (reason && (std::strstr(reason, "Unforced") != nullptr ||
                           std::strstr(reason, "Forced") != nullptr))
            {
                ++earlyDropPkts;
            }
            else
            {
                ++overflowDropPkts;
            }
            const double nowSec = Simulator::Now().GetSeconds();
            const uint8_t br = ExtractBranch(p);
            if (rec->captureEvents && nowSec >= rec->winStartSec && nowSec <= rec->winEndSec &&
                rec->events.size() < rec->maxEvents && br > 0)
            {
                const uint32_t sz = p ? p->GetSize() : 0;
                rec->events.push_back({nowSec * 1000.0, linkIdx, br, sz, 0.0, 0.0, 1});
            }
        }

        void OnMacTxDrop(Ptr<const Packet> p) { RecordQueueDrop(p, nullptr); }

        void OnQueueDiscDropBeforeEnqueue(Ptr<const QueueDiscItem> item, const char* reason)
        {
            RecordQueueDrop(item ? item->GetPacket() : nullptr, reason);
        }

        uint32_t CurrentQueuePackets() const
        {
            uint32_t q = devQueue ? devQueue->GetNPackets() : 0;
            if (rootQDisc)
            {
                q += rootQDisc->GetNPackets();
            }
            return q;
        }
    };

    bool captureEvents{true};
    double sampleMs{25.0};
    double winStartSec{1.0};
    double winEndSec{2.5};
    double durationSec{16.0};
    uint32_t maxEvents{25000};

    uint64_t brTxPkts[3]{0, 0, 0};
    uint64_t brRxPkts[3]{0, 0, 0};
    uint64_t brWindowRxBytes[3]{0, 0, 0};

    std::vector<std::unique_ptr<LinkHook>> hooks;
    std::vector<PacketEvent> events;
    std::vector<Snapshot> snapshots;

    void Attach(const std::vector<LinkInfo>& links,
                const std::vector<double>& effectiveDelaysSec,
                const NodeContainer& pcNodes,
                Ptr<Node> serverNode)
    {
        hooks.reserve(links.size());
        for (uint32_t i = 0; i < links.size(); ++i)
        {
            const LinkInfo& l = links[i];
            auto h = std::make_unique<LinkHook>();
            h->rec = this;
            h->linkIdx = i;
            h->rateBps = static_cast<double>(DataRate(l.dataRate).GetBitRate());
            h->effectiveDelaySec = effectiveDelaysSec[i];
            h->isFromPc = false;
            for (uint32_t source = 0; source < pcNodes.GetN(); ++source)
            {
                h->isFromPc = h->isFromPc || l.a == pcNodes.Get(source);
            }
            h->isToServer = (l.b == serverNode);
            h->devTx = DynamicCast<PointToPointNetDevice>(l.devices.Get(0));
            h->devRx = DynamicCast<PointToPointNetDevice>(l.devices.Get(1));
            h->devQueue = h->devTx->GetQueue();

            Ptr<TrafficControlLayer> tc = l.a->GetObject<TrafficControlLayer>();
            if (tc)
            {
                h->rootQDisc = tc->GetRootQueueDiscOnDevice(h->devTx);
            }

            h->devTx->TraceConnectWithoutContext("PhyTxBegin",
                                                 MakeCallback(&LinkHook::OnPhyTxBegin, h.get()));
            h->devRx->TraceConnectWithoutContext("PhyRxEnd",
                                                 MakeCallback(&LinkHook::OnPhyRxEnd, h.get()));
            h->devTx->TraceConnectWithoutContext("MacTxDrop",
                                                 MakeCallback(&LinkHook::OnMacTxDrop, h.get()));
            if (h->rootQDisc)
            {
                h->rootQDisc->TraceConnectWithoutContext(
                    "DropBeforeEnqueue",
                    MakeCallback(&LinkHook::OnQueueDiscDropBeforeEnqueue, h.get()));
            }
            hooks.push_back(std::move(h));
        }
    }

    void SampleNow()
    {
        Snapshot s;
        s.tMs = Simulator::Now().GetSeconds() * 1000.0;
        const double dtSec = std::max(1e-6, sampleMs / 1000.0);
        const size_t n = hooks.size();
        s.qLen.resize(n);
        s.txMbps.resize(n);
        s.qDrop.resize(n);
        for (size_t i = 0; i < n; ++i)
        {
            s.qLen[i] = hooks[i]->CurrentQueuePackets();
            s.txMbps[i] = (hooks[i]->windowTxBytes * 8.0) / (dtSec * 1e6);
            hooks[i]->windowTxBytes = 0;
            s.qDrop[i] = hooks[i]->qDropPkts;
        }
        for (int b = 0; b < 3; ++b)
        {
            s.brTx[b] = brTxPkts[b];
            s.brRx[b] = brRxPkts[b];
            s.brMbps[b] = (brWindowRxBytes[b] * 8.0) / (dtSec * 1e6);
            brWindowRxBytes[b] = 0;
        }
        snapshots.push_back(std::move(s));

        if (Simulator::Now().GetSeconds() + (sampleMs / 1000.0) <= durationSec + 1e-9)
        {
            Simulator::Schedule(MilliSeconds(sampleMs), &AnimRecorder::SampleNow, this);
        }
    }
};

int
main(int argc, char* argv[])
{
    // ---- Queue management parameters --------------------------------------
    std::string queueMode = "droptail"; // "mm1" | "droptail" | "red"
    std::string queueSize = "20p";      // Finite buffer capacity K (packets)
    double redMinTh = 5.0;              // RED min_th (packets)
    double redMaxTh = 15.0;             // RED max_th (packets)
    double redMaxP = 0.1;               // RED max_p (LInterm = 1 / redMaxP)
    double redQw = 0.02;                // RED EWMA queue weight w_q (tuned for K=20p)
    bool redGentle = false;             // Classic 2-threshold RED (hard drop at max_th)
    bool redWait = true;

    // ---- Traffic arrival parameters ---------------------------------------
    double totalGamma = 0.0; // Total Poisson arrival rate Gamma = gamma1 + gamma2 (pps)
    double gamma1 = 0.0;     // PC1 arrival rate (pps)
    double gamma2 = 0.0;     // PC2 arrival rate (pps)
    std::string rate1 = "12Mbps";
    std::string rate2 = "12Mbps";
    double meanPacketSize = 1000.0; // Mean exponential UDP payload (Bytes)

    // ---- Physical Link Media, DataRates & Propagation Delays --------------
    // Ethernet  : 100 Mbps, 200 m @ 2e8 m/s  -> 1us
    // Microwave : 20 Mbps,  25 km @ 3e8 m/s  -> 83.33us (83333ns)
    // Fiber     : 1 Gbps,  100 km @ 2e8 m/s  -> 0.5ms (500us)
    std::string ethRate = "100Mbps";
    std::string ethDelay = "1us";
    std::string mwRate = "20Mbps";
    std::string mwDelay = "83333ns";
    std::string fiberRate = "1Gbps";
    std::string fiberDelay = "0.5ms";
    std::string transitDelay = "1ns"; // Ideal internal orthogonal bend jumper
    std::string serviceRate = "";     // Optional uniform override for all 6 routers
    std::string r1Rate = "";          // Branch 1 (1 router):  default fiberRate (1Gbps Fiber)
    std::string r2Rate = "";          // Branch 2 (router 1):  default ethRate   (100Mbps Eth)
    std::string r3Rate = "";          // Branch 2 (router 2):  default mwRate    (20Mbps MW)
    std::string r4Rate = "";          // Branch 3 (router 1):  default ethRate   (100Mbps Eth)
    std::string r5Rate = "";          // Branch 3 (router 2):  default mwRate    (20Mbps MW, Bottleneck 1)
    std::string r6Rate = "";          // Branch 3 (router 3):  default mwRate    (20Mbps MW, Bottleneck 2)

    // ---- Branching probabilities (clean planar DAG) -----------------------
    double pc1ToR1 = 0.30; // PC1 -> R1 (30%), R2 (70%)
    double pc2ToR4 = 0.70; // PC2 -> R4 (70%), R2 (30%)
    double r2ToR3 = 0.50;  // R2  -> R3 (50%), R5 (50%)
    double r5ToR6 = 0.80;  // R5  -> R6 (80%), R3 (20%)

    // ---- Simulation timing & outputs --------------------------------------
    double duration = 16.0;
    double drainTime = 1.0;
    double warmup = 1.0;

    bool pcap = false;
    bool animation = true;
    std::string xmlFile = "";      // Default: sim-mm1.xml | sim-droptail.xml | sim-red.xml
    double netAnimStart = 1.20;    // Start recording packets after warm-up (steady congestion)
    double netAnimDuration = 0.60; // Steady-state capture window (trimmed to start right at drops)
    double nodeScale = 1.0;
    double layoutScale = 1.5;
    bool webAnim = true;
    double animSampleMs = 25.0;
    double animWindowStart = 1.0;
    double animWindow = 1.5;
    uint32_t animMaxEvents = 25000;

    CommandLine cmd(__FILE__);
    cmd.AddValue("queueMode", "Queue discipline: mm1 | droptail | red", queueMode);
    cmd.AddValue("queueSize", "Finite buffer capacity K for droptail/red, e.g. 20p", queueSize);
    cmd.AddValue("redMinTh", "RED minimum threshold min_th (packets)", redMinTh);
    cmd.AddValue("redMaxTh", "RED maximum threshold max_th (packets)", redMaxTh);
    cmd.AddValue("redMaxP", "RED maximum drop probability max_p (0, 1]", redMaxP);
    cmd.AddValue("redQw", "RED EWMA weight q_w", redQw);
    cmd.AddValue("redGentle", "Use Gentle RED (false = classic hard drop at max_th)", redGentle);
    cmd.AddValue("redWait", "RED Wait attribute", redWait);

    cmd.AddValue("totalGamma", "Total Poisson arrival rate Gamma (pps), split 50/50", totalGamma);
    cmd.AddValue("gamma1", "PC1 Poisson arrival rate (pps), overrides rate1", gamma1);
    cmd.AddValue("gamma2", "PC2 Poisson arrival rate (pps), overrides rate2", gamma2);
    cmd.AddValue("rate1", "PC1 offered payload rate, e.g. 12Mbps", rate1);
    cmd.AddValue("rate2", "PC2 offered payload rate, e.g. 12Mbps", rate2);
    cmd.AddValue("meanPacketSize", "Mean exponential UDP payload (bytes)", meanPacketSize);

    cmd.AddValue("ethRate", "Ethernet link DataRate (default 100Mbps)", ethRate);
    cmd.AddValue("ethDelay", "Ethernet propagation delay (200m @ 2e8 m/s = 1us)", ethDelay);
    cmd.AddValue("mwRate", "Microwave link DataRate (default 20Mbps)", mwRate);
    cmd.AddValue("mwDelay", "Microwave propagation delay (25km @ 3e8 m/s = 83333ns)", mwDelay);
    cmd.AddValue("fiberRate", "Fiber link DataRate (default 1Gbps)", fiberRate);
    cmd.AddValue("fiberDelay", "Fiber propagation delay (100km @ 2e8 m/s = 0.5ms)", fiberDelay);
    cmd.AddValue("transitDelay", "Internal ideal orthogonal bend delay", transitDelay);
    cmd.AddValue("serviceRate", "If non-empty, override DataRate for all 6 routers", serviceRate);
    cmd.AddValue("r1Rate", "Router R1 service DataRate (default fiberRate)", r1Rate);
    cmd.AddValue("r2Rate", "Router R2 service DataRate (default ethRate)", r2Rate);
    cmd.AddValue("r3Rate", "Router R3 service DataRate (default mwRate)", r3Rate);
    cmd.AddValue("r4Rate", "Router R4 service DataRate (default ethRate)", r4Rate);
    cmd.AddValue("r5Rate", "Router R5 service DataRate (default mwRate)", r5Rate);
    cmd.AddValue("r6Rate", "Router R6 service DataRate (default mwRate)", r6Rate);

    cmd.AddValue("pc1ToR1", "P(PC1 -> R1); rest goes to R2", pc1ToR1);
    cmd.AddValue("pc2ToR4", "P(PC2 -> R4); rest goes to R2", pc2ToR4);
    cmd.AddValue("r2ToR3", "P(R2 -> R3); rest goes to R5", r2ToR3);
    cmd.AddValue("r5ToR6", "P(R5 -> R6); rest goes to R3", r5ToR6);

    cmd.AddValue("duration", "Simulation duration (seconds)", duration);
    cmd.AddValue("drainTime", "Stop sources this many seconds before end", drainTime);
    cmd.AddValue("warmup", "Steady-state warm-up ignored by per-queue stats (seconds)", warmup);

    cmd.AddValue("pcap", "Write PCAP traces", pcap);
    cmd.AddValue("animation", "Write NetAnim XML", animation);
    cmd.AddValue("xmlFile", "NetAnim XML filename (default: sim-<queueMode>.xml)", xmlFile);
    cmd.AddValue("netAnimStart", "NetAnim packet trace start time (seconds)", netAnimStart);
    cmd.AddValue("netAnimDuration", "NetAnim packet trace window length (seconds)", netAnimDuration);
    cmd.AddValue("nodeScale", "NetAnim icon size multiplier", nodeScale);
    cmd.AddValue("layoutScale", "NetAnim spacing multiplier between nodes", layoutScale);
    cmd.AddValue("webAnim", "Write trace JSON/JS", webAnim);
    cmd.AddValue("animSampleMs", "Snapshot interval in ms", animSampleMs);
    cmd.AddValue("animWindowStart", "Detailed trace start (seconds)", animWindowStart);
    cmd.AddValue("animWindow", "Detailed trace length (seconds)", animWindow);
    cmd.AddValue("animMaxEvents", "Maximum detailed trace events", animMaxEvents);
    cmd.Parse(argc, argv);

    // ---- Validate arguments -----------------------------------------------
    for (char& c : queueMode)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    NS_ABORT_MSG_IF(queueMode != "mm1" && queueMode != "droptail" && queueMode != "red",
                    "queueMode must be 'mm1', 'droptail', or 'red'");
    NS_ABORT_MSG_IF(!std::isfinite(meanPacketSize) || meanPacketSize < 1 || meanPacketSize > 10000,
                    "meanPacketSize must be in [1, 10000] bytes");
    NS_ABORT_MSG_IF(!std::isfinite(redMinTh) || !std::isfinite(redMaxTh) || redMinTh < 0 ||
                        redMaxTh < redMinTh,
                    "Require 0 <= redMinTh <= redMaxTh");
    NS_ABORT_MSG_IF(!std::isfinite(redMaxP) || redMaxP <= 0.0 || redMaxP > 1.0,
                    "redMaxP must be in (0, 1]");
    NS_ABORT_MSG_IF(!std::isfinite(redQw) || redQw <= 0.0 || redQw > 1.0,
                    "redQw must be in (0, 1]");

    const double pc1ToR2 = 1.0 - pc1ToR1;
    const double pc2ToR2 = 1.0 - pc2ToR4;
    const double r2ToR5 = 1.0 - r2ToR3;
    const double r5ToR3 = 1.0 - r5ToR6;
    NS_ABORT_MSG_IF(pc1ToR1 < 0 || pc1ToR2 < -1e-9 || pc2ToR4 < 0 || pc2ToR2 < -1e-9 ||
                        r2ToR3 < 0 || r2ToR5 < -1e-9 || r5ToR6 < 0 || r5ToR3 < -1e-9,
                    "All branching probabilities must be in [0, 1]");
    NS_ABORT_MSG_IF(!std::isfinite(duration) || !std::isfinite(drainTime) || duration < 2 ||
                        drainTime <= 0 || duration - drainTime <= 1,
                    "Require duration >= 2 and 0 < drainTime < duration - 1");

    const QueueSize finiteCap(queueSize);
    NS_ABORT_MSG_IF(finiteCap.GetUnit() != QueueSizeUnit::PACKETS || finiteCap.GetValue() == 0,
                    "queueSize must be a positive packet capacity, e.g. 20p");
    const uint32_t queueCap = finiteCap.GetValue();

    constexpr size_t kNumRouters = 6;
    const std::string routerMedia[kNumRouters] = {"FIBER", "ETH", "MW", "ETH", "MW", "MW"};
    const std::string routerDelays[kNumRouters] = {fiberDelay, ethDelay, mwDelay,
                                                   ethDelay,   mwDelay,  mwDelay};
    std::string routerRates[kNumRouters] = {
        r1Rate.empty() ? fiberRate : r1Rate,
        r2Rate.empty() ? ethRate : r2Rate,
        r3Rate.empty() ? mwRate : r3Rate,
        r4Rate.empty() ? ethRate : r4Rate,
        r5Rate.empty() ? mwRate : r5Rate,
        r6Rate.empty() ? mwRate : r6Rate,
    };
    if (!serviceRate.empty())
    {
        for (auto& r : routerRates)
        {
            r = serviceRate;
        }
    }
    for (const auto& r : routerRates)
    {
        NS_ABORT_MSG_IF(DataRate(r).GetBitRate() == 0, "All router DataRates must be positive");
    }

    if (totalGamma > 0.0)
    {
        gamma1 = 0.5 * totalGamma;
        gamma2 = 0.5 * totalGamma;
    }
    else
    {
        if (gamma1 <= 0.0)
        {
            gamma1 = static_cast<double>(DataRate(rate1).GetBitRate()) / (8.0 * meanPacketSize);
        }
        if (gamma2 <= 0.0)
        {
            gamma2 = static_cast<double>(DataRate(rate2).GetBitRate()) / (8.0 * meanPacketSize);
        }
    }
    NS_ABORT_MSG_IF(gamma1 <= 0.0 || gamma2 <= 0.0, "Source arrival rates must be positive");
    const double gammaTotal = gamma1 + gamma2;

    const uint32_t maxPayload = 60000;
    const double ipUdpHeaderBytes = 28.0;
    const double pppHeaderBytes = 2.0;
    const double headerBytes = ipUdpHeaderBytes + pppHeaderBytes; // 30 B
    const double meanFrameBytes = meanPacketSize + headerBytes;   // 1030 B
    const double meanFrameBits = 8.0 * meanFrameBytes;            // 8240 bits

    std::filesystem::create_directories("results");

    // ---- Clean 90-degree Orthogonal Topology (6 Routers: 1 / 2 / 3) -------
    struct Placed
    {
        Ptr<Node> node;
        const char* label;
        double x;
        double y;
        int kind; // 0 queue router, 1 PC, 2 Server, 3 orthogonal corner/junction
    };
    std::vector<Placed> placed;
    NodeContainer all;
    auto node = [&](const char* label, double x, double y, int kind = 3) {
        auto n = CreateObject<Node>();
        all.Add(n);
        placed.push_back({n, label, x, y, kind});
        return n;
    };

    // Main nodes on a strict orthogonal grid
    auto pc1 = node("PC1", 0.5, 2.0, 1);
    auto pc2 = node("PC2", 0.5, 8.0, 1);

    // Branch 1 (1 router): R1
    auto r1 = node("R1", 10.0, 2.0, 0);
    // Branch 2 (2 routers): R2 -> R3
    auto r2 = node("R2", 5.5, 5.0, 0);
    auto r3 = node("R3", 14.5, 5.0, 0);
    // Branch 3 (3 routers): R4 -> R5 -> R6
    auto r4 = node("R4", 5.5, 8.0, 0);
    auto r5 = node("R5", 10.0, 8.0, 0);
    auto r6 = node("R6", 14.5, 8.0, 0);

    auto server = node("Server", 19.5, 5.0, 2);

    // Orthogonal corner & split/join nodes (zero crossings, strictly 90 degrees)
    auto pc1Split = node("", 2.5, 2.0);
    auto pc1ToR2Corner = node("", 2.5, 4.6);
    auto pc2Split = node("", 2.5, 8.0);
    auto pc2ToR2Corner = node("", 2.5, 5.4);
    auto r2Split = node("", 7.6, 5.0);
    auto r2ToR5Corner = node("", 7.6, 7.2);
    auto r5Split = node("", 12.2, 8.0);
    auto r5ToR3Corner = node("", 12.2, 5.6);
    auto r1OutCorner = node("", 17.2, 2.0);
    auto r6OutCorner = node("", 17.2, 8.0);
    auto serverJoin = node("", 17.2, 5.0);

    // Hidden visual drop targets directly below each router (no link, no IP stack)
    // so NetAnim renders bright red X envelopes falling out without altering RNG streams.
    Ptr<Node> routerNodes[kNumRouters] = {r1, r2, r3, r4, r5, r6};
    const double routerX[kNumRouters] = {10.0, 5.5, 14.5, 5.5, 10.0, 14.5};
    const double routerY[kNumRouters] = {2.0, 5.0, 5.0, 8.0, 8.0, 8.0};
    Ptr<Node> dropTargets[kNumRouters];

    NodeContainer sources(pc1, pc2);

    InternetStackHelper internet;
    internet.Install(all);

    Ptr<Node> bannerNode = nullptr;
    if (animation)
    {
        for (size_t i = 0; i < kNumRouters; ++i)
        {
            dropTargets[i] = CreateObject<Node>();
            placed.push_back({dropTargets[i], "", routerX[i], routerY[i] + 2.0, 4});
        }
        bannerNode = CreateObject<Node>();
        placed.push_back({bannerNode, "", 10.0, 0.35, 5});
    }

    std::vector<LinkInfo> allLinks;
    auto wireLink = [&](Ptr<Node> a,
                        Ptr<Node> b,
                        const std::string& name,
                        const std::string& type = "TRANSIT",
                        const std::string& rate = "",
                        const std::string& delay = "") {
        auto l = MakeLink(a,
                          b,
                          name,
                          type,
                          rate.empty() ? fiberRate : rate,
                          delay.empty() ? transitDelay : delay,
                          kInfiniteQueueStr,
                          false,
                          pcap);
        allLinks.push_back(l);
        return l;
    };

    auto routerLink = [&](Ptr<Node> a,
                          Ptr<Node> b,
                          const std::string& name,
                          const std::string& media,
                          const std::string& rate,
                          const std::string& delay) {
        auto l = MakeLink(a, b, name, media, rate, delay, "1p", true, pcap);
        allLinks.push_back(l);
        return l;
    };

    // Access links (100 Mbps Ethernet, 200 m -> 1us) & orthogonal splits
    const auto pc1In = wireLink(pc1, pc1Split, "pc1_input", "ETH", ethRate, ethDelay);
    const auto pc1ToR1Link = wireLink(pc1Split, r1, "pc1_to_R1");
    const auto pc1Down = wireLink(pc1Split, pc1ToR2Corner, "pc1_to_R2_v");
    const auto pc1ToR2Link = wireLink(pc1ToR2Corner, r2, "pc1_to_R2_h");

    const auto pc2In = wireLink(pc2, pc2Split, "pc2_input", "ETH", ethRate, ethDelay);
    const auto pc2ToR4Link = wireLink(pc2Split, r4, "pc2_to_R4");
    const auto pc2Up = wireLink(pc2Split, pc2ToR2Corner, "pc2_to_R2_v");
    const auto pc2ToR2Link = wireLink(pc2ToR2Corner, r2, "pc2_to_R2_h");

    // Branch 1 (1 router): R1 --[1 Gbps Fiber, 100 km]--> Server
    const auto r1Service =
        routerLink(r1, r1OutCorner, "R1_service", routerMedia[0], routerRates[0], routerDelays[0]);
    const auto r1DownToSrv = wireLink(r1OutCorner, serverJoin, "R1_to_server_v");

    // Branch 2 (2 routers): R2 --[100M Eth]--> R3 / R5, R3 --[20M MW]--> Server
    const auto r2Service =
        routerLink(r2, r2Split, "R2_service", routerMedia[1], routerRates[1], routerDelays[1]);
    const auto r2ToR3Link = wireLink(r2Split, r3, "R2_to_R3");
    const auto r2Down = wireLink(r2Split, r2ToR5Corner, "R2_to_R5_v");
    const auto r2ToR5Link = wireLink(r2ToR5Corner, r5, "R2_to_R5_h");
    const auto r3Service =
        routerLink(r3, serverJoin, "R3_service", routerMedia[2], routerRates[2], routerDelays[2]);

    // Branch 3 (3 routers): R4 --[100M Eth]--> R5 --[20M MW]--> R6 / R3, R6 --[20M MW]--> Server
    const auto r4Service =
        routerLink(r4, r5, "R4_service", routerMedia[3], routerRates[3], routerDelays[3]);
    const auto r5Service =
        routerLink(r5, r5Split, "R5_service", routerMedia[4], routerRates[4], routerDelays[4]);
    const auto r5ToR6Link = wireLink(r5Split, r6, "R5_to_R6");
    const auto r5Up = wireLink(r5Split, r5ToR3Corner, "R5_to_R3_v");
    const auto r5ToR3Link = wireLink(r5ToR3Corner, r3, "R5_to_R3_h");
    const auto r6Service =
        routerLink(r6, r6OutCorner, "R6_service", routerMedia[5], routerRates[5], routerDelays[5]);
    const auto r6UpToSrv = wireLink(r6OutCorner, serverJoin, "R6_to_server_v");

    const auto toServer = wireLink(serverJoin, server, "to_server");

    const LinkInfo stageLinks[kNumRouters] = {r1Service, r2Service, r3Service,
                                              r4Service, r5Service, r6Service};
    const char* stageNames[kNumRouters] = {"R1", "R2", "R3", "R4", "R5", "R6"};

    // ---- Traffic Control: uninstall defaults & install M/M/1 / DropTail / RED ----
    TrafficControlHelper tcClear;
    for (const auto& l : allLinks)
    {
        for (uint32_t i = 0; i < l.devices.GetN(); ++i)
        {
            auto device = l.devices.Get(i);
            auto tc = device->GetNode()->GetObject<TrafficControlLayer>();
            if (tc && tc->GetRootQueueDiscOnDevice(device))
            {
                tcClear.Uninstall(device);
            }
        }
    }

    std::vector<Ptr<QueueDisc>> stageQDiscs(kNumRouters);
    for (size_t i = 0; i < kNumRouters; ++i)
    {
        TrafficControlHelper tch;
        if (queueMode == "mm1")
        {
            tch.SetRootQueueDisc("ns3::FifoQueueDisc",
                                 "MaxSize",
                                 QueueSizeValue(QueueSize(kInfiniteQueueStr)));
        }
        else if (queueMode == "droptail")
        {
            tch.SetRootQueueDisc("ns3::FifoQueueDisc",
                                 "MaxSize",
                                 QueueSizeValue(QueueSize(queueSize)));
        }
        else
        {
            tch.SetRootQueueDisc(
                "ns3::RedQueueDisc",
                "MaxSize",
                QueueSizeValue(QueueSize(queueSize)),
                "MinTh",
                DoubleValue(redMinTh),
                "MaxTh",
                DoubleValue(redMaxTh),
                "LInterm",
                DoubleValue(1.0 / redMaxP),
                "QW",
                DoubleValue(redQw),
                "MeanPktSize",
                UintegerValue(static_cast<uint32_t>(std::llround(meanFrameBytes))),
                "LinkBandwidth",
                DataRateValue(DataRate(stageLinks[i].dataRate)),
                "LinkDelay",
                TimeValue(Time(stageLinks[i].delay)),
                "Wait",
                BooleanValue(redWait),
                "Gentle",
                BooleanValue(redGentle),
                "UseHardDrop",
                BooleanValue(true));
        }
        QueueDiscContainer qdiscs = tch.Install(stageLinks[i].devices.Get(0));
        stageQDiscs[i] = qdiscs.Get(0);
    }

    // ---- Static DAG routing via 6 Server destination IP aliases -----------
    const Ipv4Address destinations[6] = {
        Ipv4Address("10.200.0.1"), // PC1 -> R1 -> Server
        Ipv4Address("10.200.0.2"), // PC1/PC2 -> R2 -> R3 -> Server
        Ipv4Address("10.200.0.3"), // PC1/PC2 -> R2 -> R5 -> R3 -> Server
        Ipv4Address("10.200.0.4"), // PC1/PC2 -> R2 -> R5 -> R6 -> Server
        Ipv4Address("10.200.0.5"), // PC2 -> R4 -> R5 -> R3 -> Server
        Ipv4Address("10.200.0.6"), // PC2 -> R4 -> R5 -> R6 -> Server
    };

    auto serverIp = server->GetObject<Ipv4>();
    const auto serverIf = serverIp->GetInterfaceForDevice(toServer.devices.Get(1));
    for (auto destination : destinations)
    {
        serverIp->AddAddress(serverIf,
                             Ipv4InterfaceAddress(destination, Ipv4Mask("255.255.255.255")));
    }

    // Path 0: PC1 -> R1 -> Server
    InstallPathRoutes({pc1In, pc1ToR1Link, r1Service, r1DownToSrv, toServer}, destinations[0]);

    // Path 1: PC1/PC2 -> R2 -> R3 -> Server
    InstallPathRoutes({pc1In, pc1Down, pc1ToR2Link, r2Service, r2ToR3Link, r3Service, toServer},
                      destinations[1]);
    InstallPathRoutes({pc2In, pc2Up, pc2ToR2Link}, destinations[1]);

    // Path 2: PC1/PC2 -> R2 -> R5 -> R3 -> Server
    InstallPathRoutes({pc1In, pc1Down, pc1ToR2Link, r2Service, r2Down, r2ToR5Link, r5Service, r5Up,
                       r5ToR3Link, r3Service, toServer},
                      destinations[2]);
    InstallPathRoutes({pc2In, pc2Up, pc2ToR2Link}, destinations[2]);

    // Path 3: PC1/PC2 -> R2 -> R5 -> R6 -> Server
    InstallPathRoutes({pc1In, pc1Down, pc1ToR2Link, r2Service, r2Down, r2ToR5Link, r5Service,
                       r5ToR6Link, r6Service, r6UpToSrv, toServer},
                      destinations[3]);
    InstallPathRoutes({pc2In, pc2Up, pc2ToR2Link}, destinations[3]);

    // Path 4: PC2 -> R4 -> R5 -> R3 -> Server
    InstallPathRoutes(
        {pc2In, pc2ToR4Link, r4Service, r5Service, r5Up, r5ToR3Link, r3Service, toServer},
        destinations[4]);

    // Path 5: PC2 -> R4 -> R5 -> R6 -> Server
    InstallPathRoutes(
        {pc2In, pc2ToR4Link, r4Service, r5Service, r5ToR6Link, r6Service, r6UpToSrv, toServer},
        destinations[5]);

    // ---- Per-Router Queue Metrics Trackers (R1..R6) -----------------------
    const double activeStart = 1.0;
    const double activeEnd = duration - drainTime;
    const double activeTime = activeEnd - activeStart;
    const double effectiveWarmup = std::min(std::max(0.0, warmup), 0.25 * activeTime);
    const double statsStart = activeStart + effectiveWarmup;

    std::vector<std::unique_ptr<QueueMetricsTracker>> qTrackers(kNumRouters);
    for (size_t i = 0; i < kNumRouters; ++i)
    {
        qTrackers[i] = std::make_unique<QueueMetricsTracker>();
        qTrackers[i]->AttachToQueueDisc(stageLinks[i],
                                        stageQDiscs[i],
                                        stageNames[i],
                                        statsStart,
                                        activeEnd);
    }

    // ---- Applications -----------------------------------------------------
    const uint16_t dataPort = 9000;
    PacketSinkHelper sink("ns3::UdpSocketFactory",
                          InetSocketAddress(Ipv4Address::GetAny(), dataPort));
    auto sinkApp = sink.Install(server);
    sinkApp.Start(Seconds(0));
    sinkApp.Stop(Seconds(duration));

    const std::vector<Address> pc1Peers = {
        InetSocketAddress(destinations[0], dataPort),
        InetSocketAddress(destinations[1], dataPort),
        InetSocketAddress(destinations[2], dataPort),
        InetSocketAddress(destinations[3], dataPort),
    };
    const std::vector<double> pc1Weights = {
        pc1ToR1,
        pc1ToR2 * r2ToR3,
        pc1ToR2 * r2ToR5 * r5ToR3,
        pc1ToR2 * r2ToR5 * r5ToR6,
    };

    const std::vector<Address> pc2Peers = {
        InetSocketAddress(destinations[1], dataPort),
        InetSocketAddress(destinations[2], dataPort),
        InetSocketAddress(destinations[3], dataPort),
        InetSocketAddress(destinations[4], dataPort),
        InetSocketAddress(destinations[5], dataPort),
    };
    const std::vector<double> pc2Weights = {
        pc2ToR2 * r2ToR3,
        pc2ToR2 * r2ToR5 * r5ToR3,
        pc2ToR2 * r2ToR5 * r5ToR6,
        pc2ToR4 * r5ToR3,
        pc2ToR4 * r5ToR6,
    };

    auto source1 = CreateObject<PoissonUdpSource>();
    source1->Setup(pc1Peers, pc1Weights, gamma1, meanPacketSize, maxPayload, 1);
    auto source2 = CreateObject<PoissonUdpSource>();
    source2->Setup(pc2Peers, pc2Weights, gamma2, meanPacketSize, maxPayload, 2);
    pc1->AddApplication(source1);
    pc2->AddApplication(source2);
    for (auto app : {source1, source2})
    {
        app->SetStartTime(Seconds(activeStart));
        app->SetStopTime(Seconds(activeEnd));
    }

    // ---- Trace & Animation Recorders --------------------------------------
    std::vector<double> effectiveDelaysSec;
    for (const auto& l : allLinks)
    {
        effectiveDelaysSec.push_back(l.delaySeconds);
    }
    AnimRecorder recorder;
    recorder.captureEvents = webAnim;
    recorder.sampleMs = std::max(5.0, animSampleMs);
    recorder.winStartSec = std::clamp(animWindowStart, 0.0, duration);
    recorder.winEndSec = std::clamp(animWindowStart + std::max(0.05, animWindow), 0.0, duration);
    recorder.durationSec = duration;
    recorder.maxEvents = animMaxEvents;
    recorder.Attach(allLinks, effectiveDelaysSec, sources, server);

    if (webAnim)
    {
        Simulator::Schedule(Seconds(0), &AnimRecorder::SampleNow, &recorder);
    }

    std::unique_ptr<AnimationInterface> anim;
    bool haveIcons = false;
    bool haveStatusIcons = false;
    uint32_t qCounterId = 0;
    uint32_t dCounterId = 0;
    EventId netAnimUpdateEvent;
    std::function<void()> updateNetAnimStats;

    struct VisualDropEvent
    {
        double tSec;
        uint32_t fromId;
        uint32_t toId;
        bool isRedEarly;
    };
    std::vector<VisualDropEvent> visualDrops;
    double lastVisualDropSec[kNumRouters] = {-1.0, -1.0, -1.0, -1.0, -1.0, -1.0};
    constexpr uint32_t kMaxVisualDrops = 4000;
    constexpr double kMinDropVisualGapSec = 0.0;
    const double effAnimStart =
        std::clamp(netAnimStart, activeStart, std::max(activeStart, activeEnd - 0.1));
    const double effAnimStop =
        std::min(effAnimStart + std::max(0.05, netAnimDuration), activeEnd);

    struct DropVisualHook
    {
        size_t routerIdx{0};
        uint32_t fromId{0};
        uint32_t toId{0};
        double winStart{1.2};
        double winStop{1.6};
        std::vector<VisualDropEvent>* out{nullptr};
        double* lastSec{nullptr};

        void OnDrop(Ptr<const QueueDiscItem>, const char* reason)
        {
            if (!out || out->size() >= kMaxVisualDrops)
            {
                return;
            }
            const double nowSec = Simulator::Now().GetSeconds();
            if (nowSec < winStart || nowSec > winStop)
            {
                return;
            }
            if (nowSec - (*lastSec) < kMinDropVisualGapSec)
            {
                return;
            }
            *lastSec = nowSec;
            const bool isRed = reason && (std::strstr(reason, "Unforced") != nullptr ||
                                          std::strstr(reason, "Forced") != nullptr);
            out->push_back({nowSec, fromId, toId, isRed});
        }
    };
    std::vector<std::unique_ptr<DropVisualHook>> dropVisualHooks;

    const std::string effectiveXmlFile =
        xmlFile.empty() ? ("sim-" + queueMode + ".xml") : xmlFile;

    std::string modeBanner;
    if (queueMode == "mm1")
    {
        modeBanner = "CHE DO 1: M/M/1 (Bo dem vo han K=inf | Khong nghen, Khong mat goi)";
    }
    else if (queueMode == "droptail")
    {
        modeBanner = "CHE DO 2: DROPTAIL (Bo dem K=" + std::to_string(queueCap) +
                     " goi | Chi rot goi khi hang doi day " + std::to_string(queueCap) + "/" +
                     std::to_string(queueCap) + ")";
    }
    else
    {
        modeBanner = "CHE DO 3: RED (K=" + std::to_string(queueCap) +
                     ", min_th=" + std::to_string(static_cast<int>(redMinTh)) +
                     ", max_th=" + std::to_string(static_cast<int>(redMaxTh)) +
                     " | Huy som RED DROP truoc khi day dem)";
    }

    if (animation)
    {
        if (queueMode != "mm1")
        {
            dropVisualHooks.reserve(kNumRouters);
            for (size_t i = 0; i < kNumRouters; ++i)
            {
                auto h = std::make_unique<DropVisualHook>();
                h->routerIdx = i;
                h->fromId = routerNodes[i]->GetId();
                h->toId = dropTargets[i]->GetId();
                h->winStart = effAnimStart;
                h->winStop = effAnimStop;
                h->out = &visualDrops;
                h->lastSec = &lastVisualDropSec[i];
                stageQDiscs[i]->TraceConnectWithoutContext(
                    "DropBeforeEnqueue",
                    MakeCallback(&DropVisualHook::OnDrop, h.get()));
                dropVisualHooks.push_back(std::move(h));
            }
        }

        const double S = 35.0 * layoutScale;
        for (const Placed& p : placed)
        {
            AnimationInterface::SetConstantPosition(p.node, p.x * S, p.y * S);
        }

        anim = std::make_unique<AnimationInterface>(effectiveXmlFile);
        anim->SetMaxPktsPerTraceFile(500000);
        anim->EnablePacketMetadata(false);
        anim->EnableIpv4RouteTracking("multipath-routes.xml",
                                      Seconds(0),
                                      Seconds(duration),
                                      Seconds(5));

        const std::string queueIcon = FindIcon("queue.png");
        const std::string queueWarnIcon = FindIcon("queue-warn.png");
        const std::string queueDropIcon = FindIcon("queue-drop.png");
        const std::string pcIcon = FindIcon("pc.png");
        const std::string serverIcon = FindIcon("server.png");
        haveIcons = !queueIcon.empty() && !pcIcon.empty() && !serverIcon.empty();
        haveStatusIcons = haveIcons && !queueWarnIcon.empty() && !queueDropIcon.empty();
        uint32_t queueRes = 0;
        uint32_t queueWarnRes = 0;
        uint32_t queueDropRes = 0;
        uint32_t pcRes = 0;
        uint32_t serverRes = 0;
        if (haveIcons)
        {
            queueRes = anim->AddResource(queueIcon);
            pcRes = anim->AddResource(pcIcon);
            serverRes = anim->AddResource(serverIcon);
            if (haveStatusIcons)
            {
                queueWarnRes = anim->AddResource(queueWarnIcon);
                queueDropRes = anim->AddResource(queueDropIcon);
            }
        }

        for (const Placed& p : placed)
        {
            if (p.kind == 5)
            {
                // Top-center mode banner
                anim->UpdateNodeDescription(p.node, modeBanner);
                anim->UpdateNodeSize(p.node, 0.1, 0.1);
                anim->UpdateNodeColor(p.node, 255, 255, 255);
                continue;
            }
            anim->UpdateNodeDescription(p.node, p.label);
            if (p.kind == 4)
            {
                // Invisible drop target on white canvas
                anim->UpdateNodeSize(p.node, 0.1, 0.1);
                anim->UpdateNodeColor(p.node, 255, 255, 255);
                continue;
            }
            if (p.kind == 3)
            {
                anim->UpdateNodeSize(p.node, 3, 3);
                anim->UpdateNodeColor(p.node, 100, 116, 139);
                continue;
            }
            if (haveIcons)
            {
                anim->UpdateNodeImage(p.node->GetId(),
                                      p.kind == 0 ? queueRes : (p.kind == 1 ? pcRes : serverRes));
                if (p.kind == 0)
                {
                    anim->UpdateNodeSize(p.node, 84 * nodeScale, 34 * nodeScale);
                }
                else
                {
                    anim->UpdateNodeSize(p.node, 52 * nodeScale, 52 * nodeScale);
                }
            }
            else
            {
                anim->UpdateNodeSize(p.node, 22 * nodeScale, 22 * nodeScale);
                if (p.kind == 0)
                {
                    anim->UpdateNodeColor(p.node, 0, 100, 255);
                }
                else if (p.kind == 1)
                {
                    anim->UpdateNodeColor(p.node, 0, 200, 0);
                }
                else
                {
                    anim->UpdateNodeColor(p.node, 200, 0, 0);
                }
            }
        }

        for (const LinkInfo& l : allLinks)
        {
            std::string label;
            if (l.name.find("_service") != std::string::npos)
            {
                std::ostringstream desc;
                desc << l.dataRate << " " << l.type;
                if (queueMode == "mm1")
                {
                    desc << " [M/M/1]";
                }
                else if (queueMode == "droptail")
                {
                    desc << " [DT " << queueSize << "]";
                }
                else
                {
                    desc << " [RED " << static_cast<int>(redMinTh) << "/"
                         << static_cast<int>(redMaxTh) << "/" << queueSize << "]";
                }
                label = desc.str();
            }
            else if (l.name == "pc1_input" || l.name == "pc2_input")
            {
                label = l.dataRate + " ETH";
            }
            anim->UpdateLinkDescription(l.a, l.b, label);
        }

        qCounterId = anim->AddNodeCounter("QueuePackets", AnimationInterface::UINT32_COUNTER);
        dCounterId = anim->AddNodeCounter("DroppedPackets", AnimationInterface::UINT32_COUNTER);

        std::unordered_map<uint32_t, uint64_t> prevDropCounts;
        std::unordered_map<uint32_t, int> prevIconState;
        std::unordered_map<uint32_t, std::string> prevDesc;

        updateNetAnimStats = [&, queueRes, queueWarnRes, queueDropRes, prevDropCounts,
                              prevIconState, prevDesc]() mutable {
            if (!anim)
            {
                return;
            }
            for (const Placed& p : placed)
            {
                if (p.kind == 4 || p.kind == 5)
                {
                    continue;
                }
                uint32_t qDiscLen = 0;
                uint64_t dropSum = 0;
                for (size_t i = 0; i < allLinks.size(); ++i)
                {
                    if (allLinks[i].a == p.node)
                    {
                        if (recorder.hooks[i]->rootQDisc)
                        {
                            qDiscLen += recorder.hooks[i]->rootQDisc->GetNPackets();
                        }
                        dropSum += recorder.hooks[i]->qDropPkts;
                    }
                }
                const uint32_t nid = p.node->GetId();
                anim->UpdateNodeCounter(qCounterId, nid, static_cast<double>(qDiscLen));
                anim->UpdateNodeCounter(dCounterId, nid, static_cast<double>(dropSum));

                if (p.kind == 0)
                {
                    const bool recentDrop = (dropSum > prevDropCounts[nid]);
                    prevDropCounts[nid] = dropSum;

                    int state = 0; // 0 = blue (normal), 1 = orange (warn), 2 = red (drop/full)
                    if (queueMode == "mm1")
                    {
                        // M/M/1 infinite buffer: never overflows or triggers drop warnings
                        state = 0;
                    }
                    else if (queueMode == "droptail")
                    {
                        // DropTail: only warns near K and turns red when full (Q == K) or dropping
                        if (recentDrop || qDiscLen >= queueCap)
                        {
                            state = 2;
                        }
                        else if (qDiscLen + 2 >= queueCap)
                        {
                            state = 1;
                        }
                    }
                    else
                    {
                        // RED: warns at min_th and turns red at max_th or on early drop
                        if (recentDrop || qDiscLen >= static_cast<uint32_t>(redMaxTh))
                        {
                            state = 2;
                        }
                        else if (qDiscLen >= static_cast<uint32_t>(redMinTh))
                        {
                            state = 1;
                        }
                    }

                    if (prevIconState.find(nid) == prevIconState.end() ||
                        prevIconState[nid] != state)
                    {
                        prevIconState[nid] = state;
                        if (haveStatusIcons)
                        {
                            anim->UpdateNodeImage(
                                nid,
                                state == 2 ? queueDropRes
                                           : (state == 1 ? queueWarnRes : queueRes));
                        }
                        else if (!haveIcons)
                        {
                            if (state == 2)
                            {
                                anim->UpdateNodeColor(p.node, 239, 68, 68);
                            }
                            else if (state == 1)
                            {
                                anim->UpdateNodeColor(p.node, 245, 158, 11);
                            }
                            else
                            {
                                anim->UpdateNodeColor(p.node, 0, 100, 255);
                            }
                        }
                    }

                    // Mode-specific live router label
                    std::ostringstream liveDesc;
                    liveDesc << p.label;
                    if (queueMode == "mm1")
                    {
                        if (qDiscLen > 0)
                        {
                            liveDesc << " [Q:" << qDiscLen << "]";
                        }
                    }
                    else if (queueMode == "droptail")
                    {
                        if (dropSum > 0)
                        {
                            liveDesc << " [Q:" << qDiscLen << "/" << queueCap
                                     << " | Drop:" << dropSum << "]";
                        }
                        else if (qDiscLen > 0)
                        {
                            liveDesc << " [Q:" << qDiscLen << "/" << queueCap << "]";
                        }
                    }
                    else
                    {
                        if (dropSum > 0)
                        {
                            liveDesc << " [Q:" << qDiscLen << "/" << queueCap
                                     << " | RED Drop:" << dropSum << "]";
                        }
                        else if (qDiscLen > 0)
                        {
                            liveDesc << " [Q:" << qDiscLen << "/" << queueCap << "]";
                        }
                    }
                    const std::string descStr = liveDesc.str();
                    if (prevDesc[nid] != descStr)
                    {
                        prevDesc[nid] = descStr;
                        anim->UpdateNodeDescription(p.node, descStr);
                    }
                }
            }
            if (Simulator::Now().GetSeconds() + 0.01 <= effAnimStop + 1e-9)
            {
                netAnimUpdateEvent =
                    Simulator::Schedule(Seconds(0.01), [&]() { updateNetAnimStats(); });
            }
        };
        // Keep t=0 open so initial icons/sizes/links are written, then gate packet trace to
        // [effAnimStart, effAnimStop] so NetAnim opens straight into steady-state traffic & drops.
        Simulator::Schedule(Seconds(0.001), [&]() {
            if (anim)
            {
                anim->SetStartTime(Seconds(effAnimStart));
                anim->SetStopTime(Seconds(effAnimStop));
            }
        });
        Simulator::Schedule(Seconds(effAnimStart), [&]() { updateNetAnimStats(); });
    }

    // ---- Analytical Open Jackson Network (6 routers: R1..R6) --------------
    const double lamR1 = gamma1 * pc1ToR1;
    const double lamR2 = gamma1 * pc1ToR2 + gamma2 * pc2ToR2;
    const double lamR4 = gamma2 * pc2ToR4;
    const double lamR5 = lamR4 + lamR2 * r2ToR5;
    const double lamR3 = lamR2 * r2ToR3 + lamR5 * r5ToR3;
    const double lamR6 = lamR5 * r5ToR6;

    const double lamTheory[kNumRouters] = {lamR1, lamR2, lamR3, lamR4, lamR5, lamR6};
    double muTheory[kNumRouters];
    double rhoTheory[kNumRouters];
    double nTheory[kNumRouters];
    double lqTheory[kNumRouters];
    double wqTheoryMs[kNumRouters];
    double tTheoryMs[kNumRouters];

    bool allStable = true;
    double rhoMaxTheory = 0.0;
    double totalNTheory = 0.0;
    const double accessTxSec = meanFrameBits / static_cast<double>(DataRate(ethRate).GetBitRate());
    const double accessPropSec = Time(ethDelay).GetSeconds();
    double expectedPropSec = accessPropSec + accessTxSec;

    for (size_t i = 0; i < kNumRouters; ++i)
    {
        const double rateBps = static_cast<double>(DataRate(routerRates[i]).GetBitRate());
        muTheory[i] = rateBps / meanFrameBits;
        rhoTheory[i] = lamTheory[i] / muTheory[i];
        rhoMaxTheory = std::max(rhoMaxTheory, rhoTheory[i]);
        expectedPropSec += (lamTheory[i] / gammaTotal) * stageLinks[i].delaySeconds;
        if (rhoTheory[i] < 1.0)
        {
            nTheory[i] = rhoTheory[i] / (1.0 - rhoTheory[i]);
            lqTheory[i] = rhoTheory[i] * rhoTheory[i] / (1.0 - rhoTheory[i]);
            wqTheoryMs[i] = 1000.0 * rhoTheory[i] / (muTheory[i] * (1.0 - rhoTheory[i]));
            tTheoryMs[i] = 1000.0 / (muTheory[i] - lamTheory[i]);
            totalNTheory += nTheory[i];
        }
        else
        {
            allStable = false;
            nTheory[i] = -1.0;
            lqTheory[i] = -1.0;
            wqTheoryMs[i] = -1.0;
            tTheoryMs[i] = -1.0;
        }
    }
    const double expectedFixedMs = 1000.0 * expectedPropSec;
    const double totalQueueDelayTheoryMs =
        allStable ? (1000.0 * totalNTheory / gammaTotal) : -1.0;
    const double totalDelayTheoryMs =
        allStable ? (totalQueueDelayTheoryMs + expectedFixedMs) : -1.0;

    // ---- Run simulation ---------------------------------------------------
    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    std::cout << "\n=== Open Jackson Network (6 Routers: 1/2/3 Branches | M/M/1 vs DropTail vs RED) ===\n"
              << "queueMode=" << queueMode;
    if (queueMode == "mm1")
    {
        std::cout << " (K = inf)";
    }
    else if (queueMode == "droptail")
    {
        std::cout << " (FifoQueueDisc MaxSize=" << queueSize << ")";
    }
    else
    {
        std::cout << " (RedQueueDisc MaxSize=" << queueSize << ", min_th=" << redMinTh
                  << ", max_th=" << redMaxTh << ", max_p=" << redMaxP << ", qw=" << redQw
                  << ", gentle=" << (redGentle ? "true" : "false") << ")";
    }
    std::cout << "\nGamma=" << std::fixed << std::setprecision(1) << gammaTotal
              << " pps (PC1=" << gamma1 << " pps, PC2=" << gamma2 << " pps), "
              << "L_payload=" << meanPacketSize << " B (L_frame=" << meanFrameBytes << " B), "
              << "rho_max_theory=" << std::setprecision(3) << rhoMaxTheory
              << (allStable ? " [STABLE]" : " [OVERLOAD rho>=1]") << "\n"
              << "Router links: R1=" << routerRates[0] << "(" << routerMedia[0] << "), "
              << "R2=" << routerRates[1] << "(" << routerMedia[1] << "), "
              << "R3=" << routerRates[2] << "(" << routerMedia[2] << "), "
              << "R4=" << routerRates[3] << "(" << routerMedia[3] << "), "
              << "R5=" << routerRates[4] << "(" << routerMedia[4] << "), "
              << "R6=" << routerRates[5] << "(" << routerMedia[5] << ")\n";

    Simulator::Stop(Seconds(duration));
    Simulator::Run();

    for (auto& qt : qTrackers)
    {
        qt->Finalize(activeEnd);
    }

    monitor->CheckForLostPackets(Seconds(0));
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    auto stats = monitor->GetFlowStats();

    struct SummaryRow
    {
        uint32_t branch;
        uint64_t txPackets{0}, rxPackets{0}, lostPackets{0}, rxBytes{0}, rxPayloadBytes{0};
        double lossPercent{0}, measuredLambdaPps{0}, goodputMbps{0}, goodputPps{0}, meanDelayMs{0};
        double delaySeconds{0};
    };
    std::vector<SummaryRow> summaryRows(2);
    summaryRows[0].branch = 1;
    summaryRows[1].branch = 2;

    auto sourceId = [&](const Ipv4FlowClassifier::FiveTuple& tuple) -> uint32_t {
        if (tuple.protocol != 17 || tuple.destinationPort != dataPort)
        {
            return 0;
        }
        if (tuple.sourceAddress == pc1In.interfaces.GetAddress(0))
            return 1;
        if (tuple.sourceAddress == pc2In.interfaces.GetAddress(0))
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
            static_cast<uint64_t>(ipUdpHeaderBytes) * static_cast<uint64_t>(s.rxPackets);
        const uint64_t payloadBytes = (s.rxBytes > headerTotal) ? (s.rxBytes - headerTotal) : 0;
        const double goodputMbps = payloadBytes * 8.0 / activeTime / 1e6;

        csv << item.first << "," << source << "," << tuple.sourceAddress << ","
            << tuple.destinationAddress << "," << s.txPackets << "," << s.rxPackets << "," << lost
            << "," << loss << "," << s.txPackets / activeTime << "," << goodputMbps << "," << delay
            << "\n";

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
        row.measuredLambdaPps = row.txPackets / activeTime;
        row.goodputPps = row.rxPackets / activeTime;
        row.goodputMbps = row.rxPayloadBytes * 8.0 / activeTime / 1e6;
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
    const double netGoodputMbps = netRxPayloadBytes * 8.0 / activeTime / 1e6;
    const double netGoodputPps = netRxPkts / activeTime;
    const double netOfferedMbps = gammaTotal * meanPacketSize * 8.0 / 1e6;

    // ---- Per-router queue metrics CSV (R1..R6) ----------------------------
    std::ofstream queueCsv("results/queue-results.csv");
    queueCsv << "queue,rateMbps,lambdaTheoryPps,lambdaInMeasPps,lambdaAccMeasPps,muTheoryPps,"
                "rhoTheory,rhoMeas,nTheory,nMeas,lqTheory,lqMeas,wqTheoryMs,wqMeasMs,"
                "tTheoryMs,tMeasMs,maxQ,queueDrops,earlyDrops,overflowDrops,dropPercent\n";

    std::cout << "\n--- Per-Router Queue Metrics (R1..R6, steady window [" << statsStart << "s, "
              << activeEnd << "s]) ---\n"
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
            static_cast<double>(DataRate(routerRates[i]).GetBitRate()) / 1e6;
        const double nMeas = qt.AvgQueueLen() + qt.MeasuredRho();
        totalNMeas += nMeas;
        totalQueueDropsWindow += qt.queueDrops;
        totalEarlyDropsWindow += qt.earlyDrops;
        totalOverflowDropsWindow += qt.overflowDrops;

        queueCsv << stageNames[i] << "," << rateMbps << "," << lamTheory[i] << ","
                 << qt.MeasuredLambdaInPps() << "," << qt.MeasuredLambdaAcceptedPps() << ","
                 << muTheory[i] << "," << rhoTheory[i] << "," << qt.MeasuredRho() << ","
                 << nTheory[i] << "," << nMeas << "," << lqTheory[i] << "," << qt.AvgQueueLen()
                 << "," << wqTheoryMs[i] << "," << qt.AvgWaitMs() << "," << tTheoryMs[i] << ","
                 << qt.AvgSojournMs() << "," << qt.maxQueueLen << "," << qt.queueDrops << ","
                 << qt.earlyDrops << "," << qt.overflowDrops << "," << qt.DropRatePercent() << "\n";

        std::cout << std::left << std::setw(5) << stageNames[i] << std::right << std::fixed
                  << std::setprecision(1) << std::setw(8) << rateMbps << std::setw(9)
                  << lamTheory[i] << std::setw(9) << qt.MeasuredLambdaInPps()
                  << std::setprecision(3) << std::setw(8) << rhoTheory[i] << std::setw(8)
                  << qt.MeasuredRho() << std::setprecision(2) << std::setw(8) << lqTheory[i]
                  << std::setw(8) << qt.AvgQueueLen() << std::setprecision(3) << std::setw(9)
                  << tTheoryMs[i] << std::setw(9) << qt.AvgSojournMs() << std::setw(8)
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
    netCsv << queueMode << "," << (queueMode == "mm1" ? 0u : queueCap) << "," << redMinTh << ","
           << redMaxTh << "," << redMaxP << "," << gammaTotal << "," << netOfferedMbps << ","
           << rhoMaxTheory << "," << (allStable ? 1 : 0) << "," << netTxPkts << "," << netRxPkts
           << "," << netLostPkts << "," << netLossPercent << "," << netGoodputPps << ","
           << netGoodputMbps << "," << netMeanDelayMs << "," << littleDelayMeasMs << ","
           << totalDelayTheoryMs << "," << totalQueueDelayTheoryMs << "," << expectedFixedMs << ","
           << (allStable ? totalNTheory : -1.0) << "," << totalNMeas << ","
           << totalQueueDropsWindow << "," << totalEarlyDropsWindow << ","
           << totalOverflowDropsWindow << "\n";
    netCsv.close();

    std::cout << "\n=== Network-Wide Summary ===\n"
              << "  M/M/1 Theory : T_total="
              << (allStable ? (std::to_string(totalDelayTheoryMs) + " ms (queue=" +
                               std::to_string(totalQueueDelayTheoryMs) + " + prop/access=" +
                               std::to_string(expectedFixedMs) + " ms)")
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
    for (size_t i = 0; i < allLinks.size(); ++i)
    {
        const auto& l = allLinks[i];
        const auto& h = recorder.hooks[i];
        linkCsv << l.name << "," << l.type << "," << l.a->GetId() << "," << l.b->GetId() << ","
                << l.dataRate << "," << h->txPkts << "," << h->rxPkts << "," << h->qDropPkts << ","
                << h->earlyDropPkts << "," << h->overflowDropPkts << "\n";
    }
    linkCsv.close();

    monitor->SerializeToXmlFile("results/flowmon.xml", true, true);

    if (webAnim)
    {
        std::sort(recorder.events.begin(),
                  recorder.events.end(),
                  [](const AnimRecorder::PacketEvent& a, const AnimRecorder::PacketEvent& b) {
                      return a.tMs < b.tMs;
                  });

        std::unordered_map<uint32_t, size_t> nodeIdToPlacedIdx;
        for (size_t i = 0; i < placed.size(); ++i)
        {
            nodeIdToPlacedIdx[placed[i].node->GetId()] = i;
        }

        std::ostringstream js;
        js << std::fixed << std::setprecision(4);
        js << "{\n";
        js << "  \"meta\": {"
           << "\"topology\": \"open-jackson-6router-3branch-1-2-3\", "
           << "\"queueMode\": \"" << JsonEscape(queueMode) << "\", "
           << "\"queueSize\": \"" << JsonEscape(queueSize) << "\", "
           << "\"queueCap\": " << (queueMode == "mm1" ? 0u : queueCap) << ", "
           << "\"redMinTh\": " << redMinTh << ", "
           << "\"redMaxTh\": " << redMaxTh << ", "
           << "\"redMaxP\": " << redMaxP << ", "
           << "\"redQw\": " << redQw << ", "
           << "\"gammaTotalPps\": " << gammaTotal << ", "
           << "\"gamma1Pps\": " << gamma1 << ", "
           << "\"gamma2Pps\": " << gamma2 << ", "
           << "\"meanPacketSize\": " << meanPacketSize << ", "
           << "\"headerBytes\": " << headerBytes << ", "
           << "\"duration\": " << duration << ", "
           << "\"animWindowStart\": " << recorder.winStartSec << ", "
           << "\"animWindowEnd\": " << recorder.winEndSec << ", "
           << "\"animSampleMs\": " << recorder.sampleMs << "},\n";

        js << "  \"nodes\": [\n";
        for (size_t i = 0; i < placed.size(); ++i)
        {
            js << "    {\"id\": " << i << ", \"ns3Id\": " << placed[i].node->GetId()
               << ", \"name\": \"" << JsonEscape(placed[i].label) << "\", \"x\": " << placed[i].x
               << ", \"y\": " << placed[i].y << ", \"kind\": " << placed[i].kind << "}"
               << (i + 1 < placed.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        js << "  \"links\": [\n";
        for (size_t i = 0; i < allLinks.size(); ++i)
        {
            const LinkInfo& l = allLinks[i];
            const size_t fromIdx = nodeIdToPlacedIdx[l.a->GetId()];
            const size_t toIdx = nodeIdToPlacedIdx[l.b->GetId()];
            js << "    {\"id\": " << i << ", \"name\": \"" << JsonEscape(l.name) << "\", "
               << "\"from\": " << fromIdx << ", \"to\": " << toIdx << ", "
               << "\"type\": \"" << JsonEscape(l.type) << "\", "
               << "\"dataRate\": \"" << JsonEscape(l.dataRate) << "\", "
               << "\"rateBps\": " << std::setprecision(1) << recorder.hooks[i]->rateBps
               << std::setprecision(4) << ", "
               << "\"delayMs\": " << (l.delaySeconds * 1000.0) << "}"
               << (i + 1 < allLinks.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        js << "  \"summary\": [\n";
        for (size_t i = 0; i < summaryRows.size(); ++i)
        {
            const auto& r = summaryRows[i];
            js << "    {\"branch\": " << r.branch << ", \"txPackets\": " << r.txPackets
               << ", \"rxPackets\": " << r.rxPackets << ", \"lostPackets\": " << r.lostPackets
               << ", \"lossPercent\": " << r.lossPercent
               << ", \"measuredLambdaPps\": " << r.measuredLambdaPps
               << ", \"goodputMbps\": " << r.goodputMbps << ", \"meanDelayMs\": " << r.meanDelayMs
               << "}" << (i + 1 < summaryRows.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        js << "  \"snapshots\": [\n";
        for (size_t sIdx = 0; sIdx < recorder.snapshots.size(); ++sIdx)
        {
            const auto& s = recorder.snapshots[sIdx];
            js << "    [" << std::setprecision(2) << s.tMs << ", [";
            for (size_t i = 0; i < s.qLen.size(); ++i)
            {
                js << s.qLen[i] << (i + 1 < s.qLen.size() ? "," : "");
            }
            js << "], [";
            for (size_t i = 0; i < s.txMbps.size(); ++i)
            {
                js << std::setprecision(3) << s.txMbps[i] << (i + 1 < s.txMbps.size() ? "," : "");
            }
            js << "], [";
            for (size_t i = 0; i < s.qDrop.size(); ++i)
            {
                js << s.qDrop[i] << (i + 1 < s.qDrop.size() ? "," : "");
            }
            js << "], [" << s.brTx[0] << "," << s.brTx[1] << "," << s.brTx[2] << "], ["
               << s.brRx[0] << "," << s.brRx[1] << "," << s.brRx[2] << "], ["
               << std::setprecision(3) << s.brMbps[0] << "," << s.brMbps[1] << "," << s.brMbps[2]
               << "]]" << (sIdx + 1 < recorder.snapshots.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        js << "  \"events\": [\n";
        for (size_t eIdx = 0; eIdx < recorder.events.size(); ++eIdx)
        {
            const auto& ev = recorder.events[eIdx];
            js << "    [" << std::setprecision(3) << ev.tMs << "," << ev.linkIdx << ","
               << static_cast<int>(ev.branch) << "," << ev.sizeBytes << "," << ev.txDurMs << ","
               << ev.propDelayMs << "," << static_cast<int>(ev.status) << "]"
               << (eIdx + 1 < recorder.events.size() ? "," : "") << "\n";
        }
        js << "  ]\n";
        js << "}\n";

        const std::string jsonStr = js.str();
        std::ofstream jsonOut("results/anim-trace.json");
        jsonOut << jsonStr;
        jsonOut.close();

        std::ofstream jsOut("results/anim-data.js");
        jsOut << "window.ANIM_DATA = " << jsonStr << ";\n";
        jsOut.close();
    }

    std::cout << "\nWrote results/{network-summary,flow-results,source-results,queue-results,"
                 "link-results}.csv, results/flowmon.xml";
    if (animation)
    {
        std::cout << ", " << effectiveXmlFile << ", multipath-routes.xml";
    }
    if (webAnim)
    {
        std::cout << ", results/anim-trace.json, results/anim-data.js";
    }
    std::cout << "\n";

    anim.reset();

    // Inject mode-specific visual dropped-packet events (red X envelopes falling below routers)
    // and trim leading normal packets before the first active drop burst so drops appear right away.
    if (animation && !visualDrops.empty())
    {
        double burstStart = visualDrops.front().tSec;
        for (size_t i = 0; i < visualDrops.size(); ++i)
        {
            size_t countIn15Ms = 0;
            for (size_t j = i; j < visualDrops.size() &&
                               visualDrops[j].tSec <= visualDrops[i].tSec + 0.015;
                 ++j)
            {
                ++countIn15Ms;
            }
            if (countIn15Ms >= 4)
            {
                burstStart = visualDrops[i].tSec;
                break;
            }
        }
        const double leadInSec = (queueMode == "droptail") ? 0.0015 : 0.0006;
        const double trimStart = std::max(effAnimStart, burstStart - leadInSec);
        const std::string dropMeta = (queueMode == "red") ? "DROP:RED" : "DROP:DT";

        std::ifstream xmlIn(effectiveXmlFile, std::ios::in | std::ios::binary);
        std::ostringstream filtered;
        std::string line;
        uint64_t injectedDrops = 0;
        while (std::getline(xmlIn, line))
        {
            if (line.rfind("<p ", 0) == 0)
            {
                const size_t pos = line.find("fbTx=\"");
                if (pos != std::string::npos)
                {
                    const double fbTx = std::strtod(line.c_str() + pos + 6, nullptr);
                    if (fbTx < trimStart)
                    {
                        continue;
                    }
                }
            }
            if (line.find("</anim>") != std::string::npos)
            {
                filtered << std::fixed << std::setprecision(6);
                for (const auto& ev : visualDrops)
                {
                    if (ev.tSec < trimStart)
                    {
                        continue;
                    }
                    const double fbTx = ev.tSec;
                    const double lbTx = ev.tSec + 0.0003;
                    const double fbRx = ev.tSec + 0.0012;
                    const double lbRx = ev.tSec + 0.0015;
                    filtered << "<p fId=\"" << ev.fromId << "\" fbTx=\"" << fbTx << "\" lbTx=\""
                             << lbTx << "\" tId=\"" << ev.toId << "\" fbRx=\"" << fbRx
                             << "\" lbRx=\"" << lbRx << "\" meta-info=\"" << dropMeta << "\" />\n";
                    ++injectedDrops;
                }
            }
            filtered << line << "\n";
        }
        xmlIn.close();

        std::ofstream xmlOut(effectiveXmlFile,
                             std::ios::out | std::ios::binary | std::ios::trunc);
        xmlOut << filtered.str();
        xmlOut.close();
        std::cout << "Injected " << injectedDrops << " visual [" << dropMeta
                  << "] animations into " << effectiveXmlFile << " (burst starts at t="
                  << std::fixed << std::setprecision(4) << burstStart << "s)\n";
    }

    Simulator::Destroy();
    return 0;
}
