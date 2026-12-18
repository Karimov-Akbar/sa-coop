#include "entities/saves/Backup.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/saves/Saves.h"
#include "shared/lib/paths/Paths.h"

namespace coop::launcher::saves {

namespace fs = std::filesystem;

namespace {
constexpr size_t kKeep = 10;
std::wstring Root() { return paths::Data() + L"backups\\"; }
}  // namespace

std::wstring Backup(const std::wstring& userFiles, const std::wstring& gameDir) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[32];
    swprintf(name, 32, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring dir = Root() + name + L"\\";
    EnsureDirectory(dir);
    std::error_code ec;
    int copied = 0;
    for (int n = 1; n <= 8; ++n)
        if (CopyFileW(SlotPath(userFiles, n).c_str(), (dir + L"GTASAsf" + std::to_wstring(n) + L".b").c_str(), FALSE)) ++copied;
    CopyFileW((userFiles + L"coop_saved_guns.bin").c_str(), (dir + L"coop_saved_guns.bin").c_str(), FALSE);
    // which of the host's games each slot is (features/progress of the mod): its partners' profiles go by it
    CopyFileW((userFiles + L"coop_games.ini").c_str(), (dir + L"coop_games.ini").c_str(), FALSE);
    // the partners' profiles: kept by the host's server under their nicknames (Server::ProfilePath)
    fs::copy(gameDir + L"coop\\server-data\\profiles", dir + L"profiles", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (!copied && ec) {
        fs::remove_all(dir, ec);
        return L"";
    }
    LOGI("Backup: %d saves copied to %s", copied, WideToUtf8(dir).c_str());
    std::vector<Copy> all = Copies();
    for (size_t i = kKeep; i < all.size(); ++i) fs::remove_all(all[i].folder, ec);
    return dir;
}

std::vector<Copy> Copies() {
    std::vector<Copy> out;
    std::error_code ec;
    for (auto it = fs::directory_iterator(Root(), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        std::wstring folder = it->path().wstring() + L"\\";
        if (!GetFileAttributesExW(folder.c_str(), GetFileExInfoStandard, &a)) continue;
        out.push_back({folder, ((uint64_t)a.ftCreationTime.dwHighDateTime << 32) | a.ftCreationTime.dwLowDateTime});
    }
    std::sort(out.begin(), out.end(), [](const Copy& a, const Copy& b) { return a.folder > b.folder; });  // the names are times
    return out;
}

bool HasSlot(const Copy& copy, int slot) { return FileExists(copy.folder + L"GTASAsf" + std::to_wstring(slot) + L".b"); }

bool Restore(const Copy& copy, int slot, const std::wstring& userFiles, const std::wstring& gameDir) {
    if (!HasSlot(copy, slot)) return false;
    Backup(userFiles, gameDir);
    EnsureDirectory(userFiles);
    bool ok = CopyFileW((copy.folder + L"GTASAsf" + std::to_wstring(slot) + L".b").c_str(), SlotPath(userFiles, slot).c_str(), FALSE) != 0;
    // the slot's game goes back with it: a new game saved over it since has another, and its partners' profiles
    if (ok) {
        std::wstring key = L"slot" + std::to_wstring(slot);
        wchar_t game[16] = L"";
        GetPrivateProfileStringW(L"games", key.c_str(), L"", game, 16, (copy.folder + L"coop_games.ini").c_str());
        if (*game) WritePrivateProfileStringW(L"games", key.c_str(), game, (userFiles + L"coop_games.ini").c_str());
    }
    LOGI("Backup: slot %d restored from %s: %s", slot, WideToUtf8(copy.folder).c_str(), ok ? "ok" : "failed");
    return ok;
}

namespace {
uint64_t WriteTime(const std::wstring& file) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a)) return 0;
    return ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}
}  // namespace

std::vector<Copy> Versions(int slot, const std::wstring& userFiles) {
    std::vector<Copy> out;
    std::vector<uint64_t> seen{WriteTime(SlotPath(userFiles, slot))};  // CopyFile keeps a file's time: one save, one time
    std::wstring name = L"GTASAsf" + std::to_wstring(slot) + L".b";
    for (const Copy& c : Copies()) {
        uint64_t t = WriteTime(c.folder + name);
        if (!t || std::find(seen.begin(), seen.end(), t) != seen.end()) continue;
        seen.push_back(t);
        out.push_back({c.folder, t});
    }
    return out;
}

std::vector<std::wstring> Partners(int slot, const std::wstring& userFiles, const std::wstring& gameDir) {
    std::vector<std::wstring> out;
    wchar_t game[16] = L"";
    GetPrivateProfileStringW(L"games", (L"slot" + std::to_wstring(slot)).c_str(), L"", game, 16, (userFiles + L"coop_games.ini").c_str());
    if (!*game) return out;
    std::error_code ec;
    for (auto it = fs::directory_iterator(gameDir + L"coop\\server-data\\profiles\\" + game, ec); !ec && it != fs::directory_iterator();
         it.increment(ec))
        if (it->path().extension() == L".bin") out.push_back(it->path().stem().wstring());
    return out;
}

}  // namespace coop::launcher::saves
