#ifndef MULTIPATH_QUEUE_SIM_CONFIG_H
#define MULTIPATH_QUEUE_SIM_CONFIG_H

#include <cstdint>
#include <string>

constexpr size_t kNumRouters = 6;
constexpr const char* kInfiniteQueueStr = "1000000p";
constexpr uint32_t kMaxPayload = 60000;
constexpr double kIpUdpHeaderBytes = 28.0;
constexpr double kPppHeaderBytes = 2.0;
constexpr double kHeaderBytes = kIpUdpHeaderBytes + kPppHeaderBytes; // 30 B
constexpr uint16_t kDataPort = 9000;

struct SourceSummaryRow
{
    uint32_t branch{0};
    uint64_t txPackets{0};
    uint64_t rxPackets{0};
    uint64_t lostPackets{0};
    uint64_t rxBytes{0};
    uint64_t rxPayloadBytes{0};
    double lossPercent{0.0};
    double measuredLambdaPps{0.0};
    double goodputMbps{0.0};
    double goodputPps{0.0};
    double meanDelayMs{0.0};
    double delaySeconds{0.0};
};

struct SimConfig
{
    // ---- Queue management parameters --------------------------------------
    std::string queueMode{"droptail"}; // "mm1" | "droptail" | "red"
    std::string queueSize{"20p"};      // Finite buffer capacity K (packets)
    double redMinTh{5.0};              // RED min_th (packets)
    double redMaxTh{15.0};             // RED max_th (packets)
    double redMaxP{0.1};               // RED max_p (LInterm = 1 / redMaxP)
    double redQw{0.02};                // RED EWMA queue weight w_q (tuned for K=20p)
    bool redGentle{false};             // Classic 2-threshold RED (hard drop at max_th)
    bool redWait{true};

    // ---- Traffic arrival parameters ---------------------------------------
    double totalGamma{0.0}; // Total Poisson arrival rate Gamma = gamma1 + gamma2 (pps)
    double gamma1{0.0};     // PC1 arrival rate (pps)
    double gamma2{0.0};     // PC2 arrival rate (pps)
    std::string rate1{"12Mbps"};
    std::string rate2{"12Mbps"};
    double meanPacketSize{1000.0}; // Mean exponential UDP payload (Bytes)

    // ---- Physical Link Media, DataRates & Propagation Delays --------------
    // Ethernet  : 100 Mbps, 200 m @ 2e8 m/s  -> 1us
    // Microwave : 20 Mbps,  25 km @ 3e8 m/s  -> 83.33us (83333ns)
    // Fiber     : 1 Gbps,  100 km @ 2e8 m/s  -> 0.5ms (500us)
    std::string ethRate{"100Mbps"};
    std::string ethDelay{"1us"};
    std::string mwRate{"20Mbps"};
    std::string mwDelay{"83333ns"};
    std::string fiberRate{"1Gbps"};
    std::string fiberDelay{"0.5ms"};
    std::string transitDelay{"1ns"}; // Ideal internal orthogonal bend jumper
    std::string serviceRate;         // Optional uniform override for all 6 routers
    std::string r1Rate;              // Branch 1 (1 router):  default fiberRate (1Gbps Fiber)
    std::string r2Rate;              // Branch 2 (router 1):  default ethRate   (100Mbps Eth)
    std::string r3Rate;              // Branch 2 (router 2):  default mwRate    (20Mbps MW)
    std::string r4Rate;              // Branch 3 (router 1):  default ethRate   (100Mbps Eth)
    std::string r5Rate;              // Branch 3 (router 2):  default mwRate    (20Mbps MW, Bottleneck 1)
    std::string r6Rate;              // Branch 3 (router 3):  default mwRate    (20Mbps MW, Bottleneck 2)

    // ---- Branching probabilities (clean planar DAG) -----------------------
    double pc1ToR1{0.30}; // PC1 -> R1 (30%), R2 (70%)
    double pc2ToR4{0.70}; // PC2 -> R4 (70%), R2 (30%)
    double r2ToR3{0.50};  // R2  -> R3 (50%), R5 (50%)
    double r5ToR6{0.80};  // R5  -> R6 (80%), R3 (20%)

    // ---- Simulation timing & outputs --------------------------------------
    double duration{16.0};
    double drainTime{1.0};
    double warmup{1.0};

    bool pcap{false};
    bool animation{true};
    std::string xmlFile;          // Default: sim-mm1.xml | sim-droptail.xml | sim-red.xml
    double netAnimStart{1.20};    // Start recording packets after warm-up (steady congestion)
    double netAnimDuration{0.60}; // Steady-state capture window (trimmed to start right at drops)
    double nodeScale{1.0};
    double layoutScale{1.5};
    bool webAnim{true};
    double animSampleMs{25.0};
    double animWindowStart{1.0};
    double animWindow{1.5};
    uint32_t animMaxEvents{25000};

    // ---- Validated & derived parameters -----------------------------------
    double pc1ToR2{0.70};
    double pc2ToR2{0.30};
    double r2ToR5{0.50};
    double r5ToR3{0.20};

    uint32_t queueCap{20};
    std::string routerMedia[kNumRouters];
    std::string routerDelays[kNumRouters];
    std::string routerRates[kNumRouters];

    double gammaTotal{0.0};
    double meanFrameBytes{1030.0};
    double meanFrameBits{8240.0};

    double activeStart{1.0};
    double activeEnd{15.0};
    double activeTime{14.0};
    double effectiveWarmup{1.0};
    double statsStart{2.0};

    std::string effectiveXmlFile;
    double effAnimStart{1.20};
    double effAnimStop{1.80};
};

SimConfig ParseAndValidateArgs(int argc, char* argv[]);

#endif // MULTIPATH_QUEUE_SIM_CONFIG_H
