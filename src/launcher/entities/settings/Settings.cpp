#include "entities/settings/Settings.h"

#include <windows.h>

#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"
#include "shared/lib/paths/Paths.h"

namespace coop::launcher::settings {

namespace {
Settings g_settings;

std::wstring IniPath() { return paths::Data() + L"launcher.ini"; }

std::wstring WithSlash(std::wstring p) {
    if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += L'\\';
    return p;
}

bool SamePath(const std::wstring& a, const std::wstring& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }

std::wstring DefaultName(const std::wstring& path) {
    // the folder's own name: «GTA San Andreas», «GTA SA Clean»
    std::wstring p = path;
    while (!p.empty() && p.back() == L'\\') p.pop_back();
    size_t slash = p.find_last_of(L'\\');
    return slash == std::wstring::npos ? p : p.substr(slash + 1);
}
}  // namespace

Settings& Get() { return g_settings; }

void Load() {
    Ini ini;
    ini.Load(IniPath());
    Settings s;
    int count = ini.GetInt("folders", "count", 0);
    for (int i = 1; i <= count && i <= 32; ++i) {
        Folder f;
        f.path = WithSlash(Utf8ToWide(ini.Get("folders", "path" + std::to_string(i))));
        f.name = Utf8ToWide(ini.Get("folders", "name" + std::to_string(i)));
        if (f.path.size() > 1) {
            if (f.name.empty()) f.name = DefaultName(f.path);
            s.folders.push_back(f);
        }
    }
    s.current = ini.GetInt("folders", "current", s.folders.empty() ? 0 : 1) - 1;
    if (s.current < 0 || s.current >= (int)s.folders.size()) s.current = s.folders.empty() ? -1 : 0;
    std::string after = ToLower(ini.Get("launcher", "after_launch", "minimize"));
    s.after = after == "close" ? After::Close : after == "stay" ? After::Stay : After::Minimize;
    s.autoUpdate = ini.GetBool("launcher", "auto_update", true);
    s.sounds = ini.GetBool("launcher", "sounds", true);
    s.volume = ini.GetFloat("launcher", "volume", 0.8f);
    if (s.volume < 0 || s.volume > 1) s.volume = 0.8f;
    g_settings = s;
}

void Save() {
    Ini ini;
    ini.Load(IniPath());
    const Settings& s = g_settings;
    ini.SetInt("folders", "count", (int)s.folders.size());
    ini.SetInt("folders", "current", s.current + 1);
    for (size_t i = 0; i < s.folders.size(); ++i) {
        ini.Set("folders", "path" + std::to_string(i + 1), WideToUtf8(s.folders[i].path));
        ini.Set("folders", "name" + std::to_string(i + 1), WideToUtf8(s.folders[i].name));
    }
    ini.Set("launcher", "after_launch", s.after == After::Close ? "close" : s.after == After::Stay ? "stay" : "minimize");
    ini.SetInt("launcher", "auto_update", s.autoUpdate);
    ini.SetInt("launcher", "sounds", s.sounds);
    ini.Set("launcher", "volume", Format("%.2f", s.volume));
    ini.Save(IniPath());
}

const Folder* Current() {
    const Settings& s = g_settings;
    return s.current >= 0 && s.current < (int)s.folders.size() ? &s.folders[s.current] : nullptr;
}

void Use(const std::wstring& path, const std::wstring& name) {
    std::wstring p = WithSlash(path);
    Settings& s = g_settings;
    for (size_t i = 0; i < s.folders.size(); ++i)
        if (SamePath(s.folders[i].path, p)) {
            s.current = (int)i;
            if (!name.empty()) s.folders[i].name = name;
            Save();
            return;
        }
    s.folders.push_back({name.empty() ? DefaultName(p) : name, p});
    s.current = (int)s.folders.size() - 1;
    Save();
}

void Remove(int index) {
    Settings& s = g_settings;
    if (index < 0 || index >= (int)s.folders.size()) return;
    s.folders.erase(s.folders.begin() + index);
    if (s.current >= (int)s.folders.size()) s.current = (int)s.folders.size() - 1;
    Save();
}

}  // namespace coop::launcher::settings
