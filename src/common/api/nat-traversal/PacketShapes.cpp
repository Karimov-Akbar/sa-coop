#include "common/api/nat-traversal/PacketShapes.h"

#include <cstring>

namespace coop::nat {

namespace {
constexpr char kPlainMagic[] = "SACOOP-SHAPE";
constexpr size_t kPlainLen = sizeof(kPlainMagic) - 1 + 8 + 1 + 2;
constexpr size_t kStunLen = 20 + 12 + 8;  // header, XOR-MAPPED-ADDRESS, FINGERPRINT
constexpr size_t kRandomLen = 48;

uint64_t Mix(uint64_t x) {  // splitmix64
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

uint32_t Crc32(const uint8_t* d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= d[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

void Put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
void Put32(uint8_t* p, uint32_t v) { Put16(p, (uint16_t)(v >> 16)), Put16(p + 2, (uint16_t)v); }
}  // namespace

const char* ShapeName(int shape) {
    switch (shape) {
        case SHAPE_PLAIN: return "plain";
        case SHAPE_STUN: return "STUN";
        case SHAPE_RANDOM: return "random";
        default: return "?";
    }
}

size_t MakeShape(int shape, uint64_t tag, uint16_t seq, const Endpoint& to, uint8_t* out) {
    if (shape == SHAPE_PLAIN) {
        size_t m = sizeof(kPlainMagic) - 1;
        memcpy(out, kPlainMagic, m);
        memcpy(out + m, &tag, 8);
        out[m + 8] = SHAPE_PLAIN;
        memcpy(out + m + 9, &seq, 2);
        return kPlainLen;
    }
    if (shape == SHAPE_STUN) {
        // a Binding Success Response as a STUN server sends it: the transaction id carries the tag and the number
        Put16(out, 0x0101);
        Put16(out + 2, (uint16_t)(kStunLen - 20));
        Put32(out + 4, 0x2112A442);
        memcpy(out + 8, &tag, 8);
        out[16] = SHAPE_STUN;
        memcpy(out + 17, &seq, 2);
        out[19] = 0;
        Put16(out + 20, 0x0020);  // XOR-MAPPED-ADDRESS
        Put16(out + 22, 8);
        out[24] = 0, out[25] = 0x01;
        Put16(out + 26, (uint16_t)(to.port ^ 0x2112));
        const uint8_t* ip = (const uint8_t*)&to.ip;  // network order
        const uint8_t cookie[4] = {0x21, 0x12, 0xA4, 0x42};
        for (int i = 0; i < 4; ++i) out[28 + i] = ip[i] ^ cookie[i];
        Put16(out + 32, 0x8028);  // FINGERPRINT: CRC-32 of what is before it, with the length that counts it
        Put16(out + 34, 4);
        Put32(out + 36, Crc32(out, 32) ^ 0x5354554Eu);
        return kStunLen;
    }
    if (shape == SHAPE_RANDOM) {
        uint64_t key = Mix(tag), check = Mix(tag ^ ((uint64_t)seq << 48) ^ 0x5A);
        uint64_t fill = Mix(check);
        for (size_t i = 0; i < kRandomLen; i += 8, fill = Mix(fill)) memcpy(out + i, &fill, 8);
        // a QUIC short header's first byte; for ENet of an older joiner a peer number of 0x800 and up, which it lacks
        out[0] = (uint8_t)(0x48 | ((uint8_t)fill & 0x30));
        uint16_t s = (uint16_t)(seq ^ (uint16_t)key);
        memcpy(out + 2, &s, 2);
        memcpy(out + 4, &check, 8);
        return kRandomLen;
    }
    return 0;
}

int ReadShape(const uint8_t* d, size_t n, uint64_t tag) {
    if (n == kPlainLen && !memcmp(d, kPlainMagic, sizeof(kPlainMagic) - 1)) {
        size_t m = sizeof(kPlainMagic) - 1;
        return !memcmp(d + m, &tag, 8) && d[m + 8] == SHAPE_PLAIN ? SHAPE_PLAIN : -1;
    }
    if (n == kStunLen && IsStunPacket(d, n) && d[0] == 0x01 && d[1] == 0x01)
        return !memcmp(d + 8, &tag, 8) && d[16] == SHAPE_STUN ? SHAPE_STUN : -1;
    if (n == kRandomLen && (d[0] & 0xCF) == 0x48) {
        uint16_t s;
        uint64_t check;
        memcpy(&s, d + 2, 2);
        memcpy(&check, d + 4, 8);
        uint16_t seq = (uint16_t)(s ^ (uint16_t)Mix(tag));
        return check == Mix(tag ^ ((uint64_t)seq << 48) ^ 0x5A) ? SHAPE_RANDOM : -1;
    }
    return -1;
}

}  // namespace coop::nat
