#include "common/api/nat-traversal/JoinWay.h"

#include <winsock2.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/api/nat-traversal/PacketShapes.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

namespace {
enum Kind : uint8_t { K_CODE, K_LISTED, K_PUNCHED, K_NEARBY };

const char* KindName(Kind k) {
    switch (k) {
        case K_CODE: return "the code's address";
        case K_LISTED: return "an address of the host's list";
        case K_PUNCHED: return "the address the host's punches came from";
        default: return "the host in our network";
    }
}

struct Target {
    ENetAddress addr;
    Kind kind;
};
struct Answer {
    ENetAddress addr;
    uint32_t rtt;
    Kind kind;
};

// One join at a time (ENet's intercept takes no user data), touched by the client's network thread alone
struct State {
    crypto::CodeKeys keys;   // the code's (crypto::KeysOfCode): the probes' proofs, the channel
    uint64_t shapeTag = 0;   // what marks the host's packets of each look for us (PacketShapes.h)
    uint8_t salt[12] = {};   // this join's: every probe's nonce is its counter and these, which an answer must carry
    uint32_t hostIp = 0;
    std::vector<Target> targets;
    std::vector<Answer> answers;
    uint8_t stunTx[3][12] = {};
    Endpoint mapped[3];
    int stunSent = 0;
    uint32_t nonce = 0;
    uint64_t sentAt[256] = {};
    ENetAddress here{};  // a 0.3.5 server's answer to the LAN broadcast
    int punchesHeard = 0;  // the host's punches that reached us: its way to us is open
    int shapes[SHAPE_COUNT] = {};  // the host's packets of each look (PacketShapes.h) that reached us
};
State g;

bool Same(const ENetAddress& a, const ENetAddress& b) { return a.host == b.host && a.port == b.port; }
std::string ForLog(const ENetAddress& a) { return Endpoint{a.host, a.port}.ForLog(); }

const Target* TargetAt(const ENetAddress& a) {
    for (const Target& t : g.targets)
        if (Same(t.addr, a)) return &t;
    return nullptr;
}

void AddTarget(const ENetAddress& a, Kind kind) {
    if (a.host && a.port && !TargetAt(a) && g.targets.size() < 32) g.targets.push_back({a, kind});
}

int ENET_CALLBACK Intercept(ENetHost* h, ENetEvent*) {
    const uint8_t* d = h->receivedData;
    size_t n = h->receivedDataLength;
    ENetAddress from = h->receivedAddress;
    constexpr size_t punchLen = sizeof(kPunchMagic) - 1, ackLen = sizeof(kAckMagic) - 1, hereLen = sizeof(kHereMagic) - 1;
    if (n >= punchLen && !memcmp(d, kPunchMagic, punchLen)) {
        // the host opened its NAT towards us: from another port than the code's when its NAT gives each address a port of
        // its own. That one is probed as well.
        if (from.host == g.hostIp) AddTarget(from, K_PUNCHED), ++g.punchesHeard;
        return 1;
    }
    if (int s = ReadShape(d, n, g.shapeTag); s >= 0) {
        ++g.shapes[s];
        return 1;
    }
    if (n == kAckLen && !memcmp(d, kAckMagic, ackLen)) {
        // our nonce back with the code's proof over it: only the code's server makes that
        const uint8_t* nonceBytes = d + ackLen;
        uint32_t nonce;
        memcpy(&nonce, nonceBytes, 4);
        if (memcmp(nonceBytes + 4, g.salt, sizeof(g.salt)) != 0 || nonce > g.nonce || g.nonce - nonce >= 256 ||
            !g.sentAt[nonce & 255] || !crypto::ProofValid(g.keys.probe, 'A', nonceBytes, nonceBytes + crypto::kNonceLen))
            return 1;
        uint32_t rtt = (uint32_t)(NowMs() - g.sentAt[nonce & 255]);
        for (Answer& a : g.answers)
            if (Same(a.addr, from)) {
                a.rtt = std::min(a.rtt, rtt);
                return 1;
            }
        const Target* t = TargetAt(from);
        Kind kind = t ? t->kind : from.host == g.hostIp ? K_PUNCHED : K_NEARBY;
        if (g.answers.size() < 16) g.answers.push_back({from, rtt, kind});
        return 1;
    }
    if (n > hereLen && n < hereLen + 6 && !memcmp(d, kHereMagic, hereLen)) {
        g.here.host = from.host;
        g.here.port = (enet_uint16)atoi(std::string((const char*)d + hereLen, n - hereLen).c_str());
        return 1;
    }
    if (!IsStunPacket(d, n)) return 0;
    for (int i = 0; i < g.stunSent; ++i) {
        Endpoint ep;
        if (!g.mapped[i].Valid() && ParseStunResponse(d, n, g.stunTx[i], ep)) g.mapped[i] = ep;
    }
    return 1;
}

void Probe(ENetHost* client, const ENetAddress& to) {
    constexpr size_t m = sizeof(kProbeMagic) - 1;
    uint8_t p[kProbeLen];
    memcpy(p, kProbeMagic, m);
    uint32_t nonce = ++g.nonce;
    memcpy(p + m, &nonce, 4);
    memcpy(p + m + 4, g.salt, sizeof(g.salt));
    crypto::Proof(g.keys.probe, 'P', p + m, p + m + crypto::kNonceLen);
    g.sentAt[nonce & 255] = NowMs();
    ENetBuffer b{sizeof(p), p};
    enet_socket_send(client->socket, &to, &b, 1);
}

}  // namespace

