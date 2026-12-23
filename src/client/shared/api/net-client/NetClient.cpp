#include "shared/api/net-client/NetClient.h"

#include <enet/enet.h>

#include "common/api/nat-traversal/JoinWay.h"
#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/TracePath.h"
#include "common/api/net/Kex.h"
#include "common/api/net/Net.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/crypto/Crypto.h"
#include "common/lib/log/Log.h"
#include "shared/config/Config.h"
#include "shared/lib/steam/Steam.h"
#include "shared/lib/steam/SteamWay.h"
#include "common/lib/firewall/Firewall.h"

namespace coop {

namespace {
std::atomic<bool> g_signalFailed{false};  // no signalling server took our address: the host never heard of us
std::atomic<bool> g_viaCode{false};       // the last connection went by an invite code
std::atomic<bool> g_heardByHost{false};   // our probes reached the host and none of its answers came here
std::atomic<bool> g_ztTried{false};       // the host has a ZeroTier node: the way through it was tried too
std::atomic<bool> g_viaSteam{false};      // the last join went through Steam (a friend's invite)

// A join by code that failed: what of this PC could keep the host's answers out, for its log (07.12.2026: the host got
// every probe and answered each, and no answer came here): its firewalls and antivirus, the adapter its packets to the
// host leave through (a VPN's own one when it carries them)
void NoteFirewalls(uint32_t hostIp) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    firewall::State state = firewall::Check(exe);
    std::string all = firewall::Firewalls(), tools = firewall::PacketChangers(), av = firewall::Antiviruses();
    LOGI("This PC: packets to the host leave through %s; antivirus: %s", nat::WayOut(hostIp).c_str(), av.empty() ? "none told" : av.c_str());
    LOGI("This PC: Windows Firewall %s the game%s; firewalls Windows knows: %s; %s; IPv6 here: %s",
         state == firewall::State::Allowed   ? "lets in"
         : state == firewall::State::Blocked ? "blocks"
         : state == firewall::State::NoRule  ? "has no rule for"
                                             : "cannot tell of",
         firewall::BlocksAllInbound() ? ", and it blocks all incoming connections" : "", all.empty() ? "none told" : all.c_str(),
         tools.empty() ? "no zapret" : (tools + " runs").c_str(), nat::HasGlobalIpv6() ? "yes" : "no");
}
}  // namespace

bool NetClient::Start(const std::string& host, uint16_t port) {
    Stop();
    if (!net::Init()) {
        LOGE("enet init failed");
        return false;
    }
    m_quit = false;
    m_state = State::Connecting;
    m_thread = std::thread(&NetClient::ThreadMain, this, host, port);
    return true;
}

void NetClient::Stop() {
    if (m_thread.joinable()) {
        m_quit = true;
        m_thread.join();
        net::Shutdown();
    }
    m_state = State::Idle;
    std::lock_guard<std::mutex> a(m_outMutex);
    m_out.clear();
    // what came after the last poll (a refusal's reason, a world chunk) belonged to that connection: it was handled
    // in the next one ("the world arrived damaged")
    std::lock_guard<std::mutex> b(m_inMutex);
    m_in.clear();
}

void NetClient::Send(uint8_t channel, const Writer& w) { Send(channel, w.Data(), w.Size()); }

void NetClient::Send(uint8_t channel, const uint8_t* data, size_t size) {
    if (m_state != State::Connected || size == 0) return;
    std::lock_guard<std::mutex> lock(m_outMutex);
    m_out.push_back(Packet{channel, std::vector<uint8_t>(data, data + size)});
}

void NetClient::Poll(std::vector<Packet>& out) {
    std::lock_guard<std::mutex> lock(m_inMutex);
    if (m_in.empty()) return;
    if (out.empty()) {
        out.swap(m_in);
    } else {
        for (auto& p : m_in) out.push_back(std::move(p));
        m_in.clear();
    }
}

