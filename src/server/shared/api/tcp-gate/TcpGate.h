#pragma once
#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"

namespace coop::server {

// 127.b.c.d made of a friend's own address (network order), b from 1 up: never 127.0.0.1
uint32_t LoopbackOf(uint32_t ipNet);

// The host's end of nat::TcpTunnel (common/api/nat-traversal/TcpWay.h): TCP connections on the game port's number. A
// friend that proves the code (TcpWay.h) gets a UDP socket of its own towards the game port, and ENet sees an ordinary peer on
// 127.x.y.z, a loopback address made of the friend's own: three wrong passwords keep that friend out as any other, while
// 127.0.0.1 (this PC's own windows, the relay's friends) is not counted.
class TcpGate {
public:
    ~TcpGate() { Stop(); }
    // false: no TCP port (another program has it)
    bool Start(uint16_t gamePort, const nat::CodeKeyBox* keys);
    void Stop();
    // The friend whose connection ENet sees at ip:port (network order, host order), for the log
    bool FriendAt(uint32_t ip, uint16_t port, nat::Endpoint& from);

private:
    struct Conn {
        SOCKET tcp = INVALID_SOCKET, udp = INVALID_SOCKET;
        nat::Endpoint from;  // the friend as the internet shows it
        uint64_t key = 0;    // its loopback socket: ip << 16 | port
        uint64_t openedMs = 0, heardMs = 0;
        bool welcomed = false;
        std::string in, out;
        uint32_t toCount = 0, fromCount = 0;
    };
    void Thread();
    void Accept(uint64_t now);
    void Serve(Conn& c, bool readable, bool fromGame, uint64_t now);
    bool Welcome(Conn& c, const uint8_t proof[crypto::kMacLen]);
    void Close(Conn& c, const char* why);

    uint16_t m_port = 0;
    const nat::CodeKeyBox* m_keys = nullptr;
    SOCKET m_listen = INVALID_SOCKET;
    std::thread m_thread;
    std::atomic<bool> m_quit{false};
    std::vector<Conn> m_conns;  // the thread's own
    std::mutex m_mutex;
    std::map<uint64_t, nat::Endpoint> m_friends;  // loopback socket (ip << 16 | port) -> the friend
};

}  // namespace coop::server
