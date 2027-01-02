#include "entities/game/Game.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>

#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"
#include "shared/lib/paths/Paths.h"

namespace coop::launcher::game {

namespace {

uint64_t SizeOf(const std::wstring& file) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

// GTA SA 1.0 US by the mark the mod itself looks for in the running game (Core.cpp: 0x94BF at 0x82457C), where it lies in
// the file. By the size the compact exe some builds carry (#177) was known in one copy of it only: another, 1 KB of
// resources longer, was refused as a wrong version (21.12).
bool IsUs10(const std::wstring& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint32_t mark = 0;
    DWORD got = 0;
    bool ok = SetFilePointer(h, 0x82457C - 0x401000 + 0x400, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
              ReadFile(h, &mark, sizeof mark, &got, nullptr) && got == sizeof mark && mark == 0x94BF;
    CloseHandle(h);
    return ok;
}

// sa_modern's x86-64 executable (PE machine 0x8664) has no ASI loader: SA-COOP-x64.exe injects coop64.dll.
bool IsModern64(const std::wstring& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint32_t peOff = 0;
    DWORD got = 0;
    bool ok = SetFilePointer(h, 0x3C, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
              ReadFile(h, &peOff, 4, &got, nullptr) && got == 4 && peOff >= 0x40 && peOff < 0x01000000 &&
              SetFilePointer(h, peOff, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER;
    uint32_t sig = 0;
    uint16_t machine = 0;
    if (ok) ok = ReadFile(h, &sig, 4, &got, nullptr) && got == 4 && sig == 0x00004550 &&
                   ReadFile(h, &machine, 2, &got, nullptr) && got == 2 && machine == 0x8664;
    CloseHandle(h);
    return ok;
}

bool Contains(const std::vector<uint8_t>& data, std::string_view what) {
    return std::search(data.begin(), data.end(), what.begin(), what.end()) != data.end();
}

std::wstring WithSlash(std::wstring p) {
    if (!p.empty() && p.back() != L'\\') p += L'\\';
    return p;
}

std::wstring RegString(HKEY root, const wchar_t* key, const wchar_t* value, REGSAM view) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, key, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS) return L"";
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    LONG r = RegQueryValueExW(k, value, nullptr, &type, (BYTE*)buf, &size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) ? buf : L"";
}

bool CanWrite(const std::wstring& dir) {
    std::wstring probe = dir + L"sacoop-launcher.tmp";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

}  // namespace

std::wstring ExeVersion(const std::wstring& file) {
    DWORD ignored = 0, size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!size) return L"";
    std::vector<uint8_t> info(size);
    if (!GetFileVersionInfoW(file.c_str(), 0, size, info.data())) return L"";
    wchar_t* text = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\ProductVersion", (void**)&text, &len) || !text) return L"";
    return std::wstring(text, wcsnlen(text, len));
}

Check Inspect(const std::wstring& given) {
    Check c;
    if (given.empty()) return c;
    const std::wstring dir = WithSlash(given);
    c.files = FileExists(dir + L"models\\gta3.img");
    for (const wchar_t* name : {L"gta_sa.exe", L"gta-sa.exe"})
        if (FileExists(dir + name)) {
            c.exe = name;
            break;
        }
    if (c.exe.empty()) {  // a build with its own name for the exe: the 1.0 US one
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"*.exe").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (IsUs10(dir + fd.cFileName) || IsModern64(dir + fd.cFileName)) c.exe = fd.cFileName;
            } while (c.exe.empty() && FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    if (!c.exe.empty()) {
        if (IsModern64(dir + c.exe)) {
            c.exeKind = Exe::Modern64;
            c.modern64 = true;
        } else {
            c.exeKind = !IsUs10(dir + c.exe) ? Exe::Other : SizeOf(dir + c.exe) < kSupportedExeSize ? Exe::Us10Compact : Exe::Us10;
        }
    }
    if (c.modern64) {
        // x86-64 sa_modern: no ASI loader; SA-COOP-x64.exe injects coop64.dll
        c.loader = Loader::Present;
        if (FileExists(dir + L"coop64.dll")) {
            if (!FileExists(dir + kUnfinished)) c.mod = WideToUtf8(ExeVersion(dir + L"coop64.dll"));
            if (c.mod.empty()) c.mod = "?";
        }
    } else {
        // install.bat's way: the game's vorbisFile.dll has its own name inside in lower case, a loader in its place has not
        std::vector<uint8_t> vorbis;
        if (ReadFileBytes(dir + L"vorbisFile.dll", vorbis)) {
            bool original = Contains(vorbis, "vorbisfile.dll");
            c.loader = original && !FileExists(dir + L"dinput8.dll") ? Loader::Original : Loader::Present;
            std::vector<uint8_t> hooked;
            if (!original && Contains(vorbis, "vorbisHooked") && ReadFileBytes(dir + L"vorbisHooked.dll", hooked))
                c.oldOursOverOther = !Contains(hooked, "vorbisfile.dll");
        }
        if (FileExists(dir + L"coop.asi")) {
            if (!FileExists(dir + kUnfinished)) c.mod = WideToUtf8(ExeVersion(dir + L"coop.asi"));
            if (c.mod.empty()) c.mod = "?";
        }
        c.samp = FileExists(dir + L"samp.dll");
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(dir + L"modloader", std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it.depth() > 3) it.disable_recursion_pending();
            if (_wcsicmp(it->path().filename().c_str(), L"coop.asi") == 0) {
                c.inModloader = true;
                break;
            }
        }
    }
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(dir.c_str(), &free, nullptr, nullptr)) c.freeBytes = free.QuadPart;
    c.writable = CanWrite(dir);
    return c;
}

