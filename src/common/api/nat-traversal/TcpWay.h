#pragma once
// A way to the host over TCP, for a joiner no UDP datagram of the host reaches (07.12.2026: a host with a forwarded port
// got every probe of its friend and answered each one, and neither an answer nor a punch of the host came through). ENet
// runs over it unchanged: the joiner's ENet talks to a socket of the tunnel on 127.0.0.1, which passes each datagram to
// the host's TCP port of the game port's number, framed by its length; the host's server passes it on to its game port
// the same way (server/shared/api/tcp-way). The host must take connections on that port: a forward (UPnP maps it with the
// UDP one) or no NAT at all.
#include <enet/enet.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"

namespace coop::nat {

// The joiner says kTcpHello, a nonce (16) and the code's proof over it ('P', crypto::Proof); a server whose code it is
// answers kTcpWelcome and its own proof over the same nonce ('A'), any other closes the connection (protocol 68). Then
// datagrams both ways, each after its length (2 bytes, little-endian).
constexpr const char kTcpHello[] = "SACOOP-TCP3";
constexpr const char kTcpWelcome[] = "SACOOP-TCPOK3";
constexpr size_t kTcpHelloLen = sizeof(kTcpHello) - 1 + crypto::kNonceLen + crypto::kMacLen;
constexpr size_t kTcpWelcomeLen = sizeof(kTcpWelcome) - 1 + crypto::kMacLen;
constexpr size_t kTcpMaxDatagram = 4096;      // ENet's are an MTU at most (1200)
constexpr size_t kTcpMaxQueued = 256 * 1024;  // the other end reads nothing: what comes over it is dropped, as UDP would

// One datagram onto the stream
void TcpFrame(std::string& out, const uint8_t* data, size_t len);
// The whole datagrams at the front of `in` go to `out`, the rest stays. False: a length over kTcpMaxDatagram, the stream
// is not ours
bool TcpUnframe(std::string& in, std::vector<std::string>& out);

class TcpTunnel {
public:
    ~TcpTunnel();
    // Starts connecting to the host and returns at once: Poll() tells how it goes
    bool Begin(const Endpoint& host, const crypto::CodeKeys& keys);
    // 1: the host took us, 0: on the way, -1: no way (Why() says what happened)
    int Poll();
    const std::string& Why() const { return m_why; }
    // A tunnel the host took starts passing datagrams between Local() and the host, on a thread of its own
    bool Open();
    ENetAddress Local() const { return m_local; }
    bool Closed() const { return m_closed; }  // the host's end went away

private:
    void Pump();

    ENetSocket m_tcp = ENET_SOCKET_NULL, m_udp = ENET_SOCKET_NULL;
    int m_state = 0;
    bool m_connected = false;
    uint64_t m_startMs = 0;
    std::string m_hello, m_rx, m_why;
    uint8_t m_nonce[crypto::kNonceLen] = {}, m_key[crypto::kKeyLen] = {};  // the welcome's proof is checked with them
    ENetAddress m_local{};
    std::thread m_thread;
    std::atomic<bool> m_quit{false}, m_closed{false};
};

}  // namespace coop::nat
