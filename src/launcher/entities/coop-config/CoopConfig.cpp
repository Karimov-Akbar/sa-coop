#include "entities/coop-config/CoopConfig.h"

#include <windows.h>

#include "common/config/coop-ini/DefaultIni.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"

namespace coop::launcher::coopcfg {

namespace {

Ini g_ini;
std::wstring g_path;
FILETIME g_time{};
ULONGLONG g_checked = 0;

std::wstring Path() {
    const std::wstring& dir = game::CurrentDir();
    return dir.empty() ? L"" : game::CoopDir(dir) + L"coop.ini";
}

FILETIME TimeOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) ? a.ftLastWriteTime : FILETIME{};
}

const Ini& Fresh() {
    std::wstring path = Path();
    ULONGLONG now = GetTickCount64();
    if (path == g_path && now - g_checked < 1000) return g_ini;
    g_checked = now;
    FILETIME t = TimeOf(path);
    if (path == g_path && CompareFileTime(&t, &g_time) == 0) return g_ini;
    g_path = path, g_time = t;
    g_ini = Ini();
    if (!path.empty()) g_ini.Load(path);
    return g_ini;
}

}  // namespace

std::string Get(const char* section, const char* key, const std::string& def) { return Fresh().Get(section, key, def); }
int GetInt(const char* section, const char* key, int def) { return Fresh().GetInt(section, key, def); }
bool GetBool(const char* section, const char* key, bool def) { return Fresh().GetBool(section, key, def); }
float GetFloat(const char* section, const char* key, float def) { return Fresh().GetFloat(section, key, def); }

bool Set(const char* section, const char* key, const std::string& value) {
    std::wstring path = Path();
    if (path.empty()) return false;
    EnsureDirectory(path.substr(0, path.find_last_of(L'\\') + 1));
    if (!FileExists(path)) coopini::WriteDefault(path);  // the game has not run with the mod yet: its commented file
    Ini ini;
    ini.Load(path);  // the file as it is now: the mod may have written it since the copy was read
    if (ini.Get(section, key, "\x01") == value) return true;
    ini.Set(section, key, value);
    if (!ini.Save(path)) {
        LOGW("coop.ini: %s.%s not written", section, key);
        return false;
    }
    g_path.clear();  // read again on the next Get
    return true;
}

bool SetFloat(const char* section, const char* key, float value) {
    char text[32];
    snprintf(text, sizeof text, "%.2f", value);
    return Set(section, key, text);
}

}  // namespace coop::launcher::coopcfg
