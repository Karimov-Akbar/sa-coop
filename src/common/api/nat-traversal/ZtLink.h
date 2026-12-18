#pragma once
// A ZeroTier node inside the game or the server: the core of ZeroTier One (third_party/zerotier), for the way left when
// the network between two players keeps one side's packets out (08.12.2026: the host got every probe of its friend and
// answered each, and nothing of the host reached the friend, UDP or TCP, by any port or look; with the ZeroTier program
// on both they played). Only VL1 user messages: no virtual network, no adapter, no controller, no account. A node talks
// to the other straight when their NATs let it, else through ZeroTier's roots, which forward what neither side can send
// to the other. The core learns a direct path only from an answer that came back on it, so a way open in one direction
// alone stays relayed.
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/lib/crypto/Crypto.h"

namespace coop::nat {

// Our user messages: the joiner's probe and the host's answer (the code's tag, 8 bytes, and a nonce, 4), a datagram of
// ENet either way
// Protocol 68: the probe is a nonce (its first 4 bytes the ms since the tunnel began, then the tunnel's own 12) and the
// code's proof over it ('P', crypto::Proof); the answer the same nonce and the server's proof ('A'). Up to 0.3.6's 12th
// test build they carried the code's tag (types ...01 and ...02, which nobody answers now).
constexpr uint64_t kZtProbe = 0x5341434F4F500004ull, kZtAck = 0x5341434F4F500005ull, kZtData = 0x5341434F4F500003ull;
constexpr size_t kZtProbeLen = crypto::kNonceLen + crypto::kMacLen;
constexpr size_t kZtMaxDatagram = 4096;  // ENet's are an MTU at most (1200)

// "ZT 1a2b3c4d5e" on the code's signalling channel: the host's node
std::string ZtMessage(uint64_t node);
bool ParseZtMessage(const std::string& message, uint64_t& node);
// The node's first four digits, for the log: players post theirs
std::string ZtForLog(uint64_t node);

class ZtLink {
public:
    // On the node's thread: a user message from another node
    using OnMessage = std::function<void(uint64_t from, uint64_t type, const uint8_t* data, size_t len)>;
    ~ZtLink() { Stop(); }
    // Starts the node on a thread of its own and returns at once. Its identity is made anew there (0.1-2 s): one kept
    // in a game folder would go with the folder to a friend, and the roots take two live nodes of one address for one,
    // which cuts both. `dir` keeps only the roots' list, when they sign a newer one.
    bool Start(const std::wstring& dir, OnMessage onMessage);
    void Stop();
    uint64_t Address() const { return m_address; }  // 0 until the node exists
    bool Online() const { return m_online; }         // a root answered it
    const char* Failure() const { return m_failure; }  // why there is no node; null while there may be one
    // From any thread, the node's own too (a reply from OnMessage goes when it returns)
    void Send(uint64_t to, uint64_t type, const void* data, size_t len);
    // How `peer` is reached now, for the log
    std::string WayTo(uint64_t peer);

private:
    struct Hooks;  // the node's callbacks (ZtLink.cpp)
    friend struct Hooks;
    void Thread();

    std::wstring m_dir;
    uintptr_t m_socket = ~(uintptr_t)0;
    OnMessage m_onMessage;
    std::thread m_thread;
    std::atomic<bool> m_quit{false}, m_online{false};
    std::atomic<uint64_t> m_address{0};
    std::atomic<const char*> m_failure{nullptr};
    std::atomic<unsigned long> m_threadId{0};
    volatile int64_t m_deadline = 0;
    std::mutex m_nodeMutex;  // the node against its deletion: Send() and WayTo() of other threads
    void* m_node = nullptr;  // ZT_Node
    struct Out {
        uint64_t to, type;
        std::vector<uint8_t> data;
    };
    std::mutex m_outMutex;
    std::vector<Out> m_out;  // sent on the node's thread: what OnMessage answered
};

}  // namespace coop::nat
