// multipath-queue.cc
//
// 3 branches PC -> Server, built from queues (M/M/1/K style):
//   Branch 1 : PC -> Br1-R1 -> (down) Br2-R2 -> Br2-R3 -> Server      (1 router in branch 1)
//   Branch 2 : PC -> Br2-R1 -> Br2-R2 -> Br2-R3 -> Server             (3 routers in branch 2)
//   Branch 3 : PC -> Br3-R1 -> Br3-R2 -> (down) Br2-R3 -> Server      (2 routers in branch 3)
//
// - Offered load : --rate1/2/3 (e.g. 8Mbps, 2Gbps) is split into small packets
// - Arrivals     : Poisson (exponential inter-arrival times, lambda = rate / packet size)
// - Service      : exponential (exponential packet size => service time = size / link rate)
// - Errors       : only on the Br2-R2 -> Br2-R3 microwave link (bit error rate)
// - Links        : Ethernet 100 Mbps, Microwave 20 Mbps, Fiber 1 Gbps
// - NetAnim      : every link is horizontal or vertical; routers use netanim-icons/queue.png
//                  if that folder exists, otherwise plain nodes are drawn

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/internet-module.h"
#include "ns3/netanim-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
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
// Packet tag identifying source branch (1, 2, or 3) for trace animation
// ---------------------------------------------------------------------------
class BranchTag : public Tag
{
  public:
    BranchTag() = default;
    explicit BranchTag(uint8_t branch) : m_branch(branch) {}

    static TypeId GetTypeId()
    {
        static TypeId tid = TypeId("ns3::BranchTag")
                                .SetParent<Tag>()
                                .AddConstructor<BranchTag>();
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

    void Setup(Address peer,
               double lambdaPps,
               double meanPayloadBytes,
               uint32_t maxPayloadBytes,
               uint8_t branchId = 0)
    {
        m_peer = peer;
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
        m_socket->Connect(m_peer);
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
        m_socket->Send(pkt);
        ScheduleNext();
    }

    Ptr<Socket> m_socket;
    Address m_peer;
    uint8_t m_branchId{0};
    Ptr<ExponentialRandomVariable> m_gap;
    Ptr<ExponentialRandomVariable> m_size;
    EventId m_event;
};

// ---------------------------------------------------------------------------
// Links
// ---------------------------------------------------------------------------
struct LinkInfo
{
    std::string name;
    std::string type; // ETH / MW / FIBER
    Ptr<Node> a;
    Ptr<Node> b;
    NetDeviceContainer devices;
    Ipv4InterfaceContainer interfaces;
    std::string dataRate;
    std::string delay;
    double delaySeconds;
};

static uint32_t g_subnetCounter = 1;

static LinkInfo
MakeLink(Ptr<Node> a,
         Ptr<Node> b,
         const std::string& name,
         const std::string& type,
         const std::string& dataRate,
         const std::string& delay,
         const std::string& queueSize,
         bool enablePcap)
{
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", StringValue(dataRate));
    // Large MTU so that exponentially distributed packet sizes are never fragmented.
    p2p.SetDeviceAttribute("Mtu", UintegerValue(65000));
    p2p.SetChannelAttribute("Delay", StringValue(delay));
    p2p.SetQueue("ns3::DropTailQueue<Packet>", "MaxSize", QueueSizeValue(QueueSize(queueSize)));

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

    const double delayMs = std::stod(delay.substr(0, delay.find("ms")));
    return {name, type, a, b, devices, interfaces, dataRate, delay, delayMs / 1000.0};
}

// Error model: per-BIT error rate. ns-3 derives the probability that a packet is
// corrupted from its actual size, so exponentially sized packets are handled correctly.
static void
InstallBitErrorModel(const LinkInfo& link, double bitErrorRate)
{
    for (uint32_t i = 0; i < 2; ++i)
    {
        Ptr<PointToPointNetDevice> device =
            DynamicCast<PointToPointNetDevice>(link.devices.Get(i));
        Ptr<RateErrorModel> error = CreateObject<RateErrorModel>();
        error->SetAttribute("ErrorUnit", EnumValue(RateErrorModel::ERROR_UNIT_BIT));
        error->SetAttribute("ErrorRate", DoubleValue(bitErrorRate));
        device->SetAttribute("ReceiveErrorModel", PointerValue(error));
    }
}

static double
PacketErrorFromBer(double ber, double bits)
{
    if (ber <= 0.0)
    {
        return 0.0;
    }
    if (ber >= 1.0)
    {
        return 1.0;
    }
    return 1.0 - std::pow(1.0 - ber, bits);
}

static double
BerFromPacketError(double per, double bits)
{
    if (per <= 0.0)
    {
        return 0.0;
    }
    if (per >= 1.0)
    {
        return 1.0;
    }
    return -std::expm1(std::log1p(-per) / bits);
}

// Static host routes: every hop of `path` forwards `destination` to the next node.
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
// Trace-based Animation Recorder (captures real NS-3 packet & queue events)
// ---------------------------------------------------------------------------
static uint8_t
ExtractBranch(Ptr<const Packet> p)
{
    if (!p)
    {
        return 0;
    }
    BranchTag tag;
    if (p->PeekPacketTag(tag))
    {
        return tag.GetBranch();
    }
    return 0;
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

static uint32_t
ParseQueueCapacity(const std::string& qSize)
{
    std::string digits;
    for (char c : qSize)
    {
        if (std::isdigit(static_cast<unsigned char>(c)))
        {
            digits.push_back(c);
        }
        else
        {
            break;
        }
    }
    return digits.empty() ? 100u : static_cast<uint32_t>(std::stoul(digits));
}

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
        uint8_t status; // 0 = delivered, 1 = queue drop, 2 = BER drop
    };

