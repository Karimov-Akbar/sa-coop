#include "common/lib/crypto/Crypto.h"

#include <cstring>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include <node/ECC.hpp>
#include <node/Poly1305.hpp>
#include <node/SHA512.hpp>
#include <node/Salsa20.hpp>
#include <node/Utils.hpp>
#pragma clang diagnostic pop

namespace coop::crypto {

namespace {
constexpr uint32_t kCodeRounds = 20000;

void PutLe64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
uint64_t GetLe64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

void Wipe(void* p, size_t n) {
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (n--) *v++ = 0;
}

std::string Hex(const uint8_t* p, size_t n) {
    static const char kDigits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += kDigits[p[i] >> 4], s += kDigits[p[i] & 15];
    return s;
}

// HMAC-SHA-512 with its two key blocks made once: PBKDF2 calls it 20000 times
struct HmacKey {
    uint8_t inner[128], outer[128];
    HmacKey(const void* key, size_t keyLen) {
        uint8_t k[128] = {};
        if (keyLen > sizeof(k)) ZeroTier::SHA512(k, key, (unsigned)keyLen);
        else memcpy(k, key, keyLen);
        for (int i = 0; i < 128; ++i) inner[i] = k[i] ^ 0x36, outer[i] = k[i] ^ 0x5c;
        Wipe(k, sizeof(k));
    }
    ~HmacKey() { Wipe(inner, sizeof(inner)), Wipe(outer, sizeof(outer)); }
    void Mac(const void* msg, size_t msgLen, uint8_t out[64]) const {
        std::vector<uint8_t> buf(128 + (msgLen > 64 ? msgLen : 64));
        memcpy(buf.data(), inner, 128);
        if (msgLen) memcpy(buf.data() + 128, msg, msgLen);
        uint8_t h[64];
        ZeroTier::SHA512(h, buf.data(), (unsigned)(128 + msgLen));
        memcpy(buf.data(), outer, 128);
        memcpy(buf.data() + 128, h, 64);
        ZeroTier::SHA512(out, buf.data(), 128 + 64);
        Wipe(buf.data(), buf.size()), Wipe(h, sizeof(h));
    }
    // a 64-byte message, as PBKDF2's rounds have, without the heap
    void Mac64(const uint8_t msg[64], uint8_t out[64]) const {
        uint8_t buf[192], h[64];
        memcpy(buf, inner, 128);
        memcpy(buf + 128, msg, 64);
        ZeroTier::SHA512(h, buf, sizeof(buf));
        memcpy(buf, outer, 128);
        memcpy(buf + 128, h, 64);
        ZeroTier::SHA512(out, buf, sizeof(buf));
        Wipe(buf, sizeof(buf)), Wipe(h, sizeof(h));
    }
};

void Label(const uint8_t master[64], const char* label, uint8_t* out, size_t n) {
    uint8_t m[64];
    Hmac(master, 64, label, strlen(label), m);
    memcpy(out, m, n);
    Wipe(m, sizeof(m));
}

// Salsa20/20 over the packet: the first 32 bytes of block 0 are the one-time Poly1305 key, the data takes the stream
// from block 1 on (the core's own packets do so: Salsa20::crypt20 drops the rest of a block it started)
void PolyKey(ZeroTier::Salsa20& s, uint8_t key[32]) {
    memset(key, 0, 32);
    s.crypt20(key, key, 32);
}
}  // namespace

void Random(void* out, size_t len) { ZeroTier::Utils::getSecureRandom(out, (unsigned)len); }

bool Equal(const void* a, const void* b, size_t len) {
    const volatile uint8_t* x = (const volatile uint8_t*)a;
    const volatile uint8_t* y = (const volatile uint8_t*)b;
    uint8_t d = 0;
    for (size_t i = 0; i < len; ++i) d |= x[i] ^ y[i];
    return d == 0;
}

void Hmac(const void* key, size_t keyLen, const void* msg, size_t msgLen, uint8_t out[64]) {
    HmacKey(key, keyLen).Mac(msg, msgLen, out);
}

void Pbkdf2(const void* pass, size_t passLen, const void* salt, size_t saltLen, uint32_t rounds, uint8_t* out, size_t outLen) {
    HmacKey k(pass, passLen);
    std::vector<uint8_t> first(saltLen + 4);
    if (saltLen) memcpy(first.data(), salt, saltLen);
    for (uint32_t block = 1; outLen; ++block) {
        first[saltLen] = (uint8_t)(block >> 24), first[saltLen + 1] = (uint8_t)(block >> 16);
        first[saltLen + 2] = (uint8_t)(block >> 8), first[saltLen + 3] = (uint8_t)block;
        uint8_t u[64], t[64];
        k.Mac(first.data(), first.size(), u);
        memcpy(t, u, 64);
        for (uint32_t i = 1; i < rounds; ++i) {
            k.Mac64(u, u);
            for (int j = 0; j < 64; ++j) t[j] ^= u[j];
        }
        size_t n = outLen < 64 ? outLen : 64;
        memcpy(out, t, n);
        out += n, outLen -= n;
        Wipe(u, sizeof(u)), Wipe(t, sizeof(t));
    }
}

CodeKeys KeysOfCode(uint32_t ipNet, uint16_t port, uint64_t secret) {
    CodeKeys k;
    // the secret's 48 bits as 6 bytes, the lowest first; the address as in the code: its 4 bytes in network order, the
    // port with its high byte first
    uint8_t pass[19];
    memcpy(pass, "sacoop-code-3", 13);
    for (int i = 0; i < 6; ++i) pass[13 + i] = (uint8_t)(secret >> (8 * i));
    uint8_t salt[17];
    memcpy(salt, "sacoop-host", 11);
    memcpy(salt + 11, &ipNet, 4);
    salt[15] = (uint8_t)(port >> 8), salt[16] = (uint8_t)port;
    uint8_t master[64];
    Pbkdf2(pass, sizeof(pass), salt, sizeof(salt), kCodeRounds, master, sizeof(master));
    Label(master, "probe", k.probe, kKeyLen);
    Label(master, "signal", k.signal, kKeyLen);
    Label(master, "auth", k.auth, kKeyLen);
    uint8_t topic[12];
    Label(master, "topic", topic, sizeof(topic));
    k.topic = "sacoop3-" + Hex(topic, sizeof(topic));
    Wipe(master, sizeof(master)), Wipe(pass, sizeof(pass));
    k.valid = true;
    return k;
}

void Proof(const uint8_t key[kKeyLen], char kind, const uint8_t nonce[kNonceLen], uint8_t out[kMacLen]) {
    uint8_t msg[1 + kNonceLen], mac[64];
    msg[0] = (uint8_t)kind;
    memcpy(msg + 1, nonce, kNonceLen);
    Hmac(key, kKeyLen, msg, sizeof(msg), mac);
    memcpy(out, mac, kMacLen);
}

bool ProofValid(const uint8_t key[kKeyLen], char kind, const uint8_t nonce[kNonceLen], const uint8_t mac[kMacLen]) {
    uint8_t want[kMacLen];
    Proof(key, kind, nonce, want);
    return Equal(want, mac, kMacLen);
}

std::string SignMessage(const uint8_t key[kKeyLen], const std::string& text) {
    uint8_t mac[64];
    Hmac(key, kKeyLen, text.data(), text.size(), mac);
    return text + " #" + Hex(mac, 16);
}

bool OpenMessage(const uint8_t key[kKeyLen], const std::string& signedText, std::string& text) {
    if (signedText.size() < 34 || signedText.compare(signedText.size() - 34, 2, " #") != 0) return false;
    std::string body = signedText.substr(0, signedText.size() - 34);
    std::string want = SignMessage(key, body);
    if (want.size() != signedText.size() || !Equal(want.data(), signedText.data(), want.size())) return false;
    text = body;
    return true;
}

KexPair NewKexPair() {
    ZeroTier::ECC::Pair p = ZeroTier::ECC::generate();
    KexPair k;
    memcpy(k.priv, p.priv.data, sizeof(k.priv));
    memcpy(k.pub, p.pub.data, kPubLen);  // the Curve25519 half: the exchange needs no more
    Wipe(&p, sizeof(p));
    return k;
}

void SessionKeys(const KexPair& mine, const uint8_t theirPub[kPubLen], const uint8_t* transcript, size_t len,
                 const uint8_t* auth, uint8_t out[64]) {
    ZeroTier::ECC::Private priv;
    memcpy(priv.data, mine.priv, sizeof(priv.data));
    ZeroTier::ECC::Public pub;
    memset(pub.data, 0, sizeof(pub.data));
    memcpy(pub.data, theirPub, kPubLen);  // ECC::agree reads the Curve25519 half alone
    uint8_t shared[64];
    ZeroTier::ECC::agree(priv, pub, shared, sizeof(shared));
    std::vector<uint8_t> msg(transcript, transcript + len);
    if (auth) msg.insert(msg.end(), auth, auth + kKeyLen);
    Hmac(shared, sizeof(shared), msg.data(), msg.size(), out);
    Wipe(shared, sizeof(shared)), Wipe(&priv, sizeof(priv)), Wipe(msg.data(), msg.size());
}

void KexProof(const uint8_t auth[kKeyLen], const uint8_t* transcript, size_t len, uint8_t out[kMacLen]) {
    std::vector<uint8_t> msg(10 + len);
    memcpy(msg.data(), "kex-server", 10);
    memcpy(msg.data() + 10, transcript, len);
    uint8_t mac[64];
    Hmac(auth, kKeyLen, msg.data(), msg.size(), mac);
    memcpy(out, mac, kMacLen);
}

void Channel::Begin(const uint8_t sendKey[kKeyLen], const uint8_t receiveKey[kKeyLen]) {
    Reset();
    memcpy(m_send, sendKey, kKeyLen);
    memcpy(m_receive, receiveKey, kKeyLen);
    m_on = true;
}

void Channel::Reset() {
    Wipe(m_send, sizeof(m_send)), Wipe(m_receive, sizeof(m_receive));
    m_on = false, m_sent = 0, m_top = 0;
    memset(m_seen, 0, sizeof(m_seen));
}

void Channel::Seal(const uint8_t* data, size_t len, std::vector<uint8_t>& out) {
    out.resize(8 + len + kMacLen);
    uint64_t n = ++m_sent;
    PutLe64(out.data(), n);
    ZeroTier::Salsa20 s(m_send, out.data());  // the counter's 8 bytes are the nonce
    uint8_t polyKey[32];
    PolyKey(s, polyKey);
    if (len) s.crypt20(data, out.data() + 8, (unsigned)len);
    ZeroTier::Poly1305::compute(out.data() + 8 + len, out.data(), (unsigned)(8 + len), polyKey);
    Wipe(polyKey, sizeof(polyKey));
}

bool Channel::Open(const uint8_t* data, size_t len, std::vector<uint8_t>& out) {
    if (!m_on || len < kSealOverhead) return false;
    uint64_t n = GetLe64(data);
    if (n == 0) return false;
    uint64_t back = m_top - n;  // how far below the newest, when it is not newer
    if (n <= m_top && (back >= kWindowWords * 64 || (m_seen[back / 64] >> (back % 64)) & 1)) return false;
    size_t body = len - kSealOverhead;
    ZeroTier::Salsa20 s(m_receive, data);
    uint8_t polyKey[32], mac[kMacLen];
    PolyKey(s, polyKey);
    ZeroTier::Poly1305::compute(mac, data, (unsigned)(8 + body), polyKey);
    Wipe(polyKey, sizeof(polyKey));
    if (!Equal(mac, data + 8 + body, kMacLen)) return false;
    out.resize(body);
    if (body) s.crypt20(data + 8, out.data(), (unsigned)body);
    if (n > m_top) {  // the window moves up: bit i becomes bit i + shift
        uint64_t shift = n - m_top;
        if (shift >= kWindowWords * 64) {
            memset(m_seen, 0, sizeof(m_seen));
        } else {
            size_t words = (size_t)(shift / 64), bits = (size_t)(shift % 64);
            for (size_t i = kWindowWords; i-- > 0;) {
                uint64_t hi = i >= words ? m_seen[i - words] : 0;
                uint64_t lo = i >= words + 1 ? m_seen[i - words - 1] : 0;
                m_seen[i] = bits ? (hi << bits) | (lo >> (64 - bits)) : hi;
            }
        }
        m_top = n;
        m_seen[0] |= 1;
    } else {
        m_seen[back / 64] |= 1ull << (back % 64);
    }
    return true;
}

}  // namespace coop::crypto
