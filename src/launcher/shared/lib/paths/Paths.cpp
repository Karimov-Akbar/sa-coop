#include "shared/lib/paths/Paths.h"

#include <windows.h>
#include <shlobj.h>

#include "common/lib/util/Util.h"

namespace coop::launcher::paths {

namespace {
std::wstring Known(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    if (!out.empty() && out.back() != L'\\') out += L'\\';
    return out;
}
}  // namespace

std::wstring Data() {
    static std::wstring dir = [] {
        // tests: a folder of their own, the player's settings and backups stay untouched
        wchar_t test[MAX_PATH] = L"";
        if (GetEnvironmentVariableW(L"SACOOP_LAUNCHER_DATA", test, MAX_PATH) && *test) {
            std::wstring d = test;
            if (d.back() != L'\\') d += L'\\';
            EnsureDirectory(d);
            return d;
        }
        std::wstring d = Known(FOLDERID_LocalAppData);
        if (d.empty()) d = Exe();
        d += L"SA-COOP\\";
        EnsureDirectory(d);
        return d;
    }();
    return dir;
}

std::wstring Documents() { return Known(FOLDERID_Documents); }
std::wstring Desktop() { return Known(FOLDERID_Desktop); }
std::wstring Exe() { return ModuleDir(nullptr); }

}  // namespace coop::launcher::paths
