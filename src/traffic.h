#ifndef MULTIPATH_QUEUE_TRAFFIC_H
#define MULTIPATH_QUEUE_TRAFFIC_H

#include "sim-config.h"

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"

#include <cstdint>
#include <vector>

// ---------------------------------------------------------------------------
// Packet tag identifying the original source (1 = PC1, 2 = PC2).
// ---------------------------------------------------------------------------
class BranchTag : public ns3::Tag
{
  public:
    BranchTag() = default;
    explicit BranchTag(uint8_t branch);

    static ns3::TypeId GetTypeId();
    ns3::TypeId GetInstanceTypeId() const override;
    uint32_t GetSerializedSize() const override;
    void Serialize(ns3::TagBuffer i) const override;
    void Deserialize(ns3::TagBuffer i) override;
    void Print(std::ostream& os) const override;

    uint8_t GetBranch() const;

  private:
    uint8_t m_branch{0};
};

uint8_t ExtractBranch(ns3::Ptr<const ns3::Packet> p);

// ---------------------------------------------------------------------------
// Poisson / exponential UDP source
//   inter-arrival time ~ Exp(mean = 1/lambda)      -> Poisson arrival process
//   payload size       ~ Exp(mean = meanPayload)   -> exponential service time
// ---------------------------------------------------------------------------
class PoissonUdpSource : public ns3::Application
{
  public:
    PoissonUdpSource() = default;
    ~PoissonUdpSource() override = default;

    void Setup(const std::vector<ns3::Address>& peers,
               const std::vector<double>& weights,
               double lambdaPps,
               double meanPayloadBytes,
               uint32_t maxPayloadBytes,
               uint8_t branchId = 0);

  private:
    void StartApplication() override;
    void StopApplication() override;
    void ScheduleNext();
    void SendPacket();

    ns3::Ptr<ns3::Socket> m_socket;
    std::vector<ns3::Address> m_peers;
    std::vector<double> m_cumulative;
    ns3::Ptr<ns3::UniformRandomVariable> m_choice;
    uint8_t m_branchId{0};
    ns3::Ptr<ns3::ExponentialRandomVariable> m_gap;
    ns3::Ptr<ns3::ExponentialRandomVariable> m_size;
    ns3::EventId m_event;
};

void InstallTrafficApps(const SimConfig& cfg,
                        ns3::Ptr<ns3::Node> pc1,
                        ns3::Ptr<ns3::Node> pc2,
                        ns3::Ptr<ns3::Node> server,
                        const ns3::Ipv4Address destinations[6]);

#endif // MULTIPATH_QUEUE_TRAFFIC_H