std::vector<std::wstring> Find() {
    std::vector<std::wstring> out;
    auto add = [&](std::wstring d) {
        d = WithSlash(d);
        if (d.size() < 3 || !FileExists(d + L"models\\gta3.img")) return;
        for (auto& o : out)
            if (CompareStringOrdinal(o.c_str(), -1, d.c_str(), -1, TRUE) == CSTR_EQUAL) return;
        out.push_back(d);
    };
    add(paths::Exe());
    for (REGSAM view : {(REGSAM)KEY_WOW64_32KEY, (REGSAM)KEY_WOW64_64KEY}) {
        std::wstring exe = RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Rockstar Games\\GTA San Andreas\\Installation", L"ExePath", view);
        exe.erase(std::remove(exe.begin(), exe.end(), L'"'), exe.end());
        if (size_t slash = exe.find_last_of(L'\\'); slash != std::wstring::npos) add(exe.substr(0, slash));
    }
    std::wstring steam = RegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0);
    if (!steam.empty()) {
        std::replace(steam.begin(), steam.end(), L'/', L'\\');
        add(WithSlash(steam) + L"steamapps\\common\\Grand Theft Auto San Andreas");
    }
    DWORD drives = GetLogicalDrives();
    for (wchar_t d = L'C'; d <= L'Z'; ++d) {
        if (!(drives & (1u << (d - L'A')))) continue;
        std::wstring root = std::wstring(1, d) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        for (const wchar_t* sub : {L"GTA San Andreas", L"Games\\GTA San Andreas", L"Games\\Grand Theft Auto San Andreas",
                                   L"Program Files (x86)\\Rockstar Games\\GTA San Andreas",
                                   L"Program Files\\Rockstar Games\\GTA San Andreas"})
            add(root + sub);
    }
    return out;
}

std::wstring UserFiles(const std::wstring& dir) {
    Ini ini;
    ini.Load(CoopDir(dir) + L"coop.ini");
    std::wstring custom = Utf8ToWide(ini.Get("game", "user_dir"));
    if (!custom.empty()) {  // the mod's own rule (app/patches): a relative folder is under coop\ of the game
        if (custom.size() > 1 && custom[1] != L':' && custom[0] != L'\\') custom = CoopDir(dir) + custom;
        return WithSlash(custom);
    }
    return paths::Documents() + L"GTA San Andreas User Files\\";
}

}  // namespace coop::launcher::game
