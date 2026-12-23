#include "common/api/lobby/Lobby.h"

#ifdef _WIN32
#include <windows.h>  // DeleteFileW: the phone's is in Util.h
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/config/version/Version.h"
#include "common/lib/util/Util.h"

namespace coop::lobby {

namespace {

std::string Hex(const void* data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = ((const uint8_t*)data)[i];
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}
std::string Hex(const std::string& text) { return text.empty() ? "-" : Hex(text.data(), text.size()); }  // the servers trim a trailing space

int Digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool Unhex(const std::string& hex, std::vector<uint8_t>& out, size_t max) {
    if (hex.size() % 2 || hex.size() / 2 > max) return false;
    out.clear();
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = Digit(hex[i]), lo = Digit(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back((uint8_t)(hi << 4 | lo));
    }
    return true;
}
// A name or a title never holds a control character, nor the Unicode marks that turn text around or hide it: with them a
// stranger's name can read as another one (the security check of 09.12)
bool PlainText(const std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        uint8_t c = (uint8_t)s[i];
        if (c < 32 || c == 127) return false;
        uint8_t c1 = i + 1 < s.size() ? (uint8_t)s[i + 1] : 0, c2 = i + 2 < s.size() ? (uint8_t)s[i + 2] : 0;
        if (c == 0xE2 && c1 == 0x80 && ((c2 >= 0x8B && c2 <= 0x8F) || (c2 >= 0xAA && c2 <= 0xAE))) return false;  // U+200B-200F, U+202A-202E
        if (c == 0xE2 && c1 == 0x81 && c2 >= 0xA6 && c2 <= 0xA9) return false;                                    // U+2066-2069
        if ((c == 0xD8 && c1 == 0x9C) || (c == 0xEF && c1 == 0xBB && c2 == 0xBF)) return false;                     // U+061C, U+FEFF
    }
    return true;
}
bool UnhexText(const std::string& hex, std::string& out, size_t max) {
    if (hex == "-") return out.clear(), true;
    std::vector<uint8_t> bytes;
    if (!Unhex(hex, bytes, max)) return false;
    out.assign(bytes.begin(), bytes.end());
    return PlainText(out);
}
bool UnhexKey(const std::string& hex, uint8_t key[crypto::kPubLen]) {
    std::vector<uint8_t> bytes;
    if (!Unhex(hex, bytes, crypto::kPubLen) || bytes.size() != crypto::kPubLen) return false;
    memcpy(key, bytes.data(), crypto::kPubLen);
    return true;
}
bool IsId(const std::string& s, size_t len) {
    if (s.size() != len) return false;
    for (char c : s)
        if (Digit(c) < 0) return false;
    return true;
}

// both sides' keys and the request bind the answer: another request's or another host's opens nothing
void Keys(const crypto::KexPair& mine, const uint8_t theirs[crypto::kPubLen], const Ask& ask, const uint8_t hostPub[crypto::kPubLen],
          const std::string& id, uint8_t out[64]) {
    std::string t = "sacoop-lobby-answer|" + id + "|" + ask.reply + "|";
    t.append((const char*)ask.pub, crypto::kPubLen);
    t.append((const char*)hostPub, crypto::kPubLen);
    crypto::SessionKeys(mine, theirs, (const uint8_t*)t.data(), t.size(), nullptr, out);
}

void Commit(const uint8_t secret[kSecretLen], uint8_t out[kCommitLen]) {
    static const char kKey[] = "sacoop-lobby-end";
    uint8_t mac[64];
    crypto::Hmac(kKey, sizeof kKey - 1, secret, kSecretLen, mac);
    memcpy(out, mac, kCommitLen);
}

}  // namespace

std::string IdOf(const uint8_t pub[crypto::kPubLen], const uint8_t commit[kCommitLen]) {
    static const char kKey[] = "sacoop-lobby-id";
    uint8_t both[crypto::kPubLen + kCommitLen], mac[64];
    memcpy(both, pub, crypto::kPubLen);
    memcpy(both + crypto::kPubLen, commit, kCommitLen);
    crypto::Hmac(kKey, sizeof kKey - 1, both, sizeof both, mac);
    return Hex(mac, 8);
}

Session NewSession() {
    Session s;
    s.pair = crypto::NewKexPair();
    crypto::Random(s.secret, kSecretLen);
    memcpy(s.game.pub, s.pair.pub, crypto::kPubLen);
    Commit(s.secret, s.game.commit);
    s.game.id = IdOf(s.game.pub, s.game.commit);
    return s;
}

