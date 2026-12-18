#include "common/api/nat-traversal/TcpWay.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>

#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::nat {

void TcpFrame(std::string& out, const uint8_t* data, size_t len) {
    out.push_back((char)(len & 0xFF));
    out.push_back((char)(len >> 8));
    out.append((const char*)data, len);
}

bool TcpUnframe(std::string& in, std::vector<std::string>& out) {
    size_t at = 0;
    while (in.size() - at >= 2) {
        size_t len = (size_t)(uint8_t)in[at] | (size_t)(uint8_t)in[at + 1] << 8;
        if (len == 0 || len > kTcpMaxDatagram) return false;
        if (in.size() - at - 2 < len) break;
        out.emplace_back(in, at + 2, len);
        at += 2 + len;
    }
    in.erase(0, at);
    return true;
}

namespace {
void NonBlocking(SOCKET s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}

// A datagram towards a socket closed meanwhile brings an ICMP answer, and Windows fails the next receive with it
void NoResetOnUnreachable(SOCKET s) {
    BOOL off = FALSE;
    DWORD got = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
}
}  // namespace

TcpTunnel::~TcpTunnel() {
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    if (m_tcp != ENET_SOCKET_NULL) closesocket(m_tcp);
    if (m_udp != ENET_SOCKET_NULL) closesocket(m_udp);
}

bool TcpTunnel::Begin(const Endpoint& host, const crypto::CodeKeys& keys) {
    m_startMs = NowMs();
    m_tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_tcp == INVALID_SOCKET) {
        m_tcp = ENET_SOCKET_NULL;
        m_state = -1, m_why = "no socket";
        return false;
    }
    NonBlocking(m_tcp);
    BOOL on = TRUE;  // datagrams go at once: they are a game's
    setsockopt(m_tcp, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on));
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = host.ip;
    to.sin_port = htons(host.port);
    if (connect(m_tcp, (sockaddr*)&to, sizeof(to)) != 0) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            m_state = -1, m_why = Format("error %d", err);
            return false;
        }
    }
    memcpy(m_key, keys.probe, sizeof(m_key));
    crypto::Random(m_nonce, sizeof(m_nonce));
    uint8_t proof[crypto::kMacLen];
    crypto::Proof(m_key, 'P', m_nonce, proof);
    m_hello.assign(kTcpHello, sizeof(kTcpHello) - 1);
    m_hello.append((const char*)m_nonce, sizeof(m_nonce));
    m_hello.append((const char*)proof, sizeof(proof));
    return true;
}

int TcpTunnel::Poll() {
    if (m_state != 0) return m_state;
    auto fail = [this](std::string why) {
        m_why = std::move(why);
        return m_state = -1;
    };
    if (!m_connected) {
        fd_set w, e;
        FD_ZERO(&w);
        FD_ZERO(&e);
        FD_SET(m_tcp, &w);
        FD_SET(m_tcp, &e);
        timeval now{0, 0};
        if (select(0, nullptr, &w, &e, &now) > 0 && FD_ISSET(m_tcp, &e)) {
            int err = 0, len = sizeof(err);
            getsockopt(m_tcp, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
            return fail(err == WSAECONNREFUSED ? "refused: nothing takes connections there" : Format("error %d", err));
        }
        m_connected = FD_ISSET(m_tcp, &w) != 0;
    }
    if (m_connected && !m_hello.empty()) {
        int n = send(m_tcp, m_hello.data(), (int)m_hello.size(), 0);
        if (n > 0) m_hello.erase(0, (size_t)n);
        else if (WSAGetLastError() != WSAEWOULDBLOCK) return fail("closed at once");
    }
    if (m_connected) {
        char buf[256];
        int n = recv(m_tcp, buf, sizeof(buf), 0);
        if (n == 0) return fail("closed without a word: an older server, or another code's");
        if (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK) return fail(Format("error %d", WSAGetLastError()));
        if (n > 0) m_rx.append(buf, (size_t)n);
        if (m_rx.size() >= kTcpWelcomeLen) {
            constexpr size_t magic = sizeof(kTcpWelcome) - 1;
            if (memcmp(m_rx.data(), kTcpWelcome, magic) != 0) return fail("another program answers there");
            if (!crypto::ProofValid(m_key, 'A', m_nonce, (const uint8_t*)m_rx.data() + magic))
                return fail("a server answers there without the code's proof");
            m_rx.erase(0, kTcpWelcomeLen);  // anything after it is datagrams already: Pump() takes them
            return m_state = 1;
        }
    }
    if (NowMs() - m_startMs > 6000) return fail(m_connected ? "connected, but no answer to the hello in 6 s" : "no answer in 6 s");
    return 0;
}

bool TcpTunnel::Open() {
    if (m_state != 1) return false;
    if (m_thread.joinable()) return true;
    m_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (m_udp == INVALID_SOCKET) {
        m_udp = ENET_SOCKET_NULL;
        return false;
    }
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(me);
    if (bind(m_udp, (sockaddr*)&me, sizeof(me)) != 0 || getsockname(m_udp, (sockaddr*)&me, &len) != 0) {
        closesocket(m_udp);
        m_udp = ENET_SOCKET_NULL;
        return false;
    }
    NonBlocking(m_udp);
    NoResetOnUnreachable(m_udp);
    m_local.host = me.sin_addr.s_addr;
    m_local.port = ntohs(me.sin_port);
    m_thread = std::thread(&TcpTunnel::Pump, this);
    return true;
}

void TcpTunnel::Pump() {
    std::string in = std::move(m_rx), out, why = "closed by the host";
    std::vector<std::string> got;
    sockaddr_in game{};  // ENet's socket: the first that sends here
    bool gameKnown = false;
    char buf[8192];
    while (!m_quit) {
        fd_set r, w;
        FD_ZERO(&r);
        FD_ZERO(&w);
        FD_SET(m_udp, &r);
        FD_SET(m_tcp, &r);
        if (!out.empty()) FD_SET(m_tcp, &w);
        timeval tv{0, 20000};
        if (select(0, &r, &w, nullptr, &tv) < 0) {
            why = Format("error %d", WSAGetLastError());
            break;
        }
        if (FD_ISSET(m_udp, &r))
            for (;;) {  // every datagram ENet left meanwhile
                sockaddr_in from{};
                int fromLen = sizeof(from);
                int n = recvfrom(m_udp, buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
                if (n <= 0) break;
                if (!gameKnown) game = from, gameKnown = true;
                if (from.sin_addr.s_addr != game.sin_addr.s_addr || from.sin_port != game.sin_port) continue;
                if (out.size() < kTcpMaxQueued) TcpFrame(out, (const uint8_t*)buf, (size_t)n);
            }
        if (FD_ISSET(m_tcp, &r)) {
            int n = recv(m_tcp, buf, sizeof(buf), 0);
            if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) break;
            if (n > 0) {
                in.append(buf, (size_t)n);
                if (!TcpUnframe(in, got)) {
                    why = "a broken stream";
                    break;
                }
                for (const std::string& d : got)
                    if (gameKnown) sendto(m_udp, d.data(), (int)d.size(), 0, (sockaddr*)&game, sizeof(game));
                got.clear();
            }
        }
        if (!out.empty()) {
            int n = send(m_tcp, out.data(), (int)out.size(), 0);
            if (n > 0) out.erase(0, (size_t)n);
            else if (WSAGetLastError() != WSAEWOULDBLOCK) break;
        }
    }
    if (!m_quit) LOGI("The TCP way to the host ended: %s", why.c_str());
    m_closed = true;
}

}  // namespace coop::nat
