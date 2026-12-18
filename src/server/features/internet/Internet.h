#pragma once
#include <enet/enet.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "shared/api/tcp-gate/TcpGate.h"
#include "shared/api/turn-relay/TurnRelay.h"
#include "shared/api/zt-gate/ZtGate.h"

namespace coop::server {

// Internet play without VPN: UPnP port mapping, the public endpoint learned with STUN through the ENet
// socket itself, an invite code, and UDP hole punching towards joiners who announce their endpoint on
// the signalling channel; TCP on the same port for a joiner whom no UDP answer reaches (TcpGate), and a ZeroTier node
// for one whom nothing of ours reaches (ZtGate). One instance per process (ENet's intercept callback has no user data).
class Internet {
public:
    ~Internet() { Stop(); }
    // returns at once, the work runs on a thread; turnSpec: optional relay (see TurnRelay); ztDir: the ZeroTier node's
    // identity
    void Start(ENetHost* host, uint16_t port, const std::string& turnSpec, const std::wstring& ztDir);
    void Stop();
    void Service();                              // network thread: punch packets
    std::string Code();                          // empty until known
    bool TakeNewCode(std::string& code);         // the code became known since the last call
    // a peer ENet sees on a loopback address that came over TCP: the friend's own address
    bool TcpFriend(uint32_t ip, uint16_t port, nat::Endpoint& from) { return m_gate.FriendAt(ip, port, from); }
    // and one that came through ZeroTier: the friend's node
    bool ZtFriend(uint32_t ip, uint16_t port, uint64_t& node) { return m_zt.FriendAt(ip, port, node); }
    // the code's key the connection's key exchange mixes in (crypto::SessionKeys): false until the code is made
    bool AuthKey(uint8_t out[crypto::kKeyLen]) const;

private:
    void Worker();
    void QueuePunch(const std::string& message);
    static int ENET_CALLBACK Intercept(ENetHost* host, ENetEvent* event);

    ENetHost* m_host = nullptr;
    uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_quit{false};
    nat::UpnpResult m_upnp;
    bool m_upnpTcp = false;  // the router forwards the TCP port too
    nat::SignalHub m_signal;
    TurnRelay m_turn;
    TcpGate m_gate;
    ZtGate m_zt;
    bool m_turnEnabled = false;
    nat::CodeKeyBox m_keys;  // the code's (crypto::KeysOfCode): probes with its proof are answered
    std::atomic<uint64_t> m_shapeTag{0};  // nat::ShapeTagOf them: the packets of each look carry it

    std::mutex m_mutex;
    std::string m_code;
    bool m_codeNew = false;
    uint8_t m_txid[12] = {};
    bool m_stunWaiting = false;
    nat::Endpoint m_mapped;
    struct Punch {
        ENetAddress addr;
        int left;
        uint64_t nextMs;
    };
    std::vector<Punch> m_punches;
    std::vector<uint64_t> m_probedFrom;  // addresses whose first probe went to the log (ip << 16 | port)
    std::vector<nat::Endpoint> m_heard;  // internet joiners whose first probe came, for the worker: "HEARD", a trace
    struct Shaping {                     // a joiner the packets of every look go to (PacketShapes.h) for 10 s
        ENetAddress addr;
        uint64_t until, nextMs;
        uint16_t seq;
    };
    std::vector<Shaping> m_shaping;
};

}  // namespace coop::server