    struct Snapshot
    {
        double tMs;
        std::vector<uint32_t> qLen;
        std::vector<double> txMbps;
        std::vector<uint64_t> qDrop;
        std::vector<uint64_t> berDrop;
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
        uint64_t berDropPkts{0};
        uint64_t windowTxBytes{0};
        std::unordered_map<uint64_t, size_t> pendingEvents;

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
                const size_t idx = rec->events.size();
                rec->events.push_back(
                    {nowSec * 1000.0, linkIdx, br, sz, txDurMs, propMs, 0});
                if (p)
                {
                    pendingEvents[p->GetUid()] = idx;
                }
            }
        }

        void OnPhyRxEnd(Ptr<const Packet> p)
        {
            ++rxPkts;
            if (p)
            {
                pendingEvents.erase(p->GetUid());
            }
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

        void OnPhyRxDrop(Ptr<const Packet> p)
        {
            ++berDropPkts;
            const double nowSec = Simulator::Now().GetSeconds();
            if (p)
            {
                auto it = pendingEvents.find(p->GetUid());
                if (it != pendingEvents.end())
                {
                    rec->events[it->second].status = 2;
                    pendingEvents.erase(it);
                    return;
                }
            }
            const uint8_t br = ExtractBranch(p);
            if (rec->captureEvents && nowSec >= rec->winStartSec && nowSec <= rec->winEndSec &&
                rec->events.size() < rec->maxEvents && br > 0)
            {
                const uint32_t sz = p ? p->GetSize() : 0;
                rec->events.push_back({nowSec * 1000.0, linkIdx, br, sz, 0.0, 0.0, 2});
            }
        }

        void RecordQueueDrop(Ptr<const Packet> p)
        {
            ++qDropPkts;
            const double nowSec = Simulator::Now().GetSeconds();
            const uint8_t br = ExtractBranch(p);
            if (rec->captureEvents && nowSec >= rec->winStartSec && nowSec <= rec->winEndSec &&
                rec->events.size() < rec->maxEvents && br > 0)
            {
                const uint32_t sz = p ? p->GetSize() : 0;
                rec->events.push_back({nowSec * 1000.0, linkIdx, br, sz, 0.0, 0.0, 1});
            }
        }

        void OnMacTxDrop(Ptr<const Packet> p) { RecordQueueDrop(p); }

        void OnQueueDiscDrop(Ptr<const QueueDiscItem> item)
        {
            RecordQueueDrop(item ? item->GetPacket() : nullptr);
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
    double durationSec{20.0};
    uint32_t maxEvents{25000};

    uint64_t brTxPkts[3]{0, 0, 0};
    uint64_t brRxPkts[3]{0, 0, 0};
    uint64_t brWindowRxBytes[3]{0, 0, 0};

    std::vector<std::unique_ptr<LinkHook>> hooks;
    std::vector<PacketEvent> events;
    std::vector<Snapshot> snapshots;

    void Attach(const std::vector<LinkInfo>& links,
                const std::vector<double>& effectiveDelaysSec,
                Ptr<Node> pcNode,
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
            h->isFromPc = (l.a == pcNode);
            h->isToServer = (l.b == serverNode);
            h->devTx = DynamicCast<PointToPointNetDevice>(l.devices.Get(0));
            h->devRx = DynamicCast<PointToPointNetDevice>(l.devices.Get(1));
            h->devQueue = h->devTx->GetQueue();

            Ptr<TrafficControlLayer> tc = l.a->GetObject<TrafficControlLayer>();
            if (tc)
            {
                h->rootQDisc = tc->GetRootQueueDiscOnDevice(h->devTx);
            }

            h->devTx->TraceConnectWithoutContext(
                "PhyTxBegin",
                MakeCallback(&LinkHook::OnPhyTxBegin, h.get()));
            h->devRx->TraceConnectWithoutContext(
                "PhyRxEnd",
                MakeCallback(&LinkHook::OnPhyRxEnd, h.get()));
            h->devRx->TraceConnectWithoutContext(
                "PhyRxDrop",
                MakeCallback(&LinkHook::OnPhyRxDrop, h.get()));
            h->devTx->TraceConnectWithoutContext(
                "MacTxDrop",
                MakeCallback(&LinkHook::OnMacTxDrop, h.get()));
            if (h->rootQDisc)
            {
                h->rootQDisc->TraceConnectWithoutContext(
                    "Drop",
                    MakeCallback(&LinkHook::OnQueueDiscDrop, h.get()));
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
        s.berDrop.resize(n);
        for (size_t i = 0; i < n; ++i)
        {
            s.qLen[i] = hooks[i]->CurrentQueuePackets();
            s.txMbps[i] = (hooks[i]->windowTxBytes * 8.0) / (dtSec * 1e6);
            hooks[i]->windowTxBytes = 0;
            s.qDrop[i] = hooks[i]->qDropPkts;
            s.berDrop[i] = hooks[i]->berDropPkts;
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
    // ---- parameters -------------------------------------------------------
    std::string rate1 = "8Mbps";    // offered load, branch 1
    std::string rate2 = "8Mbps";    // offered load, branch 2
    std::string rate3 = "8Mbps";    // offered load, branch 3
    double meanPacketSize = 1000.0; // mean UDP payload (bytes), exponential
    std::string ethRate = "100Mbps";
    std::string mwRate = "20Mbps";
    std::string fiberRate = "1Gbps";
    std::string queueSize = "100p";
    std::string durationText = "20";
    std::string berText = "1e-6";
    uint32_t maxRetries = 3;
    bool arq = false;
    bool pcap = true;
    bool animation = true;
    bool webAnim = true;
    double animSampleMs = 25.0;
    double animWindowStart = 1.0;
    double animWindow = 1.5;
    uint32_t animMaxEvents = 25000;

    CommandLine cmd(__FILE__);
    cmd.AddValue("rate1", "Offered load on branch 1, e.g. 8Mbps or 2Gbps", rate1);
    cmd.AddValue("rate2", "Offered load on branch 2, e.g. 8Mbps or 2Gbps", rate2);
    cmd.AddValue("rate3", "Offered load on branch 3, e.g. 8Mbps or 2Gbps", rate3);
    cmd.AddValue("meanPacketSize", "Mean UDP payload size in bytes (exponential)", meanPacketSize);
    cmd.AddValue("ethRate", "Ethernet link rate", ethRate);
    cmd.AddValue("mwRate", "Microwave link rate", mwRate);
    cmd.AddValue("fiberRate", "Fiber link rate", fiberRate);
    cmd.AddValue("queueSize", "DropTail queue capacity, e.g. 100p or 50p", queueSize);
    cmd.AddValue("duration", "Simulation duration in seconds", durationText);
    cmd.AddValue("ber", "Bit error rate on the Br2-R2 -> Br2-R3 link, e.g. 1e-6", berText);
    cmd.AddValue("arq", "Enable approximate hop-by-hop ARQ on the lossy link (0/1)", arq);
    cmd.AddValue("maxRetries", "Max retransmissions represented by the ARQ model", maxRetries);
    cmd.AddValue("pcap", "Write PCAP traces (0/1)", pcap);
    cmd.AddValue("animation", "Write NetAnim XML (0/1)", animation);
    cmd.AddValue("webAnim", "Write interactive HTML5 trace JSON/JS (0/1)", webAnim);
    cmd.AddValue("animSampleMs", "Queue/throughput snapshot interval in ms", animSampleMs);
    cmd.AddValue("animWindowStart", "Start time (s) for detailed packet animation", animWindowStart);
    cmd.AddValue("animWindow", "Duration (s) for detailed packet animation", animWindow);
    cmd.AddValue("animMaxEvents", "Max packet events recorded for web animation", animMaxEvents);
    cmd.Parse(argc, argv);

    const double duration = std::stod(durationText);
    const double ber = std::stod(berText);
    NS_ABORT_MSG_IF(meanPacketSize < 1.0, "meanPacketSize must be >= 1");
    // The offered load is split into packets of mean size meanPacketSize:
    //   lambda [packets/s] = rate [bit/s] / (8 * meanPacketSize)
    const double rateBps[3] = {static_cast<double>(DataRate(rate1).GetBitRate()),
                               static_cast<double>(DataRate(rate2).GetBitRate()),
                               static_cast<double>(DataRate(rate3).GetBitRate())};
    const double lambda1 = rateBps[0] / (8.0 * meanPacketSize);
    const double lambda2 = rateBps[1] / (8.0 * meanPacketSize);
    const double lambda3 = rateBps[2] / (8.0 * meanPacketSize);
    NS_ABORT_MSG_IF(lambda1 <= 0.0 || lambda2 <= 0.0 || lambda3 <= 0.0, "rate must be > 0");
    NS_ABORT_MSG_IF(duration < 2.0, "duration must be at least 2 s");

    const std::string ethDelay = "1ms";
    const std::string mwDelay = "8ms";
    const std::string fiberDelay = "3ms";
    const uint32_t maxPayload = 60000; // truncation of the exponential size (bytes)
    const double headerBytes = 30.0;   // UDP 8 + IPv4 20 + PPP 2
    const double meanFrameBits = 8.0 * (meanPacketSize + headerBytes);

    std::filesystem::create_directories("results");
    std::filesystem::create_directories("pcap");

    // ---- nodes ------------------------------------------------------------
    Ptr<Node> pc = CreateObject<Node>();
    Ptr<Node> server = CreateObject<Node>();
    Ptr<Node> n1r1 = CreateObject<Node>(); // branch 1, router 1
    Ptr<Node> n2r1 = CreateObject<Node>(); // branch 2, router 1
    Ptr<Node> n2r2 = CreateObject<Node>(); // branch 2, router 2
    Ptr<Node> n2r3 = CreateObject<Node>(); // branch 2, router 3
    Ptr<Node> n3r1 = CreateObject<Node>(); // branch 3, router 1
    Ptr<Node> n3r2 = CreateObject<Node>(); // branch 3, router 2

    NodeContainer all;
    all.Add(pc);
    all.Add(n1r1);
    all.Add(n2r1);
    all.Add(n2r2);
    all.Add(n2r3);
    all.Add(n3r1);
    all.Add(n3r2);
    all.Add(server);

    InternetStackHelper internet;
    internet.Install(all);

    // ---- links ------------------------------------------------------------
    // Branch 1
    LinkInfo pcN1R1 = MakeLink(pc, n1r1, "b1_pc_r1_eth", "ETH", ethRate, ethDelay, queueSize, pcap);
    LinkInfo n1R1N2R2 =
        MakeLink(n1r1, n2r2, "b1_r1_b2r2_microwave", "MW", mwRate, mwDelay, queueSize, pcap);
    // Branch 2
    LinkInfo pcN2R1 = MakeLink(pc, n2r1, "b2_pc_r1_eth", "ETH", ethRate, ethDelay, queueSize, pcap);
    LinkInfo n2R1N2R2 =
        MakeLink(n2r1, n2r2, "b2_r1_r2_fiber", "FIBER", fiberRate, fiberDelay, queueSize, pcap);
    LinkInfo n2R2N2R3 =
        MakeLink(n2r2, n2r3, "b2_r2_r3_microwave_LOSSY", "MW", mwRate, mwDelay, queueSize, pcap);
    LinkInfo n2R3Srv =
        MakeLink(n2r3, server, "b2_r3_server_fiber", "FIBER", fiberRate, fiberDelay, queueSize, pcap);
    // Branch 3
    LinkInfo pcN3R1 = MakeLink(pc, n3r1, "b3_pc_r1_eth", "ETH", ethRate, ethDelay, queueSize, pcap);
    LinkInfo n3R1N3R2 =
        MakeLink(n3r1, n3r2, "b3_r1_r2_fiber", "FIBER", fiberRate, fiberDelay, queueSize, pcap);
    LinkInfo n3R2N2R3 =
        MakeLink(n3r2, n2r3, "b3_r2_b2r3_microwave", "MW", mwRate, mwDelay, queueSize, pcap);

    const std::vector<LinkInfo> path1 = {pcN1R1, n1R1N2R2, n2R2N2R3, n2R3Srv};
    const std::vector<LinkInfo> path2 = {pcN2R1, n2R1N2R2, n2R2N2R3, n2R3Srv};
    const std::vector<LinkInfo> path3 = {pcN3R1, n3R1N3R2, n3R2N2R3, n2R3Srv};
    const std::vector<LinkInfo> allLinks = {pcN1R1, n1R1N2R2, pcN2R1, n2R1N2R2, n2R2N2R3,
                                            n2R3Srv, pcN3R1, n3R1N3R2, n3R2N2R3};

    // ---- one destination address per branch (aliases on the server) --------
    // All three branches end on the same Br2-R3 -> Server link, so the server gets
    // three addresses on that interface; the PC picks the branch by destination IP.
    const Ipv4Address destinations[3] = {Ipv4Address("10.200.0.1"),
                                         Ipv4Address("10.200.0.2"),
                                         Ipv4Address("10.200.0.3")};
    {
        Ptr<Ipv4> srvIpv4 = server->GetObject<Ipv4>();
        const int32_t srvIf = srvIpv4->GetInterfaceForDevice(n2R3Srv.devices.Get(1));
        NS_ABORT_MSG_IF(srvIf < 0, "Server interface not found");
        for (const Ipv4Address& d : destinations)
        {
            srvIpv4->AddAddress(static_cast<uint32_t>(srvIf),
                                Ipv4InterfaceAddress(d, Ipv4Mask("255.255.255.255")));
        }
    }
    InstallPathRoutes(path1, destinations[0]);
    InstallPathRoutes(path2, destinations[1]);
    InstallPathRoutes(path3, destinations[2]);

    // ---- errors: ONLY on Br2-R2 -> Br2-R3 ---------------------------------
    const double perMean = PacketErrorFromBer(ber, meanFrameBits);
    double lossyLinkBer = ber;
    double residualPer = perMean;
    double extraDelay = 0.0;
    if (arq)
    {
        // Approximation: residual PER = PER^(maxRetries+1); expected retry time is
        // added to the link propagation delay (one retry = one round trip).
        residualPer = std::pow(perMean, static_cast<double>(maxRetries + 1));
        lossyLinkBer = BerFromPacketError(residualPer, meanFrameBits);

        double expectedRetries = 0.0;
        if (perMean >= 1.0)
        {
            expectedRetries = static_cast<double>(maxRetries);
        }
        else if (perMean > 0.0)
        {
            for (uint32_t k = 1; k <= maxRetries; ++k)
            {
                expectedRetries += std::pow(perMean, static_cast<double>(k));
            }
        }
        extraDelay = expectedRetries * 2.0 * n2R2N2R3.delaySeconds;
        Ptr<PointToPointChannel> channel =
            DynamicCast<PointToPointChannel>(n2R2N2R3.devices.Get(0)->GetChannel());
        channel->SetAttribute("Delay", TimeValue(Seconds(n2R2N2R3.delaySeconds + extraDelay)));
    }
    InstallBitErrorModel(n2R2N2R3, lossyLinkBer);

    // ---- applications -----------------------------------------------------
    const uint16_t ports[3] = {9001, 9002, 9003};
    for (uint16_t port : ports)
    {
        PacketSinkHelper sink("ns3::UdpSocketFactory",
                              InetSocketAddress(Ipv4Address::GetAny(), port));
        ApplicationContainer sinkApp = sink.Install(server);
        sinkApp.Start(Seconds(0.0));
        sinkApp.Stop(Seconds(duration));
    }

    const double lambdas[3] = {lambda1, lambda2, lambda3};
    for (uint32_t i = 0; i < 3; ++i)
    {
        Ptr<PoissonUdpSource> app = CreateObject<PoissonUdpSource>();
        app->Setup(InetSocketAddress(destinations[i], ports[i]),
                   lambdas[i],
                   meanPacketSize,
                   maxPayload,
                   static_cast<uint8_t>(i + 1));
        pc->AddApplication(app);
        app->SetStartTime(Seconds(1.0));
        app->SetStopTime(Seconds(duration - 0.1));
    }

    // ---- Trace-based AnimRecorder -----------------------------------------
    std::vector<double> effectiveDelaysSec;
    effectiveDelaysSec.reserve(allLinks.size());
    for (size_t i = 0; i < allLinks.size(); ++i)
    {
        double d = allLinks[i].delaySeconds;
        if (i == 4 && arq) // n2R2N2R3
        {
            d += extraDelay;
        }
        effectiveDelaysSec.push_back(d);
    }

    AnimRecorder recorder;
    recorder.captureEvents = webAnim;
    recorder.sampleMs = std::max(5.0, animSampleMs);
    recorder.winStartSec = std::clamp(animWindowStart, 0.0, duration);
    recorder.winEndSec = std::clamp(animWindowStart + std::max(0.05, animWindow), 0.0, duration);
    recorder.durationSec = duration;
    recorder.maxEvents = animMaxEvents;
    if (webAnim || animation)
    {
        recorder.Attach(allLinks, effectiveDelaysSec, pc, server);
    }
    if (webAnim)
    {
        Simulator::Schedule(Seconds(0.0), &AnimRecorder::SampleNow, &recorder);
    }

    // ---- NetAnim ----------------------------------------------------------
    // Every link is exactly horizontal or vertical (grid units, 1 unit = S pixels):
    //
    //   Br3-R1 (3,2) ------------------------------------ Br3-R2 (24,2)
    //      |                                                  |
    //     PC (3,8) ------ Br1-R1 (12,8)                       |
    //      |                  |                                |
    //   Br2-R1 (3,14) --- Br2-R2 (12,14) -------------- Br2-R3 (24,14) ---- Server (34,14)
    struct Placed
    {
        Ptr<Node> node;
        const char* label;
        double x;
        double y;
        int kind; // 0 = router (queue), 1 = PC, 2 = server
    };
    const Placed placed[8] = {
        {pc, "PC", 3.0, 8.0, 1},
        {n1r1, "Br1-R1", 12.0, 8.0, 0},
        {n2r1, "Br2-R1", 3.0, 14.0, 0},
        {n2r2, "Br2-R2", 12.0, 14.0, 0},
        {n2r3, "Br2-R3", 24.0, 14.0, 0},
        {n3r1, "Br3-R1", 3.0, 2.0, 0},
        {n3r2, "Br3-R2", 24.0, 2.0, 0},
        {server, "Server", 34.0, 14.0, 2},
    };

    std::unique_ptr<AnimationInterface> anim;
    bool haveIcons = false;
    uint32_t qCounterId = 0;
    uint32_t dCounterId = 0;
    EventId netAnimUpdateEvent;
    std::function<void()> updateNetAnimStats;

    if (animation)
    {
        const double S = 35.0; // grid unit -> NetAnim coordinates
        for (const Placed& p : placed)
        {
            AnimationInterface::SetConstantPosition(p.node, p.x * S, p.y * S);
        }

        anim = std::make_unique<AnimationInterface>("multipath-queue.xml");
        anim->SetMaxPktsPerTraceFile(500000);
        anim->EnablePacketMetadata(false);
        anim->EnableIpv4RouteTracking("multipath-routes.xml",
                                      Seconds(0),
                                      Seconds(duration),
                                      Seconds(5));

        const std::string queueIcon = FindIcon("queue.png");
        const std::string pcIcon = FindIcon("pc.png");
        const std::string serverIcon = FindIcon("server.png");
        haveIcons = !queueIcon.empty() && !pcIcon.empty() && !serverIcon.empty();
        uint32_t queueRes = 0;
        uint32_t pcRes = 0;
        uint32_t serverRes = 0;
        if (haveIcons)
        {
            queueRes = anim->AddResource(queueIcon);
            pcRes = anim->AddResource(pcIcon);
            serverRes = anim->AddResource(serverIcon);
        }
        else
        {
            std::cout << "NetAnim: netanim-icons/{queue,pc,server}.png not found, "
                         "drawing plain nodes instead of queue shapes\n";
        }

        for (const Placed& p : placed)
        {
            anim->UpdateNodeDescription(p.node, p.label);
            if (haveIcons)
            {
                anim->UpdateNodeImage(p.node->GetId(),
                                      p.kind == 0 ? queueRes : (p.kind == 1 ? pcRes : serverRes));
                if (p.kind == 0)
                {
                    anim->UpdateNodeSize(p.node, 84, 34);
                }
                else
                {
                    anim->UpdateNodeSize(p.node, 52, 52);
                }
            }
            else
            {
                anim->UpdateNodeSize(p.node, 22, 22);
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
            anim->UpdateLinkDescription(l.a, l.b, l.type + " " + l.dataRate + "/" + l.delay);
        }

        qCounterId = anim->AddNodeCounter("QueuePackets", AnimationInterface::UINT32_COUNTER);
        dCounterId = anim->AddNodeCounter("DroppedPackets", AnimationInterface::UINT32_COUNTER);

        updateNetAnimStats = [&]() {
            if (!anim)
            {
                return;
            }
            for (const Placed& p : placed)
            {
                uint32_t qSum = 0;
                uint64_t dropSum = 0;
                for (size_t i = 0; i < allLinks.size(); ++i)
                {
                    if (allLinks[i].a == p.node)
                    {
                        qSum += recorder.hooks[i]->CurrentQueuePackets();
                        dropSum += recorder.hooks[i]->qDropPkts;
                    }
                    if (allLinks[i].b == p.node)
                    {
                        dropSum += recorder.hooks[i]->berDropPkts;
                    }
                }
                const uint32_t nid = p.node->GetId();
                anim->UpdateNodeCounter(qCounterId, nid, static_cast<double>(qSum));
                anim->UpdateNodeCounter(dCounterId, nid, static_cast<double>(dropSum));
                if (!haveIcons && p.kind == 0)
                {
                    if (qSum >= 60)
                    {
                        anim->UpdateNodeColor(p.node, 239, 68, 68);
                    }
                    else if (qSum >= 15)
                    {
                        anim->UpdateNodeColor(p.node, 245, 158, 11);
                    }
                    else
                    {
                        anim->UpdateNodeColor(p.node, 0, 100, 255);
                    }
                }
            }
            if (Simulator::Now().GetSeconds() + 0.1 <= duration + 1e-9)
            {
                netAnimUpdateEvent = Simulator::Schedule(Seconds(0.1), [&]() { updateNetAnimStats(); });
            }
        };
        Simulator::Schedule(Seconds(0.0), [&]() { updateNetAnimStats(); });
    }

    // ---- run --------------------------------------------------------------
    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    std::cout << "\n=== Simulation configuration ===\n"
              << "Offered : " << rate1 << ", " << rate2 << ", " << rate3
              << " (branch 1, 2, 3) split into packets of mean " << meanPacketSize << " B\n"
              << "Arrivals: Poisson, lambda = " << lambda1 << ", " << lambda2 << ", " << lambda3
              << " packets/s\n"
              << "Service : exponential packet size, mean payload = " << meanPacketSize
              << " bytes (+" << headerBytes << " B headers)\n"
              << "Links   : ETH " << ethRate << ", MW " << mwRate << ", FIBER " << fiberRate
              << ", queue = " << queueSize << ", duration = " << duration << " s\n"
              << "Errors  : only on Br2-R2 -> Br2-R3, BER = " << ber
              << ", mean PER = " << perMean << "\n";
    if (arq)
    {
        std::cout << "ARQ approx: maxRetries = " << maxRetries << ", residual PER = " << residualPer
                  << ", equivalent BER = " << lossyLinkBer
                  << ", added one-way delay = " << extraDelay * 1000.0 << " ms\n";
    }

    // M/M/1 reference values for the three microwave (20 Mbps) queues.
    auto theory = [&](const std::string& name, const std::string& rate, double lambda) {
        const double mu = static_cast<double>(DataRate(rate).GetBitRate()) / meanFrameBits;
        const double rho = lambda / mu;
        std::cout << "  " << std::setw(22) << std::left << name << std::right
                  << " lambda=" << std::setw(7) << lambda << "  mu=" << std::setw(8) << mu
                  << "  rho=" << std::setw(6) << rho;
        if (rho < 1.0)
        {
            std::cout << "  W=1/(mu-lambda)=" << 1000.0 / (mu - lambda) << " ms";
        }
        else
        {
            std::cout << "  (rho >= 1: overloaded, queue will fill and drop)";
        }
        std::cout << "\n";
    };
    std::cout << "M/M/1 reference (queueing + service time per queue):\n";
    theory("Br1-R1 -> Br2-R2 (MW)", mwRate, lambda1);
    theory("Br2-R2 -> Br2-R3 (MW)", mwRate, lambda1 + lambda2);
    theory("Br3-R2 -> Br2-R3 (MW)", mwRate, lambda3);
    for (uint32_t i = 0; i < 3; ++i)
    {
        if (rateBps[i] > static_cast<double>(DataRate(ethRate).GetBitRate()))
        {
            std::cout << "WARNING: branch " << i + 1 << " offers more than the " << ethRate
                      << " Ethernet link can carry, expect heavy drops at the PC.\n";
        }
    }

    Simulator::Stop(Seconds(duration));
    Simulator::Run();

    monitor->CheckForLostPackets();
    Ptr<Ipv4FlowClassifier> classifier =
        DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());

    std::ofstream csv("results/flow-results.csv");
    csv << "flowId,branch,source,destination,txPackets,rxPackets,lostPackets,"
           "lossPercent,measuredLambdaPps,throughputMbps,meanDelayMs\n";

    const double activeTime = (duration - 0.1) - 1.0;
    auto stats = monitor->GetFlowStats();
    for (const auto& item : stats)
    {
        Ipv4FlowClassifier::FiveTuple tuple = classifier->FindFlow(item.first);
        const auto& s = item.second;

        std::string branch = "?";
        for (uint32_t i = 0; i < 3; ++i)
        {
            if (tuple.destinationAddress == destinations[i])
            {
                branch = std::to_string(i + 1);
            }
        }

        const double loss = s.txPackets ? 100.0 * s.lostPackets / s.txPackets : 0.0;
        const double measuredLambda = static_cast<double>(s.txPackets) / activeTime;
        const double throughput =
            (s.timeLastRxPacket > s.timeFirstTxPacket)
                ? (s.rxBytes * 8.0 /
                   (s.timeLastRxPacket.GetSeconds() - s.timeFirstTxPacket.GetSeconds()) / 1e6)
                : 0.0;
        const double meanDelay =
            s.rxPackets ? 1000.0 * s.delaySum.GetSeconds() / s.rxPackets : 0.0;

        csv << item.first << "," << branch << "," << tuple.sourceAddress << ","
            << tuple.destinationAddress << "," << s.txPackets << "," << s.rxPackets << ","
            << s.lostPackets << "," << std::fixed << std::setprecision(4) << loss << ","
            << measuredLambda << "," << throughput << "," << meanDelay << "\n";

        std::cout << "Flow " << item.first << " (branch " << branch << ", " << tuple.sourceAddress
                  << " -> " << tuple.destinationAddress << "): TX=" << s.txPackets
                  << ", RX=" << s.rxPackets << ", lost=" << s.lostPackets << ", loss=" << loss
                  << "%, measured lambda=" << measuredLambda << " pkt/s, throughput=" << throughput
                  << " Mbps, mean delay=" << meanDelay << " ms\n";
    }
    csv.close();

    monitor->SerializeToXmlFile("results/flowmon.xml", true, true);

    if (webAnim)
    {
        struct SummaryRow
        {
            uint32_t branch;
            uint64_t txPackets;
            uint64_t rxPackets;
            uint64_t lostPackets;
            double lossPercent;
            double measuredLambdaPps;
            double throughputMbps;
            double meanDelayMs;
        };
        std::vector<SummaryRow> summaryRows;
        for (const auto& item : stats)
        {
            Ipv4FlowClassifier::FiveTuple tuple = classifier->FindFlow(item.first);
            const auto& s = item.second;
            uint32_t branchNum = 0;
            for (uint32_t i = 0; i < 3; ++i)
            {
                if (tuple.destinationAddress == destinations[i])
                {
                    branchNum = i + 1;
                }
            }
            if (branchNum == 0)
            {
                continue;
            }
            const double loss = s.txPackets ? 100.0 * s.lostPackets / s.txPackets : 0.0;
            const double measuredLambda = static_cast<double>(s.txPackets) / activeTime;
            const double throughput =
                (s.timeLastRxPacket > s.timeFirstTxPacket)
                    ? (s.rxBytes * 8.0 /
                       (s.timeLastRxPacket.GetSeconds() - s.timeFirstTxPacket.GetSeconds()) / 1e6)
                    : 0.0;
            const double meanDelay =
                s.rxPackets ? 1000.0 * s.delaySum.GetSeconds() / s.rxPackets : 0.0;
            summaryRows.push_back({branchNum,
                                   s.txPackets,
                                   s.rxPackets,
                                   s.lostPackets,
                                   loss,
                                   measuredLambda,
                                   throughput,
                                   meanDelay});
        }
        std::sort(summaryRows.begin(),
                  summaryRows.end(),
                  [](const SummaryRow& a, const SummaryRow& b) { return a.branch < b.branch; });

        std::sort(recorder.events.begin(),
                  recorder.events.end(),
                  [](const AnimRecorder::PacketEvent& a, const AnimRecorder::PacketEvent& b) {
                      return a.tMs < b.tMs;
                  });

        std::unordered_map<uint32_t, size_t> nodeIdToPlacedIdx;
        for (size_t i = 0; i < 8; ++i)
        {
            nodeIdToPlacedIdx[placed[i].node->GetId()] = i;
        }

        const uint32_t queueCap = ParseQueueCapacity(queueSize);
        std::ostringstream js;
        js << std::fixed << std::setprecision(4);
        js << "{\n";
        js << "  \"meta\": {"
           << "\"duration\": " << duration << ", "
           << "\"rate1\": \"" << JsonEscape(rate1) << "\", "
           << "\"rate2\": \"" << JsonEscape(rate2) << "\", "
           << "\"rate3\": \"" << JsonEscape(rate3) << "\", "
           << "\"meanPacketSize\": " << meanPacketSize << ", "
           << "\"headerBytes\": " << headerBytes << ", "
           << "\"ethRate\": \"" << JsonEscape(ethRate) << "\", "
           << "\"mwRate\": \"" << JsonEscape(mwRate) << "\", "
           << "\"fiberRate\": \"" << JsonEscape(fiberRate) << "\", "
           << "\"queueSize\": \"" << JsonEscape(queueSize) << "\", "
           << "\"queueCap\": " << queueCap << ", "
           << "\"ber\": " << std::scientific << std::setprecision(6) << ber << std::fixed
           << std::setprecision(4) << ", "
           << "\"arq\": " << (arq ? "true" : "false") << ", "
           << "\"maxRetries\": " << maxRetries << ", "
           << "\"perMean\": " << perMean << ", "
           << "\"residualPer\": " << residualPer << ", "
           << "\"extraDelayMs\": " << (extraDelay * 1000.0) << ", "
           << "\"animWindowStart\": " << recorder.winStartSec << ", "
           << "\"animWindowEnd\": " << recorder.winEndSec << ", "
           << "\"animSampleMs\": " << recorder.sampleMs << "},\n";

        js << "  \"nodes\": [\n";
        for (size_t i = 0; i < 8; ++i)
        {
            js << "    {\"id\": " << i << ", \"ns3Id\": " << placed[i].node->GetId()
               << ", \"name\": \"" << JsonEscape(placed[i].label) << "\", \"x\": " << placed[i].x
               << ", \"y\": " << placed[i].y << ", \"kind\": " << placed[i].kind << "}"
               << (i + 1 < 8 ? "," : "") << "\n";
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
               << "\"delayMs\": " << (l.delaySeconds * 1000.0) << ", "
               << "\"effectiveDelayMs\": " << (effectiveDelaysSec[i] * 1000.0) << ", "
               << "\"lossy\": " << (i == 4 ? "true" : "false") << "}"
               << (i + 1 < allLinks.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        const std::string branchRates[3] = {rate1, rate2, rate3};
        const std::vector<int> branchLinks[3] = {{0, 1, 4, 5}, {2, 3, 4, 5}, {6, 7, 8, 5}};
        js << "  \"branches\": [\n";
        for (int b = 0; b < 3; ++b)
        {
            js << "    {\"id\": " << (b + 1) << ", \"name\": \"Nhánh " << (b + 1) << "\", "
               << "\"dstIp\": \"" << destinations[b] << "\", "
               << "\"rate\": \"" << JsonEscape(branchRates[b]) << "\", "
               << "\"lambda\": " << lambdas[b] << ", \"links\": [";
            for (size_t k = 0; k < branchLinks[b].size(); ++k)
            {
                js << branchLinks[b][k] << (k + 1 < branchLinks[b].size() ? ", " : "");
            }
            js << "]}" << (b < 2 ? "," : "") << "\n";
        }
        js << "  ],\n";

        struct TheoryRow
        {
            const char* name;
            int linkIdx;
            double lam;
        };
        const TheoryRow tRows[3] = {{"Br1-R1 -> Br2-R2 (MW)", 1, lambda1},
                                    {"Br2-R2 -> Br2-R3 (MW)", 4, lambda1 + lambda2},
                                    {"Br3-R2 -> Br2-R3 (MW)", 8, lambda3}};
        const double mwMu = static_cast<double>(DataRate(mwRate).GetBitRate()) / meanFrameBits;
        js << "  \"theory\": [\n";
        for (int i = 0; i < 3; ++i)
        {
            const double rho = tRows[i].lam / mwMu;
            js << "    {\"name\": \"" << tRows[i].name << "\", \"linkIdx\": " << tRows[i].linkIdx
               << ", \"lambda\": " << tRows[i].lam << ", \"mu\": " << mwMu << ", \"rho\": " << rho
               << ", \"waitMs\": ";
            if (rho < 1.0 && std::isfinite(1000.0 / (mwMu - tRows[i].lam)))
            {
                js << (1000.0 / (mwMu - tRows[i].lam));
            }
            else
            {
                js << "null";
            }
            js << "}" << (i < 2 ? "," : "") << "\n";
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
               << ", \"throughputMbps\": " << r.throughputMbps
               << ", \"meanDelayMs\": " << r.meanDelayMs << "}"
               << (i + 1 < summaryRows.size() ? "," : "") << "\n";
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
            js << "], [";
            for (size_t i = 0; i < s.berDrop.size(); ++i)
            {
                js << s.berDrop[i] << (i + 1 < s.berDrop.size() ? "," : "");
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

    std::cout << "\nWrote results/flow-results.csv, results/flowmon.xml";
    if (pcap)
    {
        std::cout << ", and pcap/*.pcap";
    }
    if (animation)
    {
        std::cout << ", multipath-queue.xml, multipath-routes.xml";
    }
    if (webAnim)
    {
        std::cout << ", results/anim-trace.json, results/anim-data.js";
    }
    std::cout << "\n";

    anim.reset(); // close and flush the NetAnim XML BEFORE Simulator::Destroy()
    Simulator::Destroy();
    return 0;
}