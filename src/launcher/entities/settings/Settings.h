#pragma once
#include <string>
#include <vector>

namespace coop::launcher::settings {

enum class After { Minimize, Close, Stay };  // what the launcher does once the game has started

struct Folder {
    std::wstring name;  // the player's name for this copy of the game («С модами»)
    std::wstring path;  // with a trailing backslash
};

// launcher.ini in %LOCALAPPDATA%\SA-COOP: the launcher's own settings. The mod's live in coop\coop.ini of each game.
struct Settings {
    std::vector<Folder> folders;
    int current = -1;
    After after = After::Minimize;
    bool autoUpdate = true;
    bool sounds = true;
    float volume = 0.8f;
};

Settings& Get();
void Load();
void Save();
const Folder* Current();
// a folder of the game: added once (by its path), made the current one
void Use(const std::wstring& path, const std::wstring& name = L"");
void Remove(int index);

}  // namespace coop::launcher::settings
