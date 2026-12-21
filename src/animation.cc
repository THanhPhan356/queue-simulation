#include "animation.h"
#include "traffic.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

using namespace ns3;

namespace
{
constexpr uint32_t kMaxVisualDrops = 4000;
constexpr double kMinDropVisualGapSec = 0.0;
}

std::string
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

std::string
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

void
AnimRecorder::LinkHook::OnPhyTxBegin(Ptr<const Packet> p)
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

void
AnimRecorder::LinkHook::OnPhyRxEnd(Ptr<const Packet> p)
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

void
AnimRecorder::LinkHook::RecordQueueDrop(Ptr<const Packet> p, const char* reason)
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

void
AnimRecorder::LinkHook::OnMacTxDrop(Ptr<const Packet> p)
{
    RecordQueueDrop(p, nullptr);
}

void
AnimRecorder::LinkHook::OnQueueDiscDropBeforeEnqueue(Ptr<const QueueDiscItem> item,
                                                     const char* reason)
{
    RecordQueueDrop(item ? item->GetPacket() : nullptr, reason);
}

uint32_t
AnimRecorder::LinkHook::CurrentQueuePackets() const
{
    uint32_t q = devQueue ? devQueue->GetNPackets() : 0;
    if (rootQDisc)
    {
        q += rootQDisc->GetNPackets();
    }
    return q;
}

