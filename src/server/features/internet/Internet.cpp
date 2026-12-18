#include "features/internet/Internet.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>

#include "common/api/nat-traversal/PacketShapes.h"
#include "common/api/nat-traversal/TracePath.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::server {

namespace {
Internet* g_self = nullptr;
}

void Internet::Start(ENetHost* host, uint16_t port, const std::string& turnSpec, const std::wstring& ztDir) {
    m_host = host;
    m_port = port;
    m_turnEnabled = !turnSpec.empty();
    if (m_turnEnabled) m_turn.Start(turnSpec, port);
    g_self = this;
    host->intercept = &Internet::Intercept;
    if (!m_gate.Start(port, &m_keys)) LOGW("TCP: порт %u занят другой программой. Друзьям, до которых не доходит UDP, путь закрыт", port);
    if (!m_zt.Start(port, &m_keys, ztDir)) LOGW("ZeroTier: нет сокета для узла. Друзьям, до которых не доходят наши пакеты, путь закрыт");
    m_quit = false;
    m_thread = std::thread(&Internet::Worker, this);
}

void Internet::Stop() {
    m_quit = true;
    m_signal.Stop();
    m_turn.Stop();
    m_gate.Stop();
    m_zt.Stop();
    if (m_thread.joinable()) m_thread.join();
    if (m_upnp.ok) {
        nat::UpnpUnmapPort(m_upnp, m_port);
        if (m_upnpTcp) nat::UpnpUnmapPort(m_upnp, m_port, "TCP");
        m_upnp.ok = m_upnpTcp = false;
    }
    if (m_host) m_host->intercept = nullptr;
    m_host = nullptr;  // destroyed by the server right after: the destructor's Stop() wrote into it again
    g_self = nullptr;
}

bool Internet::AuthKey(uint8_t out[crypto::kKeyLen]) const {
    crypto::CodeKeys keys;
    if (!m_keys.Get(keys)) return false;
    memcpy(out, keys.auth, crypto::kKeyLen);
    return true;
}

std::string Internet::Code() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_code;
}

bool Internet::TakeNewCode(std::string& code) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_codeNew) return false;
    m_codeNew = false;
    code = m_code;
    return true;
}

// STUN answers and punch packets arrive on the game port: they never reach ENet's protocol code
int ENET_CALLBACK Internet::Intercept(ENetHost* host, ENetEvent*) {
    Internet* self = g_self;
    const uint8_t* data = host->receivedData;
    size_t len = host->receivedDataLength;
    if (!self) return 0;
    if (len >= sizeof(nat::kPunchMagic) - 1 && !memcmp(data, nat::kPunchMagic, sizeof(nat::kPunchMagic) - 1)) return 1;
    // a joiner's probe of a way to us: the answer goes back where it came from, with the probe's nonce and our proof
    // over it. Only a probe with the code's proof gets one, so nobody learns of the server without the code.
    constexpr size_t probeMagic = sizeof(nat::kProbeMagic) - 1;
    if (len == nat::kProbeLen && !memcmp(data, nat::kProbeMagic, probeMagic)) {
        const uint8_t* nonce = data + probeMagic;
        crypto::CodeKeys keys;
        bool ours = self->m_keys.Get(keys) && crypto::ProofValid(keys.probe, 'P', nonce, nonce + crypto::kNonceLen);
        {
            // the first probe of each address: which of a joiner's ways reach us at all (07.12: none came by the internet)
            std::lock_guard<std::mutex> lock(self->m_mutex);
            uint64_t key = (uint64_t)host->receivedAddress.host << 16 | host->receivedAddress.port;
            if (self->m_probedFrom.size() < 32 &&
                std::find(self->m_probedFrom.begin(), self->m_probedFrom.end(), key) == self->m_probedFrom.end()) {
                self->m_probedFrom.push_back(key);
                nat::Endpoint from{host->receivedAddress.host, host->receivedAddress.port};
                LOGI("Probe from %s: %s", from.ForLog().c_str(), ours ? "answered" : "without our code's proof (an old code or version), not answered");
                if (ours && nat::IsPublicIp(from.ip) && self->m_shaping.size() < 8) {
                    self->m_heard.push_back(from);  // the worker tells and traces
                    self->m_shaping.push_back({host->receivedAddress, NowMs() + 10000, 0, 0});
                }
            }
        }
        if (ours) {
            uint8_t ack[nat::kAckLen];
            constexpr size_t ackMagic = sizeof(nat::kAckMagic) - 1;
            memcpy(ack, nat::kAckMagic, ackMagic);
            memcpy(ack + ackMagic, nonce, crypto::kNonceLen);
            crypto::Proof(keys.probe, 'A', nonce, ack + ackMagic + crypto::kNonceLen);
            ENetBuffer buf{sizeof(ack), ack};
            enet_socket_send(host->socket, &host->receivedAddress, &buf, 1);
        }
        return 1;
    }
    if (len == sizeof(nat::kDiscoverMagic) - 1 && !memcmp(data, nat::kDiscoverMagic, len)) {
        std::string reply = nat::kHereMagic + std::to_string(self->m_port);
        ENetBuffer buf{reply.size(), (void*)reply.data()};
        enet_socket_send(host->socket, &host->receivedAddress, &buf, 1);
        return 1;
    }
    if (!nat::IsStunPacket(data, len)) return 0;
    std::lock_guard<std::mutex> lock(self->m_mutex);
    nat::Endpoint mapped;
    if (self->m_stunWaiting && nat::ParseStunResponse(data, len, self->m_txid, mapped)) {
        self->m_mapped = mapped;
        self->m_stunWaiting = false;
    }
    return 1;
}

