#pragma once
#include <enet/enet.h>

#include <cstdint>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/buffer/Buffer.h"

namespace coop::net {

// Reference-counted enet_initialize/enet_deinitialize.
bool Init();
void Shutdown();

// ENet's datagrams of up to 1392 bytes (1420 with IP and UDP) do not pass every line (a VPN, a mobile network, a router
// that drops IP fragments): a reliable packet that never gets through ends the connection 10-20 s later. The two sides
// agree on the smaller MTU of the two (the connect handshake), so either one setting this is enough.
constexpr enet_uint32 kMtu = 1200;
// Through a TURN relay the server went silent from its first large send (the world, a cutscene) until the connection
// ended 10-14 s later (issues #14, #50): there ENet's smallest datagrams and a narrow window (the server keeps at most
// 8 KB unacknowledged towards such a peer: ENet derives its window from the bandwidth the peer announces).
constexpr enet_uint32 kRelayMtu = 576;
constexpr enet_uint32 kRelayBandwidth = 128 * 1024;  // bytes/s
// A phone's line (its client, and the server it hosts): ENet's smallest datagram. On Wi-Fi the full-size ones of a PC
// host were lost for tens of seconds at a time while the small ones passed (acknowledgements came, the reliable packets
// did not: 30.11.2026), and a frame half as long is on the air half as long. The two ends take the smaller MTU.
constexpr enet_uint32 kPhoneMtu = 576;

// ENet takes packets of 32 MB and keeps 32 MB of them waiting for each peer unless told otherwise: one peer filled the
// memory of a 32-bit server or game, and ENet aborts when it gets none. The largest packet of ours is a partner's
// profile (64 KB), the world goes in chunks of 16 KB. Set on every host: a packet over the limit is not sent at all.
constexpr size_t kMaxPacket = 256 * 1024, kMaxWaiting = 4 * 1024 * 1024;
inline void Limit(ENetHost* host) {
    host->maximumPacketSize = kMaxPacket;
    host->maximumWaitingData = kMaxWaiting;
}

// Packet flags for a channel: reliable channels get ENET_PACKET_FLAG_RELIABLE.
uint32_t FlagsForChannel(uint8_t channel);

inline ENetPacket* MakePacket(const void* data, size_t size, uint8_t channel) {
    return enet_packet_create(data, size, FlagsForChannel(channel));
}

inline void Send(ENetPeer* peer, uint8_t channel, const Writer& w) {
    if (!peer) return;
    ENetPacket* p = MakePacket(w.Data(), w.Size(), channel);
    if (p && enet_peer_send(peer, channel, p) != 0) enet_packet_destroy(p);  // a peer going away takes nothing
}

}  // namespace coop::net
