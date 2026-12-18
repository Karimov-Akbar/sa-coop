#include "shared/api/tcp-gate/TcpGate.h"

#include <ws2tcpip.h>
#include <mswsock.h>

#include <algorithm>
#include <cstring>

#include "common/api/nat-traversal/TcpWay.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::server {

uint32_t LoopbackOf(uint32_t ipNet) {
    uint32_t h = ntohl(ipNet) * 2654435761u;
    return htonl(0x7F000000u | (1 + (h >> 24) % 254) << 16 | ((h >> 8) & 0xFF) << 8 | (1 + (h & 0xFF) % 254));
}

namespace {
// Connections at once: still saying hello (a port scanner holds one 5 s at most), and taken ones; from one address
constexpr size_t kMaxConns = 16, kMaxWelcomed = 8, kMaxPerAddress = 4;

void NonBlocking(SOCKET s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
}  // namespace

bool TcpGate::Start(uint16_t gamePort, const nat::CodeKeyBox* keys) {
    m_port = gamePort, m_keys = keys;
    m_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_listen == INVALID_SOCKET) return false;
    BOOL on = TRUE;  // nobody else's listener on this port takes our friends
    setsockopt(m_listen, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&on, sizeof(on));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(gamePort);
    if (bind(m_listen, (sockaddr*)&a, sizeof(a)) != 0 || listen(m_listen, 8) != 0) {
        closesocket(m_listen);
        m_listen = INVALID_SOCKET;
        return false;
    }
    NonBlocking(m_listen);
    m_quit = false;
    m_thread = std::thread(&TcpGate::Thread, this);
    return true;
}

void TcpGate::Stop() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_listen != INVALID_SOCKET) closesocket(m_listen);
    m_listen = INVALID_SOCKET;
}

bool TcpGate::FriendAt(uint32_t ip, uint16_t port, nat::Endpoint& from) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_friends.find((uint64_t)ip << 16 | port);
    if (it == m_friends.end()) return false;
    from = it->second;
    return true;
}

void TcpGate::Accept(uint64_t now) {
    sockaddr_in from{};
    int len = sizeof(from);
    SOCKET s = accept(m_listen, (sockaddr*)&from, &len);
    if (s == INVALID_SOCKET) return;
    size_t same = std::count_if(m_conns.begin(), m_conns.end(), [&](const Conn& c) { return c.from.ip == from.sin_addr.s_addr; });
    if (m_conns.size() >= kMaxConns || same >= kMaxPerAddress) {
        closesocket(s);
        return;
    }
    NonBlocking(s);
    BOOL on = TRUE;  // datagrams go at once: they are a game's
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
    Conn c;
    c.tcp = s;
    c.from = {from.sin_addr.s_addr, ntohs(from.sin_port)};
    c.openedMs = c.heardMs = now;
    m_conns.push_back(std::move(c));
}

