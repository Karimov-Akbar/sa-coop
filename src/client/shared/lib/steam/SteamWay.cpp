#include "shared/lib/steam/SteamWay.h"

#include <ws2tcpip.h>
#include <mswsock.h>

#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lib/steam/Steam.h"

namespace coop::steam {

namespace {

class OverSteam : public Carrier {
public:
    bool Send(uint64_t to, const void* data, uint32_t len) override { return steam::Send(to, data, len); }
    void Receive(std::vector<std::pair<uint64_t, std::vector<uint8_t>>>& out) override {
        out.clear();
        std::vector<Message> in;
        steam::Receive(in);
        for (Message& m : in) out.emplace_back(m.from, std::move(m.data));
    }
    bool Allowed(uint64_t from) override { return steam::InLobby(from); }
    void Forget(uint64_t peer) override { steam::Forget(peer); }
};

constexpr uint64_t kIdleMs = 60000;  // a gate's player silent this long is let go (ENet pings every second)
constexpr size_t kMaxPlayers = 8;

SOCKET Udp(uint32_t ip) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    if (bind(s, (sockaddr*)&a, sizeof a) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    BOOL reset = FALSE;  // an ICMP "port unreachable" must not fail the next reads (the server restarting)
    DWORD got = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &reset, sizeof reset, nullptr, 0, &got, nullptr, nullptr);
    return s;
}

uint16_t PortOf(SOCKET s) {
    sockaddr_in a{};
    int len = sizeof a;
    getsockname(s, (sockaddr*)&a, &len);
    return ntohs(a.sin_port);
}

}  // namespace

Carrier& SteamCarrier() {
    static OverSteam carrier;
    return carrier;
}

Tunnel::Tunnel(uint64_t host, Carrier& carrier) : m_carrier(carrier), m_host(host) {
    m_sock = Udp(INADDR_LOOPBACK);
    if (m_sock == INVALID_SOCKET) {
        LOGW("Steam: the tunnel's socket did not open (%d)", WSAGetLastError());
        return;
    }
    m_port = PortOf(m_sock);
    m_thread = std::thread([this] { Run(); });
}

Tunnel::~Tunnel() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_sock != INVALID_SOCKET) closesocket(m_sock);
    m_carrier.Forget(m_host);
}

ENetAddress Tunnel::Local() const {
    ENetAddress a{};
    a.host = htonl(INADDR_LOOPBACK);  // ENet keeps the address in network order, the port in the host's
    a.port = m_port;
    return a;
}

void Tunnel::Run() {
    std::vector<uint8_t> buf(65536);
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> in;
    sockaddr_in enet{};
    bool known = false;  // ENet's socket, from its first datagram
    while (!m_quit) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(m_sock, &fds);
        timeval wait{0, 2000};
        if (select(0, &fds, nullptr, nullptr, &wait) > 0) {
            for (;;) {
                sockaddr_in from{};
                int fromLen = sizeof from;
                int n = recvfrom(m_sock, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fromLen);
                if (n <= 0) break;
                if (from.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) continue;  // this game's ENet alone
                enet = from, known = true;
                m_carrier.Send(m_host, buf.data(), (uint32_t)n);
            }
        }
        m_carrier.Receive(in);
        for (auto& [from, data] : in)
            if (from == m_host && known) sendto(m_sock, (const char*)data.data(), (int)data.size(), 0, (sockaddr*)&enet, sizeof enet);
    }
}

Gate::Gate(uint16_t serverPort, Carrier& carrier) : m_carrier(carrier), m_serverPort(serverPort) {
    m_thread = std::thread([this] { Run(); });
}

Gate::~Gate() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    for (auto& [id, peer] : m_peers) {
        closesocket(peer.sock);
        m_carrier.Forget(id);
    }
}

SOCKET Gate::Open(uint64_t player) {
    // the player's own address 127.x.y.z of its id: never 127.0.0.1, the host's own game
    uint32_t mix = (uint32_t)(player ^ (player >> 32)) * 2654435761u;
    for (int tries = 0; tries < 16; ++tries, mix += 0x10001) {
        uint32_t ip = 0x7F000000 | (mix & 0x00FFFFFF);
        if ((ip & 0x00FFFF00) == 0 || (ip & 0xFF) == 0 || (ip & 0xFF) == 0xFF) continue;
        bool taken = false;
        for (auto& [id, peer] : m_peers) {
            sockaddr_in a{};
            int len = sizeof a;
            getsockname(peer.sock, (sockaddr*)&a, &len);
            taken |= ntohl(a.sin_addr.s_addr) == ip;
        }
        if (taken) continue;
        SOCKET s = Udp(ip);
        if (s == INVALID_SOCKET) continue;
        sockaddr_in server{};
        server.sin_family = AF_INET;
        server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        server.sin_port = htons(m_serverPort);
        if (connect(s, (sockaddr*)&server, sizeof server) == 0) return s;  // the server's datagrams alone come back
        closesocket(s);
    }
    LOGW("Steam: no local address for a player (%d)", WSAGetLastError());
    return INVALID_SOCKET;
}

void Gate::Run() {
    std::vector<uint8_t> buf(65536);
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> in;
    while (!m_quit) {
        m_carrier.Receive(in);
        uint64_t now = NowMs();
        for (auto& [from, data] : in) {
            auto it = m_peers.find(from);
            if (it == m_peers.end()) {
                if (m_peers.size() >= kMaxPlayers || !m_carrier.Allowed(from)) continue;
                SOCKET s = Open(from);
                if (s == INVALID_SOCKET) continue;
                it = m_peers.emplace(from, Peer{s, now}).first;
                m_count = m_peers.size();
                LOGI("Steam: a player came through Steam (%u now)", (unsigned)m_peers.size());
            }
            it->second.heardMs = now;
            send(it->second.sock, (const char*)data.data(), (int)data.size(), 0);
        }
        if (m_peers.empty()) {
            Sleep(2);
            continue;
        }
        fd_set fds;
        FD_ZERO(&fds);
        for (auto& [id, peer] : m_peers) FD_SET(peer.sock, &fds);
        timeval wait{0, 2000};
        if (select(0, &fds, nullptr, nullptr, &wait) > 0)
            for (auto& [id, peer] : m_peers)
                if (FD_ISSET(peer.sock, &fds))
                    for (int n; (n = recv(peer.sock, (char*)buf.data(), (int)buf.size(), 0)) > 0;) m_carrier.Send(id, buf.data(), (uint32_t)n);
        for (auto it = m_peers.begin(); it != m_peers.end();) {
            if (now - it->second.heardMs <= kIdleMs) {
                ++it;
                continue;
            }
            closesocket(it->second.sock);
            m_carrier.Forget(it->first);
            it = m_peers.erase(it);
            m_count = m_peers.size();
            LOGI("Steam: a player through Steam went silent, let go");
        }
    }
}

}  // namespace coop::steam