void
AnimRecorder::Attach(const std::vector<LinkInfo>& links,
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

void
AnimRecorder::SampleNow()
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

void
DropVisualHook::OnDrop(Ptr<const QueueDiscItem>, const char* reason)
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

void
NetAnimSession::Setup(const SimConfig& cfg, const NetworkTopology& topo, AnimRecorder& recorder)
{
    m_cfg = &cfg;
    m_topo = &topo;
    m_recorder = &recorder;

    if (!cfg.animation)
    {
        return;
    }

    std::string modeBanner;
    if (cfg.queueMode == "mm1")
    {
        modeBanner = "CHE DO 1: M/M/1 (Bo dem vo han K=inf | Khong nghen, Khong mat goi)";
    }
    else if (cfg.queueMode == "droptail")
    {
        modeBanner = "CHE DO 2: DROPTAIL (Bo dem K=" + std::to_string(cfg.queueCap) +
                     " goi | Chi rot goi khi hang doi day " + std::to_string(cfg.queueCap) + "/" +
                     std::to_string(cfg.queueCap) + ")";
    }
    else
    {
        modeBanner = "CHE DO 3: RED (K=" + std::to_string(cfg.queueCap) +
                     ", min_th=" + std::to_string(static_cast<int>(cfg.redMinTh)) +
                     ", max_th=" + std::to_string(static_cast<int>(cfg.redMaxTh)) +
                     " | Huy som RED DROP truoc khi day dem)";
    }

    if (cfg.queueMode != "mm1")
    {
        m_dropVisualHooks.reserve(kNumRouters);
        for (size_t i = 0; i < kNumRouters; ++i)
        {
            auto h = std::make_unique<DropVisualHook>();
            h->routerIdx = i;
            h->fromId = topo.routerNodes[i]->GetId();
            h->toId = topo.dropTargets[i]->GetId();
            h->winStart = cfg.effAnimStart;
            h->winStop = cfg.effAnimStop;
            h->out = &m_visualDrops;
            h->lastSec = &m_lastVisualDropSec[i];
            topo.stageQDiscs[i]->TraceConnectWithoutContext(
                "DropBeforeEnqueue",
                MakeCallback(&DropVisualHook::OnDrop, h.get()));
            m_dropVisualHooks.push_back(std::move(h));
        }
    }

    const double S = 35.0 * cfg.layoutScale;
    for (const PlacedNode& p : topo.placed)
    {
        AnimationInterface::SetConstantPosition(p.node, p.x * S, p.y * S);
    }

    m_anim = std::make_unique<AnimationInterface>(cfg.effectiveXmlFile);
    m_anim->SetMaxPktsPerTraceFile(500000);
    m_anim->EnablePacketMetadata(false);
    m_anim->EnableIpv4RouteTracking("multipath-routes.xml",
                                    Seconds(0),
                                    Seconds(cfg.duration),
                                    Seconds(5));

    const std::string queueIcon = FindIcon("queue.png");
    const std::string queueWarnIcon = FindIcon("queue-warn.png");
    const std::string queueDropIcon = FindIcon("queue-drop.png");
    const std::string pcIcon = FindIcon("pc.png");
    const std::string serverIcon = FindIcon("server.png");
    m_haveIcons = !queueIcon.empty() && !pcIcon.empty() && !serverIcon.empty();
    m_haveStatusIcons = m_haveIcons && !queueWarnIcon.empty() && !queueDropIcon.empty();
    uint32_t pcRes = 0;
    uint32_t serverRes = 0;
    if (m_haveIcons)
    {
        m_queueRes = m_anim->AddResource(queueIcon);
        pcRes = m_anim->AddResource(pcIcon);
        serverRes = m_anim->AddResource(serverIcon);
        if (m_haveStatusIcons)
        {
            m_queueWarnRes = m_anim->AddResource(queueWarnIcon);
            m_queueDropRes = m_anim->AddResource(queueDropIcon);
        }
    }

    for (const PlacedNode& p : topo.placed)
    {
        if (p.kind == 5)
        {
            // Top-center mode banner
            m_anim->UpdateNodeDescription(p.node, modeBanner);
            m_anim->UpdateNodeSize(p.node, 0.1, 0.1);
            m_anim->UpdateNodeColor(p.node, 255, 255, 255);
            continue;
        }
        m_anim->UpdateNodeDescription(p.node, p.label);
        if (p.kind == 4)
        {
            // Invisible drop target on white canvas
            m_anim->UpdateNodeSize(p.node, 0.1, 0.1);
            m_anim->UpdateNodeColor(p.node, 255, 255, 255);
            continue;
        }
        if (p.kind == 3)
        {
            m_anim->UpdateNodeSize(p.node, 3, 3);
            m_anim->UpdateNodeColor(p.node, 100, 116, 139);
            continue;
        }
        if (m_haveIcons)
        {
            m_anim->UpdateNodeImage(
                p.node->GetId(),
                p.kind == 0 ? m_queueRes : (p.kind == 1 ? pcRes : serverRes));
            if (p.kind == 0)
            {
                m_anim->UpdateNodeSize(p.node, 84 * cfg.nodeScale, 34 * cfg.nodeScale);
            }
            else
            {
                m_anim->UpdateNodeSize(p.node, 52 * cfg.nodeScale, 52 * cfg.nodeScale);
            }
        }
        else
        {
            m_anim->UpdateNodeSize(p.node, 22 * cfg.nodeScale, 22 * cfg.nodeScale);
            if (p.kind == 0)
            {
                m_anim->UpdateNodeColor(p.node, 0, 100, 255);
            }
            else if (p.kind == 1)
            {
                m_anim->UpdateNodeColor(p.node, 0, 200, 0);
            }
            else
            {
                m_anim->UpdateNodeColor(p.node, 200, 0, 0);
            }
        }
    }

    for (const LinkInfo& l : topo.allLinks)
    {
        std::string label;
        if (l.name.find("_service") != std::string::npos)
        {
            std::ostringstream desc;
            desc << l.dataRate << " " << l.type;
            if (cfg.queueMode == "mm1")
            {
                desc << " [M/M/1]";
            }
            else if (cfg.queueMode == "droptail")
            {
                desc << " [DT " << cfg.queueSize << "]";
            }
            else
            {
                desc << " [RED " << static_cast<int>(cfg.redMinTh) << "/"
                     << static_cast<int>(cfg.redMaxTh) << "/" << cfg.queueSize << "]";
            }
            label = desc.str();
        }
        else if (l.name == "pc1_input" || l.name == "pc2_input")
        {
            label = l.dataRate + " ETH";
        }
        m_anim->UpdateLinkDescription(l.a, l.b, label);
    }

    m_qCounterId = m_anim->AddNodeCounter("QueuePackets", AnimationInterface::UINT32_COUNTER);
    m_dCounterId = m_anim->AddNodeCounter("DroppedPackets", AnimationInterface::UINT32_COUNTER);

    // Keep t=0 open so initial icons/sizes/links are written, then gate packet trace to
    // [effAnimStart, effAnimStop] so NetAnim opens straight into steady-state traffic & drops.
    Simulator::Schedule(Seconds(0.001), &NetAnimSession::ApplyAnimWindow, this);
    Simulator::Schedule(Seconds(cfg.effAnimStart), &NetAnimSession::UpdateStats, this);
}

void
NetAnimSession::ApplyAnimWindow()
{
    if (m_anim && m_cfg)
    {
        m_anim->SetStartTime(Seconds(m_cfg->effAnimStart));
        m_anim->SetStopTime(Seconds(m_cfg->effAnimStop));
    }
}

void
NetAnimSession::UpdateStats()
{
    if (!m_anim || !m_cfg || !m_topo || !m_recorder)
    {
        return;
    }

    for (const PlacedNode& p : m_topo->placed)
    {
        if (p.kind == 4 || p.kind == 5)
        {
            continue;
        }
        uint32_t qDiscLen = 0;
        uint64_t dropSum = 0;
        for (size_t i = 0; i < m_topo->allLinks.size(); ++i)
        {
            if (m_topo->allLinks[i].a == p.node)
            {
                if (m_recorder->hooks[i]->rootQDisc)
                {
                    qDiscLen += m_recorder->hooks[i]->rootQDisc->GetNPackets();
                }
                dropSum += m_recorder->hooks[i]->qDropPkts;
            }
        }
        const uint32_t nid = p.node->GetId();
        m_anim->UpdateNodeCounter(m_qCounterId, nid, static_cast<double>(qDiscLen));
        m_anim->UpdateNodeCounter(m_dCounterId, nid, static_cast<double>(dropSum));

        if (p.kind == 0)
        {
            const bool recentDrop = (dropSum > m_prevDropCounts[nid]);
            m_prevDropCounts[nid] = dropSum;

            int state = 0; // 0 = blue (normal), 1 = orange (warn), 2 = red (drop/full)
            if (m_cfg->queueMode == "mm1")
            {
                // M/M/1 infinite buffer: never overflows or triggers drop warnings
                state = 0;
            }
            else if (m_cfg->queueMode == "droptail")
            {
                // DropTail: only warns near K and turns red when full (Q == K) or dropping
                if (recentDrop || qDiscLen >= m_cfg->queueCap)
                {
                    state = 2;
                }
                else if (qDiscLen + 2 >= m_cfg->queueCap)
                {
                    state = 1;
                }
            }
            else
            {
                // RED: warns at min_th and turns red at max_th or on early drop
                if (recentDrop || qDiscLen >= static_cast<uint32_t>(m_cfg->redMaxTh))
                {
                    state = 2;
                }
                else if (qDiscLen >= static_cast<uint32_t>(m_cfg->redMinTh))
                {
                    state = 1;
                }
            }

            if (m_prevIconState.find(nid) == m_prevIconState.end() ||
                m_prevIconState[nid] != state)
            {
                m_prevIconState[nid] = state;
                if (m_haveStatusIcons)
                {
                    m_anim->UpdateNodeImage(
                        nid,
                        state == 2 ? m_queueDropRes
                                   : (state == 1 ? m_queueWarnRes : m_queueRes));
                }
                else if (!m_haveIcons)
                {
                    if (state == 2)
                    {
                        m_anim->UpdateNodeColor(p.node, 239, 68, 68);
                    }
                    else if (state == 1)
                    {
                        m_anim->UpdateNodeColor(p.node, 245, 158, 11);
                    }
                    else
                    {
                        m_anim->UpdateNodeColor(p.node, 0, 100, 255);
                    }
                }
            }

            // Mode-specific live router label
            std::ostringstream liveDesc;
            liveDesc << p.label;
            if (m_cfg->queueMode == "mm1")
            {
                if (qDiscLen > 0)
                {
                    liveDesc << " [Q:" << qDiscLen << "]";
                }
            }
            else if (m_cfg->queueMode == "droptail")
            {
                if (dropSum > 0)
                {
                    liveDesc << " [Q:" << qDiscLen << "/" << m_cfg->queueCap
                             << " | Drop:" << dropSum << "]";
                }
                else if (qDiscLen > 0)
                {
                    liveDesc << " [Q:" << qDiscLen << "/" << m_cfg->queueCap << "]";
                }
            }
            else
            {
                if (dropSum > 0)
                {
                    liveDesc << " [Q:" << qDiscLen << "/" << m_cfg->queueCap
                             << " | RED Drop:" << dropSum << "]";
                }
                else if (qDiscLen > 0)
                {
                    liveDesc << " [Q:" << qDiscLen << "/" << m_cfg->queueCap << "]";
                }
            }
            const std::string descStr = liveDesc.str();
            if (m_prevDesc[nid] != descStr)
            {
                m_prevDesc[nid] = descStr;
                m_anim->UpdateNodeDescription(p.node, descStr);
            }
        }
    }

    if (Simulator::Now().GetSeconds() + 0.01 <= m_cfg->effAnimStop + 1e-9)
    {
        m_updateEvent = Simulator::Schedule(Seconds(0.01), &NetAnimSession::UpdateStats, this);
    }
}

void
NetAnimSession::FinalizeAndInjectDrops(const SimConfig& cfg)
{
    m_anim.reset();

    // Inject mode-specific visual dropped-packet events (red X envelopes falling below routers)
    // and trim leading normal packets before the first active drop burst so drops appear right away.
    if (cfg.animation && !m_visualDrops.empty())
    {
        double burstStart = m_visualDrops.front().tSec;
        for (size_t i = 0; i < m_visualDrops.size(); ++i)
        {
            size_t countIn15Ms = 0;
            for (size_t j = i;
                 j < m_visualDrops.size() && m_visualDrops[j].tSec <= m_visualDrops[i].tSec + 0.015;
                 ++j)
            {
                ++countIn15Ms;
            }
            if (countIn15Ms >= 4)
            {
                burstStart = m_visualDrops[i].tSec;
                break;
            }
        }
        const double leadInSec = (cfg.queueMode == "droptail") ? 0.0015 : 0.0006;
        const double trimStart = std::max(cfg.effAnimStart, burstStart - leadInSec);
        const std::string dropMeta = (cfg.queueMode == "red") ? "DROP:RED" : "DROP:DT";

        std::ifstream xmlIn(cfg.effectiveXmlFile, std::ios::in | std::ios::binary);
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
                for (const auto& ev : m_visualDrops)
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

        std::ofstream xmlOut(cfg.effectiveXmlFile,
                             std::ios::out | std::ios::binary | std::ios::trunc);
        xmlOut << filtered.str();
        xmlOut.close();
        std::cout << "Injected " << injectedDrops << " visual [" << dropMeta
                  << "] animations into " << cfg.effectiveXmlFile << " (burst starts at t="
                  << std::fixed << std::setprecision(4) << burstStart << "s)\n";
    }
}

void
WriteWebAnimTrace(const SimConfig& cfg,
                  const NetworkTopology& topo,
                  AnimRecorder& recorder,
                  const std::vector<SourceSummaryRow>& summaryRows)
{
    std::sort(recorder.events.begin(),
              recorder.events.end(),
              [](const AnimRecorder::PacketEvent& a, const AnimRecorder::PacketEvent& b) {
                  return a.tMs < b.tMs;
              });

    std::unordered_map<uint32_t, size_t> nodeIdToPlacedIdx;
    for (size_t i = 0; i < topo.placed.size(); ++i)
    {
        nodeIdToPlacedIdx[topo.placed[i].node->GetId()] = i;
    }

    std::ostringstream js;
    js << std::fixed << std::setprecision(4);
    js << "{\n";
    js << "  \"meta\": {"
       << "\"topology\": \"open-jackson-6router-3branch-1-2-3\", "
       << "\"queueMode\": \"" << JsonEscape(cfg.queueMode) << "\", "
       << "\"queueSize\": \"" << JsonEscape(cfg.queueSize) << "\", "
       << "\"queueCap\": " << (cfg.queueMode == "mm1" ? 0u : cfg.queueCap) << ", "
       << "\"redMinTh\": " << cfg.redMinTh << ", "
       << "\"redMaxTh\": " << cfg.redMaxTh << ", "
       << "\"redMaxP\": " << cfg.redMaxP << ", "
       << "\"redQw\": " << cfg.redQw << ", "
       << "\"gammaTotalPps\": " << cfg.gammaTotal << ", "
       << "\"gamma1Pps\": " << cfg.gamma1 << ", "
       << "\"gamma2Pps\": " << cfg.gamma2 << ", "
       << "\"meanPacketSize\": " << cfg.meanPacketSize << ", "
       << "\"headerBytes\": " << kHeaderBytes << ", "
       << "\"duration\": " << cfg.duration << ", "
       << "\"animWindowStart\": " << recorder.winStartSec << ", "
       << "\"animWindowEnd\": " << recorder.winEndSec << ", "
       << "\"animSampleMs\": " << recorder.sampleMs << "},\n";

    js << "  \"nodes\": [\n";
    for (size_t i = 0; i < topo.placed.size(); ++i)
    {
        js << "    {\"id\": " << i << ", \"ns3Id\": " << topo.placed[i].node->GetId()
           << ", \"name\": \"" << JsonEscape(topo.placed[i].label) << "\", \"x\": "
           << topo.placed[i].x << ", \"y\": " << topo.placed[i].y
           << ", \"kind\": " << topo.placed[i].kind << "}"
           << (i + 1 < topo.placed.size() ? "," : "") << "\n";
    }
    js << "  ],\n";

    js << "  \"links\": [\n";
    for (size_t i = 0; i < topo.allLinks.size(); ++i)
    {
        const LinkInfo& l = topo.allLinks[i];
        const size_t fromIdx = nodeIdToPlacedIdx[l.a->GetId()];
        const size_t toIdx = nodeIdToPlacedIdx[l.b->GetId()];
        js << "    {\"id\": " << i << ", \"name\": \"" << JsonEscape(l.name) << "\", "
           << "\"from\": " << fromIdx << ", \"to\": " << toIdx << ", "
           << "\"type\": \"" << JsonEscape(l.type) << "\", "
           << "\"dataRate\": \"" << JsonEscape(l.dataRate) << "\", "
           << "\"rateBps\": " << std::setprecision(1) << recorder.hooks[i]->rateBps
           << std::setprecision(4) << ", "
           << "\"delayMs\": " << (l.delaySeconds * 1000.0) << "}"
           << (i + 1 < topo.allLinks.size() ? "," : "") << "\n";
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
        js << "], [" << s.brTx[0] << "," << s.brTx[1] << "," << s.brTx[2] << "], [" << s.brRx[0]
           << "," << s.brRx[1] << "," << s.brRx[2] << "], [" << std::setprecision(3) << s.brMbps[0]
           << "," << s.brMbps[1] << "," << s.brMbps[2] << "]]"
           << (sIdx + 1 < recorder.snapshots.size() ? "," : "") << "\n";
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