bool TcpGate::Welcome(Conn& c, const uint8_t proof[crypto::kMacLen]) {
    c.udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (c.udp == INVALID_SOCKET) return false;
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = LoopbackOf(c.from.ip);
    if (bind(c.udp, (sockaddr*)&me, sizeof(me)) != 0) {
        me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // not seen to happen: the friend is then counted as the relay's are
        if (bind(c.udp, (sockaddr*)&me, sizeof(me)) != 0) return false;
    }
    int len = sizeof(me);
    getsockname(c.udp, (sockaddr*)&me, &len);
    sockaddr_in game{};
    game.sin_family = AF_INET;
    game.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    game.sin_port = htons(m_port);
    if (connect(c.udp, (sockaddr*)&game, sizeof(game)) != 0) return false;
    NonBlocking(c.udp);
    BOOL off = FALSE;  // a datagram of ENet's towards a socket closed meanwhile must not fail the next receive
    DWORD got = 0;
    WSAIoctl(c.udp, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
    c.key = (uint64_t)me.sin_addr.s_addr << 16 | ntohs(me.sin_port);
    c.out.append(nat::kTcpWelcome, sizeof(nat::kTcpWelcome) - 1);
    c.out.append((const char*)proof, crypto::kMacLen);
    c.welcomed = true;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_friends[c.key] = c.from;
    return true;
}

void TcpGate::Close(Conn& c, const char* why) {
    // every joiner opens one beside its UDP probes and lets it go when UDP takes it: only one ENet used goes to the log
    if (why && c.welcomed && c.fromCount)
        LOGI("TCP: соединение с %s закрыто (%s): %llu с, датаграмм ему %u, от него %u", nat::IpForLog(c.from.ip).c_str(), why,
             (unsigned long long)((NowMs() - c.openedMs) / 1000), c.toCount, c.fromCount);
    closesocket(c.tcp);
    if (c.udp != INVALID_SOCKET) closesocket(c.udp);
    c.tcp = c.udp = INVALID_SOCKET;
    if (c.welcomed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_friends.erase(c.key);
    }
}

void TcpGate::Serve(Conn& c, bool readable, bool fromGame, uint64_t now) {
    char buf[8192];
    if (readable) {
        int n = recv(c.tcp, buf, sizeof(buf), 0);
        if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) return Close(c, "the friend closed it");
        if (n > 0) {
            c.heardMs = now;
            c.in.append(buf, (size_t)n);
            if (!c.welcomed && c.in.size() >= nat::kTcpHelloLen) {
                // Only the code's proof is let in, silently: nobody learns there is a server here without the code
                constexpr size_t magic = sizeof(nat::kTcpHello) - 1;
                const uint8_t* nonce = (const uint8_t*)c.in.data() + magic;
                crypto::CodeKeys keys;
                size_t taken = std::count_if(m_conns.begin(), m_conns.end(), [](const Conn& o) { return o.welcomed; });
                if (memcmp(c.in.data(), nat::kTcpHello, magic) != 0 || !m_keys->Get(keys) ||
                    !crypto::ProofValid(keys.probe, 'P', nonce, nonce + crypto::kNonceLen) || taken >= kMaxWelcomed)
                    return Close(c, nullptr);
                uint8_t proof[crypto::kMacLen];
                crypto::Proof(keys.probe, 'A', nonce, proof);
                if (!Welcome(c, proof)) return Close(c, "no socket for it");
                c.in.erase(0, nat::kTcpHelloLen);
            }
            if (c.welcomed) {
                std::vector<std::string> got;
                if (!nat::TcpUnframe(c.in, got)) return Close(c, "a broken stream");
                for (const std::string& d : got) send(c.udp, d.data(), (int)d.size(), 0);
                if (!c.fromCount && !got.empty()) LOGI("TCP: %s подключается по TCP", nat::IpForLog(c.from.ip).c_str());
                c.fromCount += (uint32_t)got.size();
            }
        }
    }
    if (fromGame)
        for (;;) {  // every datagram the server sent meanwhile
            int n = recv(c.udp, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (c.out.size() < nat::kTcpMaxQueued) nat::TcpFrame(c.out, (const uint8_t*)buf, (size_t)n);
            ++c.toCount;
        }
    if (!c.out.empty()) {
        int n = send(c.tcp, c.out.data(), (int)c.out.size(), 0);
        if (n > 0) c.out.erase(0, (size_t)n);
        else if (WSAGetLastError() != WSAEWOULDBLOCK) return Close(c, "the friend closed it");
    }
    if (!c.welcomed && now - c.openedMs > 5000) return Close(c, nullptr);
    // ENet says something every second: a minute of silence is a friend gone without a word
    if (c.welcomed && now - c.heardMs > 60000) return Close(c, "silent for a minute");
}

void TcpGate::Thread() {
    while (!m_quit) {
        fd_set r, w;
        FD_ZERO(&r);
        FD_ZERO(&w);
        FD_SET(m_listen, &r);
        for (const Conn& c : m_conns) {
            FD_SET(c.tcp, &r);
            if (c.udp != INVALID_SOCKET) FD_SET(c.udp, &r);
            if (!c.out.empty()) FD_SET(c.tcp, &w);
        }
        timeval tv{0, 20000};
        int ready = select(0, &r, &w, nullptr, &tv);
        if (ready < 0) Sleep(20);  // not seen to happen: no loop at full speed meanwhile
        uint64_t now = NowMs();
        for (Conn& c : m_conns)
            Serve(c, ready > 0 && FD_ISSET(c.tcp, &r), ready > 0 && c.udp != INVALID_SOCKET && FD_ISSET(c.udp, &r), now);
        std::erase_if(m_conns, [](const Conn& c) { return c.tcp == INVALID_SOCKET; });
        if (ready > 0 && FD_ISSET(m_listen, &r)) Accept(now);
    }
    for (Conn& c : m_conns) Close(c, "the server stops");
    m_conns.clear();
}

}  // namespace coop::server
