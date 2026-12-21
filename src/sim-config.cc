#include "sim-config.h"

#include "ns3/core-module.h"
#include "ns3/network-module.h"

#include <algorithm>
#include <cctype>
#include <cmath>

using namespace ns3;

SimConfig
ParseAndValidateArgs(int argc, char* argv[])
{
    SimConfig cfg;

    CommandLine cmd(__FILE__);
    cmd.AddValue("queueMode", "Queue discipline: mm1 | droptail | red", cfg.queueMode);
    cmd.AddValue("queueSize", "Finite buffer capacity K for droptail/red, e.g. 20p", cfg.queueSize);
    cmd.AddValue("redMinTh", "RED minimum threshold min_th (packets)", cfg.redMinTh);
    cmd.AddValue("redMaxTh", "RED maximum threshold max_th (packets)", cfg.redMaxTh);
    cmd.AddValue("redMaxP", "RED maximum drop probability max_p (0, 1]", cfg.redMaxP);
    cmd.AddValue("redQw", "RED EWMA weight q_w", cfg.redQw);
    cmd.AddValue("redGentle",
                 "Use Gentle RED (false = classic hard drop at max_th)",
                 cfg.redGentle);
    cmd.AddValue("redWait", "RED Wait attribute", cfg.redWait);

    cmd.AddValue("totalGamma", "Total Poisson arrival rate Gamma (pps), split 50/50", cfg.totalGamma);
    cmd.AddValue("gamma1", "PC1 Poisson arrival rate (pps), overrides rate1", cfg.gamma1);
    cmd.AddValue("gamma2", "PC2 Poisson arrival rate (pps), overrides rate2", cfg.gamma2);
    cmd.AddValue("rate1", "PC1 offered payload rate, e.g. 12Mbps", cfg.rate1);
    cmd.AddValue("rate2", "PC2 offered payload rate, e.g. 12Mbps", cfg.rate2);
    cmd.AddValue("meanPacketSize", "Mean exponential UDP payload (bytes)", cfg.meanPacketSize);

    cmd.AddValue("ethRate", "Ethernet link DataRate (default 100Mbps)", cfg.ethRate);
    cmd.AddValue("ethDelay", "Ethernet propagation delay (200m @ 2e8 m/s = 1us)", cfg.ethDelay);
    cmd.AddValue("mwRate", "Microwave link DataRate (default 20Mbps)", cfg.mwRate);
    cmd.AddValue("mwDelay",
                 "Microwave propagation delay (25km @ 3e8 m/s = 83333ns)",
                 cfg.mwDelay);
    cmd.AddValue("fiberRate", "Fiber link DataRate (default 1Gbps)", cfg.fiberRate);
    cmd.AddValue("fiberDelay", "Fiber propagation delay (100km @ 2e8 m/s = 0.5ms)", cfg.fiberDelay);
    cmd.AddValue("transitDelay", "Internal ideal orthogonal bend delay", cfg.transitDelay);
    cmd.AddValue("serviceRate", "If non-empty, override DataRate for all 6 routers", cfg.serviceRate);
    cmd.AddValue("r1Rate", "Router R1 service DataRate (default fiberRate)", cfg.r1Rate);
    cmd.AddValue("r2Rate", "Router R2 service DataRate (default ethRate)", cfg.r2Rate);
    cmd.AddValue("r3Rate", "Router R3 service DataRate (default mwRate)", cfg.r3Rate);
    cmd.AddValue("r4Rate", "Router R4 service DataRate (default ethRate)", cfg.r4Rate);
    cmd.AddValue("r5Rate", "Router R5 service DataRate (default mwRate)", cfg.r5Rate);
    cmd.AddValue("r6Rate", "Router R6 service DataRate (default mwRate)", cfg.r6Rate);

    cmd.AddValue("pc1ToR1", "P(PC1 -> R1); rest goes to R2", cfg.pc1ToR1);
    cmd.AddValue("pc2ToR4", "P(PC2 -> R4); rest goes to R2", cfg.pc2ToR4);
    cmd.AddValue("r2ToR3", "P(R2 -> R3); rest goes to R5", cfg.r2ToR3);
    cmd.AddValue("r5ToR6", "P(R5 -> R6); rest goes to R3", cfg.r5ToR6);

    cmd.AddValue("duration", "Simulation duration (seconds)", cfg.duration);
    cmd.AddValue("drainTime", "Stop sources this many seconds before end", cfg.drainTime);
    cmd.AddValue("warmup", "Steady-state warm-up ignored by per-queue stats (seconds)", cfg.warmup);

    cmd.AddValue("pcap", "Write PCAP traces", cfg.pcap);
    cmd.AddValue("animation", "Write NetAnim XML", cfg.animation);
    cmd.AddValue("xmlFile", "NetAnim XML filename (default: sim-<queueMode>.xml)", cfg.xmlFile);
    cmd.AddValue("netAnimStart", "NetAnim packet trace start time (seconds)", cfg.netAnimStart);
    cmd.AddValue("netAnimDuration",
                 "NetAnim packet trace window length (seconds)",
                 cfg.netAnimDuration);
    cmd.AddValue("nodeScale", "NetAnim icon size multiplier", cfg.nodeScale);
    cmd.AddValue("layoutScale", "NetAnim spacing multiplier between nodes", cfg.layoutScale);
    cmd.AddValue("webAnim", "Write trace JSON/JS", cfg.webAnim);
    cmd.AddValue("animSampleMs", "Snapshot interval in ms", cfg.animSampleMs);
    cmd.AddValue("animWindowStart", "Detailed trace start (seconds)", cfg.animWindowStart);
    cmd.AddValue("animWindow", "Detailed trace length (seconds)", cfg.animWindow);
    cmd.AddValue("animMaxEvents", "Maximum detailed trace events", cfg.animMaxEvents);
    cmd.Parse(argc, argv);

    // ---- Validate arguments -----------------------------------------------
    for (char& c : cfg.queueMode)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    NS_ABORT_MSG_IF(cfg.queueMode != "mm1" && cfg.queueMode != "droptail" && cfg.queueMode != "red",
                    "queueMode must be 'mm1', 'droptail', or 'red'");
    NS_ABORT_MSG_IF(!std::isfinite(cfg.meanPacketSize) || cfg.meanPacketSize < 1 ||
                        cfg.meanPacketSize > 10000,
                    "meanPacketSize must be in [1, 10000] bytes");
    NS_ABORT_MSG_IF(!std::isfinite(cfg.redMinTh) || !std::isfinite(cfg.redMaxTh) ||
                        cfg.redMinTh < 0 || cfg.redMaxTh < cfg.redMinTh,
                    "Require 0 <= redMinTh <= redMaxTh");
    NS_ABORT_MSG_IF(!std::isfinite(cfg.redMaxP) || cfg.redMaxP <= 0.0 || cfg.redMaxP > 1.0,
                    "redMaxP must be in (0, 1]");
    NS_ABORT_MSG_IF(!std::isfinite(cfg.redQw) || cfg.redQw <= 0.0 || cfg.redQw > 1.0,
                    "redQw must be in (0, 1]");

    cfg.pc1ToR2 = 1.0 - cfg.pc1ToR1;
    cfg.pc2ToR2 = 1.0 - cfg.pc2ToR4;
    cfg.r2ToR5 = 1.0 - cfg.r2ToR3;
    cfg.r5ToR3 = 1.0 - cfg.r5ToR6;
    NS_ABORT_MSG_IF(cfg.pc1ToR1 < 0 || cfg.pc1ToR2 < -1e-9 || cfg.pc2ToR4 < 0 ||
                        cfg.pc2ToR2 < -1e-9 || cfg.r2ToR3 < 0 || cfg.r2ToR5 < -1e-9 ||
                        cfg.r5ToR6 < 0 || cfg.r5ToR3 < -1e-9,
                    "All branching probabilities must be in [0, 1]");
    NS_ABORT_MSG_IF(!std::isfinite(cfg.duration) || !std::isfinite(cfg.drainTime) ||
                        cfg.duration < 2 || cfg.drainTime <= 0 ||
                        cfg.duration - cfg.drainTime <= 1,
                    "Require duration >= 2 and 0 < drainTime < duration - 1");

    const QueueSize finiteCap(cfg.queueSize);
    NS_ABORT_MSG_IF(finiteCap.GetUnit() != QueueSizeUnit::PACKETS || finiteCap.GetValue() == 0,
                    "queueSize must be a positive packet capacity, e.g. 20p");
    cfg.queueCap = finiteCap.GetValue();

    cfg.routerMedia[0] = "FIBER";
    cfg.routerMedia[1] = "ETH";
    cfg.routerMedia[2] = "MW";
    cfg.routerMedia[3] = "ETH";
    cfg.routerMedia[4] = "MW";
    cfg.routerMedia[5] = "MW";

    cfg.routerDelays[0] = cfg.fiberDelay;
    cfg.routerDelays[1] = cfg.ethDelay;
    cfg.routerDelays[2] = cfg.mwDelay;
    cfg.routerDelays[3] = cfg.ethDelay;
    cfg.routerDelays[4] = cfg.mwDelay;
    cfg.routerDelays[5] = cfg.mwDelay;

    cfg.routerRates[0] = cfg.r1Rate.empty() ? cfg.fiberRate : cfg.r1Rate;
    cfg.routerRates[1] = cfg.r2Rate.empty() ? cfg.ethRate : cfg.r2Rate;
    cfg.routerRates[2] = cfg.r3Rate.empty() ? cfg.mwRate : cfg.r3Rate;
    cfg.routerRates[3] = cfg.r4Rate.empty() ? cfg.ethRate : cfg.r4Rate;
    cfg.routerRates[4] = cfg.r5Rate.empty() ? cfg.mwRate : cfg.r5Rate;
    cfg.routerRates[5] = cfg.r6Rate.empty() ? cfg.mwRate : cfg.r6Rate;
    if (!cfg.serviceRate.empty())
    {
        for (auto& r : cfg.routerRates)
        {
            r = cfg.serviceRate;
        }
    }
    for (const auto& r : cfg.routerRates)
    {
        NS_ABORT_MSG_IF(DataRate(r).GetBitRate() == 0, "All router DataRates must be positive");
    }

    if (cfg.totalGamma > 0.0)
    {
        cfg.gamma1 = 0.5 * cfg.totalGamma;
        cfg.gamma2 = 0.5 * cfg.totalGamma;
    }
    else
    {
        if (cfg.gamma1 <= 0.0)
        {
            cfg.gamma1 =
                static_cast<double>(DataRate(cfg.rate1).GetBitRate()) / (8.0 * cfg.meanPacketSize);
        }
        if (cfg.gamma2 <= 0.0)
        {
            cfg.gamma2 =
                static_cast<double>(DataRate(cfg.rate2).GetBitRate()) / (8.0 * cfg.meanPacketSize);
        }
    }
    NS_ABORT_MSG_IF(cfg.gamma1 <= 0.0 || cfg.gamma2 <= 0.0, "Source arrival rates must be positive");
    cfg.gammaTotal = cfg.gamma1 + cfg.gamma2;

    cfg.meanFrameBytes = cfg.meanPacketSize + kHeaderBytes;
    cfg.meanFrameBits = 8.0 * cfg.meanFrameBytes;

    cfg.activeStart = 1.0;
    cfg.activeEnd = cfg.duration - cfg.drainTime;
    cfg.activeTime = cfg.activeEnd - cfg.activeStart;
    cfg.effectiveWarmup = std::min(std::max(0.0, cfg.warmup), 0.25 * cfg.activeTime);
    cfg.statsStart = cfg.activeStart + cfg.effectiveWarmup;

    cfg.effectiveXmlFile = cfg.xmlFile.empty() ? ("sim-" + cfg.queueMode + ".xml") : cfg.xmlFile;
    cfg.effAnimStart =
        std::clamp(cfg.netAnimStart, cfg.activeStart, std::max(cfg.activeStart, cfg.activeEnd - 0.1));
    cfg.effAnimStop =
        std::min(cfg.effAnimStart + std::max(0.05, cfg.netAnimDuration), cfg.activeEnd);

    return cfg;
}
