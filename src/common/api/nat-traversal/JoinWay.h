#pragma once
// The joiner's way to the host of an invite code. Every address the host may be reached at is probed at once: the
// code's, the ones of the host's own list (its LAN and VPN adapters, its address inside a carrier's NAT) and the ones
// its punches come from. Meanwhile the host learns ours on every signalling server and opens its NAT towards them. The
// address whose answer came back fastest is the way.
#include <enet/enet.h>

#include <atomic>
#include <memory>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/nat-traversal/TcpWay.h"
#include "common/api/nat-traversal/ZtWay.h"

namespace coop::nat {

struct Way {
    ENetAddress server{};                  // where ENet connects
    ENetAddress relay{};                   // the host's TURN relay, when it has one
    bool verified = false;                 // a probe came back from `server`: the way is open
    bool hostKnown = false;                // the host's own list was on a signalling server: it answers probes (0.3.6+)
    bool heard = false;                    // the host said our probes came ("HEARD"): its way to us is the shut one
    bool ztTried = false;                  // our ZeroTier node asked the host's (its "ZT" message came), answered or not
    std::shared_ptr<SignalReplies> told;   // our address on the signalling servers (null: STUN did not tell it)
    // TCP to the code's address (TcpWay.h): the host took it, or it is still on the way (the caller polls it on). Null:
    // no way there
    std::unique_ptr<TcpTunnel> tcp;
    // Through ZeroTier (ZtWay.h), the same way: taken or on the way. Null: the host has no node, or the way was given up
    std::unique_ptr<ZtTunnel> zt;
};

// On the ENet thread of a client with no peer yet, before enet_host_connect: up to 8 s, `quit` ends it at once; up to
// 20 s when only ZeroTier is left. Its intercept stays on `client` and keeps the late answers, punches and STUN replies
// away from ENet. `keys`: the code's (crypto::KeysOfCode). `ztDir` empty: no way through ZeroTier.
Way FindWay(ENetHost* client, const Endpoint& code, const crypto::CodeKeys& keys, const std::atomic<bool>& quit,
            const std::wstring& ztDir);

}  // namespace coop::nat
