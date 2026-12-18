#include "shared/api/zt-gate/ZtGate.h"

#include <ws2tcpip.h>
#include <mswsock.h>

#include <algorithm>
#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/api/tcp-gate/TcpGate.h"

namespace coop::server {

namespace {
constexpr size_t kMaxFriends = 8;  // as the TCP gate's taken connections
}

bool ZtGate::Start(uint16_t gamePort, const nat::CodeKeyBox* keys, const std::wstring& dir) {
    m_port = gamePort, m_keys = keys;
    if (!m_link.Start(dir, [this](uint64_t from, uint64_t type, const uint8_t* d, size_t n) { OnMessage(from, type, d, n); }))
        return false;
    m_quit = false;
    m_thread = std::thread(&ZtGate::Thread, this);
    return true;
}

void ZtGate::Stop() {
    m_link.Stop();  // no more of the node's callbacks: they write to the friends' sockets
    m_quit = true;
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    for (Friend& f : m_friends) Close(f, "the server stops");
    m_friends.clear();
}

ZtGate::Friend* ZtGate::Find(uint64_t node) {
    for (Friend& f : m_friends)
        if (f.node == node && f.udp != INVALID_SOCKET) return &f;
    return nullptr;
}

bool ZtGate::FriendAt(uint32_t ip, uint16_t port, uint64_t& node) {
    std::lock_guard<std::mutex> lock(m_mutex);
    uint64_t key = (uint64_t)ip << 16 | port;
    for (const Friend& f : m_friends)
        if (f.key == key) {
            node = f.node;
            return true;
        }
    return false;
}

bool ZtGate::Welcome(Friend& f) {
    f.udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (f.udp == INVALID_SOCKET) return false;
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = LoopbackOf(htonl((uint32_t)(f.node ^ f.node >> 32)));
    if (bind(f.udp, (sockaddr*)&me, sizeof(me)) != 0) {
        me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // not seen to happen: the friend is then counted as this PC's windows
        if (bind(f.udp, (sockaddr*)&me, sizeof(me)) != 0) {
            closesocket(f.udp);
            f.udp = INVALID_SOCKET;
            return false;
        }
    }
    int len = sizeof(me);
    getsockname(f.udp, (sockaddr*)&me, &len);
    sockaddr_in game{};
    game.sin_family = AF_INET;
    game.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    game.sin_port = htons(m_port);
    if (connect(f.udp, (sockaddr*)&game, sizeof(game)) != 0) {
        closesocket(f.udp);
        f.udp = INVALID_SOCKET;
        return false;
    }
    u_long on = 1;
    ioctlsocket(f.udp, FIONBIO, &on);
    BOOL off = FALSE;  // a datagram of ENet's towards a socket closed meanwhile must not fail the next receive
    DWORD got = 0;
    WSAIoctl(f.udp, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
    f.key = (uint64_t)me.sin_addr.s_addr << 16 | ntohs(me.sin_port);
    return true;
}

void ZtGate::Close(Friend& f, const char* why) {
    if (f.fromCount)  // only one that ENet used: a joiner that took another way probed and went
        LOGI("ZeroTier: %s ушёл (%s): датаграмм ему %u, от него %u", nat::ZtForLog(f.node).c_str(), why, f.toCount, f.fromCount);
    if (f.udp != INVALID_SOCKET) closesocket(f.udp);
    f.udp = INVALID_SOCKET;
}

void ZtGate::OnMessage(uint64_t from, uint64_t type, const uint8_t* data, size_t len) {
    if (type == nat::kZtProbe && len == nat::kZtProbeLen) {
        // Only the code's proof is answered, nothing else: nobody learns there is a server here without the code
        crypto::CodeKeys keys;
        if (!m_keys->Get(keys) || !crypto::ProofValid(keys.probe, 'P', data, data + crypto::kNonceLen)) return;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!Find(from)) {
                if (m_friends.size() >= kMaxFriends) return;
                Friend f;
                f.node = from;
                f.heardMs = NowMs();
                if (!Welcome(f)) return;
                m_friends.push_back(f);
                LOGI("ZeroTier: %s asks the way with the code: answered", nat::ZtForLog(from).c_str());
            }
        }
        uint8_t ack[nat::kZtProbeLen];  // its nonce back with our proof over it
        memcpy(ack, data, crypto::kNonceLen);
        crypto::Proof(keys.probe, 'A', data, ack + crypto::kNonceLen);
        m_link.Send(from, nat::kZtAck, ack, sizeof(ack));
        return;
    }
    if (type == nat::kZtData && len) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Friend* f = Find(from);
        if (!f) return;
        send(f->udp, (const char*)data, (int)len, 0);
        if (!f->fromCount) LOGI("ZeroTier: %s подключается через ZeroTier", nat::ZtForLog(from).c_str());
        ++f->fromCount;
        f->heardMs = NowMs();
    }
}

void ZtGate::Thread() {
    char buf[8192];
    while (!m_quit) {
        std::vector<std::pair<SOCKET, uint64_t>> open;  // only this thread closes them: they stay valid below
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            uint64_t now = NowMs();
            // ENet says something every second: a minute of silence is a friend gone without a word
            for (Friend& f : m_friends)
                if (now - f.heardMs > 60000) Close(f, "silent for a minute");
            std::erase_if(m_friends, [](const Friend& f) { return f.udp == INVALID_SOCKET; });
            for (const Friend& f : m_friends) open.push_back({f.udp, f.node});
        }
        if (open.empty()) {
            Sleep(20);
            continue;
        }
        fd_set r;
        FD_ZERO(&r);
        for (const auto& o : open) FD_SET(o.first, &r);
        timeval tv{0, 20000};
        int ready = select(0, &r, nullptr, nullptr, &tv);
        if (ready < 0) Sleep(20);  // not seen to happen: no loop at full speed meanwhile
        if (ready <= 0) continue;
        for (const auto& [s, node] : open) {
            if (!FD_ISSET(s, &r)) continue;
            uint32_t sent = 0;
            for (;;) {  // every datagram the server sent it meanwhile
                int n = recv(s, buf, sizeof(buf), 0);
                if (n <= 0) break;
                m_link.Send(node, nat::kZtData, buf, (size_t)n);
                ++sent;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            if (Friend* f = Find(node)) f->toCount += sent;
        }
    }
}

}  // namespace coop::server