bool KnownLanguage(const std::string& code) {
    return std::find_if(std::begin(kLanguages), std::end(kLanguages), [&](const char* l) { return code == l; }) != std::end(kLanguages);
}
std::string LanguageTag(const std::string& code) {
    std::string tag = code;
    for (char& c : tag) c = (char)toupper((unsigned char)c);
    return tag;
}
std::string LanguageName(const std::string& code) {
    static const char* const kNames[] = {"Русский", "English", "Español", "Português", "Deutsch", "Français", "Italiano", "Polski", "Українська", "Türkçe", "中文", "Indonesia"};
    static_assert(std::size(kNames) == std::size(kLanguages));
    for (size_t i = 0; i < std::size(kLanguages); ++i)
        if (code == kLanguages[i]) return kNames[i];
    return LanguageTag(code);
}
std::string NextLanguage(const std::string& code, int step) {
    int n = (int)std::size(kLanguages), at = 0;
    for (int i = 0; i < n; ++i)
        if (code == kLanguages[i]) at = i;
    return kLanguages[((at + step) % n + n) % n];
}

std::string Announce(const Game& g) {
    std::string mission = g.mission;
    if (g.language != "ru" && g.language != "en" && KnownLanguage(g.language))
        mission = "[" + LanguageTag(g.language) + "] " + (mission.empty() ? "-" : mission);
    if (mission.size() > 96) {  // what a list reads, with no letter cut in half
        size_t end = 96;
        while (end && ((uint8_t)mission[end] & 0xC0) == 0x80) --end;
        mission.resize(end);
    }
    return Format("GAME %s %s %s %d %d %s %s %s %s", g.id.c_str(), Hex(g.pub, crypto::kPubLen).c_str(), Hex(g.commit, kCommitLen).c_str(),
                  g.players, g.max, g.language == "ru" || !KnownLanguage(g.language) ? "ru" : "en", Hex(g.version.substr(0, 16)).c_str(),
                  Hex(g.host.substr(0, 64)).c_str(), Hex(mission).c_str());
}

std::string Gone(const Session& s) { return "GONE " + s.game.id + " " + Hex(s.secret, kSecretLen); }

namespace {
std::string KeptEnd(const std::wstring& file) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(file, bytes) || bytes.size() > 256) return "";
    std::string text(bytes.begin(), bytes.end());
    Game game;
    End end;
    Parse(text, game, end);
    return end.id.empty() ? "" : text;
}
}  // namespace

void KeepEnd(const std::wstring& file, const Session& s) {
    std::string text = Gone(s);
    WriteFileBytes(file, text.data(), text.size());
}

bool SendEnd(const std::wstring& file, int waitMs) {
    std::string text = KeptEnd(file);
    if (text.empty()) return false;
    auto replies = nat::SignalPublishAsync(kTopic, text);
    auto finish = [replies, file, text](int ms) {
        for (int at = 0; at < ms && !replies->Finished(); at += 50) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (replies->ok > 0 && KeptEnd(file) == text) DeleteFileW(file.c_str());  // not the next game's, begun meanwhile
    };
    if (waitMs > 0) finish(waitMs);
    else std::thread(finish, 8000).detach();
    return true;
}

bool Parse(const std::string& text, Game& game, End& end) {
    std::vector<std::string> f = Split(text, ' ');
    std::vector<uint8_t> bytes;
    if (f.size() == 3 && f[0] == "GONE" && IsId(f[1], 16) && Unhex(f[2], bytes, kSecretLen) && bytes.size() == kSecretLen) {
        end.id = f[1];
        memcpy(end.secret, bytes.data(), kSecretLen);
        return false;
    }
    if (f.size() != 10 || f[0] != "GAME" || !IsId(f[1], 16)) return false;
    Game g;
    g.id = f[1];
    if (!UnhexKey(f[2], g.pub) || !Unhex(f[3], bytes, kCommitLen) || bytes.size() != kCommitLen) return false;
    memcpy(g.commit, bytes.data(), kCommitLen);
    if (IdOf(g.pub, g.commit) != g.id) return false;  // another key with somebody's id
    g.players = atoi(f[4].c_str()), g.max = atoi(f[5].c_str());
    g.language = f[6] == "en" ? "en" : "ru";
    if (g.max < 2 || g.max > 4 || g.players < 1 || g.players > g.max) return false;
    if (!UnhexText(f[7], g.version, 16) || !UnhexText(f[8], g.host, 64) || !UnhexText(f[9], g.mission, 96) || g.host.empty()) return false;
    if (g.mission.size() > 5 && g.mission[0] == '[' && g.mission[3] == ']' && g.mission[4] == ' ')
        for (const char* l : kLanguages)
            if (g.mission.compare(1, 2, LanguageTag(l)) == 0) {
                g.language = l;
                g.mission = g.mission.substr(5) == "-" ? "" : g.mission.substr(5);
                break;
            }
    game = g;
    return true;
}

bool Ends(const End& end, const Game& game) {
    uint8_t commit[kCommitLen];
    Commit(end.secret, commit);
    return end.id == game.id && crypto::Equal(commit, game.commit, kCommitLen);
}

bool Listed::Compatible() const { return protocol == (int)kProtocolVersion; }

