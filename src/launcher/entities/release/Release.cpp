#include "entities/release/Release.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-literal-operator"
#include <nlohmann/json.hpp>
#pragma clang diagnostic pop

#include "common/lib/util/Util.h"

namespace coop::launcher::release {

void ReadNotes(const std::string& body, Release& out) {
    std::vector<Section> all;
    auto space = [](char c) { return c == ' ' || c == '\t'; };
    for (const std::string& line : Split(body, '\n')) {
        size_t level = line.find_first_not_of('#');
        if (level != std::string::npos && level >= 1 && level <= 6 && space(line[level])) {
            if (std::string title = Trim(line.substr(level)); !title.empty()) all.push_back({std::move(title), {}});
        } else if (!all.empty() && line.size() > 2 && (line[0] == '-' || line[0] == '*' || line[0] == '+') && space(line[1])) {
            if (std::string item = Trim(line.substr(2)); !item.empty()) all.back().items.push_back(std::move(item));
        }
    }
    for (Section& s : all) {
        std::string title = ToLower(s.title);
        // «установк»: the installation is not news
        constexpr const char* kInstall = "\xD1\x83\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xBA";
        if (s.items.empty() || title.rfind(kInstall, 0) == 0 || title.rfind("install", 0) == 0) continue;
        bool russian = title.find_first_of("\xD0\xD1") != std::string::npos;  // the first byte of a Cyrillic letter in UTF-8
        (russian ? out.ru : out.en).push_back(std::move(s));
    }
}

std::vector<std::string> Titles(const Release& r, bool english) {
    std::vector<std::string> out;
    const std::vector<Section>& notes = r.Notes(english);
    if (notes.empty()) return out;
    for (std::string item : notes.front().items) {
        if (item.rfind("**", 0) == 0) {
            size_t end = item.find("**", 2);
            item = end == std::string::npos ? item.substr(2) : item.substr(2, end - 2);
        } else if (size_t dot = item.find(". "); dot != std::string::npos) {
            item = item.substr(0, dot);
        }
        item = Trim(item);
        while (!item.empty() && (item.back() == '.' || item.back() == ':')) item.pop_back();
        if (!item.empty()) out.push_back(std::move(item));
    }
    return out;
}

namespace {
// Fields of the expected type or nothing: value() throws on another type, and a list in the cache with one ("draft":
// "yes") closed the launcher at every start (the security check of 09.12)
std::string Text(const nlohmann::json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<std::string>() : "";
}
bool Flag(const nlohmann::json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_boolean() && it->get<bool>();
}
uint64_t Number(const nlohmann::json& o, const char* key) {
    auto it = o.find(key);
    return it != o.end() && it->is_number_unsigned() ? it->get<uint64_t>() : 0;
}

// "v0.3.5" -> "0.3.5"; empty when the tag names no version (the site's rule)
std::string VersionOf(const std::string& tag) {
    std::string v = tag.substr(!tag.empty() && tag[0] == 'v');
    return v.find_first_not_of("0123456789.") == std::string::npos && v.find('.') != std::string::npos ? v : "";
}

void NewestFirst(std::vector<Release>& all) {
    std::stable_sort(all.begin(), all.end(), [](const Release& a, const Release& b) { return Compare(a.version, b.version) > 0; });
}
}  // namespace

bool Parse(const std::string& json, std::vector<Release>& out) {
    out.clear();
    nlohmann::json doc = nlohmann::json::parse(json, nullptr, false);
    if (!doc.is_array()) return false;
    for (const auto& r : doc) {
        if (!r.is_object() || Flag(r, "draft") || Flag(r, "prerelease")) continue;
        Release rel;
        rel.version = VersionOf(Text(r, "tag_name"));
        rel.date = Text(r, "published_at").substr(0, 10);
        rel.url = Text(r, "html_url");
        ReadNotes(Text(r, "body"), rel);
        auto assets = r.find("assets");
        if (assets != r.end() && assets->is_array())
            for (const auto& a : *assets)
                if (a.is_object() && Text(a, "name") == "SA-COOP.zip" && Text(a, "browser_download_url").rfind(kAssets, 0) == 0) {
                    rel.zipUrl = Text(a, "browser_download_url");
                    rel.zipSize = Number(a, "size");
                }
        if (!rel.version.empty()) out.push_back(std::move(rel));
    }
    NewestFirst(out);
    return !out.empty();
}

namespace {
std::string Between(const std::string& s, const char* from, const char* to) {
    size_t a = s.find(from);
    if (a == std::string::npos) return "";
    a += strlen(from);
    size_t b = s.find(to, a);
    return b == std::string::npos ? "" : s.substr(a, b - a);
}

std::string Unescape(const std::string& s) {
    static constexpr std::pair<std::string_view, char> kNames[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&amp;", '&'}};
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '&')
            for (auto& [name, ch] : kNames)
                if (s.compare(i, name.size(), name) == 0) {
                    c = ch, i += name.size() - 1;
                    break;
                }
        out += c;
    }
    return out;
}

// the headings, lists, ** and ` of a release's HTML as release-notes.md has them
std::string FromHtml(const std::string& html) {
    std::string out;
    bool begins = false;  // an item's text begins on the next line when blank lines part the items (<li> <p>)
    for (size_t i = 0; i < html.size(); ++i) {
        if (html[i] != '<') {
            if (begins && (unsigned char)html[i] <= ' ') continue;
            begins = false;
            out += html[i];
            continue;
        }
        size_t end = html.find('>', i);
        if (end == std::string::npos) break;
        std::string tag = html.substr(i + 1, end - i - 1);
        tag.resize(std::min(tag.size(), tag.find(' ')));
        if (tag.size() == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6') out += "\n## ";
        else if (tag == "li") out += "\n- ", begins = true;
        else if (tag == "strong" || tag == "/strong") out += "**";
        else if (tag == "code" || tag == "/code") out += '`';
        i = end;
    }
    return Unescape(out);
}
}  // namespace

bool ParseFeed(const std::string& xml, const std::vector<Release>& known, std::vector<Release>& out) {
    out.clear();
    for (size_t at = xml.find("<entry>"); at != std::string::npos;) {
        size_t next = xml.find("<entry>", at + 1);
        std::string entry = xml.substr(at, next == std::string::npos ? next : next - at);
        at = next;
        std::string tag = Between(entry, "/releases/tag/", "\"");
        Release rel;
        rel.version = VersionOf(tag);
        if (rel.version.empty()) continue;  // the tag goes into an address
        rel.date = Between(entry, "<updated>", "T");
        rel.url = "https://github.com/" + std::string(kRepo) + "/releases/tag/" + tag;
        rel.zipUrl = kAssets + tag + "/SA-COOP.zip";
        ReadNotes(FromHtml(Unescape(Between(entry, "<content type=\"html\">", "</content>"))), rel);
        out.push_back(std::move(rel));
    }
    NewestFirst(out);
    // the feed's date is the last edit's, and it has ten releases: the days and the older ones known already stay
    const size_t fresh = out.size();
    for (const Release& k : known) {
        auto it = std::find_if(out.begin(), out.begin() + fresh, [&](const Release& r) { return r.version == k.version; });
        if (it != out.begin() + fresh) it->date = k.date;
        else if (fresh && Compare(k.version, out[fresh - 1].version) < 0) out.push_back(k);
    }
    return !out.empty();
}

int Compare(const std::string& a, const std::string& b) {
    auto pa = Split(a, '.'), pb = Split(b, '.');
    for (size_t i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        int x = i < pa.size() ? atoi(pa[i].c_str()) : 0, y = i < pb.size() ? atoi(pb[i].c_str()) : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

}  // namespace coop::launcher::release
