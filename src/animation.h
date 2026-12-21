#ifndef MULTIPATH_QUEUE_ANIMATION_H
#define MULTIPATH_QUEUE_ANIMATION_H

#include "sim-config.h"
#include "topology.h"

#include "ns3/core-module.h"
#include "ns3/netanim-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/traffic-control-module.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

std::string FindIcon(const std::string& name);
std::string JsonEscape(const std::string& s);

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
        ns3::Ptr<ns3::PointToPointNetDevice> devTx;
        ns3::Ptr<ns3::PointToPointNetDevice> devRx;
        ns3::Ptr<ns3::Queue<ns3::Packet>> devQueue;
        ns3::Ptr<ns3::QueueDisc> rootQDisc;
        uint64_t txPkts{0};
        uint64_t rxPkts{0};
        uint64_t qDropPkts{0};
        uint64_t earlyDropPkts{0};
        uint64_t overflowDropPkts{0};
        uint64_t windowTxBytes{0};

        void OnPhyTxBegin(ns3::Ptr<const ns3::Packet> p);
        void OnPhyRxEnd(ns3::Ptr<const ns3::Packet> p);
        void RecordQueueDrop(ns3::Ptr<const ns3::Packet> p, const char* reason = nullptr);
        void OnMacTxDrop(ns3::Ptr<const ns3::Packet> p);
        void OnQueueDiscDropBeforeEnqueue(ns3::Ptr<const ns3::QueueDiscItem> item,
                                          const char* reason);
        uint32_t CurrentQueuePackets() const;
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
                const ns3::NodeContainer& pcNodes,
                ns3::Ptr<ns3::Node> serverNode);

    void SampleNow();
};

struct VisualDropEvent
{
    double tSec;
    uint32_t fromId;
    uint32_t toId;
    bool isRedEarly;
};

struct DropVisualHook
{
    size_t routerIdx{0};
    uint32_t fromId{0};
    uint32_t toId{0};
    double winStart{1.2};
    double winStop{1.6};
    std::vector<VisualDropEvent>* out{nullptr};
    double* lastSec{nullptr};

    void OnDrop(ns3::Ptr<const ns3::QueueDiscItem> item, const char* reason);
};

class NetAnimSession
{
  public:
    void Setup(const SimConfig& cfg, const NetworkTopology& topo, AnimRecorder& recorder);
    void FinalizeAndInjectDrops(const SimConfig& cfg);

  private:
    void ApplyAnimWindow();
    void UpdateStats();

    const SimConfig* m_cfg{nullptr};
    const NetworkTopology* m_topo{nullptr};
    AnimRecorder* m_recorder{nullptr};

    std::unique_ptr<ns3::AnimationInterface> m_anim;
    bool m_haveIcons{false};
    bool m_haveStatusIcons{false};
    uint32_t m_queueRes{0};
    uint32_t m_queueWarnRes{0};
    uint32_t m_queueDropRes{0};
    uint32_t m_qCounterId{0};
    uint32_t m_dCounterId{0};
    ns3::EventId m_updateEvent;

    std::vector<VisualDropEvent> m_visualDrops;
    double m_lastVisualDropSec[kNumRouters]{-1.0, -1.0, -1.0, -1.0, -1.0, -1.0};
    std::vector<std::unique_ptr<DropVisualHook>> m_dropVisualHooks;

    std::unordered_map<uint32_t, uint64_t> m_prevDropCounts;
    std::unordered_map<uint32_t, int> m_prevIconState;
    std::unordered_map<uint32_t, std::string> m_prevDesc;
};

void WriteWebAnimTrace(const SimConfig& cfg,
                       const NetworkTopology& topo,
                       AnimRecorder& recorder,
                       const std::vector<SourceSummaryRow>& summaryRows);

#endif // MULTIPATH_QUEUE_ANIMATION_H
