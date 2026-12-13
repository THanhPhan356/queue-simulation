// multipath-queue.cc
//
// Two Poisson sources, eight finite FIFO queues, two BER links and physical
// NACK feedback loops. PC1 chooses top/middle/bottom; PC2 joins the bottom.
// Top: R1 --BER--> R2 -> R3 or R7.
// Middle: R4 -> R6. Bottom: R5 --BER--> R6 -> R7.
// R3 and R7 merge into R8 -> Server.
// An ARQ retry re-enters the SAME transmitting device queue; no artificial
// reduction of BER or added propagation delay is used. Packet sizes are
// truncated exponentials, retained across hops/retries: M/M/1 is only a
// reference approximation, not an exact Jackson-network model.

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/internet-module.h"
#include "ns3/netanim-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/ppp-header.h"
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
// Packet tag identifying the original source (1 = PC1, 2 = PC2).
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

    void Setup(const std::vector<Address>& peers,
               const std::vector<double>& weights,
               double lambdaPps,
               double meanPayloadBytes,
               uint32_t maxPayloadBytes,
               uint8_t branchId = 0)
    {
        NS_ABORT_MSG_IF(peers.empty() || peers.size() != weights.size(), "Invalid source routes");
        m_peers = peers;
        double cumulative = 0.0;
        for (double weight : weights)
        {
            cumulative += weight;
            m_cumulative.push_back(cumulative);
        }
        NS_ABORT_MSG_IF(std::abs(cumulative - 1.0) > 1e-9, "Route weights must sum to one");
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
    // Let the finite device FIFO accept or drop every arrival. Otherwise TC
    // silently drops at a stopped device before the DropTail trace sees it.
    p2p.DisableFlowControl();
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

    return {name, type, a, b, devices, interfaces, dataRate, delay, Time(delay).GetSeconds()};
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

// Feedback carries a packet UID and the transmission generation. Old NACKs
// cannot retransmit a packet which has already succeeded or been retried.
class NackHeader : public Header
{
  public:
    static TypeId GetTypeId()
    {
        static TypeId tid = TypeId("ns3::QueueNackHeader")
                                .SetParent<Header>()
                                .AddConstructor<NackHeader>();
        return tid;
    }
    TypeId GetInstanceTypeId() const override { return GetTypeId(); }
    uint32_t GetSerializedSize() const override { return 12; }
    void Serialize(Buffer::Iterator i) const override
    {
        i.WriteHtonU64(uid);
        i.WriteHtonU32(generation);
    }
    uint32_t Deserialize(Buffer::Iterator i) override
    {
        uid = i.ReadNtohU64();
        generation = i.ReadNtohU32();
        return 12;
    }
    void Print(std::ostream& os) const override { os << uid << ":" << generation; }
    uint64_t uid{0};
    uint32_t generation{0};
};
NS_OBJECT_ENSURE_REGISTERED(NackHeader);

// Selective NACK ARQ. Error detection happens at the receiving PHY. Only a
// small NACK returns around the drawn loop; the cached DATA frame is queued
// again at the original sender. Receiver success frees simulator bookkeeping
// immediately (ideal error detection; no ACK traffic). A timeout recovers lost
// NACKs. This is pipelined ARQ, not stop-and-wait.
class LinkArq
{
  public:
    void Setup(const LinkInfo& dataLink,
               Ipv4Address feedbackDestination,
               uint16_t port,
               uint32_t maxRetries,
               double timeoutSeconds)
    {
        m_sender = DynamicCast<PointToPointNetDevice>(dataLink.devices.Get(0));
        m_maxRetries = maxRetries;
        m_timeout = Seconds(timeoutSeconds);
        m_nackRx = Socket::CreateSocket(dataLink.a, UdpSocketFactory::GetTypeId());
        NS_ABORT_MSG_IF(m_nackRx->Bind(InetSocketAddress(feedbackDestination, port)) < 0,
                        "Cannot bind NACK receiver");
        m_nackRx->SetRecvCallback(MakeCallback(&LinkArq::ReceiveNack, this));
        m_nackTx = Socket::CreateSocket(dataLink.b, UdpSocketFactory::GetTypeId());
        m_nackTx->Bind();
        NS_ABORT_MSG_IF(m_nackTx->Connect(InetSocketAddress(feedbackDestination, port)) < 0,
                        "Cannot connect NACK sender");
        m_sender->TraceConnectWithoutContext("PhyTxBegin", MakeCallback(&LinkArq::OnTx, this));
        m_sender->TraceConnectWithoutContext("MacTxDrop", MakeCallback(&LinkArq::OnQueueDrop, this));
        auto receiver = DynamicCast<PointToPointNetDevice>(dataLink.devices.Get(1));
        receiver->TraceConnectWithoutContext("PhyRxDrop", MakeCallback(&LinkArq::OnError, this));
        receiver->TraceConnectWithoutContext("PhyRxEnd", MakeCallback(&LinkArq::OnSuccess, this));
    }

    void Close()
    {
        for (auto& item : m_pending)
        {
            Simulator::Cancel(item.second.timeout);
        }
        m_pending.clear();
        m_nackRx->Close();
        m_nackTx->Close();
    }

    uint64_t retries{0};
    uint64_t errors{0};
    uint64_t exhausted{0};
    uint64_t nackSent{0};
    uint64_t nackReceived{0};
    uint64_t timeoutRetries{0};

  private:
    struct Pending
    {
        Ptr<Packet> frame;
        uint32_t generation{0};
        EventId timeout;
    };

    void OnTx(Ptr<const Packet> packet)
    {
        if (!packet)
        {
            return;
        }
        auto& pending = m_pending[packet->GetUid()];
        pending.frame = packet->Copy();
        Simulator::Cancel(pending.timeout);
        pending.timeout = Simulator::Schedule(m_timeout,
                                               &LinkArq::OnTimeout,
                                               this,
                                               packet->GetUid(),
                                               pending.generation);
    }

    void Forget(uint64_t uid)
    {
        auto it = m_pending.find(uid);
        if (it != m_pending.end())
        {
            Simulator::Cancel(it->second.timeout);
            m_pending.erase(it);
        }
    }

    void OnSuccess(Ptr<const Packet> packet) { Forget(packet->GetUid()); }
    void OnQueueDrop(Ptr<const Packet> packet) { Forget(packet->GetUid()); }

    void OnError(Ptr<const Packet> packet)
    {
        ++errors;
        const auto it = m_pending.find(packet->GetUid());
        if (it == m_pending.end())
        {
            return;
        }
        NackHeader header;
        header.uid = packet->GetUid();
        header.generation = it->second.generation;
        auto nack = Create<Packet>();
        nack->AddHeader(header);
        BranchTag source;
        if (packet->PeekPacketTag(source))
        {
            nack->AddPacketTag(source);
        }
        if (m_nackTx->Send(nack) >= 0)
        {
            ++nackSent;
        }
    }

    void ReceiveNack(Ptr<Socket> socket)
    {
        while (auto packet = socket->Recv())
        {
            if (packet->GetSize() < 12)
            {
                continue;
            }
            NackHeader header;
            packet->RemoveHeader(header);
            ++nackReceived;
            Retry(header.uid, header.generation, false);
        }
    }

    void OnTimeout(uint64_t uid, uint32_t generation) { Retry(uid, generation, true); }

    void Retry(uint64_t uid, uint32_t generation, bool timedOut)
    {
        auto it = m_pending.find(uid);
        if (it == m_pending.end() || it->second.generation != generation)
        {
            return;
        }
        Simulator::Cancel(it->second.timeout);
        if (generation >= m_maxRetries)
        {
            ++exhausted;
            m_pending.erase(it);
            return;
        }
        auto frame = it->second.frame->Copy();
        PppHeader ppp;
        frame->RemoveHeader(ppp);
        NS_ABORT_MSG_IF(ppp.GetProtocol() != 0x0021, "ARQ expects IPv4/PPP data");
        ++it->second.generation;
        ++retries;
        timeoutRetries += timedOut ? 1 : 0;
        // PointToPointNetDevice::Send adds PPP back and uses its ordinary FIFO.
        m_sender->Send(frame, m_sender->GetBroadcast(), 0x0800);
    }

    Ptr<PointToPointNetDevice> m_sender;
    Ptr<Socket> m_nackTx;
    Ptr<Socket> m_nackRx;
    uint32_t m_maxRetries{3};
    Time m_timeout;
    std::unordered_map<uint64_t, Pending> m_pending;
};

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
    std::string rate1 = "8Mbps"; // total traffic generated by PC1, before splitting
    std::string rate2 = "8Mbps"; // total traffic generated by PC2
    const std::string rate3 = "0bps"; // unused legacy web-animation metadata slot
    double meanPacketSize = 1000.0;
    std::string ethRate = "100Mbps";
    std::string mwRate = "20Mbps";
    std::string fiberRate = "1Gbps";
    std::string serviceRate = "20Mbps";
    std::string queueSize = "100p";
    double duration = 5.0;
    double drainTime = 1.0;
    std::string berText = "1e-6";
    std::string topBerText, bottomBerText;
    double splitTop = 1.0 / 3.0;
    double splitMiddle = 1.0 / 3.0;
    double topToTop = 0.5;
    uint32_t maxRetries = 3;
    double arqTimeout = 0.25;
    bool arq = true;
    bool pcap = false;
    bool animation = true;
    double nodeScale = 1.0;
    double layoutScale = 1.5;
    bool webAnim = true;
    double animSampleMs = 25.0;
    double animWindowStart = 1.0;
    double animWindow = 1.5;
    uint32_t animMaxEvents = 25000;

    CommandLine cmd(__FILE__);
    cmd.AddValue("rate1", "Total offered load from PC1, before splitting", rate1);
    cmd.AddValue("rate2", "Total offered load from PC2 (bottom branch)", rate2);
    cmd.AddValue("meanPacketSize", "Mean exponential UDP payload, bytes", meanPacketSize);
    cmd.AddValue("ethRate", "PC/access link rate", ethRate);
    cmd.AddValue("mwRate", "Service/link rate of the two BER links", mwRate);
    cmd.AddValue("fiberRate", "Rate of transit and NACK cables", fiberRate);
    cmd.AddValue("serviceRate", "Service rate of the six other queue stages", serviceRate);
    cmd.AddValue("queueSize", "Device FIFO capacity, packets, e.g. 100p", queueSize);
    cmd.AddValue("duration", "Simulation duration, seconds", duration);
    cmd.AddValue("drainTime", "Stop sources this many seconds before simulation end", drainTime);
    cmd.AddValue("ber", "Default BER for both marked links", berText);
    cmd.AddValue("topBer", "Override BER on R1 -> R2", topBerText);
    cmd.AddValue("bottomBer", "Override BER on R5 -> R6", bottomBerText);
    cmd.AddValue("splitTop", "PC1 fraction entering the top branch", splitTop);
    cmd.AddValue("splitMiddle", "PC1 fraction entering the middle branch; rest goes bottom", splitMiddle);
    cmd.AddValue("topToTop", "Fraction of top traffic routed through R3; rest joins R7", topToTop);
    cmd.AddValue("arq", "Enable NACK loops and actual queued retransmission", arq);
    cmd.AddValue("maxRetries", "Maximum retransmissions per data packet on a BER link", maxRetries);
    cmd.AddValue("arqTimeout", "NACK-loss timeout in seconds", arqTimeout);
    cmd.AddValue("pcap", "Write PCAP traces", pcap);
    cmd.AddValue("animation", "Write NetAnim XML", animation);
    cmd.AddValue("nodeScale", "NetAnim icon size multiplier", nodeScale);
    cmd.AddValue("layoutScale", "NetAnim spacing multiplier between nodes", layoutScale);
    cmd.AddValue("webAnim", "Write trace JSON/JS", webAnim);
    cmd.AddValue("animSampleMs", "Snapshot interval in ms", animSampleMs);
    cmd.AddValue("animWindowStart", "Detailed trace start, seconds", animWindowStart);
    cmd.AddValue("animWindow", "Detailed trace length, seconds", animWindow);
    cmd.AddValue("animMaxEvents", "Maximum detailed trace events", animMaxEvents);
    cmd.Parse(argc, argv);

    NS_ABORT_MSG_IF(!std::isfinite(nodeScale) || nodeScale <= 0,
                    "nodeScale must be positive");
    NS_ABORT_MSG_IF(!std::isfinite(layoutScale) || layoutScale <= 0,
                    "layoutScale must be positive");

    const double ber = std::stod(berText);
    const double topBer = topBerText.empty() ? ber : std::stod(topBerText);
    const double bottomBer = bottomBerText.empty() ? ber : std::stod(bottomBerText);
    NS_ABORT_MSG_IF(!std::isfinite(ber) || ber < 0 || ber > 1 ||
                    !std::isfinite(topBer) || topBer < 0 || topBer > 1 ||
                    !std::isfinite(bottomBer) || bottomBer < 0 || bottomBer > 1,
                    "BER must be in [0, 1]");
    NS_ABORT_MSG_IF(!std::isfinite(meanPacketSize) || meanPacketSize < 1 || meanPacketSize > 10000,
                    "meanPacketSize must be in [1, 10000] bytes (payload capped at 60000)");
    NS_ABORT_MSG_IF(!std::isfinite(splitTop) || !std::isfinite(splitMiddle) ||
                    !std::isfinite(topToTop) || splitTop < 0 || splitMiddle < 0 ||
                    splitTop + splitMiddle > 1 || topToTop < 0 || topToTop > 1,
                    "Invalid split probabilities");
    NS_ABORT_MSG_IF(!std::isfinite(duration) || !std::isfinite(drainTime) ||
                    duration < 2 || drainTime <= 0 || duration - drainTime <= 1,
                    "Require duration >= 2 and 0 < drainTime < duration - 1");
    NS_ABORT_MSG_IF(!std::isfinite(arqTimeout) || arqTimeout <= 0,
                    "arqTimeout must be positive");
    NS_ABORT_MSG_IF(queueSize.empty() || queueSize.back() != 'p' || QueueSize(queueSize).GetValue() == 0,
                    "queueSize must be a positive packet capacity, e.g. 100p");
    const double splitBottom = 1.0 - splitTop - splitMiddle;
    const double rateBps[3] = {static_cast<double>(DataRate(rate1).GetBitRate()),
                               static_cast<double>(DataRate(rate2).GetBitRate()), 0};
    const double lambda1 = rateBps[0] / (8.0 * meanPacketSize);
    const double lambda2 = rateBps[1] / (8.0 * meanPacketSize);
    const double lambdas[3] = {lambda1, lambda2, 0};
    NS_ABORT_MSG_IF(lambda1 <= 0 || lambda2 <= 0, "Source rates must be positive");
    NS_ABORT_MSG_IF(DataRate(ethRate).GetBitRate() == 0 || DataRate(mwRate).GetBitRate() == 0 ||
                    DataRate(fiberRate).GetBitRate() == 0 || DataRate(serviceRate).GetBitRate() == 0,
                    "All link rates must be positive");
    const double minimumTimeout = (60000.0 + 30.0) * 8 / DataRate(mwRate).GetBitRate()
                                  + 0.011 + 3 * 42.0 * 8 / DataRate(fiberRate).GetBitRate();
    NS_ABORT_MSG_IF(arq && arqTimeout <= minimumTimeout,
                    "arqTimeout must exceed the maximum data-flight and NACK-return time: "
                        << minimumTimeout << " s");
    const uint32_t maxPayload = 60000;
    const double headerBytes = 30.0;
    const double meanFrameBits = 8.0 * (meanPacketSize + headerBytes);
    const double perMean = PacketErrorFromBer(topBer, meanFrameBits);
    // No PER reduction or synthetic ARQ delay: actual events determine both.
    const double residualPer = perMean;
    const double extraDelay = 0.0;

    std::filesystem::create_directories("results");

    struct Placed
    {
        Ptr<Node> node;
        const char* label;
        double x;
        double y;
        int kind; // 0 queue, 1 PC, 2 server, 3 cable bend/junction (no service stage)
    };
    std::vector<Placed> placed;
    NodeContainer all;
    auto node = [&](const char* label, double x, double y, int kind = 3) {
        auto n = CreateObject<Node>();
        all.Add(n);
        placed.push_back({n, label, x, y, kind});
        return n;
    };
    // The positions follow the user's drawing; bend nodes route cables only.
    auto pc1 = node("PC1", 0, 2, 1);
    auto pc2 = node("PC2", 0, 8, 1);
    auto top1 = node("R1", 3, 2, 0);
    auto top2 = node("R2", 9, 2, 0);
    auto top3 = node("R3", 14, 2, 0);
    auto middle = node("R4", 5, 5, 0);
    auto bottom1 = node("R5", 3, 8, 0);
    auto bottom2 = node("R6", 9, 8, 0);
    auto bottom3 = node("R7", 14, 8, 0);
    auto finalQueue = node("R8", 18, 8, 0);
    auto server = node("Server", 22, 8, 2);
    auto split = node("", 1, 2);
    auto midSplit = node("", 1, 5);
    auto lowSplit = node("", 1, 8);
    auto midBend = node("", 7, 5);
    auto midJoin = node("", 7, 8);
    auto topExit = node("", 11, 2);
    auto bottomExit = node("", 11, 8);
    auto finalBend = node("", 18, 2);
    auto topNackRight = node("", 9, 0);
    auto topNackLeft = node("", 3, 0);
    auto bottomNackRight = node("", 9, 10);
    auto bottomNackLeft = node("", 3, 10);
    NodeContainer sources(pc1, pc2);

    InternetStackHelper internet;
    internet.Install(all);
    std::vector<LinkInfo> allLinks;
    auto link = [&](Ptr<Node> a, Ptr<Node> b, const std::string& name,
                    const std::string& type = "TRANSIT",
                    const std::string& rate = "", const std::string& delay = "1ms") {
        auto l = MakeLink(a, b, name, type, rate.empty() ? fiberRate : rate,
                          delay, queueSize, pcap);
        allLinks.push_back(l);
        return l;
    };
    const auto pc1In = link(pc1, split, "pc1_input", "ETH", ethRate);
    const auto pc2In = link(pc2, lowSplit, "pc2_input", "ETH", ethRate);
    const auto splitTopLink = link(split, top1, "pc1_top");
    const auto splitMidLink = link(split, midSplit, "pc1_mid_split");
    const auto splitLowLink = link(midSplit, lowSplit, "pc1_bottom_split");
    const auto midIn = link(midSplit, middle, "middle_input");
    const auto lowIn = link(lowSplit, bottom1, "bottom_input");
    const auto topLoss = link(top1, top2, "top_BER", "MW", mwRate, "8ms");
    const auto topService = link(top2, topExit, "top2_service", "SERVICE", serviceRate);
    const auto topOut = link(topExit, top3, "top3_input");
    const auto cross = link(topExit, bottomExit, "top_to_bottom");
    const auto top3Service = link(top3, finalBend, "top3_service", "SERVICE", serviceRate);
    const auto topFinal = link(finalBend, finalQueue, "top_final_input");
    const auto midService = link(middle, midBend, "middle_service", "SERVICE", serviceRate);
    const auto midDown = link(midBend, midJoin, "middle_down");
    const auto midOut = link(midJoin, bottom2, "middle_to_bottom2");
    const auto bottomLoss = link(bottom1, bottom2, "bottom_BER", "MW", mwRate, "8ms");
    const auto bottomService = link(bottom2, bottomExit, "bottom2_service", "SERVICE", serviceRate);
    const auto bottomOut = link(bottomExit, bottom3, "bottom3_input");
    const auto bottom3Service = link(bottom3, finalQueue, "bottom3_service", "SERVICE", serviceRate);
    const auto finalService = link(finalQueue, server, "final_service", "SERVICE", serviceRate);
    const std::vector<LinkInfo> topFeedback = {
        link(top2, topNackRight, "top_nack_up", "NACK"),
        link(topNackRight, topNackLeft, "top_nack_return", "NACK"),
        link(topNackLeft, top1, "top_nack_sender", "NACK")};
    const std::vector<LinkInfo> bottomFeedback = {
        link(bottom2, bottomNackRight, "bottom_nack_down", "NACK"),
        link(bottomNackRight, bottomNackLeft, "bottom_nack_return", "NACK"),
        link(bottomNackLeft, bottom1, "bottom_nack_sender", "NACK")};

    // Remove default root queue discs: each depicted stage has a single
    // finite DropTail device queue, rather than a hidden second FIFO.
    TrafficControlHelper trafficControl;
    for (const auto& l : allLinks)
    {
        for (uint32_t i = 0; i < l.devices.GetN(); ++i)
        {
            auto device = l.devices.Get(i);
            auto tc = device->GetNode()->GetObject<TrafficControlLayer>();
            if (tc && tc->GetRootQueueDiscOnDevice(device))
            {
                trafficControl.Uninstall(device);
            }
        }
    }
    const Ipv4Address destinations[4] = {Ipv4Address("10.200.0.1"),
                                         Ipv4Address("10.200.0.2"),
                                         Ipv4Address("10.200.0.3"),
                                         Ipv4Address("10.200.0.4")};
    auto serverIp = server->GetObject<Ipv4>();
    const auto serverIf = serverIp->GetInterfaceForDevice(finalService.devices.Get(1));
    for (auto destination : destinations)
    {
        serverIp->AddAddress(serverIf, Ipv4InterfaceAddress(destination, Ipv4Mask("255.255.255.255")));
    }
    const std::vector<LinkInfo> pathTop = {pc1In, splitTopLink, topLoss, topService,
                                          topOut, top3Service, topFinal, finalService};
    const std::vector<LinkInfo> pathCross = {pc1In, splitTopLink, topLoss, topService,
                                            cross, bottomOut, bottom3Service, finalService};
    const std::vector<LinkInfo> pathMiddle = {pc1In, splitMidLink, midIn, midService,
                                             midDown, midOut, bottomService, bottomOut,
                                             bottom3Service, finalService};
    const std::vector<LinkInfo> pathBottom = {pc1In, splitMidLink, splitLowLink, lowIn,
                                             bottomLoss, bottomService, bottomOut,
                                             bottom3Service, finalService};
    const std::vector<LinkInfo> pathPc2 = {pc2In, lowIn, bottomLoss, bottomService,
                                          bottomOut, bottom3Service, finalService};
    InstallPathRoutes(pathTop, destinations[0]);
    InstallPathRoutes(pathCross, destinations[1]);
    InstallPathRoutes(pathMiddle, destinations[2]);
    InstallPathRoutes(pathBottom, destinations[3]);
    InstallPathRoutes({pc2In}, destinations[3]);
    // Destination aliases preselect independent branch choices at source.
    // This avoids IP routing loops and keeps each packet on its chosen path
    // through retries; it does not duplicate a PC1 packet into three branches.
    InstallBitErrorModel(topLoss, topBer);
    InstallBitErrorModel(bottomLoss, bottomBer);
    const auto topNackDestination = topFeedback.back().interfaces.GetAddress(1);
    const auto bottomNackDestination = bottomFeedback.back().interfaces.GetAddress(1);
    InstallPathRoutes(topFeedback, topNackDestination);
    InstallPathRoutes(bottomFeedback, bottomNackDestination);
    LinkArq topArq, bottomArq;
    if (arq)
    {
        topArq.Setup(topLoss, topNackDestination, 9101, maxRetries, arqTimeout);
        bottomArq.Setup(bottomLoss, bottomNackDestination, 9102, maxRetries, arqTimeout);
    }

    const uint16_t dataPort = 9000;
    PacketSinkHelper sink("ns3::UdpSocketFactory", InetSocketAddress(Ipv4Address::GetAny(), dataPort));
    auto sinkApp = sink.Install(server);
    sinkApp.Start(Seconds(0));
    sinkApp.Stop(Seconds(duration));
    std::vector<Address> pc1Peers;
    for (auto destination : destinations)
    {
        pc1Peers.push_back(InetSocketAddress(destination, dataPort));
    }
    auto source1 = CreateObject<PoissonUdpSource>();
    source1->Setup(pc1Peers, {splitTop * topToTop, splitTop * (1 - topToTop),
                              splitMiddle, splitBottom}, lambda1, meanPacketSize, maxPayload, 1);
    auto source2 = CreateObject<PoissonUdpSource>();
    source2->Setup({InetSocketAddress(destinations[3], dataPort)}, {1.0},
                    lambda2, meanPacketSize, maxPayload, 2);
    pc1->AddApplication(source1);
    pc2->AddApplication(source2);
    for (auto app : {source1, source2})
    {
        app->SetStartTime(Seconds(1));
        app->SetStopTime(Seconds(duration - drainTime));
    }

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
    uint32_t qCounterId = 0;
    uint32_t dCounterId = 0;
    EventId netAnimUpdateEvent;
    std::function<void()> updateNetAnimStats;

    if (animation)
    {
        const double S = 35.0 * layoutScale; // spacing independent of icon size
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
            if (l.type == "MW")
            {
                std::ostringstream description;
                description << l.dataRate << " BER=" << (l.name == "top_BER" ? topBer : bottomBer);
                label = description.str();
            }
            else if (l.type == "SERVICE")
            {
                label = l.dataRate;
            }
            else if (l.name.find("nack_return") != std::string::npos)
            {
                label = "NACK / ARQ";
            }
            anim->UpdateLinkDescription(l.a, l.b, label);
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

    std::cout << "\n=== Two-source queue network ===\n"
              << "PC1=" << rate1 << ", PC2=" << rate2 << "; Poisson lambda="
              << lambda1 << ", " << lambda2 << " packets/s\n"
              << "PC1 split top/middle/bottom=" << splitTop << "/" << splitMiddle << "/"
              << splitBottom << "; top exit to R3=" << topToTop << "\n"
              << "BER top=" << topBer << ", bottom=" << bottomBer << "; ARQ=" << arq
              << ", maxRetries=" << maxRetries << "; queue=" << queueSize << "\n"
              << "Eight FIFO stages; finite/truncated exponential packet sizes.\n"
              << "M/M/1 is only an approximation: service sizes are correlated across hops,"
                 " with retries and finite queues.\n";

    Simulator::Stop(Seconds(duration));
    Simulator::Run();

    monitor->CheckForLostPackets(Seconds(0));
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    const double activeTime = duration - drainTime - 1.0;
    const double measurementTime = duration - 1.0; // includes source-drain interval
    auto stats = monitor->GetFlowStats();
    struct SummaryRow
    {
        uint32_t branch;
        uint64_t txPackets{0}, rxPackets{0}, lostPackets{0}, rxBytes{0};
        double lossPercent{0}, measuredLambdaPps{0}, throughputMbps{0}, meanDelayMs{0};
        double delaySeconds{0};
    };
    std::vector<SummaryRow> summaryRows(2);
    summaryRows[0].branch = 1;
    summaryRows[1].branch = 2;
    auto sourceId = [&](const Ipv4FlowClassifier::FiveTuple& tuple) -> uint32_t {
        if (tuple.protocol != 17 || tuple.destinationPort != dataPort)
        {
            return 0; // never mix NACK traffic into end-to-end data results
        }
        if (tuple.sourceAddress == pc1In.interfaces.GetAddress(0)) return 1;
        if (tuple.sourceAddress == pc2In.interfaces.GetAddress(0)) return 2;
        return 0;
    };
    std::ofstream csv("results/flow-results.csv");
    csv << "flowId,sourceId,source,destination,txPackets,rxPackets,lostPackets,"
           "lossPercent,measuredLambdaPps,throughputMbps,meanDelayMs\n";
    for (const auto& item : stats)
    {
        const auto tuple = classifier->FindFlow(item.first);
        const auto source = sourceId(tuple);
        if (!source) continue;
        const auto& s = item.second;
        const auto lost = s.txPackets - s.rxPackets;
        const double loss = s.txPackets ? 100.0 * lost / s.txPackets : 0;
        const double delay = s.rxPackets ? 1000.0 * s.delaySum.GetSeconds() / s.rxPackets : 0;
        csv << item.first << "," << source << "," << tuple.sourceAddress << ","
            << tuple.destinationAddress << "," << s.txPackets << "," << s.rxPackets << ","
            << lost << "," << loss << "," << s.txPackets / activeTime << ","
            << s.rxBytes * 8.0 / measurementTime / 1e6 << "," << delay << "\n";
        auto& row = summaryRows[source - 1];
        row.txPackets += s.txPackets;
        row.rxPackets += s.rxPackets;
        row.rxBytes += s.rxBytes;
        row.delaySeconds += s.delaySum.GetSeconds();
    }
    csv.close();
    std::ofstream sourceCsv("results/source-results.csv");
    sourceCsv << "sourceId,txPackets,rxPackets,lostPackets,lossPercent,measuredLambdaPps,throughputMbps,meanDelayMs\n";
    for (auto& row : summaryRows)
    {
        row.lostPackets = row.txPackets - row.rxPackets;
        row.lossPercent = row.txPackets ? 100.0 * row.lostPackets / row.txPackets : 0;
        row.measuredLambdaPps = row.txPackets / activeTime;
        row.throughputMbps = row.rxBytes * 8.0 / measurementTime / 1e6;
        row.meanDelayMs = row.rxPackets ? 1000.0 * row.delaySeconds / row.rxPackets : 0;
        sourceCsv << row.branch << "," << row.txPackets << "," << row.rxPackets << ","
                  << row.lostPackets << "," << row.lossPercent << "," << row.measuredLambdaPps
                  << "," << row.throughputMbps << "," << row.meanDelayMs << "\n";
        std::cout << "PC" << row.branch << ": TX=" << row.txPackets << ", RX=" << row.rxPackets
                  << ", undelivered=" << row.lostPackets << ", delay=" << row.meanDelayMs << " ms\n";
    }
    sourceCsv.close();
    std::ofstream linkCsv("results/link-results.csv");
    linkCsv << "link,type,from,to,txPackets,rxPackets,queueDrops,berDrops\n";
    for (size_t i = 0; i < allLinks.size(); ++i)
    {
        const auto& l = allLinks[i];
        const auto& h = recorder.hooks[i];
        linkCsv << l.name << "," << l.type << "," << l.a->GetId() << "," << l.b->GetId()
                << "," << h->txPkts << "," << h->rxPkts << "," << h->qDropPkts
                << "," << h->berDropPkts << "\n";
    }
    linkCsv.close();
    std::ofstream arqCsv("results/arq-results.csv");
    arqCsv << "link,ber,errors,nackSent,nackReceived,retries,exhausted,timeoutRetries\n";
    auto reportArq = [&](const char* name, double errorRate, const LinkArq& control) {
        uint64_t errors = 0;
        for (size_t i = 0; i < allLinks.size(); ++i)
        {
            if (allLinks[i].name == std::string(name) + "_BER")
            {
                errors = recorder.hooks[i]->berDropPkts;
            }
        }
        arqCsv << name << "," << errorRate << "," << errors << "," << control.nackSent
               << "," << control.nackReceived << "," << control.retries << "," << control.exhausted
               << "," << control.timeoutRetries << "\n";
        std::cout << name << ": BER errors=" << errors << ", retries=" << control.retries
                  << ", exhausted=" << control.exhausted << "\n";
    };
    reportArq("top", topBer, topArq);
    reportArq("bottom", bottomBer, bottomArq);
    arqCsv.close();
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

        const uint32_t queueCap = ParseQueueCapacity(queueSize);
        std::ostringstream js;
        js << std::fixed << std::setprecision(4);
        js << "{\n";
        js << "  \"meta\": {"
           << "\"topology\": \"two-source-ber-arq\", "
           << "\"topBer\": " << std::scientific << topBer << ", "
           << "\"bottomBer\": " << bottomBer << std::fixed << ", "
           << "\"splitTop\": " << splitTop << ", "
           << "\"splitMiddle\": " << splitMiddle << ", "
           << "\"topToTop\": " << topToTop << ", "
           << "\"serviceRate\": \"" << JsonEscape(serviceRate) << "\", "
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
               << "\"delayMs\": " << (l.delaySeconds * 1000.0) << ", "
               << "\"effectiveDelayMs\": " << (effectiveDelaysSec[i] * 1000.0) << ", "
               << "\"lossy\": " << (l.type == "MW" ? "true" : "false") << "}"
               << (i + 1 < allLinks.size() ? "," : "") << "\n";
        }
        js << "  ],\n";

        const std::string branchRates[2] = {rate1, rate2};
        std::vector<int> branchLinks[2];
        for (size_t i = 0; i < allLinks.size(); ++i)
        {
            // All data branches are available to PC1; PC2 uses the lower path.
            const auto& l = allLinks[i];
            if (l.name != "pc2_input") branchLinks[0].push_back(i);
            for (const auto& p : pathPc2)
            {
                if (p.name == l.name) branchLinks[1].push_back(i);
            }
            for (const auto& p : bottomFeedback)
            {
                if (p.name == l.name) branchLinks[1].push_back(i);
            }
        }
        js << "  \"branches\": [\n";
        for (int b = 0; b < 2; ++b)
        {
            js << "    {\"id\": " << b + 1 << ", \"name\": \"PC" << b + 1 << "\", "
               << "\"dstIp\": \"" << destinations[b == 0 ? 0 : 3] << "\", "
               << "\"rate\": \"" << branchRates[b] << "\", \"lambda\": " << lambdas[b]
               << ", \"links\": [";
            for (size_t k = 0; k < branchLinks[b].size(); ++k)
            {
                js << branchLinks[b][k] << (k + 1 < branchLinks[b].size() ? "," : "");
            }
            js << "]}" << (b == 0 ? "," : "") << "\n";
        }
        js << "  ],\n";
        js << "  \"theory\": [],\n"; // old feed-forward M/M/1 rows do not apply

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

    std::cout << "\nWrote results/{flow,source,link,arq}-results.csv, results/flowmon.xml";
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
    if (arq)
    {
        topArq.Close();
        bottomArq.Close();
    }
    Simulator::Destroy();
    return 0;
}