void Internet::Worker() {
    // 1. the router forwards the port (works for most home routers; useless behind carrier NAT)
    m_upnp = nat::UpnpMapPort(m_port, "SA:COOP server");
    if (m_upnp.ok) LOGI("UPnP: порт %u проброшен. Внешний адрес роутера: %s", m_port, nat::IpForLog(m_upnp.externalIp).c_str());
    else LOGI("UPnP недоступен (%s). Будем пробивать NAT", m_upnp.error.c_str());
    // the same port over TCP (TcpGate): the way for a friend whom no UDP answer of ours reaches
    if (m_upnp.ok) {
        m_upnpTcp = nat::UpnpMapAlso(m_upnp, m_port, "TCP", "SA:COOP server");
        LOGI("UPnP: TCP %u %s", m_port, m_upnpTcp ? "проброшен тоже" : "роутер не пробросил");
    }

    // 2. the address the internet sees for our socket. Each STUN server in turn till one answers (the code waits for it),
    //    then two more for the list below
    auto askStun = [this](const ENetAddress& addr) {
        uint8_t req[20];
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            nat::BuildStunRequest(req, m_txid);
            m_stunWaiting = true;
        }
        ENetBuffer buf{sizeof(req), req};
        enet_socket_send(m_host->socket, &addr, &buf, 1);
    };
    // asks the next STUN server of the list (`next`): what it saw, invalid when it did not answer in 2 s
    size_t next = 0;
    auto askNext = [&](ENetAddress& asked) {
        while (next < nat::StunServers().size() && !m_quit) {
            const std::string& server = nat::StunServers()[next++];
            size_t colon = server.rfind(':');
            if (enet_address_set_host(&asked, server.substr(0, colon).c_str()) != 0) continue;
            asked.port = (enet_uint16)atoi(server.c_str() + colon + 1);
            askStun(asked);
            for (int i = 0; i < 20 && !m_quit; ++i) {
                Sleep(100);
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_stunWaiting) break;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            bool answered = !m_stunWaiting;
            m_stunWaiting = false;
            return answered ? m_mapped : nat::Endpoint{};
        }
        return nat::Endpoint{};
    };
    ENetAddress stunAddr{};  // the server that answered first: the keepalive goes to it
    nat::Endpoint seenBy[3];
    int asked = 0;
    while (next < nat::StunServers().size() && !m_quit) {
        ENetAddress addr{};
        nat::Endpoint m = askNext(addr);
        if (m.Valid()) {
            stunAddr = addr;
            seenBy[asked++] = m;
            break;
        }
    }
    if (m_quit) return;

    nat::Endpoint ep, upnpEp, seen = seenBy[0];
    bool forwarded = m_upnp.ok && nat::Endpoint::Parse(m_upnp.externalIp + ":" + std::to_string(m_port), upnpEp) &&
                     !nat::IsPrivateIp(upnpEp.ip);
    // The router's own "external" address counts only when the internet sees us under it too: behind a provider's
    // network whose inner addresses look public (DS-Lite, a carrier NAT on borrowed ranges) the code led nowhere.
    // Then the address STUN saw goes into the code, and the way in is punched.
    if (forwarded && seen.Valid() && seen.ip != upnpEp.ip) {
        LOGI("UPnP: адрес роутера %s не тот, под которым нас видит интернет (%s). В код идёт второй", upnpEp.ForLog().c_str(),
             seen.ForLog().c_str());
        forwarded = false;
    }
    ep = forwarded ? upnpEp : seen;  // forwarded: directly reachable
    // the relay address goes to the signalling channel (or into the code when nothing else works)
    nat::Endpoint relay;
    for (int i = 0; i < 150 && m_turnEnabled && !m_quit && !(relay = m_turn.Relayed()).Valid(); ++i) Sleep(100);
    if (!ep.Valid()) ep = relay;
    if (!ep.Valid()) {
        LOGW("Внешний адрес не определён (нет интернета?). Подключиться можно только по локальной сети или по IP");
        return;
    }
    // the code's secret names the signalling channel (NatTraversal.h): 48 bits of the system's generator
    std::random_device rd;
    uint64_t secret = (((uint64_t)rd() << 32) | rd()) & 0xFFFFFFFFFFFFull;
    std::string code = nat::MakeInviteCode(ep, secret);
    // its keys (crypto::KeysOfCode, ~80 ms) before anybody can have the code: its first probe is answered
    const crypto::CodeKeys keys = crypto::KeysOfCode(ep.ip, ep.port, secret);
    m_keys.Set(keys);
    m_shapeTag = nat::ShapeTagOf(keys);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_code = code;
        m_codeNew = true;
    }
    // The log is what players post when something fails: no code in it (it holds the address and the channel), the
    // address without its last two numbers. A server run by hand shows the code in its window and in invite.txt.
    LOGI("Код приглашения готов (внешний адрес %s)", ep.ForLog().c_str());
    std::printf("Код приглашения: %s\n", code.c_str());
    std::fflush(stdout);

    // 3. joiners behind NAT announce their endpoint; we answer with packets that open our NAT for them. They probe every
    //    address of ours they know, and the ones besides the code's are on the channel: our LAN and VPN adapters (a friend
    //    in the same flat, in the same Radmin VPN or ZeroTier network) and the router's outer address when it is inside a
    //    carrier's network (a friend of the same provider). Every signalling server carries it all, so one blocked
    //    server (ntfy.sh in #129) does not cut the way.
    if (m_quit) return;  // stopped meanwhile: no channel's thread started behind Stop()'s back
    // The channel's name and its signatures are the code's keys': the signalling servers see the name and not the
    // secret, and a message nobody with the code signed is dropped (protocol 68)
    const std::string topic = keys.topic;
    auto sign = [&keys](const std::string& m) { return crypto::SignMessage(keys.signal, m); };
    m_signal.Start(topic, [this, keys](const std::string& msg) {
        if (std::string text; crypto::OpenMessage(keys.signal, msg, text)) QueuePunch(text);
    });
    // Where else the internet sees our socket: two more STUN servers. A router that gives our packets another port than
    // the forwarded one answers a joiner from there, and the joiner's NAT keeps out what comes from a port it never sent
    // to (07.12.2026: every probe of a friend came to the forwarded port and was answered, and no answer came back, nor a
    // punch of ours). Those ports go to the list first: the joiner probes them too, which lets our answers in.
    while (asked < 3 && seen.Valid() && next < nat::StunServers().size() && !m_quit) {
        ENetAddress addr{};
        seenBy[asked++] = askNext(addr);
    }
    bool onePort = false, stepping = false;
    std::vector<nat::Endpoint> own;
    for (const nat::Endpoint& o : nat::OuterAddresses(seenBy, asked, onePort, stepping))
        if (o.ip != ep.ip || o.port != ep.port) own.push_back(o);
    if (seen.Valid()) {
        std::string ports;
        int answered = 0;
        for (int i = 0; i < asked; ++i) {
            answered += seenBy[i].Valid();
            ports += (i ? ", " : "") + (!seenBy[i].Valid() ? std::string("-") : seenBy[i].ip == seen.ip ? std::to_string(seenBy[i].port) : seenBy[i].ForLog());
        }
        LOGI("STUN sees our socket at %s, ports %s: %s%s", nat::IpForLog(seen.ip).c_str(), ports.c_str(),
             answered < 2 ? "one server answered, "
             : !onePort   ? (stepping ? "a new port for every address, in steps, " : "a new port for every address, ")
                          : "one port for every address, ",
             seen.ip == ep.ip && seen.port == ep.port ? "the code's"
             : seen.port == m_port                    ? "the game port's own"
                                                      : "not the code's port: our answers go from there, joiners probe it too");
    }
    for (uint32_t ip : nat::LocalAddresses())
        if (ip != ep.ip) own.push_back({ip, m_port});
    if (nat::Endpoint inner; m_upnp.ok && nat::Endpoint::Parse(m_upnp.externalIp + ":" + std::to_string(m_port), inner) &&
                             nat::IsPrivateIp(inner.ip) && inner.ip != ep.ip &&
                             std::none_of(own.begin(), own.end(), [&](const nat::Endpoint& e) { return e.ip == inner.ip; }))
        own.push_back(inner);
    std::string hostMessage = "HOST " + nat::FormatEndpoints(own);
    // Our ZeroTier node (ZtGate.h): the way left for a joiner whom nothing of ours reaches (08.12.2026). Its identity is
    // made at each start, 0.1-2 s. It goes before the list: a joiner that reads the list has it too.
    for (int i = 0; i < 50 && !m_zt.Address() && !m_zt.Failure() && !m_quit; ++i) Sleep(100);
    std::string ztMessage = m_zt.Address() ? nat::ZtMessage(m_zt.Address()) : "";
    auto announce = [&] {
        if (!ztMessage.empty()) nat::SignalPublishAll(topic, sign(ztMessage));
        int took = nat::SignalPublishAll(topic, sign(hostMessage));
        if (relay.Valid() && relay.ip != ep.ip) nat::SignalPublishAll(topic, sign("RELAY " + relay.ToString()));
        return took;
    };
    int took = announce();
    std::string listed;  // which adapters: a VPN's own one shows here
    for (const nat::Endpoint& o : own) listed += (listed.empty() ? "" : ", ") + o.ForLog();
    LOGI("The server's addresses besides the code's: %s, on %d signalling servers of %u; IPv6 here: %s; ZeroTier node: %s",
         listed.empty() ? "none" : listed.c_str(), took, (unsigned)nat::SignalServers().size(), nat::HasGlobalIpv6() ? "yes" : "no",
         m_zt.Address() ? nat::ZtForLog(m_zt.Address()).c_str() : m_zt.Failure() ? m_zt.Failure() : "not ready in 5 s");
    if (relay.Valid() && relay.ip != ep.ip) LOGI("Ретранслятор для друзей за любым NAT: %s", relay.ForLog().c_str());

    // 4. while the server runs: renew a finite UPnP lease, and keep the port's mapping alive. A router gave a forwarded
    //    port a new external port after a minute of silence (12.11), and the code given to a player who came later led
    //    nowhere (#133, #138: a new port and code helped). A STUN request every 15 s keeps it; a changed one is logged.
    nat::Endpoint coded;  // what the code says when it came from STUN (the first server that answered: the keepalive's)
    if (ep.ip == seen.ip && ep.port == seen.port) coded = ep;
    uint64_t renewAt = NowMs() + (uint64_t)m_upnp.leaseSeconds * 500, keepAt = NowMs() + 15000, checkAt = 0;
    // the servers keep a message 12 hours: a server that runs longer says it all again now and then
    uint64_t announceAt = NowMs() + 30 * 60 * 1000;
    bool told = false;
    // 5. a joiner's probe came from the internet: the joiner learns it ("HEARD"), so a join that gets nothing back knows
    //    the way from us to it is the shut one, which no port of ours opens. That way is traced for this log, a STUN
    //    server's first as one that works (07.12.2026: each probe of a friend came and was answered, and nothing of ours
    //    reached the friend, UDP or TCP, zapret off).
    std::vector<uint32_t> traced;
    bool tracedStun = false;
    while (!m_quit) {
        Sleep(500);
        std::vector<nat::Endpoint> heard;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            heard.swap(m_heard);
        }
        for (const nat::Endpoint& h : heard) nat::SignalPublishAsync(topic, sign("HEARD " + h.ToString()));
        for (const nat::Endpoint& h : heard) {
            if (traced.size() >= 4 || std::find(traced.begin(), traced.end(), h.ip) != traced.end()) continue;
            traced.push_back(h.ip);
            if (!tracedStun && stunAddr.host) {
                tracedStun = true;
                LOGI("The way to a STUN server (%s): %s", nat::IpForLog(stunAddr.host).c_str(), nat::TracePath(stunAddr.host, m_quit).c_str());
            }
            LOGI("The way to %s: %s", nat::IpForLog(h.ip).c_str(), nat::TracePath(h.ip, m_quit).c_str());
        }
        if (ztMessage.empty() && m_zt.Address()) {  // a slow PC made its node's identity past the announcement
            ztMessage = nat::ZtMessage(m_zt.Address());
            nat::SignalPublishAsync(topic, sign(ztMessage));
            LOGI("ZeroTier node: %s, on the channel now", nat::ZtForLog(m_zt.Address()).c_str());
        }
        uint64_t now = NowMs();
        if (now >= announceAt) {
            announceAt = now + 30 * 60 * 1000;
            if (!ztMessage.empty()) nat::SignalPublishAsync(topic, sign(ztMessage));
            nat::SignalPublishAsync(topic, sign(hostMessage));
            if (relay.Valid() && relay.ip != ep.ip) nat::SignalPublishAsync(topic, sign("RELAY " + relay.ToString()));
        }
        if (m_upnp.ok && m_upnp.leaseSeconds > 0 && now >= renewAt) {
            nat::UpnpResult again = nat::UpnpMapPort(m_port, "SA:COOP server");
            if (again.ok) m_upnp = again, m_upnpTcp = nat::UpnpMapAlso(m_upnp, m_port, "TCP", "SA:COOP server");
            renewAt = NowMs() + (uint64_t)m_upnp.leaseSeconds * 500;
        }
        if (stunAddr.host && now >= keepAt) {
            keepAt = now + 15000, checkAt = now + 3000;
            askStun(stunAddr);
        }
        if (checkAt && now >= checkAt) {
            checkAt = 0;
            std::lock_guard<std::mutex> lock(m_mutex);
            // an answer of the keepalive's server: m_mapped holds the last STUN server's before the first one
            if (coded.Valid() && !m_stunWaiting && m_mapped.Valid() && (m_mapped.ip != coded.ip || m_mapped.port != coded.port) &&
                !told) {
                told = true;
                LOGW("Внешний адрес сервера сменился (%s): код приглашения больше не ведёт сюда", m_mapped.ForLog().c_str());
            }
        }
    }
}

