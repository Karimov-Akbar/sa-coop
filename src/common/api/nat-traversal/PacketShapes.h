#pragma once
// The host's packets to a joiner in three looks, to learn whether something on the way reads what is inside them
// (08.12.2026: no packet of one host reached a friend over UDP or TCP, ports 7788 and 443, while the answers of STUN
// servers did). PLAIN is what the mod sends now; STUN looks like a STUN server's answer; RANDOM looks like ciphered
// traffic (a QUIC short header's first byte, the rest without a pattern). Each carries the code's tag and a number, so
// the joiner counts which looks came through. A joiner of an older version consumes STUN (a STUN answer of none of its
// requests) and drops PLAIN and RANDOM in ENet (a peer number it does not have).
#include <cstddef>
#include <cstdint>

#include "common/api/nat-traversal/NatTraversal.h"

namespace coop::nat {

enum Shape : uint8_t { SHAPE_PLAIN, SHAPE_STUN, SHAPE_RANDOM, SHAPE_COUNT };
constexpr size_t kShapeMax = 64;  // the longest packet MakeShape writes

const char* ShapeName(int shape);
// The packet of look `shape` with number `seq` to the joiner at `to` (a STUN answer names it, as a real one does) into
// `out` (kShapeMax bytes); its length
size_t MakeShape(int shape, uint64_t tag, uint16_t seq, const Endpoint& to, uint8_t* out);
// The look of a packet of ours made with `tag`, or -1
int ReadShape(const uint8_t* d, size_t n, uint64_t tag);

}  // namespace coop::nat
