#include "topology.h"

#include "ns3/point-to-point-module.h"

#include <cmath>
#include <filesystem>
#include <sstream>

using namespace ns3;

namespace
{
uint32_t g_subnetCounter = 1;
}

LinkInfo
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

void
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

NetworkTopology
BuildTopology(const SimConfig& cfg)
{
    NetworkTopology topo;

    auto addNode = [&](const char* label, double x, double y, int kind = 3) {
        auto n = CreateObject<Node>();
        topo.allNodes.Add(n);
        topo.placed.push_back({n, label, x, y, kind});
        return n;
    };

    // Primary nodes on a strict orthogonal grid
    topo.pc1 = addNode("PC1", 0.5, 2.0, 1);
    topo.pc2 = addNode("PC2", 0.5, 8.0, 1);

    // Branch 1 (1 router): R1
    auto r1 = addNode("R1", 10.0, 2.0, 0);
    // Branch 2 (2 routers): R2 -> R3
    auto r2 = addNode("R2", 5.5, 5.0, 0);
    auto r3 = addNode("R3", 14.5, 5.0, 0);
    // Branch 3 (3 routers): R4 -> R5 -> R6
    auto r4 = addNode("R4", 5.5, 8.0, 0);
    auto r5 = addNode("R5", 10.0, 8.0, 0);
    auto r6 = addNode("R6", 14.5, 8.0, 0);

    topo.server = addNode("Server", 19.5, 5.0, 2);

    // Orthogonal corner & split/join nodes (zero crossings, strictly 90 degrees)
    auto pc1Split = addNode("", 2.5, 2.0);
    auto pc1ToR2Corner = addNode("", 2.5, 4.6);
    auto pc2Split = addNode("", 2.5, 8.0);
    auto pc2ToR2Corner = addNode("", 2.5, 5.4);
    auto r2Split = addNode("", 7.6, 5.0);
    auto r2ToR5Corner = addNode("", 7.6, 7.2);
    auto r5Split = addNode("", 12.2, 8.0);
    auto r5ToR3Corner = addNode("", 12.2, 5.6);
    auto r1OutCorner = addNode("", 17.2, 2.0);
    auto r6OutCorner = addNode("", 17.2, 8.0);
    auto serverJoin = addNode("", 17.2, 5.0);

    // Hidden visual drop targets directly below each router (no link, no IP stack)
    // so NetAnim renders bright red X envelopes falling out without altering RNG streams.
    topo.routerNodes[0] = r1;
    topo.routerNodes[1] = r2;
    topo.routerNodes[2] = r3;
    topo.routerNodes[3] = r4;
    topo.routerNodes[4] = r5;
    topo.routerNodes[5] = r6;
    const double routerX[kNumRouters] = {10.0, 5.5, 14.5, 5.5, 10.0, 14.5};
    const double routerY[kNumRouters] = {2.0, 5.0, 5.0, 8.0, 8.0, 8.0};

    topo.sources = NodeContainer(topo.pc1, topo.pc2);

    InternetStackHelper internet;
    internet.Install(topo.allNodes);

    if (cfg.animation)
    {
        for (size_t i = 0; i < kNumRouters; ++i)
        {
            topo.dropTargets[i] = CreateObject<Node>();
            topo.placed.push_back({topo.dropTargets[i], "", routerX[i], routerY[i] + 2.0, 4});
        }
        topo.bannerNode = CreateObject<Node>();
        topo.placed.push_back({topo.bannerNode, "", 10.0, 0.35, 5});
    }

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
                          rate.empty() ? cfg.fiberRate : rate,
                          delay.empty() ? cfg.transitDelay : delay,
                          kInfiniteQueueStr,
                          false,
                          cfg.pcap);
        topo.allLinks.push_back(l);
        return l;
    };

    auto routerLink = [&](Ptr<Node> a,
                          Ptr<Node> b,
                          const std::string& name,
                          const std::string& media,
                          const std::string& rate,
                          const std::string& delay) {
        auto l = MakeLink(a, b, name, media, rate, delay, "1p", true, cfg.pcap);
        topo.allLinks.push_back(l);
        return l;
    };

    // Access links (100 Mbps Ethernet, 200 m -> 1us) & orthogonal splits
    topo.pc1In = wireLink(topo.pc1, pc1Split, "pc1_input", "ETH", cfg.ethRate, cfg.ethDelay);
    const auto pc1ToR1Link = wireLink(pc1Split, r1, "pc1_to_R1");
    const auto pc1Down = wireLink(pc1Split, pc1ToR2Corner, "pc1_to_R2_v");
    const auto pc1ToR2Link = wireLink(pc1ToR2Corner, r2, "pc1_to_R2_h");

    topo.pc2In = wireLink(topo.pc2, pc2Split, "pc2_input", "ETH", cfg.ethRate, cfg.ethDelay);
    const auto pc2ToR4Link = wireLink(pc2Split, r4, "pc2_to_R4");
    const auto pc2Up = wireLink(pc2Split, pc2ToR2Corner, "pc2_to_R2_v");
    const auto pc2ToR2Link = wireLink(pc2ToR2Corner, r2, "pc2_to_R2_h");

    // Branch 1 (1 router): R1 --[1 Gbps Fiber, 100 km]--> Server
    const auto r1Service = routerLink(r1,
                                      r1OutCorner,
                                      "R1_service",
                                      cfg.routerMedia[0],
                                      cfg.routerRates[0],
                                      cfg.routerDelays[0]);
    const auto r1DownToSrv = wireLink(r1OutCorner, serverJoin, "R1_to_server_v");

    // Branch 2 (2 routers): R2 --[100M Eth]--> R3 / R5, R3 --[20M MW]--> Server
    const auto r2Service = routerLink(r2,
                                      r2Split,
                                      "R2_service",
                                      cfg.routerMedia[1],
                                      cfg.routerRates[1],
                                      cfg.routerDelays[1]);
    const auto r2ToR3Link = wireLink(r2Split, r3, "R2_to_R3");
    const auto r2Down = wireLink(r2Split, r2ToR5Corner, "R2_to_R5_v");
    const auto r2ToR5Link = wireLink(r2ToR5Corner, r5, "R2_to_R5_h");
    const auto r3Service = routerLink(r3,
                                      serverJoin,
                                      "R3_service",
                                      cfg.routerMedia[2],
                                      cfg.routerRates[2],
                                      cfg.routerDelays[2]);

    // Branch 3 (3 routers): R4 --[100M Eth]--> R5 --[20M MW]--> R6 / R3, R6 --[20M MW]--> Server
    const auto r4Service = routerLink(r4,
                                      r5,
                                      "R4_service",
                                      cfg.routerMedia[3],
                                      cfg.routerRates[3],
                                      cfg.routerDelays[3]);
    const auto r5Service = routerLink(r5,
                                      r5Split,
                                      "R5_service",
                                      cfg.routerMedia[4],
                                      cfg.routerRates[4],
                                      cfg.routerDelays[4]);
    const auto r5ToR6Link = wireLink(r5Split, r6, "R5_to_R6");
    const auto r5Up = wireLink(r5Split, r5ToR3Corner, "R5_to_R3_v");
    const auto r5ToR3Link = wireLink(r5ToR3Corner, r3, "R5_to_R3_h");
    const auto r6Service = routerLink(r6,
                                      r6OutCorner,
                                      "R6_service",
                                      cfg.routerMedia[5],
                                      cfg.routerRates[5],
                                      cfg.routerDelays[5]);
    const auto r6UpToSrv = wireLink(r6OutCorner, serverJoin, "R6_to_server_v");

    topo.toServer = wireLink(serverJoin, topo.server, "to_server");

    topo.stageLinks[0] = r1Service;
    topo.stageLinks[1] = r2Service;
    topo.stageLinks[2] = r3Service;
    topo.stageLinks[3] = r4Service;
    topo.stageLinks[4] = r5Service;
    topo.stageLinks[5] = r6Service;

    // ---- Traffic Control: uninstall defaults & install M/M/1 / DropTail / RED ----
    TrafficControlHelper tcClear;
    for (const auto& l : topo.allLinks)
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

    topo.stageQDiscs.resize(kNumRouters);
    for (size_t i = 0; i < kNumRouters; ++i)
    {
        TrafficControlHelper tch;
        if (cfg.queueMode == "mm1")
        {
            tch.SetRootQueueDisc("ns3::FifoQueueDisc",
                                 "MaxSize",
                                 QueueSizeValue(QueueSize(kInfiniteQueueStr)));
        }
        else if (cfg.queueMode == "droptail")
        {
            tch.SetRootQueueDisc("ns3::FifoQueueDisc",
                                 "MaxSize",
                                 QueueSizeValue(QueueSize(cfg.queueSize)));
        }
        else
        {
            tch.SetRootQueueDisc(
                "ns3::RedQueueDisc",
                "MaxSize",
                QueueSizeValue(QueueSize(cfg.queueSize)),
                "MinTh",
                DoubleValue(cfg.redMinTh),
                "MaxTh",
                DoubleValue(cfg.redMaxTh),
                "LInterm",
                DoubleValue(1.0 / cfg.redMaxP),
                "QW",
                DoubleValue(cfg.redQw),
                "MeanPktSize",
                UintegerValue(static_cast<uint32_t>(std::llround(cfg.meanFrameBytes))),
                "LinkBandwidth",
                DataRateValue(DataRate(topo.stageLinks[i].dataRate)),
                "LinkDelay",
                TimeValue(Time(topo.stageLinks[i].delay)),
                "Wait",
                BooleanValue(cfg.redWait),
                "Gentle",
                BooleanValue(cfg.redGentle),
                "UseHardDrop",
                BooleanValue(true));
        }
        QueueDiscContainer qdiscs = tch.Install(topo.stageLinks[i].devices.Get(0));
        topo.stageQDiscs[i] = qdiscs.Get(0);
    }

    // ---- Static DAG routing via 6 Server destination IP aliases -----------
    topo.destinations[0] = Ipv4Address("10.200.0.1"); // PC1 -> R1 -> Server
    topo.destinations[1] = Ipv4Address("10.200.0.2"); // PC1/PC2 -> R2 -> R3 -> Server
    topo.destinations[2] = Ipv4Address("10.200.0.3"); // PC1/PC2 -> R2 -> R5 -> R3 -> Server
    topo.destinations[3] = Ipv4Address("10.200.0.4"); // PC1/PC2 -> R2 -> R5 -> R6 -> Server
    topo.destinations[4] = Ipv4Address("10.200.0.5"); // PC2 -> R4 -> R5 -> R3 -> Server
    topo.destinations[5] = Ipv4Address("10.200.0.6"); // PC2 -> R4 -> R5 -> R6 -> Server

    auto serverIp = topo.server->GetObject<Ipv4>();
    const auto serverIf = serverIp->GetInterfaceForDevice(topo.toServer.devices.Get(1));
    for (auto destination : topo.destinations)
    {
        serverIp->AddAddress(serverIf,
                             Ipv4InterfaceAddress(destination, Ipv4Mask("255.255.255.255")));
    }

    // Path 0: PC1 -> R1 -> Server
    InstallPathRoutes({topo.pc1In, pc1ToR1Link, r1Service, r1DownToSrv, topo.toServer},
                      topo.destinations[0]);

    // Path 1: PC1/PC2 -> R2 -> R3 -> Server
    InstallPathRoutes(
        {topo.pc1In, pc1Down, pc1ToR2Link, r2Service, r2ToR3Link, r3Service, topo.toServer},
        topo.destinations[1]);
    InstallPathRoutes({topo.pc2In, pc2Up, pc2ToR2Link}, topo.destinations[1]);

    // Path 2: PC1/PC2 -> R2 -> R5 -> R3 -> Server
    InstallPathRoutes({topo.pc1In,
                       pc1Down,
                       pc1ToR2Link,
                       r2Service,
                       r2Down,
                       r2ToR5Link,
                       r5Service,
                       r5Up,
                       r5ToR3Link,
                       r3Service,
                       topo.toServer},
                      topo.destinations[2]);
    InstallPathRoutes({topo.pc2In, pc2Up, pc2ToR2Link}, topo.destinations[2]);

    // Path 3: PC1/PC2 -> R2 -> R5 -> R6 -> Server
    InstallPathRoutes({topo.pc1In,
                       pc1Down,
                       pc1ToR2Link,
                       r2Service,
                       r2Down,
                       r2ToR5Link,
                       r5Service,
                       r5ToR6Link,
                       r6Service,
                       r6UpToSrv,
                       topo.toServer},
                      topo.destinations[3]);
    InstallPathRoutes({topo.pc2In, pc2Up, pc2ToR2Link}, topo.destinations[3]);

    // Path 4: PC2 -> R4 -> R5 -> R3 -> Server
    InstallPathRoutes(
        {topo.pc2In, pc2ToR4Link, r4Service, r5Service, r5Up, r5ToR3Link, r3Service, topo.toServer},
        topo.destinations[4]);

    // Path 5: PC2 -> R4 -> R5 -> R6 -> Server
    InstallPathRoutes(
        {topo.pc2In, pc2ToR4Link, r4Service, r5Service, r5ToR6Link, r6Service, r6UpToSrv, topo.toServer},
        topo.destinations[5]);

    return topo;
}
