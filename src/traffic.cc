#include "traffic.h"

#include <algorithm>
#include <cmath>

using namespace ns3;

BranchTag::BranchTag(uint8_t branch) : m_branch(branch)
{
}

TypeId
BranchTag::GetTypeId()
{
    static TypeId tid = TypeId("ns3::BranchTag").SetParent<Tag>().AddConstructor<BranchTag>();
    return tid;
}

TypeId
BranchTag::GetInstanceTypeId() const
{
    return GetTypeId();
}

uint32_t
BranchTag::GetSerializedSize() const
{
    return 1;
}

void
BranchTag::Serialize(TagBuffer i) const
{
    i.WriteU8(m_branch);
}

void
BranchTag::Deserialize(TagBuffer i)
{
    m_branch = i.ReadU8();
}

void
BranchTag::Print(std::ostream& os) const
{
    os << "branch=" << +m_branch;
}

uint8_t
BranchTag::GetBranch() const
{
    return m_branch;
}

NS_OBJECT_ENSURE_REGISTERED(BranchTag);

uint8_t
ExtractBranch(Ptr<const Packet> p)
{
    if (!p)
    {
        return 0;
    }
    BranchTag tag;
    return p->PeekPacketTag(tag) ? tag.GetBranch() : 0;
}

void
PoissonUdpSource::Setup(const std::vector<Address>& peers,
                        const std::vector<double>& weights,
                        double lambdaPps,
                        double meanPayloadBytes,
                        uint32_t maxPayloadBytes,
                        uint8_t branchId)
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

void
PoissonUdpSource::StartApplication()
{
    m_socket = Socket::CreateSocket(GetNode(), UdpSocketFactory::GetTypeId());
    m_socket->Bind();
    ScheduleNext();
}

void
PoissonUdpSource::StopApplication()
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

void
PoissonUdpSource::ScheduleNext()
{
    m_event = Simulator::Schedule(Seconds(m_gap->GetValue()),
                                  &PoissonUdpSource::SendPacket,
                                  this);
}

void
PoissonUdpSource::SendPacket()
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

void
InstallTrafficApps(const SimConfig& cfg,
                   Ptr<Node> pc1,
                   Ptr<Node> pc2,
                   Ptr<Node> server,
                   const Ipv4Address destinations[6])
{
    PacketSinkHelper sink("ns3::UdpSocketFactory",
                          InetSocketAddress(Ipv4Address::GetAny(), kDataPort));
    auto sinkApp = sink.Install(server);
    sinkApp.Start(Seconds(0));
    sinkApp.Stop(Seconds(cfg.duration));

    const std::vector<Address> pc1Peers = {
        InetSocketAddress(destinations[0], kDataPort),
        InetSocketAddress(destinations[1], kDataPort),
        InetSocketAddress(destinations[2], kDataPort),
        InetSocketAddress(destinations[3], kDataPort),
    };
    const std::vector<double> pc1Weights = {
        cfg.pc1ToR1,
        cfg.pc1ToR2 * cfg.r2ToR3,
        cfg.pc1ToR2 * cfg.r2ToR5 * cfg.r5ToR3,
        cfg.pc1ToR2 * cfg.r2ToR5 * cfg.r5ToR6,
    };

    const std::vector<Address> pc2Peers = {
        InetSocketAddress(destinations[1], kDataPort),
        InetSocketAddress(destinations[2], kDataPort),
        InetSocketAddress(destinations[3], kDataPort),
        InetSocketAddress(destinations[4], kDataPort),
        InetSocketAddress(destinations[5], kDataPort),
    };
    const std::vector<double> pc2Weights = {
        cfg.pc2ToR2 * cfg.r2ToR3,
        cfg.pc2ToR2 * cfg.r2ToR5 * cfg.r5ToR3,
        cfg.pc2ToR2 * cfg.r2ToR5 * cfg.r5ToR6,
        cfg.pc2ToR4 * cfg.r5ToR3,
        cfg.pc2ToR4 * cfg.r5ToR6,
    };

    auto source1 = CreateObject<PoissonUdpSource>();
    source1->Setup(pc1Peers, pc1Weights, cfg.gamma1, cfg.meanPacketSize, kMaxPayload, 1);
    auto source2 = CreateObject<PoissonUdpSource>();
    source2->Setup(pc2Peers, pc2Weights, cfg.gamma2, cfg.meanPacketSize, kMaxPayload, 2);
    pc1->AddApplication(source1);
    pc2->AddApplication(source2);
    for (auto app : {source1, source2})
    {
        app->SetStartTime(Seconds(cfg.activeStart));
        app->SetStopTime(Seconds(cfg.activeEnd));
    }
}
