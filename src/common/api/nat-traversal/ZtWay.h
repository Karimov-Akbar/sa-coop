#pragma once
// The joiner's way to the host through ZeroTier (ZtLink.h), for a host whose packets do not reach the joiner at all,
// by UDP or TCP, by any port or look (08.12.2026). The host's node comes on the code's channel ("ZT ..."), ours asks it
// with the code's tag, and ENet runs unchanged over a socket of ours on 127.0.0.1, as over the TCP way (TcpWay.h); the
// host's server passes each datagram on to its game port (server/shared/api/zt-gate).
#include <enet/enet.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "common/api/nat-traversal/ZtLink.h"

namespace coop::nat {

class ZtTunnel {
public:
    ~ZtTunnel();
    // Starts our node (identity in `dir`) and returns at once; the probes go to `host`, the host's node
    bool Begin(const std::wstring& dir, const crypto::CodeKeys& keys, uint64_t host);
    uint64_t Host() const { return m_host; }
    // 1: the host answered a probe, 0: on the way, -1: no way (Why() says what happened). The probes go from here:
    // polled every few milliseconds, as FindWay and the client's network thread do
    int Poll();
    const char* Why() const { return m_why; }
    uint32_t Rtt() const { return m_rtt; }  // the first answer's round trip
    // A tunnel the host took passes datagrams between Local() and the host's node from now, on a thread of its own
    bool Open();
    ENetAddress Local() const { return m_local; }
    std::string WayToHost() { return m_link.WayTo(m_host); }

private:
    void OnMessage(uint64_t from, uint64_t type, const uint8_t* data, size_t len);  // the node's thread
    void Pump();                                                                    // ENet's datagrams to the host

    ZtLink m_link;
    uint64_t m_host = 0, m_startMs = 0, m_nextProbeMs = 0;
    uint8_t m_key[crypto::kKeyLen] = {}, m_salt[12] = {};  // the code's probe key; this tunnel's part of every nonce
    std::atomic<int> m_state{0};
    const char* m_why = "";
    std::atomic<uint32_t> m_rtt{0};
    ENetSocket m_udp = ENET_SOCKET_NULL;
    ENetAddress m_local{};
    std::atomic<uint64_t> m_game{0};  // ENet's socket (ip << 16 | port): the first that sent to Local()
    std::atomic<bool> m_quit{false};
    std::thread m_thread;
};

}  // namespace coop::nat
