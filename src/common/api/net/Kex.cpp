#include "common/api/net/Kex.h"

#include <cstring>

#include "common/config/version/Version.h"

namespace coop::net {

namespace {
// what both ends' keys are made over: the two keys, nonces and the flags, in this order
std::vector<uint8_t> Transcript(const KexHello& h, const KexReply& r) {
    std::vector<uint8_t> t;
    const char kLabel[] = "sacoop-kex1";
    t.insert(t.end(), kLabel, kLabel + sizeof(kLabel) - 1);
    t.insert(t.end(), h.pub, h.pub + sizeof(h.pub));
    t.insert(t.end(), h.nonce, h.nonce + sizeof(h.nonce));
    t.push_back(h.flags);
    t.insert(t.end(), r.pub, r.pub + sizeof(r.pub));
    t.insert(t.end(), r.nonce, r.nonce + sizeof(r.nonce));
    return t;
}
}  // namespace

void KexHello::Write(Writer& w) const {
    w.U32(protocol);
    w.U8(version);
    w.Raw(pub, sizeof(pub));
    w.Raw(nonce, sizeof(nonce));
    w.U8(flags);
}

bool KexHello::Read(Reader& r) {
    protocol = r.U32();
    version = r.U8();
    r.Raw(pub, sizeof(pub));
    r.Raw(nonce, sizeof(nonce));
    flags = r.U8();
    return r.Ok();
}

void KexReply::Write(Writer& w) const {
    w.U8(version);
    w.Raw(pub, sizeof(pub));
    w.Raw(nonce, sizeof(nonce));
    w.Raw(proof, sizeof(proof));
}

bool KexReply::Read(Reader& r) {
    version = r.U8();
    r.Raw(pub, sizeof(pub));
    r.Raw(nonce, sizeof(nonce));
    r.Raw(proof, sizeof(proof));
    return r.Ok();
}

KexHello NewKexHello(const crypto::KexPair& pair, bool byCode) {
    KexHello h;
    h.protocol = kProtocolVersion;
    h.version = kKexVersion;
    memcpy(h.pub, pair.pub, sizeof(h.pub));
    crypto::Random(h.nonce, sizeof(h.nonce));
    h.flags = byCode ? kKexByCode : 0;
    return h;
}

void ServerAnswer(const KexHello& hello, const uint8_t* auth, KexReply& reply, crypto::Channel& channel) {
    crypto::KexPair mine = crypto::NewKexPair();
    reply = KexReply{};
    reply.version = kKexVersion;
    memcpy(reply.pub, mine.pub, sizeof(reply.pub));
    crypto::Random(reply.nonce, sizeof(reply.nonce));
    const uint8_t* key = (hello.flags & kKexByCode) ? auth : nullptr;
    std::vector<uint8_t> t = Transcript(hello, reply);
    if (key) crypto::KexProof(key, t.data(), t.size(), reply.proof);
    uint8_t keys[64];
    crypto::SessionKeys(mine, hello.pub, t.data(), t.size(), key, keys);
    channel.Begin(keys + 32, keys);  // the server sends with the second, takes the client's with the first
    memset(keys, 0, sizeof(keys));
    memset(mine.priv, 0, sizeof(mine.priv));
}

bool ClientFinish(const crypto::KexPair& mine, const KexHello& hello, const KexReply& reply, const uint8_t* auth,
                  crypto::Channel& channel) {
    if (reply.version != kKexVersion) return false;
    std::vector<uint8_t> t = Transcript(hello, reply);
    if (auth) {
        uint8_t want[crypto::kMacLen];
        crypto::KexProof(auth, t.data(), t.size(), want);
        if (!crypto::Equal(want, reply.proof, sizeof(want))) return false;
    }
    uint8_t keys[64];
    crypto::SessionKeys(mine, reply.pub, t.data(), t.size(), auth, keys);
    channel.Begin(keys, keys + 32);
    memset(keys, 0, sizeof(keys));
    return true;
}

}  // namespace coop::net