std::vector<Listed> Collect(const std::vector<std::string>& messages) {
    std::vector<End> ends;
    std::map<std::string, Listed> games;
    for (const std::string& text : messages) {
        Game g;
        End end;
        if (Parse(text, g, end)) {
            Listed one;
            static_cast<Game&>(one) = g;
            size_t slash = g.version.find('/');
            one.modVersion = g.version.substr(0, slash);
            one.protocol = slash == std::string::npos ? 0 : atoi(g.version.c_str() + slash + 1);
            games[g.id] = one;  // the later message of the same game: its players now (the id holds its key)
        } else if (!end.id.empty()) {
            ends.push_back(end);
        }
    }
    std::vector<Listed> list;
    for (auto& [id, g] : games)
        if (std::none_of(ends.begin(), ends.end(), [&g](const End& e) { return Ends(e, g); })) list.push_back(g);
    std::sort(list.begin(), list.end(), [](const Listed& a, const Listed& b) {
        if (a.Compatible() != b.Compatible()) return a.Compatible();
        return a.players > b.players;
    });
    return list;
}

std::string Link(const Game& g) {
    return "https://karimov-akbar.github.io/sa-coop-landing/join#g=" + g.id + "&k=" + Hex(g.pub, crypto::kPubLen);
}

int ParseLink(const std::string& text, Game& game) {
    size_t at = text.find("/sa-coop-landing/join");
    if (at == std::string::npos) at = text.find("sacoop://join");
    if (at == std::string::npos) return 0;
    at = text.find("g=", at);
    constexpr size_t kId = 2, kKey = 21, kLen = 85;  // g=<16>&k=<64>
    std::string q = at == std::string::npos ? "" : text.substr(at, kLen + 1);
    for (char& c : q)
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';  // the topics are in lower case
    Game g;
    if (q.size() < kLen || q.compare(18, 3, "&k=") != 0 || (q.size() > kLen && Digit(q[kLen]) >= 0)) return -1;
    g.id = q.substr(kId, 16);
    if (!IsId(g.id, 16) || !UnhexKey(q.substr(kKey, 64), g.pub)) return -1;
    game = g;
    return 1;
}

std::string AskTopic(const std::string& id) { return "sacoop-ask-" + id; }
std::string ReplyTopic(const std::string& reply) { return "sacoop-reply-" + reply; }

std::string FormatAsk(const Ask& a) {
    return "ASK " + Hex(a.nickname.substr(0, 64)) + " " + a.reply + " " + Hex(a.pub, crypto::kPubLen);
}

bool ParseAsk(const std::string& text, Ask& a) {
    std::vector<std::string> f = Split(text, ' ');
    if (f.size() != 4 || f[0] != "ASK" || !IsId(f[2], 24)) return false;
    Ask out;
    out.reply = f[2];
    if (!UnhexText(f[1], out.nickname, 64) || out.nickname.empty() || !UnhexKey(f[3], out.pub)) return false;
    a = out;
    return true;
}

std::string Answer(const crypto::KexPair& host, const Ask& ask, const std::string& id, bool yes, const std::string& code,
                   const std::string& password) {
    uint8_t keys[64];
    Keys(host, ask.pub, ask, host.pub, id, keys);
    crypto::Channel ch;
    ch.Begin(keys + 32, keys);
    std::string plain = yes ? "Y" + code.substr(0, 40) + '\x1F' + password.substr(0, 64) : "N";
    std::vector<uint8_t> sealed;
    ch.Seal((const uint8_t*)plain.data(), plain.size(), sealed);
    return "ANSWER " + Hex(sealed.data(), sealed.size());
}

int OpenAnswer(const crypto::KexPair& mine, const Ask& ask, const uint8_t hostPub[crypto::kPubLen], const std::string& id,
               const std::string& text, std::string& code, std::string& password) {
    std::vector<std::string> f = Split(text, ' ');
    std::vector<uint8_t> sealed, plain;
    if (f.size() != 2 || f[0] != "ANSWER" || !Unhex(f[1], sealed, 256)) return -1;
    uint8_t keys[64];
    Keys(mine, hostPub, ask, hostPub, id, keys);
    crypto::Channel ch;
    ch.Begin(keys, keys + 32);
    if (!ch.Open(sealed.data(), sealed.size(), plain) || plain.empty()) return -1;
    if (plain[0] == 'N') return 0;
    std::string text2(plain.begin() + 1, plain.end());
    size_t sep = text2.find('\x1F');
    if (plain[0] != 'Y' || sep == std::string::npos || sep == 0 || sep > 40) return -1;
    // both go into coop.ini as they are: a line break there would add keys of the host's choosing, and the code must be
    // an invite code, not an address or a path of the host's choosing (09.12)
    nat::Endpoint ep;
    uint64_t secret;
    if (!nat::ParseInviteCode(text2.substr(0, sep), ep, secret) || !PlainText(text2.substr(sep + 1))) return -1;
    code = text2.substr(0, sep);
    password = text2.substr(sep + 1);
    return 1;
}

}  // namespace coop::lobby