Way FindWay(ENetHost* client, const Endpoint& code, const crypto::CodeKeys& keys, const std::atomic<bool>& quit,
            const std::wstring& ztDir) {
    Way way;
    g = State{};
    g.keys = keys;
    g.shapeTag = ShapeTagOf(keys);
    crypto::Random(g.salt, sizeof(g.salt));
    g.hostIp = code.ip;
    client->intercept = &Intercept;
    enet_socket_set_option(client->socket, ENET_SOCKOPT_BROADCAST, 1);
    ENetAddress codeAddr{code.ip, code.port};
    way.server = codeAddr;
    AddTarget(codeAddr, K_CODE);
    const std::string topic = keys.topic;
    auto sign = [&keys](const std::string& m) { return crypto::SignMessage(keys.signal, m); };
    // the host's list and relay; at the 4th second without an answer once more, for the host's word that our probes came
    std::shared_ptr<SignalReplies> polled = SignalPollAsync(topic), repoll, heardPoll;
    // TCP to the code's address meanwhile: the way when no answer of the host comes by UDP
    auto tcp = std::make_unique<TcpTunnel>();
    int tcpState = tcp->Begin(code, keys) ? 0 : -1;

    // three STUN servers in turn, then the first probe to the host: on a NAT that steps its ports the host's is the next
    for (const std::string& s : StunServers()) {
        if (g.stunSent == 3 || quit) break;
        size_t colon = s.rfind(':');
        ENetAddress stun{};
        if (enet_address_set_host(&stun, s.substr(0, colon).c_str()) != 0) continue;
        stun.port = (enet_uint16)atoi(s.c_str() + colon + 1);
        uint8_t req[20];
        BuildStunRequest(req, g.stunTx[g.stunSent]);
        ENetBuffer buf{sizeof(req), req};
        enet_socket_send(client->socket, &stun, &buf, 1);
        ++g.stunSent;
    }

    uint64_t start = NowMs(), nextProbe = start, firstAnswer = 0, deadline = start + 3000;
    size_t seen = 0, seenAgain = 0, seenHeard = 0;
    bool published = false, sameNetwork = false, stunKnown = false;
    uint32_t own = LocalIp(), outerIp = 0;
    // The host's ZeroTier node: ours starts when no probe came back in 2 s. A join that works straight never needs it
    // (its answers come within a second), and a node of ours tells ZeroTier's servers of us.
    uint64_t ztHost = 0;
    std::unique_ptr<ZtTunnel> zt;
    auto take = [&](SignalReplies& r, size_t& at) {
        std::lock_guard<std::mutex> lock(r.mutex);
        for (; at < r.messages.size(); ++at) {
            // the code's own messages alone: the signalling servers and whoever else writes there cannot make one
            std::string m;
            if (!crypto::OpenMessage(keys.signal, r.messages[at], m)) continue;
            if (m.rfind("HOST ", 0) == 0) {
                for (const Endpoint& ep : ParseEndpoints(m.substr(5))) AddTarget({ep.ip, ep.port}, K_LISTED);
                if (!way.hostKnown) {
                    // it answers probes: the time its NAT and ours need to open (our message, its punches) is worth waiting
                    way.hostKnown = true;
                    deadline = std::max(deadline, start + 8000);
                    LOGI("The host's list of addresses came: %u to try", (unsigned)g.targets.size());
                }
            } else if (Endpoint ep; m.rfind("RELAY ", 0) == 0 && Endpoint::Parse(m.substr(6), ep)) {
                way.relay = {ep.ip, ep.port};
            } else if (m.rfind("HEARD ", 0) == 0 && Endpoint::Parse(m.substr(6), ep) && outerIp && ep.ip == outerIp) {
                way.heard = true;  // by our outer address alone: a NAT that gives each address its own port
            } else if (uint64_t node; !ztHost && ParseZtMessage(m, node)) {
                ztHost = node;
            }
        }
    };
    while (!quit) {
        uint64_t now = NowMs();
        int stunAnswers = 0;
        for (int i = 0; i < g.stunSent; ++i) stunAnswers += g.mapped[i].Valid();
        if (!published && (stunAnswers == g.stunSent || now - start >= 1200)) {
            published = true;
            bool onePort = false, stepping = false;
            std::vector<Endpoint> ours = OuterAddresses(g.mapped, g.stunSent, onePort, stepping);
            if (ours.empty()) {
                LOGW("Our external address is unknown (no STUN server answered): the host cannot open its NAT for us");
            } else {
                stunKnown = true;
                outerIp = ours[0].ip;
                sameNetwork = ours[0].ip == code.ip;
                way.told = SignalPublishAsync(topic, sign("PUNCH " + ours[0].ToString()));
                if (ours.size() > 1) SignalPublishAsync(topic, sign("PUNCHES " + FormatEndpoints(ours)));
                LOGI("Our external address: %s (%s)", ours[0].ForLog().c_str(),
                     onePort    ? "one port for every address"
                     : stepping ? "a new port for every address, in steps: the next ones go to the host too"
                                : "a new port for every address: a direct way is unlikely");
            }
        }
        take(*polled, seen);
        if (repoll) take(*repoll, seenAgain);
        if (heardPoll) take(*heardPoll, seenHeard);
        // the list could come after our first look (a server started a moment ago)
        if (!way.hostKnown && !repoll && now - start >= 1500) repoll = SignalPollAsync(topic);
        if (way.hostKnown && outerIp && !firstAnswer && !heardPoll && now - start >= 4000) heardPoll = SignalPollAsync(topic);
        if (now >= nextProbe) {
            nextProbe = now + 200;
            for (const Target& t : g.targets) Probe(client, t.addr);
            // the host in our own network, where the router does not loop back to its outer address: a broadcast. A 0.3.5
            // server answers only its discovery message.
            if (sameNetwork || !stunKnown) {
                ENetBuffer disc{sizeof(kDiscoverMagic) - 1, (void*)kDiscoverMagic};
                for (enet_uint16 port : {(enet_uint16)7788, (enet_uint16)code.port}) {
                    ENetAddress all{ENET_HOST_BROADCAST, port}, subnet{own | htonl(0xFF), port};
                    Probe(client, all);
                    enet_socket_send(client->socket, &all, &disc, 1);
                    if (own) {
                        Probe(client, subnet);
                        enet_socket_send(client->socket, &subnet, &disc, 1);
                    }
                }
            }
        }
        if (tcpState == 0) tcpState = tcp->Poll();
        if (!g.answers.empty() && !firstAnswer) firstAnswer = now;
        if (ztHost && !zt && !firstAnswer && now - start >= 2000 && !ztDir.empty()) {
            zt = std::make_unique<ZtTunnel>();
            zt->Begin(ztDir, keys, ztHost);  // one that failed says so in its Poll()
            LOGI("The host has a ZeroTier node (%s): ours starts beside the probes", ZtForLog(ztHost).c_str());
        }
        int ztState = zt ? zt->Poll() : -1;  // -1 too: the host has no node (an older version), or none came yet
        if (firstAnswer && now - firstAnswer >= 250) break;       // the ones that answer soon after the first: the fastest
        if (g.here.host && !firstAnswer && !way.hostKnown) break;  // a 0.3.5 server in our network
        // no UDP answer: TCP's own is waited for (6 s at most), then ZeroTier's (20 s at most), the last way left
        if (now >= deadline && (firstAnswer || tcpState == 1 || (tcpState < 0 && ztState != 0))) break;
        ENetEvent ev;
        enet_host_service(client, &ev, 10);
    }

    if (!g.answers.empty()) {
        const Answer* best = &g.answers[0];
        for (const Answer& a : g.answers)
            if (a.rtt < best->rtt) best = &a;
        way.server = best->addr;
        way.verified = true;
        LOGI("The way to the host: %s, %s, %u ms (%u answered)", ForLog(best->addr).c_str(), KindName(best->kind), best->rtt,
             (unsigned)g.answers.size());
    } else if (g.here.host) {
        way.server = g.here;
        LOGI("The host found in the local network: %s", ForLog(g.here).c_str());
    } else if (!quit) {
        LOGI("No probe came back in %u ms: %s", (unsigned)(NowMs() - start),
             way.heard       ? "the host says our probes came, so it is its packets that do not reach us"
             : way.hostKnown ? "the host answers probes, so its NAT and ours did not open to each other"
                             : "no list of the host's addresses was found (an older version, or no signalling server answered)");
    }
    // which way is shut, for a failed join's log (07.12): the host's punches reach us when its way to us is open
    if (!quit && !way.verified)
        LOGI("The host's punches heard here: %d; its packets by look: plain %d, STUN %d, random %d; probes sent: %u to %u addresses",
             g.punchesHeard, g.shapes[SHAPE_PLAIN], g.shapes[SHAPE_STUN], g.shapes[SHAPE_RANDOM], g.nonce, (unsigned)g.targets.size());
    // a look that came while the plain ones did not: something on the way reads what is inside the packets (08.12.2026)
    for (int s = SHAPE_STUN; s < SHAPE_COUNT && !quit && !way.verified; ++s)
        if (g.shapes[s] && !g.shapes[SHAPE_PLAIN])
            LOGW("The host's %s packets reach us, its plain ones do not: the way reads what is in them", ShapeName(s));
    if (!quit && !way.verified && tcpState == 1) LOGI("The host took us over TCP at %s: the game goes that way", code.ForLog().c_str());
    if (!quit && !way.verified && tcpState < 0) LOGI("TCP to %s: %s", code.ForLog().c_str(), tcp->Why().c_str());
    way.ztTried = zt != nullptr;
    if (zt && !quit && !way.verified && tcpState != 1) {
        int ztState = zt->Poll();
        if (ztState == 1) LOGI("The host took us through ZeroTier, %u ms there and back: the game goes that way", zt->Rtt());
        else LOGI("ZeroTier: %s", ztState < 0 ? zt->Why() : "no answer yet");
    }
    if (way.relay.host) LOGI("The host has a relay: %s", ForLog(way.relay).c_str());
    if (tcpState >= 0 && !quit) way.tcp = std::move(tcp);
    if (zt && zt->Poll() >= 0 && !quit) way.zt = std::move(zt);
    return way;
}

}  // namespace coop::nat
