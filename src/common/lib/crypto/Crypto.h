#pragma once
// The protection of a game between players (protocol 68, 08.12.2026): what proves an invite code and seals the game's
// traffic. The primitives are the ZeroTier core's (third_party/zerotier, built into coop.asi and coop-server.exe for its
// way already): Curve25519 for the key exchange, Salsa20/20 with Poly1305 for the packets, SHA-512 for HMAC and the
// code's slow key derivation. The phone's port has the same core and must make the same bytes.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace coop::crypto {

constexpr size_t kKeyLen = 32, kMacLen = 16, kNonceLen = 16, kPubLen = 32;
constexpr size_t kSealOverhead = 8 + kMacLen;  // the packet's counter and its MAC

// The system's random source through the ZeroTier core's (it adds its own Salsa20 over it)
void Random(void* out, size_t len);
// Equal in time that does not depend on where they differ
bool Equal(const void* a, const void* b, size_t len);
void Hmac(const void* key, size_t keyLen, const void* msg, size_t msgLen, uint8_t out[64]);  // HMAC-SHA-512
// PBKDF2-HMAC-SHA-512
void Pbkdf2(const void* pass, size_t passLen, const void* salt, size_t saltLen, uint32_t rounds, uint8_t* out, size_t outLen);

// What an invite code gives the host and whoever has the code. The code carries 48 bits of secret: they go through
// 20000 rounds of PBKDF2 with the host's address in the code as salt, so the channel's name, a probe or a packet seen on
// the way gives the secret back only after 2^48 of those (a moment for both ends: about 30 ms).
struct CodeKeys {
    bool valid = false;
    uint8_t probe[kKeyLen] = {};   // the proofs of a probe and its answer (UDP, TCP, ZeroTier)
    uint8_t signal[kKeyLen] = {};  // the signatures of the channel's messages
    uint8_t auth[kKeyLen] = {};    // mixed into the connection's keys: only the code's server and players agree on them
    std::string topic;             // the channel's name on the signalling servers ("sacoop3-" and 24 hex digits)
};
CodeKeys KeysOfCode(uint32_t ipNet, uint16_t port, uint64_t secret);

// A proof of the code's keys over a nonce: 'P' a joiner's probe, 'A' the server's answer to it. Who has not the keys
// makes neither, and one seen on the way proves nothing for another nonce.
void Proof(const uint8_t key[kKeyLen], char kind, const uint8_t nonce[kNonceLen], uint8_t out[kMacLen]);
bool ProofValid(const uint8_t key[kKeyLen], char kind, const uint8_t nonce[kNonceLen], const uint8_t mac[kMacLen]);

// A channel message signed: "<text> #<32 hex digits>"; Open takes the text back when the signature is right
std::string SignMessage(const uint8_t key[kKeyLen], const std::string& text);
bool OpenMessage(const uint8_t key[kKeyLen], const std::string& signedText, std::string& text);

// The connection's key exchange (Curve25519, a pair for each connection)
struct KexPair {
    uint8_t priv[64] = {};  // the core's private set: Curve25519 first, Ed25519 (unused) after
    uint8_t pub[kPubLen] = {};
};
KexPair NewKexPair();
// The connection's two keys: [0, 32) the joiner's packets, [32, 64) the server's. From both keys, the exchange's bytes
// (both sides' keys, nonces and flags) and the code's auth key when the joiner came with the code (null: by address).
void SessionKeys(const KexPair& mine, const uint8_t theirPub[kPubLen], const uint8_t* transcript, size_t len,
                 const uint8_t* auth, uint8_t out[64]);
// The server's proof that it has the code: over the exchange's bytes
void KexProof(const uint8_t auth[kKeyLen], const uint8_t* transcript, size_t len, uint8_t out[kMacLen]);

// One connection's packets both ways: [counter, 8 bytes][Salsa20/20 of the data][Poly1305 of both]. The counter is the
// nonce (each key is this connection's alone); one already opened, or older than the 65536 before the newest, is refused.
// The counter is one for all of ENet's channels, and a reliable packet ENet holds back while the line stalls comes after
// state packets sealed later: with 1024 a phone dropped three of the host's events after a stall of 2.5 s (15.12.2026).
// ENet drops a peer after 20 s without answers, and no game seals 3000 packets a second.
class Channel {
public:
    void Begin(const uint8_t sendKey[kKeyLen], const uint8_t receiveKey[kKeyLen]);
    void Reset();
    bool On() const { return m_on; }
    void Seal(const uint8_t* data, size_t len, std::vector<uint8_t>& out);
    bool Open(const uint8_t* data, size_t len, std::vector<uint8_t>& out);

private:
    bool m_on = false;
    uint8_t m_send[kKeyLen] = {}, m_receive[kKeyLen] = {};
    uint64_t m_sent = 0;      // the last counter sealed
    uint64_t m_top = 0;       // the newest counter opened
    static constexpr size_t kWindowWords = 1024;  // 65536 counters
    uint64_t m_seen[kWindowWords] = {};          // bit i: counter m_top - i came
};

}  // namespace coop::crypto