void Internet::QueuePunch(const std::string& message) {
    // "PUNCH 1.2.3.4:5678" (every version), "PUNCHES 1.2.3.4:5678 1.2.3.4:5690 ..." (0.3.6: with the ports a joiner's NAT
    // will likely give us)
    std::vector<nat::Endpoint> list;
    if (message.rfind("PUNCH ", 0) == 0) list = nat::ParseEndpoints(message.substr(6), 1);
    else if (message.rfind("PUNCHES ", 0) == 0) list = nat::ParseEndpoints(message.substr(8), 12);
    // A joiner's address as STUN saw it is a host on the internet: no packets of ours to an address inside our own
    // network, to a broadcast or a multicast one, whoever wrote it into the channel. Its punches go on for 15 s (2 s up
    // to 0.3.5): a joiner's probes come through the moment both NATs are open, which a slow signalling server delayed.
    std::erase_if(list, [](const nat::Endpoint& ep) { return !nat::IsPublicIp(ep.ip); });
    if (list.empty()) return;
    LOGI("Пробивка NAT к %s%s", list[0].ForLog().c_str(), list.size() > 1 ? Format(" и ещё %u адресам", (unsigned)list.size() - 1).c_str() : "");
    if (m_turnEnabled) m_turn.AllowPeer(list[0].ip);  // TURN forwards only peers we named
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const nat::Endpoint& ep : list) {
        ENetAddress addr{ep.ip, ep.port};
        auto it = std::find_if(m_punches.begin(), m_punches.end(),
                               [&](const Punch& p) { return p.addr.host == addr.host && p.addr.port == addr.port; });
        if (it != m_punches.end()) it->left = 75;
        else if (m_punches.size() < 64) m_punches.push_back({addr, 75, 0});
    }
}

