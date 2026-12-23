#include "common/lib/i18n/I18n.h"

#include <array>
#include <atomic>
#include <iterator>
#include <unordered_map>
#include <vector>

#include "common/lib/util/Util.h"

namespace coop::i18n {

namespace {

struct Text {
    const char *en, *own;
};
constexpr Text kPt[] = {
#include "common/config/texts/pt.inc"
};
constexpr Text kEs[] = {
#include "common/config/texts/es.inc"
};
constexpr Text kZh[] = {
#include "common/config/texts/zh.inc"
};
constexpr Text kId[] = {
#include "common/config/texts/id.inc"
};
constexpr Text kPl[] = {
#include "common/config/texts/pl.inc"
};
constexpr Text kDe[] = {
#include "common/config/texts/de.inc"
};
constexpr Text kUk[] = {
#include "common/config/texts/uk.inc"
};
constexpr Text kTr[] = {
#include "common/config/texts/tr.inc"
};
constexpr Text kFr[] = {
#include "common/config/texts/fr.inc"
};

struct Info {
    const char *code, *name;
    unsigned char primary;  // the low ten bits of Windows' LANGID (LANG_PORTUGUESE)
    const Text* texts;
    size_t count;
};
constexpr Info kInfo[] = {
    {"ru", "Русский", 0x19, nullptr, 0},
    {"en", "English", 0x09, nullptr, 0},
    {"pt", "Português", 0x16, kPt, std::size(kPt)},
    {"es", "Español", 0x0A, kEs, std::size(kEs)},
    {"zh", "中文", 0x04, kZh, std::size(kZh)},
    {"id", "Indonesia", 0x21, kId, std::size(kId)},
    {"pl", "Polski", 0x15, kPl, std::size(kPl)},
    {"de", "Deutsch", 0x07, kDe, std::size(kDe)},
    {"uk", "Українська", 0x22, kUk, std::size(kUk)},
    {"tr", "Türkçe", 0x1F, kTr, std::size(kTr)},
    {"fr", "Français", 0x0C, kFr, std::size(kFr)},
};
constexpr size_t kLangs = (size_t)Lang::Count;
static_assert(std::size(kInfo) == kLangs);

std::atomic<Lang> g_lang{Lang::Ru};

// The lines of src/server/app/server/Server.cpp that hold names or numbers. A longer form stands before the one it begins
// or ends with.
constexpr const char* kServerForms[] = {
    "%s joined the game (host).",
    "%s joined the game.",
    "%s left the game.",
    "%s lost connection to the server.",
    "%s was kicked from the server: %s.",
    "%s was kicked from the server.",
    "%s is the host now.",
    "[PM from %s] %s",
    "[PM to %s] %s",
    "[Server] %s",
    "your version of the mod differs (the server has %u, you have %u). Both players need the same version",
};

// The pieces of a form between its %s and %u
std::vector<std::string_view> Pieces(std::string_view form) {
    std::vector<std::string_view> out;
    for (size_t at; (at = form.find('%')) != std::string_view::npos; form.remove_prefix(at + 2)) out.push_back(form.substr(0, at));
    out.push_back(form);
    return out;
}

bool Match(std::string_view text, const std::vector<std::string_view>& pieces, std::vector<std::string_view>& args) {
    args.clear();
    if (text.substr(0, pieces[0].size()) != pieces[0]) return false;
    text.remove_prefix(pieces[0].size());
    for (size_t i = 1; i < pieces.size(); ++i) {
        bool last = i + 1 == pieces.size();
        size_t at = !last ? text.find(pieces[i]) : text.size() < pieces[i].size() ? std::string_view::npos : text.size() - pieces[i].size();
        if (at == std::string_view::npos || (last && text.substr(at) != pieces[i])) return false;
        args.push_back(text.substr(0, at));
        text.remove_prefix(at + pieces[i].size());
    }
    return true;
}

// nullptr: no translation
const char* Find(std::string_view en) {
    static const auto maps = [] {
        std::array<std::unordered_map<std::string_view, const char*>, kLangs> all;
        for (size_t i = 0; i < kLangs; ++i) {
            all[i].reserve(kInfo[i].count);
            for (size_t k = 0; k < kInfo[i].count; ++k) all[i].emplace(kInfo[i].texts[k].en, kInfo[i].texts[k].own);
        }
        return all;
    }();
    const auto& map = maps[(size_t)Current()];
    auto it = map.find(en);
    return it == map.end() ? nullptr : it->second;
}

}  // namespace

Lang Current() { return g_lang.load(std::memory_order_relaxed); }
void Use(Lang lang) { g_lang = lang; }

const char* Code(Lang lang) { return kInfo[(size_t)lang].code; }
const char* Name(Lang lang) { return kInfo[(size_t)lang].name; }

Lang FromCode(std::string_view code) {
    std::string low = ToLower(code);
    for (size_t i = 0; i < kLangs; ++i)
        if (low == kInfo[i].code) return (Lang)i;
    return Lang::En;
}

Lang Next(Lang lang, int step) { return (Lang)((((int)lang + step) % (int)kLangs + (int)kLangs) % (int)kLangs); }

Lang OfSystem(unsigned short langId) {
    for (size_t i = 0; i < kLangs; ++i)
        if ((langId & 0x3FF) == kInfo[i].primary) return (Lang)i;
    return Lang::En;
}

const char* Tr(const char* ru, const char* en) {
    if (Current() == Lang::Ru) return ru;
    const char* own = Current() == Lang::En ? nullptr : Find(en);
    return own ? own : en;
}

const wchar_t* Tr(const wchar_t* ru, const wchar_t* en) {
    if (Current() == Lang::Ru) return ru;
    if (Current() == Lang::En) return en;
    static const auto maps = [] {
        std::array<std::unordered_map<std::wstring, std::wstring>, kLangs> all;
        for (size_t i = 0; i < kLangs; ++i)
            for (size_t k = 0; k < kInfo[i].count; ++k) all[i].emplace(Utf8ToWide(kInfo[i].texts[k].en), Utf8ToWide(kInfo[i].texts[k].own));
        return all;
    }();
    const auto& map = maps[(size_t)Current()];
    auto it = map.find(en);
    return it == map.end() ? en : it->second.c_str();
}

std::string FromServer(const std::string& ru, const std::string& en) {
    if (Current() == Lang::Ru || en.empty()) return ru;
    if (Current() == Lang::En) return en;
    if (const char* own = Find(en)) return own;
    std::vector<std::string_view> args;
    for (const char* form : kServerForms) {
        const char* own = Find(form);
        if (!own || !Match(en, Pieces(form), args)) continue;
        std::vector<std::string_view> pieces = Pieces(own);
        std::string out(pieces[0]);
        for (size_t i = 1; i < pieces.size() && i <= args.size(); ++i) {
            const char* known = Find(args[i - 1]);  // a reason of the server's own: "too much data"
            out += known ? std::string_view(known) : args[i - 1];
            out += pieces[i];
        }
        return out;
    }
    return en;
}

bool Ideograph(wchar_t c) { return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF); }

bool MayBreak(wchar_t before, wchar_t after) {
    if (!Ideograph(before) && !Ideograph(after)) return false;
    constexpr std::wstring_view kNotBefore = L"，。、；：？！）》」』】”’…·,.;:?!)%\"", kNotAfter = L"（《「『【“‘(\"";
    return before != L' ' && after != L' ' && kNotBefore.find(after) == std::wstring_view::npos && kNotAfter.find(before) == std::wstring_view::npos;
}

}  // namespace coop::i18n
