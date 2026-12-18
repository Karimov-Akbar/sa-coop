#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::launcher::saves {

// A copy of the saves and the partners' profiles, made before each game the player hosts (the last 10 are kept in
// %LOCALAPPDATA%\SA-COOP\backups): a story that went wrong for everyone comes back in one click.
struct Copy {
    std::wstring folder;  // with a trailing backslash
    uint64_t time = 0;    // FILETIME
};

std::wstring Backup(const std::wstring& userFiles, const std::wstring& gameDir);
std::vector<Copy> Copies();  // newest first
bool HasSlot(const Copy& copy, int slot);
// The earlier states of one slot the copies hold: each once (a slot unchanged between copies is one file), newest
// first, without the one in the game now. Copy::time is the save's own time there.
std::vector<Copy> Versions(int slot, const std::wstring& userFiles);
// The partners whose profiles the slot's game keeps (the host's server keeps them by game, under their nicknames)
std::vector<std::wstring> Partners(int slot, const std::wstring& userFiles, const std::wstring& gameDir);
// puts one slot back; the save it replaces is copied first, so a restore can be undone the same way
bool Restore(const Copy& copy, int slot, const std::wstring& userFiles, const std::wstring& gameDir);

}  // namespace coop::launcher::saves
