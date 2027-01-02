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

}  // namespace

bool Symbols::Load(const std::wstring& path, uintptr_t moduleBase) {
    m_names.clear();
    m_addresses.clear();
    m_header = BuildHeader{};
    m_error.clear();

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
    if (header.empty() || header[0] != '#') return fail("no header line");
    std::string parseError;
    if (!ParseBuildHeader(header, m_header, parseError)) return fail(parseError);
    const uint64_t base = m_header.base;

    struct Pending {
        std::string name;
        uint64_t atBase;
        bool readableAlias = false;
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
            if (!readable.empty() && readable != name) pending.push_back({std::string(readable), at, true});
        }
    }
    m_names.reserve(pending.size());
    m_addresses.clear();
    for (Pending& p : pending) {
        uint64_t delta = p.atBase - base;
        if (delta > (uint64_t)UINTPTR_MAX - moduleBase) return fail("address does not fit this process: " + p.name);
        uintptr_t address = (uintptr_t)(moduleBase + (uintptr_t)delta);
        m_names.push_back({std::move(p.name), address, p.readableAlias});
        m_addresses.push_back(address);
    }
    std::sort(m_addresses.begin(), m_addresses.end());
    m_addresses.erase(std::unique(m_addresses.begin(), m_addresses.end()), m_addresses.end());
    std::stable_sort(m_names.begin(), m_names.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    m_names.erase(std::unique(m_names.begin(), m_names.end(), [](const Entry& a, const Entry& b) { return a.name == b.name; }),
                  m_names.end());
    return true;
}

bool Symbols::LoadExtra(const std::wstring& path, uintptr_t moduleBase) {
    std::vector<uint8_t> bytes;
    if (!coop::ReadFileBytes(path, bytes) || bytes.empty()) return false;
    const std::string_view text((const char*)bytes.data(), bytes.size());
    struct Pending { std::string name; uintptr_t address; };
    std::vector<Pending> added;
    size_t pos = 0;
    auto nextLine = [&]() -> std::string_view {
        size_t eol = text.find('\n', pos);
        if (eol == std::string_view::npos) eol = text.size();
        std::string_view line = text.substr(pos, eol - pos);
        pos = eol < text.size() ? eol + 1 : text.size();
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        return line;
    };
    while (pos < text.size()) {
        std::string_view line = nextLine();
        if (line.empty() || line[0] == '#') continue;
        size_t space = line.find(' ');
        if (space == std::string_view::npos) return false;
        uint64_t at = 0;
        if (!HexValue(line.substr(0, space), at)) return false;
        if (at < m_header.base) return false;
        uint64_t delta = at - m_header.base;
        if (delta > (uint64_t)UINTPTR_MAX - moduleBase) return false;
        std::string_view rest = line.substr(space + 1);
        size_t tab = rest.find('\t');
        std::string_view name = Trim(rest.substr(0, tab));
        if (name.empty()) return false;
        added.push_back({std::string(name), (uintptr_t)(moduleBase + (uintptr_t)delta)});
    }
    for (auto& a : added) {
        m_names.push_back({std::move(a.name), a.address, false});
        m_addresses.push_back(a.address);
    }
    std::sort(m_addresses.begin(), m_addresses.end());
    m_addresses.erase(std::unique(m_addresses.begin(), m_addresses.end()), m_addresses.end());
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

bool Symbols::Extent(std::string_view name, uintptr_t& begin, uintptr_t& end) const {
    begin = Find(name);
    if (!begin) return false;
    auto it = std::upper_bound(m_addresses.begin(), m_addresses.end(), begin);
    if (it == m_addresses.end()) return false;
    end = *it;
    return true;
}

size_t Symbols::NamesAt(uintptr_t address) const {
    size_t count = 0;
    for (const Entry& e : m_names)
        if (e.address == address && !e.readableAlias) ++count;
    return count;
}

}  // namespace game
