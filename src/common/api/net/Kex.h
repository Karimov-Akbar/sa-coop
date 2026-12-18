#pragma once
// The connection's key exchange (protocol 68, 08.12.2026): the first packet of a connection, before the Hello, and the
// sealing of every packet after it (common/lib/crypto). Every way to the server ends in ENet (direct, TCP, ZeroTier, the
// relay, a LAN address), so it is done here once for all of them.
//
// The client's first packet is a plain C_HELLO: u32 protocol (first, as in every Hello: an older server reads it and
// says the versions differ), u8 kKexVersion, its public key (32), its nonce (16), u8 flags. The server answers a plain
// S_KEX: u8 kKexVersion, its public key (32), its nonce (16), its proof of the code (16). Both make the connection's two
// keys from the two keys and those bytes, and with kKexByCode the code's auth key in them: a server without the code
// cannot agree on them (the client's check of its proof says so first), nor can anybody between the two. A client that
// came by address (LAN, "ip:port") has no code: its connection is sealed against whoever listens, not against one who
// stands in between. From then on every packet both ways is sealed, the Hello with its password the first of them.
#include <cstdint>
#include <vector>

#include "common/lib/buffer/Buffer.h"
#include "common/lib/crypto/Crypto.h"

namespace coop::net {

constexpr uint8_t kKexVersion = 1;
constexpr uint8_t kKexByCode = 1;  // the client came with the invite code: the code's auth key is in the keys

struct KexHello {
    uint32_t protocol = 0;
    uint8_t version = 0;
    uint8_t pub[crypto::kPubLen] = {};
    uint8_t nonce[crypto::kNonceLen] = {};
    uint8_t flags = 0;
    void Write(Writer& w) const;  // after the message id
    bool Read(Reader& r);         // after the message id
};

struct KexReply {
    uint8_t version = 0;
    uint8_t pub[crypto::kPubLen] = {};
    uint8_t nonce[crypto::kNonceLen] = {};
    uint8_t proof[crypto::kMacLen] = {};
    void Write(Writer& w) const;
    bool Read(Reader& r);
};

// the client's hello for a new connection: `pair` is kept for ClientFinish
KexHello NewKexHello(const crypto::KexPair& pair, bool byCode);
// The server's answer to a hello and its end of the connection. `auth`: its code's key, null when it has no code (a LAN
// server); used only for a client that came with a code.
void ServerAnswer(const KexHello& hello, const uint8_t* auth, KexReply& reply, crypto::Channel& channel);
// The client's end, from the answer: false when the server did not prove the code (`auth` given: the client came with
// it) or answered with another exchange's version
bool ClientFinish(const crypto::KexPair& mine, const KexHello& hello, const KexReply& reply, const uint8_t* auth,
                  crypto::Channel& channel);

}  // namespace coop::net
