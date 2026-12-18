#pragma once
// A skin's vertices with no weight (11.12: 17 of the 266 skins of the packs, 4 vertices of the Families' FAM11): RenderWare
// moves a vertex by the sum of its weights times its bones, and one with none went to the model's middle as soon as the
// body moved, a long spike out of an arm in the F4 window's preview. Mended in the .dff before RenderWare reads it.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::skin {

// Every geometry's vertices whose weights add up to less than 0.99: scaled up to 1, or, with almost none (under 0.01),
// given the bones and the weights of the nearest vertex that has them. The count of vertices mended; a file it cannot
// follow is left as it is.
inline int MendWeights(std::vector<uint8_t>& b) {
    auto u32 = [&](size_t at) {
        uint32_t v;
        memcpy(&v, b.data() + at, 4);
        return v;
    };
    // the chunks between from and to: each(type, start, end) until it says stop; false for a chunk past its parent's end
    auto walk = [&](size_t from, size_t to, auto&& each) {
        while (from + 12 <= to) {
            uint32_t type = u32(from), size = u32(from + 4);
            if (size > to - from - 12) return false;
            if (!each(type, from + 12, from + 12 + size)) return true;
            from += 12 + size;
        }
        return true;
    };
    auto child = [&](size_t from, size_t to, uint32_t want, size_t& f, size_t& e) {
        bool found = false;
        walk(from, to, [&](uint32_t t, size_t cf, size_t ce) {
            if (t == want) f = cf, e = ce, found = true;
            return !found;
        });
        return found;
    };
    int mended = 0;
    size_t cf, ce, lf, le;
    if (!child(0, b.size(), 0x10, cf, ce) || !child(cf, ce, 0x1A, lf, le)) return 0;  // rwID_CLUMP, rwID_GEOMETRYLIST
    walk(lf, le, [&](uint32_t type, size_t gf, size_t ge) {
        if (type != 0x0F) return true;  // rwID_GEOMETRY
        size_t sf, se, xf, xe, kf, ke;
        if (!child(gf, ge, 0x01, sf, se) || se - sf < 16) return true;  // its struct
        uint32_t flags = u32(sf), tris = u32(sf + 4), verts = u32(sf + 8), morphs = u32(sf + 12);
        if (!verts || verts > 65535 || !child(gf, ge, 0x03, xf, xe) || !child(xf, xe, 0x116, kf, ke)) return true;  // rwID_SKIN
        // the positions of its first morph target: past the prelit colours, the texture sets and the triangles
        std::vector<float> pos;
        size_t at = sf + 16;
        if (!(flags & 0x01000000)) {  // rpGEOMETRYNATIVE: no vertex data here
            uint32_t sets = (flags >> 16) & 0xFF;
            if (!sets) sets = (flags & 0x80) ? 2 : (flags & 0x04) ? 1 : 0;  // rpGEOMETRYTEXTURED2, rpGEOMETRYTEXTURED
            at += ((flags & 0x08) ? 4ull * verts : 0) + 8ull * verts * sets + 8ull * tris;  // rpGEOMETRYPRELIT
            if (morphs && at + 24 <= se && u32(at + 16) && at + 24 + 12ull * verts <= se) {  // sphere, hasVertices
                pos.resize(3ull * verts);
                memcpy(pos.data(), b.data() + at + 24, 12ull * verts);
            }
        }
        // the skin: bones, used bones, the most weights of a vertex, then 4 bone numbers and 4 weights a vertex
        if (ke - kf < 4) return true;
        size_t idx = kf + 4 + b[kf + 1], wts = idx + 4ull * verts;
        if (wts + 16ull * verts > ke) return true;
        // the weights through memcpy: the file puts them at any byte, not at a float's alignment
        auto get = [&](uint32_t v, float (&w)[4]) { memcpy(w, b.data() + wts + 16ull * v, 16); };
        auto sum = [&](uint32_t v) {
            float w[4];
            get(v, w);
            float s = 0;
            for (float x : w) s += std::isfinite(x) && x > 0 ? x : 0.0f;
            return s;
        };
        for (uint32_t v = 0; v < verts; ++v) {
            float s = sum(v);
            if (s >= 0.99f) continue;
            float w[4];
            get(v, w);
            if (s >= 0.01f) {
                for (float& x : w) x = std::isfinite(x) && x > 0 ? x / s : 0.0f;
                memcpy(b.data() + wts + 16ull * v, w, 16);
                ++mended;
                continue;
            }
            if (pos.empty()) continue;  // no place to find a neighbour by
            int best = -1;
            float bestD = 0;
            for (uint32_t o = 0; o < verts; ++o) {
                if (o == v || sum(o) < 0.99f) continue;
                float dx = pos[3 * o] - pos[3 * v], dy = pos[3 * o + 1] - pos[3 * v + 1], dz = pos[3 * o + 2] - pos[3 * v + 2];
                float d = dx * dx + dy * dy + dz * dz;
                if (best < 0 || d < bestD) best = (int)o, bestD = d;
            }
            if (best < 0) continue;
            memcpy(b.data() + idx + 4ull * v, b.data() + idx + 4ull * best, 4);
            memcpy(b.data() + wts + 16ull * v, b.data() + wts + 16ull * best, 16);
            ++mended;
        }
        return true;
    });
    return mended;
}

}  // namespace coop::skin
