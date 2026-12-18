#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::launcher::release {

constexpr const char* kRepo = "Karimov-Akbar/sa-coop";
// the archive is taken from the repository's own releases only (09.12: a cached list could have named any address)
constexpr const char* kAssets = "https://github.com/Karimov-Akbar/sa-coop/releases/download/";

// A list of a release's text, «Что нового» or «Исправления»: its items as they are written there, with ** and `
struct Section {
    std::string title;
    std::vector<std::string> items;
    bool operator==(const Section&) const = default;
};

// A release of SA:COOP on GitHub
struct Release {
    std::string version;             // "0.3.5" (the tag without its v)
    std::string date;                // "2026-12-04"
    std::string url;                 // the release's page
    std::string zipUrl;              // its SA-COOP.zip
    uint64_t zipSize = 0;
    std::vector<Section> ru, en;     // its lists in each language
    bool operator==(const Release&) const = default;
    // the lists in that language, in the other one when it has none
    const std::vector<Section>& Notes(bool english) const {
        const std::vector<Section>&own = english ? en : ru, &other = english ? ru : en;
        return own.empty() ? other : own;
    }
};

// GitHub's answer to /repos/.../releases: published, not drafts, a version in the tag; the highest version first
bool Parse(const std::string& json, std::vector<Release>& out);
// the same out of the repository's feed (releases.atom), completed with the list known before: the text there is HTML, the
// archives have no size
bool ParseFeed(const std::string& xml, const std::vector<Release>& known, std::vector<Release>& out);
// the lists of a release's text (release-notes.md) as the site reads them (latest.ts, sectionsOf): under headings of any
// level, the installation left out; a heading with a Russian letter is a Russian list's
void ReadNotes(const std::string& body, Release& out);
// the titles of the first list's items: "**Голос по расстоянию.** ..." -> "Голос по расстоянию"
std::vector<std::string> Titles(const Release& r, bool english);
// a < b: -1, equal 0, a > b: 1 ("0.3.10" is newer than "0.3.9")
int Compare(const std::string& a, const std::string& b);

}  // namespace coop::launcher::release
