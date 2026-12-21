#ifndef MULTIPATH_QUEUE_TOPOLOGY_H
#define MULTIPATH_QUEUE_TOPOLOGY_H

#include "sim-config.h"

#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/traffic-control-module.h"

#include <string>
#include <vector>

struct LinkInfo
{
    std::string name;
    std::string type; // ETH / MW / FIBER / TRANSIT
    ns3::Ptr<ns3::Node> a;
    ns3::Ptr<ns3::Node> b;
    ns3::NetDeviceContainer devices;
    ns3::Ipv4InterfaceContainer interfaces;
    std::string dataRate;
    std::string delay;
    double delaySeconds{0.0};
};

struct PlacedNode
{
    ns3::Ptr<ns3::Node> node;
    const char* label;
    double x;
    double y;
    int kind; // 0 queue router, 1 PC, 2 Server, 3 orthogonal corner/junction, 4 drop target, 5 banner
};

struct NetworkTopology
{
    std::vector<PlacedNode> placed;
    ns3::NodeContainer allNodes;
    ns3::NodeContainer sources;
    ns3::Ptr<ns3::Node> pc1;
    ns3::Ptr<ns3::Node> pc2;
    ns3::Ptr<ns3::Node> server;
    ns3::Ptr<ns3::Node> routerNodes[kNumRouters];
    ns3::Ptr<ns3::Node> dropTargets[kNumRouters];
    ns3::Ptr<ns3::Node> bannerNode;

    std::vector<LinkInfo> allLinks;
    LinkInfo pc1In;
    LinkInfo pc2In;
    LinkInfo toServer;
    LinkInfo stageLinks[kNumRouters];
    const char* stageNames[kNumRouters]{"R1", "R2", "R3", "R4", "R5", "R6"};

    std::vector<ns3::Ptr<ns3::QueueDisc>> stageQDiscs;
    ns3::Ipv4Address destinations[6];
};

LinkInfo MakeLink(ns3::Ptr<ns3::Node> a,
                  ns3::Ptr<ns3::Node> b,
                  const std::string& name,
                  const std::string& type,
                  const std::string& dataRate,
                  const std::string& delay,
                  const std::string& devQueueSize,
                  bool enableFlowControl,
                  bool enablePcap);

void InstallPathRoutes(const std::vector<LinkInfo>& path, ns3::Ipv4Address destination);

NetworkTopology BuildTopology(const SimConfig& cfg);

#endif // MULTIPATH_QUEUE_TOPOLOGY_H
