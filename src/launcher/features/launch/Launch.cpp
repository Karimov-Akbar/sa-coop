#include "features/launch/Launch.h"

#include <windows.h>
#include <shellapi.h>

#include <atomic>

#include "common/config/coop-ini/DefaultIni.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/saves/Backup.h"
#include "entities/settings/Settings.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/task/Task.h"

namespace coop::launcher::launch {

namespace {

// "<game folder>\n<the player's own auto_connect>" while coop.ini holds ours, until the game has read it
std::wstring Pending() { return paths::Data() + L"auto-connect.txt"; }

std::atomic<bool> g_watching{false};

void PutBack(const std::wstring& dir, bool own) {
    Ini ini;
    std::wstring path = game::CoopDir(dir) + L"coop.ini";
    if (ini.Load(path) && ini.GetBool("connect", "auto_connect", false) != own) {
        ini.SetInt("connect", "auto_connect", own ? 1 : 0);
        ini.Save(path);
        LOGI("Launch: auto_connect is %d again", own ? 1 : 0);
    }
    DeleteFileW(Pending().c_str());
}

// The mod reads coop.ini as it loads and says «Initialisation complete» in coop.log; from then on the player's own
// value can go back (a game started later by hand must not host or join by itself).
void WatchStart(std::wstring dir, bool own, FILETIME started, HANDLE process) {
    std::wstring log = game::CoopDir(dir) + L"coop.log";
    for (int i = 0; i < 180; ++i) {
        if (WaitForSingleObject(process, 500) == WAIT_OBJECT_0) break;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (!GetFileAttributesExW(log.c_str(), GetFileExInfoStandard, &a) || CompareFileTime(&a.ftLastWriteTime, &started) < 0) continue;
        std::vector<uint8_t> data;
        if (ReadFileBytes(log, data) && std::string(data.begin(), data.end()).find("Initialisation complete") != std::string::npos) break;
    }
    CloseHandle(process);
    task::Post([dir, own] {
        PutBack(dir, own);
        g_watching = false;
    });
}

}  // namespace

std::wstring Start(Mode mode, const std::string& address, const std::string& password, bool listed) {
    const std::wstring& dir = game::CurrentDir();
    const game::Check& c = game::Current();
    if (dir.empty() || c.exe.empty()) return TR(L"Игра не найдена.", L"Game not found.");
    if (c.mod.empty()) return TR(L"Мод не установлен.", L"The mod is not installed.");
    if (game::Running(dir)) return TR(L"Игра уже запущена.", L"The game is already running.");
    if (g_watching) return TR(L"Игра ещё запускается.", L"The game is still starting.");

    std::wstring path = game::CoopDir(dir) + L"coop.ini";
    EnsureDirectory(game::CoopDir(dir));
    if (!FileExists(path)) coopini::WriteDefault(path);  // the game has not run with the mod yet
    Ini ini;
    ini.Load(path);
    bool own = ini.GetBool("connect", "auto_connect", false);
    bool want = mode != Mode::Solo;
    if (mode != Mode::Solo) {
        ini.Set("connect", "mode", mode == Mode::Host ? "host" : "join");
        if (mode == Mode::Join) {
            ini.Set("connect", "host", address);
            ini.Set("connect", "password", password);
            if (listed) ini.Set("connect", "listed", address);
        }
    }
    bool watch = want || own;  // «Играть одному» with the player's own auto_connect: off for this start only
    if (watch) {
        ini.SetInt("connect", "auto_connect", want ? 1 : 0);
        if (!ini.Save(path)) return TR(L"Не удалось записать coop.ini.", L"Could not write coop.ini.");
        std::string marker = WideToUtf8(dir) + "\n" + (own ? "1" : "0");
        WriteFileBytes(Pending(), marker.data(), marker.size());
    }
    if (mode == Mode::Host) saves::Backup(game::UserFiles(dir), dir);

    std::wstring exe = dir + c.exe;
    std::wstring injector, params;
    if (c.exeKind == game::Exe::Modern64) {
        // x86-64 sa_modern: SA-COOP-x64.exe injects coop64.dll into the game
        for (const std::wstring& at : {dir + L"SA-COOP-x64.exe", paths::Exe() + L"SA-COOP-x64.exe"}) {
            if (FileExists(at)) { injector = at; break; }
        }
        if (injector.empty() || !FileExists(dir + L"coop64.dll")) {
            if (watch) PutBack(dir, own);
            return std::wstring(TR(L"Игра не запустилась.", L"The game did not start.")) + L" (SA-COOP-x64.exe / coop64.dll)";
        }
        auto quote = [](const std::wstring& a) { return L"\"" + a + L"\""; };
        params = L"--dll " + quote(dir + L"coop64.dll") + L" " + quote(exe);
    }
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    // ShellExecuteEx, not CreateProcess: a game set to run as administrator asks for it instead of failing
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = (injector.empty() ? exe : injector).c_str();
    if (!params.empty()) sei.lpParameters = params.c_str();
    sei.lpDirectory = dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        LOGW("Launch: %s did not start (%lu)", WideToUtf8(injector.empty() ? exe : injector).c_str(), GetLastError());
        if (watch) PutBack(dir, own);
        return TR(L"Игра не запустилась.", L"The game did not start.");
    }
    LOGI("Launch: %s started (%s)", WideToUtf8(injector.empty() ? exe : injector).c_str(), mode == Mode::Host ? "host" : mode == Mode::Join ? "join" : "alone");
    if (watch && sei.hProcess) {
        g_watching = true;
        task::Async([dir, own, now, h = sei.hProcess] { WatchStart(dir, own, now, h); });
    } else if (sei.hProcess) {
        CloseHandle(sei.hProcess);
    }
    return L"";
}

bool Watching() { return g_watching; }

void AfterStart(ui::Ui& ui) {
    switch (settings::Get().after) {
    case settings::After::Minimize: ui.Request(ui::Window::Minimize); break;
    case settings::After::Close: ui.Request(ui::Window::Close); break;
    case settings::After::Stay: break;
    }
}

void Recover() {
    std::vector<uint8_t> data;
    if (!ReadFileBytes(Pending(), data)) return;
    std::string text(data.begin(), data.end());
    size_t nl = text.find('\n');
    std::wstring dir = Utf8ToWide(text.substr(0, nl));
    bool own = nl != std::string::npos && text.compare(nl + 1, 1, "1") == 0;
    if (!dir.empty() && !game::Running(dir)) PutBack(dir, own);
}

}  // namespace coop::launcher::launch
