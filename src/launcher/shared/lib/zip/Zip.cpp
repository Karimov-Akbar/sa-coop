#include "shared/lib/zip/Zip.h"

#include <windows.h>

#include <cstring>

#include "common/lib/util/Util.h"

namespace coop::launcher::zip {

namespace {

uint16_t U16(const char* p) { return (uint16_t)((uint8_t)p[0] | (uint8_t)p[1] << 8); }
uint32_t U32(const char* p) { return (uint32_t)U16(p) | (uint32_t)U16(p + 2) << 16; }
uint64_t U64(const char* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }

// ---------------------------------------------------------------- inflate

struct Bits {
    const uint8_t* p;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    // only whole bytes as they are needed: at a stored block the bits left are of the current byte
    bool Need(int k) {
        while (cnt < k) {
            if (pos >= n) return false;
            buf |= (uint32_t)p[pos++] << cnt;
            cnt += 8;
        }
        return true;
    }
    uint32_t Take(int k) {
        uint32_t v = buf & ((1u << k) - 1);
        buf >>= k;
        cnt -= k;
        return v;
    }
};

struct Huff {
    uint16_t count[16];
    uint16_t sym[320];
};

bool Build(Huff& h, const uint8_t* len, int n) {
    memset(h.count, 0, sizeof h.count);
    for (int i = 0; i < n; ++i) h.count[len[i]]++;
    int left = 1;
    for (int l = 1; l < 16; ++l) {
        left <<= 1;
        left -= h.count[l];
        if (left < 0) return false;  // over-subscribed
    }
    uint16_t offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; ++l) offs[l + 1] = offs[l] + h.count[l];
    for (int s = 0; s < n; ++s)
        if (len[s]) h.sym[offs[len[s]]++] = (uint16_t)s;
    return true;
}

int Decode(Bits& b, const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; ++l) {
        if (!b.Need(1)) return -1;
        code |= (int)b.Take(1);
        int count = h.count[l];
        if (code - count < first) return h.sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

constexpr uint16_t kLenBase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                  2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// The output with its last 32 KB kept for back-references; it goes to the sink in pieces.
struct Window {
    const std::function<bool(const uint8_t*, size_t)>& out;
    std::vector<uint8_t> w = std::vector<uint8_t>(1 << 17);
    size_t have = 0, sent = 0;
    bool failed = false;
    void Flush() {
        if (have > sent && !out(w.data() + sent, have - sent)) failed = true;
        sent = have;
    }
    void Put(uint8_t c) {
        if (have == w.size()) {
            Flush();
            memmove(w.data(), w.data() + have - 32768, 32768);
            have = sent = 32768;
        }
        w[have++] = c;
    }
};

bool Codes(Bits& b, Window& o, const Huff& lens, const Huff& dists) {
    for (;;) {
        int sym = Decode(b, lens);
        if (sym < 0) return false;
        if (sym < 256) {
            o.Put((uint8_t)sym);
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            if (!b.Need(kLenExtra[sym])) return false;
            int len = kLenBase[sym] + (int)b.Take(kLenExtra[sym]);
            int ds = Decode(b, dists);
            if (ds < 0 || ds >= 30) return false;
            if (!b.Need(kDistExtra[ds])) return false;
            size_t dist = kDistBase[ds] + b.Take(kDistExtra[ds]);
            if (dist > o.have) return false;  // before the start of the output
            for (int i = 0; i < len; ++i) o.Put(o.w[o.have - dist]);
        }
        if (o.failed) return false;
    }
}

bool Dynamic(Bits& b, Window& o) {
    static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    if (!b.Need(14)) return false;
    int nlen = (int)b.Take(5) + 257, ndist = (int)b.Take(5) + 1, ncode = (int)b.Take(4) + 4;
    if (nlen > 286 || ndist > 30) return false;
    uint8_t lengths[320] = {};
    for (int i = 0; i < ncode; ++i) {
        if (!b.Need(3)) return false;
        lengths[kOrder[i]] = (uint8_t)b.Take(3);
    }
    Huff code;
    if (!Build(code, lengths, 19)) return false;
    memset(lengths, 0, sizeof lengths);
    for (int i = 0; i < nlen + ndist;) {
        int sym = Decode(b, code);
        if (sym < 0) return false;
        if (sym < 16) {
            lengths[i++] = (uint8_t)sym;
            continue;
        }
        uint8_t value = 0;
        int repeat;
        if (sym == 16) {
            if (i == 0 || !b.Need(2)) return false;
            value = lengths[i - 1];
            repeat = 3 + (int)b.Take(2);
        } else if (sym == 17) {
            if (!b.Need(3)) return false;
            repeat = 3 + (int)b.Take(3);
        } else {
            if (!b.Need(7)) return false;
            repeat = 11 + (int)b.Take(7);
        }
        if (i + repeat > nlen + ndist) return false;
        while (repeat--) lengths[i++] = value;
    }
    if (lengths[256] == 0) return false;  // no end of block
    Huff lens, dists;
    if (!Build(lens, lengths, nlen) || !Build(dists, lengths + nlen, ndist)) return false;
    return Codes(b, o, lens, dists);
}

bool Fixed(Bits& b, Window& o) {
    static Huff lens, dists;
    static bool ready = [] {
        uint8_t l[320];
        int s = 0;
        for (; s < 144; ++s) l[s] = 8;
        for (; s < 256; ++s) l[s] = 9;
        for (; s < 280; ++s) l[s] = 7;
        for (; s < 288; ++s) l[s] = 8;
        Build(lens, l, 288);
        for (s = 0; s < 30; ++s) l[s] = 5;
        Build(dists, l, 30);
        return true;
    }();
    (void)ready;
    return Codes(b, o, lens, dists);
}

bool Stored(Bits& b, Window& o) {
    b.buf = 0, b.cnt = 0;  // to the next byte
    if (b.pos + 4 > b.n) return false;
    unsigned len = b.p[b.pos] | b.p[b.pos + 1] << 8, nlen = b.p[b.pos + 2] | b.p[b.pos + 3] << 8;
    b.pos += 4;
    if (len != (~nlen & 0xFFFF) || b.pos + len > b.n) return false;
    for (unsigned i = 0; i < len; ++i) o.Put(b.p[b.pos + i]);
    b.pos += len;
    return !o.failed;
}

}  // namespace

bool Inflate(std::string_view packed, const std::function<bool(const uint8_t*, size_t)>& out) {
    Bits b{(const uint8_t*)packed.data(), packed.size()};
    Window o{out};
    for (;;) {
        if (!b.Need(3)) return false;
        bool last = b.Take(1);
        int type = (int)b.Take(2);
        bool ok = type == 0 ? Stored(b, o) : type == 1 ? Fixed(b, o) : type == 2 ? Dynamic(b, o) : false;
        if (!ok) return false;
        if (last) break;
    }
    o.Flush();
    return !o.failed;
}

// ---------------------------------------------------------------- reading

bool Locate(std::string_view tail, uint64_t total, uint64_t& cdOffset, uint64_t& cdSize) {
    if (tail.size() < 22) return false;
    for (size_t at = tail.size() - 22 + 1; at-- > 0;) {
        const char* p = tail.data() + at;
        if (U32(p) != 0x06054b50) continue;
        cdSize = U32(p + 12);
        cdOffset = U32(p + 16);
        if (cdOffset == 0xFFFFFFFF && at >= 20 && U32(p - 20) == 0x07064b50) {  // ZIP64
            uint64_t rec = U64(p - 20 + 8);
            uint64_t tailStart = total - tail.size();
            if (rec < tailStart || rec - tailStart + 56 > tail.size()) return false;
            const char* r = tail.data() + (rec - tailStart);
            if (U32(r) != 0x06064b50) return false;
            cdSize = U64(r + 40);
            cdOffset = U64(r + 48);
        }
        return cdOffset <= total && cdSize <= total - cdOffset;  // the sum wraps around 2^64 with crafted ZIP64 values (09.12)
    }
    return false;
}

bool Directory(std::string_view cd, std::vector<Entry>& out) {
    out.clear();
    size_t at = 0;
    while (at + 46 <= cd.size() && U32(cd.data() + at) == 0x02014b50) {
        const char* p = cd.data() + at;
        size_t nameLen = U16(p + 28), extraLen = U16(p + 30), commentLen = U16(p + 32);
        if (at + 46 + nameLen + extraLen + commentLen > cd.size()) return false;
        Entry e;
        e.method = U16(p + 10);
        e.dosTime = U16(p + 12);
        e.dosDate = U16(p + 14);
        e.crc = U32(p + 16);
        e.packed = U32(p + 20);
        e.size = U32(p + 24);
        e.offset = U32(p + 42);
        e.name.assign(p + 46, nameLen);
        // ZIP64: the 32-bit fields full of ones are in the extra field, in this order
        const char* x = p + 46 + nameLen;
        for (size_t xi = 0; xi + 4 <= extraLen;) {
            uint16_t id = U16(x + xi), len = U16(x + xi + 2);
            if (xi + 4 + len > extraLen) return false;  // a field longer than the extra: its values lay past the record (09.12)
            if (id == 0x0001) {
                const char* v = x + xi + 4;
                size_t vi = 0;
                if (e.size == 0xFFFFFFFF && vi + 8 <= len) e.size = U64(v + vi), vi += 8;
                if (e.packed == 0xFFFFFFFF && vi + 8 <= len) e.packed = U64(v + vi), vi += 8;
                if (e.offset == 0xFFFFFFFF && vi + 8 <= len) e.offset = U64(v + vi), vi += 8;
            }
            xi += 4 + len;
        }
        if (!e.name.empty() && e.name.back() != '/') out.push_back(std::move(e));
        at += 46 + nameLen + extraLen + commentLen;
    }
    return !out.empty();
}

size_t LocalHeaderSize(std::string_view first30) {
    if (first30.size() < 30 || U32(first30.data()) != 0x04034b50) return 0;
    return 30 + (size_t)U16(first30.data() + 26) + U16(first30.data() + 28);
}

// ---------------------------------------------------------------- writing

namespace {
void Put16(std::string& s, uint16_t v) { s.push_back((char)v), s.push_back((char)(v >> 8)); }
void Put32(std::string& s, uint32_t v) { Put16(s, (uint16_t)v), Put16(s, (uint16_t)(v >> 16)); }
}  // namespace

Writer::~Writer() {
    if (m_file) fclose(m_file);
}

bool Writer::Open(const std::wstring& path) {
    m_file = _wfopen(path.c_str(), L"wb");
    return m_file != nullptr;
}

bool Writer::Add(const std::string& name, std::string_view data) {
    if (!m_file || m_offset + data.size() > 0xF0000000ull) return false;
    SYSTEMTIME st;
    GetLocalTime(&st);
    uint16_t time = (uint16_t)(st.wHour << 11 | st.wMinute << 5 | st.wSecond / 2);
    uint16_t date = (uint16_t)((st.wYear - 1980) << 9 | st.wMonth << 5 | st.wDay);
    uint32_t crc = Crc32(data.data(), data.size());
    std::string local;
    Put32(local, 0x04034b50);
    Put16(local, 20), Put16(local, 0x0800), Put16(local, 0);  // version, UTF-8 names, stored
    Put16(local, time), Put16(local, date);
    Put32(local, crc), Put32(local, (uint32_t)data.size()), Put32(local, (uint32_t)data.size());
    Put16(local, (uint16_t)name.size()), Put16(local, 0);
    local += name;
    if (fwrite(local.data(), 1, local.size(), m_file) != local.size() ||
        (!data.empty() && fwrite(data.data(), 1, data.size(), m_file) != data.size()))
        return false;
    Put32(m_central, 0x02014b50);
    Put16(m_central, 20), Put16(m_central, 20), Put16(m_central, 0x0800), Put16(m_central, 0);
    Put16(m_central, time), Put16(m_central, date);
    Put32(m_central, crc), Put32(m_central, (uint32_t)data.size()), Put32(m_central, (uint32_t)data.size());
    Put16(m_central, (uint16_t)name.size()), Put16(m_central, 0), Put16(m_central, 0), Put16(m_central, 0), Put16(m_central, 0);
    Put32(m_central, 0), Put32(m_central, (uint32_t)m_offset);
    m_central += name;
    m_offset += local.size() + data.size();
    ++m_count;
    return true;
}

bool Writer::Close() {
    if (!m_file) return false;
    std::string end = m_central;
    Put32(end, 0x06054b50);
    Put16(end, 0), Put16(end, 0), Put16(end, (uint16_t)m_count), Put16(end, (uint16_t)m_count);
    Put32(end, (uint32_t)m_central.size()), Put32(end, (uint32_t)m_offset), Put16(end, 0);
    bool ok = fwrite(end.data(), 1, end.size(), m_file) == end.size();
    ok = fclose(m_file) == 0 && ok;
    m_file = nullptr;
    return ok;
}

}  // namespace coop::launcher::zip
