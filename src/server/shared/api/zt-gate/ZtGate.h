#pragma once
#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/ZtLink.h"

namespace coop::server {

// The host's end of nat::ZtTunnel (common/api/nat-traversal/ZtWay.h): our ZeroTier node. A friend's node that says the
// code's tag gets a UDP socket of its own towards the game port, and ENet sees an ordinary peer on a 127.x.y.z made of
// that node, as a friend over TCP (TcpGate.h): three wrong passwords keep it out as any other.
class ZtGate {
public:
    ~ZtGate() { Stop(); }
    // Starts the node (its identity in `dir`) and returns at once. False: no socket for it
    bool Start(uint16_t gamePort, const nat::CodeKeyBox* keys, const std::wstring& dir);
    void Stop();
    uint64_t Address() const { return m_link.Address(); }  // 0 until the node exists
    const char* Failure() const { return m_link.Failure(); }
    // The friend's node whose datagrams ENet sees at ip:port (network order, host order), for the log
    bool FriendAt(uint32_t ip, uint16_t port, uint64_t& node);

private:
    struct Friend {
        uint64_t node = 0;
        SOCKET udp = INVALID_SOCKET;  // its own socket towards the game port
        uint64_t key = 0;             // that socket: ip << 16 | port
        uint64_t heardMs = 0;
        uint32_t toCount = 0, fromCount = 0;
    };
    void OnMessage(uint64_t from, uint64_t type, const uint8_t* data, size_t len);  // the node's thread
    void Thread();                                                                  // the server's datagrams to the nodes
    Friend* Find(uint64_t node);                                                    // m_mutex held
    bool Welcome(Friend& f);
    void Close(Friend& f, const char* why);  // m_mutex held

    nat::ZtLink m_link;
    uint16_t m_port = 0;
    const nat::CodeKeyBox* m_keys = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_quit{false};
    // the node's thread adds friends and writes to their sockets, ours reads them and closes the silent ones
    std::mutex m_mutex;
    std::vector<Friend> m_friends;
};

}  // namespace coop::server
