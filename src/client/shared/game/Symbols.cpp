#include "shared/game/Symbols.h"

#include <algorithm>
#include <cctype>

#include "common/lib/util/Util.h"

namespace game {

namespace {

std::string_view Trim(std::string_view s) {
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

bool HexValue(std::string_view s, uint64_t& out) {
    if (s.empty() || s.size() > 16) return false;
    out = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        out = (out << 4) | (uint64_t)d;
    }
    return true;
}

// Splits "name, base 0x..., relocatable, sha256 ..." at the commas, trimming each part.
std::vector<std::string_view> Parts(std::string_view s) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (true) {
        size_t comma = s.find(',', start);
        out.push_back(Trim(s.substr(start, comma == std::string_view::npos ? comma : comma - start)));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return out;
}

}  // namespace

bool Symbols::Load(const std::wstring& path, uintptr_t moduleBase) {
    m_names.clear();
    m_image.clear();
    m_kind.clear();
    m_sha256.clear();
    m_error.clear();
    m_base = 0;
    m_movable = false;

    std::vector<uint8_t> bytes;
    if (!coop::ReadFileBytes(path, bytes) || bytes.empty()) {
        m_error = "cannot read " + coop::WideToUtf8(path);
        return false;
    }
    const std::string_view text((const char*)bytes.data(), bytes.size());

    size_t pos = 0;
    auto nextLine = [&]() -> std::string_view {
        size_t eol = text.find('\n', pos);
        if (eol == std::string_view::npos) eol = text.size();
        std::string_view line = text.substr(pos, eol - pos);
        pos = eol < text.size() ? eol + 1 : text.size();
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        return line;
    };
    auto fail = [&](const std::string& why) {
        m_names.clear();
        m_error = why;
        return false;
    };

    std::string_view header = nextLine();
    if (header.size() < 2 || header[0] != '#') return fail("no header line");
    header = Trim(header.substr(1));
    std::vector<std::string_view> parts = Parts(header);
    if (parts.size() != 4) return fail("malformed header");
    {
        std::string_view first = parts[0];
        size_t space = first.find(' ');
        if (space == std::string_view::npos) return fail("header has no image and kind");
        m_image = std::string(first.substr(0, space));
        m_kind = std::string(Trim(first.substr(space + 1)));
    }
    uint64_t base = 0;
    std::string_view basePart = parts[1];
    if (basePart.substr(0, 5) != "base ") return fail("header has no base");
    basePart = Trim(basePart.substr(5));
    if (basePart.substr(0, 2) == "0x" || basePart.substr(0, 2) == "0X") basePart.remove_prefix(2);
    if (!HexValue(basePart, base) || base > UINTPTR_MAX) return fail("header base is not an address of this process");
    m_base = (uintptr_t)base;
    if (parts[2] == "relocatable" || parts[2] == "PIE") {
        m_movable = true;
    } else if (parts[2] != "fixed") {
        return fail("header has an unknown placement, " + std::string(parts[2]));
    }
    std::string_view shaPart = parts[3];
    if (shaPart.substr(0, 7) != "sha256 ") return fail("header has no sha256");
    shaPart = Trim(shaPart.substr(7));
    if (shaPart.size() != 64) return fail("header sha256 is not 64 hex digits");
    for (char c : shaPart)
        if (!std::isxdigit((unsigned char)c)) return fail("header sha256 is not hex");
    m_sha256 = std::string(shaPart);

    struct Pending {
        std::string name;
        uint64_t atBase;
    };
    std::vector<Pending> pending;
    pending.reserve(1 << 15);
    while (pos < text.size()) {
        std::string_view line = nextLine();
        if (line.empty()) continue;
        if (line[0] == '#') continue;
        size_t space = line.find(' ');
        if (space == std::string_view::npos) return fail("line without a space: " + std::string(line.substr(0, 64)));
        uint64_t at = 0;
        if (!HexValue(line.substr(0, space), at)) return fail("line address is not hex: " + std::string(line.substr(0, 64)));
        if (at < base) return fail("symbol below the header base: " + std::string(line.substr(0, 64)));
        std::string_view rest = line.substr(space + 1);
        size_t tab = rest.find('\t');
        std::string_view name = Trim(rest.substr(0, tab));
        if (name.empty()) return fail("line has no name: " + std::string(line.substr(0, 64)));
        pending.push_back({std::string(name), at});
        if (tab != std::string_view::npos) {
            std::string_view readable = Trim(rest.substr(tab + 1));
            if (!readable.empty() && readable != name) pending.push_back({std::string(readable), at});
        }
    }
    m_names.reserve(pending.size());
    for (Pending& p : pending) {
        uint64_t delta = p.atBase - base;
        if (delta > (uint64_t)UINTPTR_MAX - moduleBase) return fail("address does not fit this process: " + p.name);
        m_names.push_back({std::move(p.name), (uintptr_t)(moduleBase + (uintptr_t)delta)});
    }
    std::stable_sort(m_names.begin(), m_names.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    m_names.erase(std::unique(m_names.begin(), m_names.end(), [](const Entry& a, const Entry& b) { return a.name == b.name; }),
                  m_names.end());
    return true;
}

uintptr_t Symbols::Find(std::string_view name) const {
    auto it = std::lower_bound(m_names.begin(), m_names.end(), name,
                               [](const Entry& e, std::string_view n) { return std::string_view(e.name) < n; });
    if (it == m_names.end() || std::string_view(it->name) != name) return 0;
    return it->address;
}

}  // namespace game
