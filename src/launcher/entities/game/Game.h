#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::launcher::game {

enum class Exe { Missing, Us10, Us10Compact, Modern64, Other };
// Original: the game's own vorbisFile.dll, nothing loads ASI plugins yet
enum class Loader { Missing, Original, Present };

// There from the first file the launcher puts in to the last one (features/update). coop.asi is the first: after an
// installation that broke off the launcher took the mod for whole, said "All set" and never got the rest (18.12.2026)
inline constexpr const wchar_t* kUnfinished = L"coop\\launcher-unfinished.txt";

struct Check {
    bool files = false;         // the game's own files (models\gta3.img): some builds call their exe otherwise (#54)
    bool modern64 = false;      // x86-64 sa_modern build (injected with SA-COOP-x64.exe, no ASI loader)
    std::wstring exe;           // the exe's file name
    Exe exeKind = Exe::Missing;
    Loader loader = Loader::Missing;
    bool oldOursOverOther = false;  // the old install.bat renamed another loader to vorbisHooked.dll and put ours instead
    std::string mod;            // the version of coop.asi / coop64.dll; empty when it is not there, "?" when unknown or not whole
    bool samp = false;          // SA-MP: the mod turns itself off under it
    bool inModloader = false;   // coop.asi under modloader: the mod closes the game from there
    bool writable = false;      // the launcher may write there (Program Files needs administrator rights)
    uint64_t freeBytes = 0;
};

Check Inspect(const std::wstring& dir);
// folders with the game in the usual places: next to the launcher, the installer's and Steam's registry keys, drives
std::vector<std::wstring> Find();
std::wstring UserFiles(const std::wstring& dir);  // the folder of the saves, with a trailing backslash
inline std::wstring CoopDir(const std::wstring& dir) { return dir + L"coop\\"; }
std::wstring ExeVersion(const std::wstring& file);  // a file's ProductVersion ("0.3.5"), empty without one

// The current copy of the game (launcher.ini) and what Inspect found in it last. Recheck also takes the mod's language
// from its coop.ini.
const std::wstring& CurrentDir();
const Check& Current();
void Recheck();
// The game (an exe in its folder, under any name) or its hosted server (coop\coop-server.exe) runs: they hold the mod's
// files.
bool Running(const std::wstring& dir);

}  // namespace coop::launcher::game
