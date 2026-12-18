#pragma once
// ENet's UDP over Steam (Steam.h). The joining game's ENet connects to a local port of the tunnel, which carries its
// datagrams to the host's Steam id and back. The host's gate hands each lobby member's datagrams to the server as UDP
// from an address of its own (127.x.y.z, as the server's TCP gate does): the server keeps telling players apart by
// address (a wrong password holds one address a minute), and the host's own game on 127.0.0.1 stays apart from them.
#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <thread>
#include <utility>
#include <vector>

#include <enet/enet.h>

namespace coop::steam {

// How a datagram goes to a Steam id and comes from one: Steam's messages in the game, a fake one in the tests
struct Carrier {
    virtual ~Carrier() = default;
    virtual bool Send(uint64_t to, const void* data, uint32_t len) = 0;
    virtual void Receive(std::vector<std::pair<uint64_t, std::vector<uint8_t>>>& out) = 0;
    virtual bool Allowed(uint64_t from) = 0;  // the host's gate: a member of its lobby
    virtual void Forget(uint64_t peer) = 0;
};
Carrier& SteamCarrier();

class Tunnel {
public:
    Tunnel(uint64_t host, Carrier& carrier = SteamCarrier());
    ~Tunnel();
    bool Ok() const { return m_sock != INVALID_SOCKET; }
    ENetAddress Local() const;  // where ENet connects: 127.0.0.1 and the tunnel's port

private:
    void Run();
    Carrier& m_carrier;
    uint64_t m_host;
    SOCKET m_sock = INVALID_SOCKET;
    uint16_t m_port = 0;
    std::atomic<bool> m_quit{false};
    std::thread m_thread;
};

class Gate {
public:
    Gate(uint16_t serverPort, Carrier& carrier = SteamCarrier());
    ~Gate();
    size_t Players() const { return m_count; }

private:
    struct Peer {
        SOCKET sock = INVALID_SOCKET;
        uint64_t heardMs = 0;
    };
    void Run();
    SOCKET Open(uint64_t player);
    Carrier& m_carrier;
    uint16_t m_serverPort;
    std::map<uint64_t, Peer> m_peers;  // the gate's thread alone
    std::atomic<size_t> m_count{0};
    std::atomic<bool> m_quit{false};
    std::thread m_thread;
};

}  // namespace coop::steam
