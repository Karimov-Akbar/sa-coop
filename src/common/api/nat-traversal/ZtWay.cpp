#include "common/api/nat-traversal/ZtWay.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>

#include <cstring>

#include "common/lib/util/Util.h"

namespace coop::nat {

namespace {
// Our identity, the roots and the first answer through a root take a few seconds (7 s for both nodes on 08.12, the
// first identity made among them): past 20 s the way is given up, a network that keeps ZeroTier's servers out too
constexpr uint64_t kGiveUpMs = 20000;
}  // namespace

ZtTunnel::~ZtTunnel() {
    m_quit = true;
    m_link.Stop();  // no more of the node's callbacks: they write to m_udp
    if (m_thread.joinable()) m_thread.join();
    if (m_udp != ENET_SOCKET_NULL) closesocket(m_udp);
}

bool ZtTunnel::Begin(const std::wstring& dir, const crypto::CodeKeys& keys, uint64_t host) {
    m_host = host, m_startMs = m_nextProbeMs = NowMs();
    memcpy(m_key, keys.probe, sizeof(m_key));
    crypto::Random(m_salt, sizeof(m_salt));
    if (!m_link.Start(dir, [this](uint64_t from, uint64_t type, const uint8_t* d, size_t n) { OnMessage(from, type, d, n); })) {
        m_state = -1, m_why = "no socket for our node";
        return false;
    }
    return true;
}

void ZtTunnel::OnMessage(uint64_t from, uint64_t type, const uint8_t* data, size_t len) {
    if (from != m_host) return;  // any node of the world may write to ours
    if (type == kZtAck && len == kZtProbeLen) {
        uint32_t sentAt;  // ms after Begin(), echoed in the nonce
        memcpy(&sentAt, data, 4);
        int pending = 0;
        if (memcmp(data + 4, m_salt, sizeof(m_salt)) == 0 && crypto::ProofValid(m_key, 'A', data, data + crypto::kNonceLen)) {
            m_rtt = (uint32_t)(NowMs() - m_startMs) - sentAt;
            m_state.compare_exchange_strong(pending, 1);
        }
        return;
    }
    uint64_t game = m_game;  // set by Pump() after m_udp: Open() made the socket before
    if (type == kZtData && game && len) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = (uint32_t)(game >> 16);
        to.sin_port = htons((uint16_t)game);
        sendto(m_udp, (const char*)data, (int)len, 0, (sockaddr*)&to, sizeof(to));
    }
}

int ZtTunnel::Poll() {
    if (m_state != 0) return m_state;
    uint64_t now = NowMs();
    const char* failure = m_link.Failure();
    if (failure || now - m_startMs > kGiveUpMs) {
        m_why = failure                ? failure
                : !m_link.Address()    ? "our node did not start in 20 s"
                : !m_link.Online()     ? "our node reached no ZeroTier server in 20 s"
                                       : "the host's node did not answer in 20 s";
        int pending = 0;
        m_state.compare_exchange_strong(pending, -1);  // an answer that came this very moment stays
        return m_state;
    }
    // From the node's first moment: it says hello to the roots at once, and asks them for the host's identity meanwhile.
    // Its "online" comes with its next check of them, 5 s later (08.12.2026).
    if (now >= m_nextProbeMs && m_link.Address()) {
        m_nextProbeMs = now + 500;
        uint8_t p[kZtProbeLen];
        uint32_t at = (uint32_t)(now - m_startMs);
        memcpy(p, &at, 4);
        memcpy(p + 4, m_salt, sizeof(m_salt));
        crypto::Proof(m_key, 'P', p, p + crypto::kNonceLen);
        m_link.Send(m_host, kZtProbe, p, sizeof(p));
    }
    return m_state;
}

bool ZtTunnel::Open() {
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
    u_long on = 1;
    ioctlsocket(m_udp, FIONBIO, &on);
    BOOL off = FALSE;  // a datagram towards ENet's socket closed meanwhile must not fail the next receive
    DWORD got = 0;
    WSAIoctl(m_udp, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
    m_local.host = me.sin_addr.s_addr;
    m_local.port = ntohs(me.sin_port);
    m_thread = std::thread(&ZtTunnel::Pump, this);
    return true;
}

void ZtTunnel::Pump() {
    char buf[8192];
    while (!m_quit) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(m_udp, &r);
        timeval tv{0, 20000};
        int ready = select(0, &r, nullptr, nullptr, &tv);
        if (ready < 0) Sleep(20);  // not seen to happen: no loop at full speed meanwhile
        if (ready <= 0) continue;
        for (;;) {  // every datagram ENet left meanwhile
            sockaddr_in from{};
            int fromLen = sizeof(from);
            int n = recvfrom(m_udp, buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
            if (n <= 0) break;
            uint64_t who = (uint64_t)from.sin_addr.s_addr << 16 | ntohs(from.sin_port), none = 0;
            m_game.compare_exchange_strong(none, who);
            if (m_game == who) m_link.Send(m_host, kZtData, buf, (size_t)n);
        }
    }
}

}  // namespace coop::nat