void Internet::Service() {
    std::lock_guard<std::mutex> lock(m_mutex);
    uint64_t now = NowMs();
    for (auto it = m_punches.begin(); it != m_punches.end();) {
        if (now >= it->nextMs) {
            ENetBuffer buf{sizeof(nat::kPunchMagic) - 1, (void*)nat::kPunchMagic};
            enet_socket_send(m_host->socket, &it->addr, &buf, 1);
            it->nextMs = now + 200;
            if (--it->left <= 0) {
                it = m_punches.erase(it);
                continue;
            }
        }
        ++it;
    }
    // which look of our packets reaches a joiner none of whose answers came (PacketShapes.h): each look every 200 ms
    for (auto it = m_shaping.begin(); it != m_shaping.end();) {
        if (now >= it->until) {
            it = m_shaping.erase(it);
            continue;
        }
        if (now >= it->nextMs) {
            it->nextMs = now + 200;
            uint8_t pkt[nat::kShapeMax];
            for (int s = 0; s < nat::SHAPE_COUNT; ++s) {
                ENetBuffer buf{nat::MakeShape(s, m_shapeTag.load(), it->seq, {it->addr.host, it->addr.port}, pkt), pkt};
                enet_socket_send(m_host->socket, &it->addr, &buf, 1);
            }
            ++it->seq;
        }
        ++it;
    }
}

}  // namespace coop::server