bool NetClient::SignalFailed() const { return g_signalFailed; }
bool NetClient::ViaCode() const { return g_viaCode; }
bool NetClient::HeardByHost() const { return g_heardByHost; }
bool NetClient::ZtTried() const { return g_ztTried; }
bool NetClient::ViaSteam() const { return g_viaSteam; }

void NetClient::ThreadMain(std::string host, uint16_t port) {
    ENetHost* client = enet_host_create(nullptr, 1, proto::CH_COUNT, 0, 0);
    if (!client) {
        LOGE("enet_host_create failed");
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    enet_host_compress_with_range_coder(client);
    client->mtu = net::kMtu;
    net::Limit(client);
    ENetAddress addr{}, relay{};
    nat::Endpoint codeEp;
    uint64_t secret = 0;
    bool verified = false, hostKnown = false;
    std::shared_ptr<nat::SignalReplies> told;  // our address on the signalling servers, until they all answered
    std::unique_ptr<nat::TcpTunnel> tcp;       // the way to the host over TCP (TcpWay.h), taken or still on its way
    std::unique_ptr<nat::ZtTunnel> zt;         // and through ZeroTier (ZtWay.h): our node lives as long as the way
    // A join by code no probe of which came back: the way to the host traced meanwhile, for the log. Its hops show
    // whether the routers past our own answer at all, which the host's trace to us cannot tell (08.12.2026).
    std::thread tracer;
    struct JoinAtEnd {
        std::thread& t;
        ~JoinAtEnd() {
            if (t.joinable()) t.join();
        }
    } joinTracer{tracer};
    g_signalFailed = false;
    g_heardByHost = false;
    g_ztTried = false;
    g_viaSteam = false;
    m_byeData = 0;
    g_viaCode = nat::ParseInviteCode(host, codeEp, secret);
    // the code's keys (crypto::KeysOfCode, ~80 ms): the probes' proofs, its channel, and the key exchange's auth key
    crypto::CodeKeys keys;
    // a join by a friend's Steam invite (features/steam-join): the code's way is Steam's, to the host's Steam id
    std::unique_ptr<steam::Tunnel> overSteam;
    if (g_viaCode) {
        LOGI("Код приглашения: хост %s", codeEp.ForLog().c_str());
        keys = crypto::KeysOfCode(codeEp.ip, codeEp.port, secret);
        if (uint64_t steamHost = steam::RouteFor(host)) {
            overSteam = std::make_unique<steam::Tunnel>(steamHost);
            if (overSteam->Ok()) addr = overSteam->Local(), verified = true, g_viaSteam = true;
            else overSteam.reset();
        }
    }
    if (g_viaCode && !overSteam) {
        nat::Way way = nat::FindWay(client, codeEp, keys, m_quit, Cfg().coopDir + L"zerotier\\");
        addr = way.server, relay = way.relay, verified = way.verified, hostKnown = way.hostKnown, told = way.told;
        g_heardByHost = way.heard && !way.verified;
        g_ztTried = way.ztTried && !way.verified;
        tcp = std::move(way.tcp);
        zt = std::move(way.zt);
        // A direct answer came, however late or lossy the line: the game goes that way as before ZeroTier was built in,
        // and our node (started after 2 s without an answer) stops at once instead of waiting as a fallback
        if (verified) zt.reset();
        if (!verified && !m_quit)
            tracer = std::thread([this, ip = codeEp.ip] { LOGI("The way to the host: %s", nat::TracePath(ip, m_quit).c_str()); });
    } else if (!g_viaCode && enet_address_set_host(&addr, host.c_str()) != 0) {
        LOGE("Не удалось определить адрес сервера \"%s\"", host.c_str());
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    if (!codeEp.Valid()) addr.port = port;
    // The way a probe came back from first. TCP when no probe came back (the host took it, so the UDP way is what is
    // shut), and when the direct way does not take the connection within 5 s; then ZeroTier the same way, through its
    // servers most likely (a straight TCP line is the shorter one); the relay so when there is neither (4 s for a host
    // that does not answer probes, an older one). A host that answers probes and none came back: the relay at once.
    auto tcpTaken = [&tcp] { return tcp && tcp->Poll() == 1; };
    auto ztTaken = [&zt] { return zt && zt->Poll() == 1; };
    bool viaTcp = !verified && !Cfg().forceRelay && tcpTaken() && tcp->Open();
    bool viaZt = !verified && !viaTcp && !Cfg().forceRelay && ztTaken() && zt->Open();
    bool useRelay = !viaTcp && !viaZt && relay.host && (Cfg().forceRelay || (hostKnown && !verified));
    uint64_t fallbackAt =
        !viaTcp && !viaZt && !useRelay && (tcp || zt || relay.host) ? GetTickCount64() + (verified ? 5000 : 4000) : 0;
    auto viaRelay = [client] {  // what the connect handshake tells the server (net::kRelayMtu)
        client->mtu = net::kRelayMtu;
        enet_host_bandwidth_limit(client, net::kRelayBandwidth, 0);
    };
    if (useRelay) viaRelay();
    ENetAddress target = viaTcp ? tcp->Local() : viaZt ? zt->Local() : useRelay ? relay : addr;
    ENetPeer* peer = enet_host_connect(client, &target, proto::CH_COUNT, 0);
    if (!peer) {
        enet_host_destroy(client);
        m_state = State::Disconnected;
        m_disconnectEvent = true;
        return;
    }
    // a lossy line (2-6 %) dropped the connection now and then: 15 s before a silent peer counts as gone, 20 s at most
    enet_peer_timeout(peer, 0, 15000, 20000);
    LOGI("Подключение к %s%s...",
         viaTcp || viaZt ? codeEp.ForLog().c_str() : nat::Endpoint{target.host, target.port}.ForLog().c_str(),
         !g_viaCode ? "" : overSteam ? " (через Steam)" : viaTcp ? " (по TCP)" : viaZt ? " (через ZeroTier)" : useRelay ? " (ретранслятор хоста)" : " (по коду)");

    std::vector<Packet> outLocal;
    bool connected = false;  // ENet's connection: the key exchange runs over it, the game only once it is `secure`
    // The connection's key exchange (api/net/Kex.h, protocol 68): our hello goes first, plain; the game's own packets,
    // the Hello with its password the first, only once the server's answer made the channel, sealed both ways
    crypto::KexPair kexPair;
    net::KexHello kexHello;
    crypto::Channel channel;
    bool secure = false;
    uint64_t kexSentAt = 0;
    uint32_t unopened = 0;  // sealed packets that did not open (changed on the way, or not this connection's)
    std::vector<uint8_t> sealed, opened;
    // a failed exchange ends the join with its reason, as the server's own refusal would (Session: S_REJECT)
    auto refuse = [this](const char* reason) {
        Writer w(proto::S_REJECT);
        w.Str(reason);
        w.Str("");
        std::lock_guard<std::mutex> lock(m_inMutex);
        m_in.push_back(Packet{proto::CH_RELIABLE, std::vector<uint8_t>(w.Data(), w.Data() + w.Size())});
    };
    // the connection just before it ended, for the log: ENet resets the peer before it reports the end
    enet_uint32 lastLoss = 0, lastInTransit = 0, lastHeard = 0;
    while (!m_quit) {
        if (told && told->Finished()) {  // read by the failure's message, long after: they all answer within 6 s
            g_signalFailed = told->ok == 0;
            told.reset();
        }
        // flush outgoing
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            outLocal.swap(m_out);
        }
        if (secure) {
            for (auto& p : outLocal) {
                channel.Seal(p.data.data(), p.data.size(), sealed);
                ENetPacket* pkt = net::MakePacket(sealed.data(), sealed.size(), p.channel);
                if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
                m_bytesOut += p.data.size();
            }
        }
        outLocal.clear();
        // a server that took the connection and never answered the exchange (no older version: those refuse it)
        if (connected && !secure && kexSentAt && GetTickCount64() - kexSentAt > 10000) {
            kexSentAt = 0;
            LOGW("The server took the connection and did not answer the key exchange in 10 s");
            refuse(TR("сервер не ответил на запрос защищённого соединения", "the server did not answer the secure handshake"));
            enet_peer_disconnect(peer, 0);
        }

        if (!connected && fallbackAt && (GetTickCount64() >= fallbackAt || peer->state == ENET_PEER_STATE_DISCONNECTED)) {
            fallbackAt = 0;
            viaTcp = tcpTaken() && tcp->Open();
            viaZt = !viaTcp && ztTaken() && zt->Open();
            if (viaTcp || viaZt || relay.host) {
                LOGI("Напрямую сервер не отвечает. Подключаемся %s", viaTcp ? "по TCP" : viaZt ? "через ZeroTier" : "через ретранслятор");
                enet_peer_reset(peer);
                if (!viaTcp && !viaZt) viaRelay();
                target = viaTcp ? tcp->Local() : viaZt ? zt->Local() : relay;
                peer = enet_host_connect(client, &target, proto::CH_COUNT, 0);
                if (!peer) break;
                enet_peer_timeout(peer, 0, 15000, 20000);
            }
        }

        ENetEvent ev;
        int rc = enet_host_service(client, &ev, 2);
        while (rc > 0) {
            switch (ev.type) {
                case ENET_EVENT_TYPE_CONNECT: {
                    connected = true;
                    // the key exchange's first half; the game learns of the connection with the second (S_KEX)
                    kexPair = crypto::NewKexPair();
                    kexHello = net::NewKexHello(kexPair, g_viaCode);
                    Writer kw(proto::C_HELLO);
                    kexHello.Write(kw);
                    ENetPacket* kp = net::MakePacket(kw.Data(), kw.Size(), proto::CH_RELIABLE);
                    if (enet_peer_send(peer, proto::CH_RELIABLE, kp) != 0) enet_packet_destroy(kp);
                    kexSentAt = GetTickCount64();
                    LOGI("Соединение с сервером установлено (MTU %u%s)", peer->mtu,
                         overSteam ? ", через Steam" : viaTcp ? ", по TCP" : viaZt ? ", через ZeroTier" : "");
                    if (viaZt) LOGI("ZeroTier: the host's node is reached %s", zt->WayToHost().c_str());
                    if (!viaTcp) tcp.reset();  // the direct way took it: the host's TCP end is let go
                    if (!viaZt) zt.reset();    // and our ZeroTier node stops
                    break;
                }
                case ENET_EVENT_TYPE_DISCONNECT:
                    if (!connected && fallbackAt && (tcpTaken() || ztTaken() || relay.host)) {
                        fallbackAt = 1;  // the direct attempt gave up: switch to TCP or the relay above
                        break;
                    }
                    if (!connected && g_viaCode) NoteFirewalls(codeEp.ip);
                    m_byeData = ev.data;  // a server that stops says so (proto::kByeServerStops)
                    LOGW("Соединение с сервером %s", connected ? "потеряно" : "не установлено");
                    if (connected)
                        LOGI("Перед разрывом: пинг %u мс, потери %.1f%%, без подтверждения %u байт, сервер молчал %u мс, код %u",
                             m_rtt.load(), lastLoss * 100.0 / (double)ENET_PEER_PACKET_LOSS_SCALE, lastInTransit,
                             enet_time_get() - lastHeard, ev.data);
                    connected = false;
                    m_state = State::Disconnected;
                    m_disconnectEvent = true;
                    m_quit = true;
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    m_bytesIn += ev.packet->dataLength;
                    const uint8_t* data = ev.packet->data;
                    size_t size = ev.packet->dataLength;
                    Packet p{ev.channelID, {}};
                    if (!secure) {
                        // before the exchange's end: its answer, or the server's refusal (another version, a wrong
                        // password three times), plain as an older server sends it; nothing else
                        uint8_t id = size ? data[0] : 0;
                        if (id == proto::S_KEX) {
                            net::KexReply reply;
                            Reader kr(data + 1, size - 1);
                            bool ok = reply.Read(kr) &&
                                      net::ClientFinish(kexPair, kexHello, reply, g_viaCode ? keys.auth : nullptr, channel);
                            memset(kexPair.priv, 0, sizeof(kexPair.priv));
                            enet_packet_destroy(ev.packet);
                            if (ok) {
                                secure = true;
                                m_state = State::Connected;
                                m_connectEvent = true;
                                LOGI("Связь с сервером защищена%s", g_viaCode ? ": сервер подтвердил код приглашения" : " (вход по адресу, без кода)");
                            } else {
                                LOGW("The server did not prove the invite code in the key exchange");
                                refuse(TR("сервер не подтвердил код приглашения. Код устарел, потому что хост создал "
                                          "игру заново, или это чужой сервер",
                                          "the server did not confirm the invite code. The code is old because the "
                                          "host created the game again, or this is someone else's server"));
                                enet_peer_disconnect(peer, 0);
                            }
                            break;
                        }
                        if (id == proto::S_REJECT || id == proto::S_KICKED) p.data.assign(data, data + size);
                        enet_packet_destroy(ev.packet);
                        if (p.data.empty()) break;
                    } else {
                        bool ok = channel.Open(data, size, opened);
                        enet_packet_destroy(ev.packet);
                        if (!ok) {
                            if (++unopened <= 3 || unopened % 100 == 0) LOGW("A sealed packet from the server did not open (%u so far)", unopened);
                            break;
                        }
                        p.data.swap(opened);
                    }
                    std::lock_guard<std::mutex> lock(m_inMutex);
                    // a game that stands (a long load, a hang, alt-tab without run_in_background) piled up every state
                    // and applied them all at once, stale: past a few thousand only the reliable ones are kept
                    if (m_in.size() > 4000 && (p.channel == proto::CH_STATE || p.channel == proto::CH_VOICE)) break;
                    m_in.push_back(std::move(p));
                    break;
                }
                default:
                    break;
            }
            if (m_quit) break;
            rc = enet_host_check_events(client, &ev);
        }
        if (connected) {
            m_rtt = peer->roundTripTime;
            lastLoss = peer->packetLoss;
            lastInTransit = peer->reliableDataInTransit;
            lastHeard = peer->lastReceiveTime;
        }
    }

    if (connected) {
        // what the game queued last goes first (the partner's profile on leaving): enet_peer_disconnect drops the
        // queues, enet_peer_disconnect_later sends them and then disconnects
        {
            std::lock_guard<std::mutex> lock(m_outMutex);
            outLocal.swap(m_out);
        }
        for (auto& p : outLocal) {
            if (!secure) break;
            channel.Seal(p.data.data(), p.data.size(), sealed);
            ENetPacket* pkt = net::MakePacket(sealed.data(), sealed.size(), p.channel);
            if (enet_peer_send(peer, p.channel, pkt) != 0) enet_packet_destroy(pkt);
        }
        outLocal.clear();
        // graceful quit: data = 1 tells the server it was not a timeout
        enet_peer_disconnect_later(peer, proto::kByeLeaving);
        ENetEvent ev;
        uint64_t deadline = GetTickCount64() + 1000;
        while (GetTickCount64() < deadline && enet_host_service(client, &ev, 50) >= 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
            if (ev.type == ENET_EVENT_TYPE_DISCONNECT) break;
        }
        enet_peer_reset(peer);
    }
    enet_host_destroy(client);
    if (m_state != State::Disconnected) {
        m_state = State::Disconnected;
    }
}

}  // namespace coop
