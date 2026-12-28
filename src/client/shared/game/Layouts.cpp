#include "shared/game/Layouts.h"

#include <cstdlib>
#include <vector>

#include "common/lib/util/Util.h"

namespace game {

namespace {

std::vector<std::string_view> Tabs(std::string_view line) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (true) {
        size_t tab = line.find('\t', start);
        out.push_back(line.substr(start, tab == std::string_view::npos ? line.npos : tab - start));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return out;
}

bool ParseInt(std::string_view s, int& out) {
    if (s.empty() || s.size() > 10) return false;
    bool negative = s.front() == '-';
    if (negative) s.remove_prefix(1);
    if (s.empty()) return false;
    long long value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    if (value > 0x7FFFFFFF) return false;
    out = (int)(negative ? -value : value);
    return true;
}

}  // namespace

bool Layouts::Load(const std::wstring& path) {
    m_classes.clear();
    m_header = BuildHeader{};
    m_error.clear();
    m_fields = m_bases = 0;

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
        m_classes.clear();
        m_error = why;
        return false;
    };

    std::string_view header = nextLine();
    if (header.empty() || header[0] != '#') return fail("no header line");
    std::string parseError;
    if (!ParseBuildHeader(header, m_header, parseError)) return fail(parseError);

    int lineNumber = 1;
    while (pos < text.size()) {
        ++lineNumber;
        std::string_view line = nextLine();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string_view> cols = Tabs(line);
        if (cols[0] == "class" && cols.size() == 3) {
            int size = 0;
            if (cols[1].empty() || !ParseInt(cols[2], size) || size < 0)
                return fail("malformed class line " + std::to_string(lineNumber));
            m_classes[std::string(cols[1])].size = size;
        } else if (cols[0] == "field" && cols.size() == 4) {
            int offset = 0;
            if (cols[1].empty() || cols[2].empty() || !ParseInt(cols[3], offset))
                return fail("malformed field line " + std::to_string(lineNumber));
            m_classes[std::string(cols[1])].fields.push_back({std::string(cols[2]), offset});
            ++m_fields;
        } else if (cols[0] == "base" && cols.size() == 4) {
            int offset = 0;
            if (cols[1].empty() || cols[2].empty() || !ParseInt(cols[3], offset))
                return fail("malformed base line " + std::to_string(lineNumber));
            m_classes[std::string(cols[1])].bases.push_back({std::string(cols[2]), offset});
            ++m_bases;
        } else {
            return fail("unknown or malformed record at line " + std::to_string(lineNumber));
        }
    }
    return true;
}

int Layouts::FindIn(const Class& c, std::string_view member, int depth) const {
    if (depth > 32) return -1;
    for (const Field& f : c.fields)
        if (f.name == member) return f.offset;
    for (const Base& b : c.bases) {
        auto it = m_classes.find(b.name);
        if (it == m_classes.end()) continue;
        int offset = FindIn(it->second, member, depth + 1);
        if (offset >= 0) return b.offset + offset;
    }
    return -1;
}

int Layouts::Find(std::string_view cls, std::string_view member) const {
    auto it = m_classes.find(std::string(cls));
    if (it == m_classes.end()) return -1;
    return FindIn(it->second, member, 0);
}

int Layouts::SizeOf(std::string_view cls) const {
    auto it = m_classes.find(std::string(cls));
    return it == m_classes.end() ? -1 : it->second.size;
}

}  // namespace game
