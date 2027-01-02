// SA-COOP.exe: the launcher of SA:COOP. It finds the game, installs and updates the mod, sets coop.ini and starts the
// game to host, join or play alone (docs/ARCHITECTURE.md, «Лаунчер»).
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <map>
#include <string>

#include "app/router/Router.h"
#include "app/window/Window.h"
#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "app/boot/Boot.h"
#include "pages/main/MainPage.h"
#include "entities/game/Game.h"
#include "entities/settings/Settings.h"
#include "features/launch/Launch.h"
#include "features/invite-link/InviteLink.h"
#include "features/update/Update.h"
#include "shared/gfx/Painter.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/task/Task.h"

using namespace coop;
using namespace coop::launcher;

namespace {

const std::map<std::wstring, ui::PageId> kPages = {
    {L"main", ui::PageId::Main},       {L"start", ui::PageId::Start},     {L"host", ui::PageId::Host},
    {L"saves", ui::PageId::Saves},     {L"join", ui::PageId::Join},       {L"settings", ui::PageId::Settings},
    {L"updates", ui::PageId::Updates}, {L"help", ui::PageId::Help},       {L"install", ui::PageId::Install},
    {L"network", ui::PageId::Network}, {L"folders", ui::PageId::Folders},
};

// Tests: SA-COOP.exe --shot <page> <out.png> [--size W H] [--wait ms] [--en] [--hero N] [--link L] draws a page into a PNG
// without a window (the screen is never captured). --wait lets the release list and checks come in first; --hero: the main
// screen's first character (a wait of 15.5 s then shows the dissolve into the next half-way); --link: the join page as the
// browser opens it.
int Shot(int argc, wchar_t** argv) {
    if (argc < 4 || !kPages.count(argv[2])) return 2;
    update::HoldAuto();  // a picture never changes the player's game
    int w = 1280, h = 720;
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--hero") == 0) pages::FixHeroes(_wtoi(argv[i + 1]));
        if (wcscmp(argv[i], L"--link") == 0) invitelink::Keep(WideToUtf8(argv[i + 1]));
    }
    app::Router router;
    router.Open(kPages.at(argv[2]));  // first: what the page starts (a check, the list of games) runs during the wait
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--en") == 0) i18n::Use(i18n::Lang::En);
        if (wcscmp(argv[i], L"--lang") == 0 && i + 1 < argc) i18n::Use(i18n::FromCode(WideToUtf8(argv[i + 1])));
        if (wcscmp(argv[i], L"--size") == 0 && i + 2 < argc) w = _wtoi(argv[i + 1]), h = _wtoi(argv[i + 2]);
        if (wcscmp(argv[i], L"--wait") == 0 && i + 1 < argc) {
            DWORD until = GetTickCount() + (DWORD)_wtoi(argv[i + 1]);
            while (GetTickCount() < until) {
                task::RunPosted();
                Sleep(50);
            }
            task::RunPosted();
        }
    }
    // --input "move X Y; click X Y; key VK; type TEXT; wheel N; wait MS": what a player does before the picture (canvas
    // units at 1280x720; the wheel's notches, down is negative)
    std::vector<ui::Input> events;
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], L"--input") != 0) continue;
        for (const std::string& step : Split(WideToUtf8(argv[i + 1]), ';')) {
            std::vector<std::string> f = Split(Trim(step), ' ');
            ui::Input in;
            if (f.size() == 3 && (f[0] == "move" || f[0] == "click")) {
                in.mx = (float)atof(f[1].c_str()), in.my = (float)atof(f[2].c_str());
                in.moved = true, in.click = f[0] == "click";
            } else if (f.size() == 2 && f[0] == "key") {
                in.key = atoi(f[1].c_str());
            } else if (f.size() == 2 && f[0] == "wheel") {
                in.wheel = (float)atof(f[1].c_str());
            } else if (f.size() >= 2 && f[0] == "type") {
                in.typed = Utf8ToWide(Trim(step).substr(5));  // the rest of the step, spaces too
            } else if (f.size() == 2 && f[0] == "wait") {
                in.wait = atoi(f[1].c_str());
            } else {
                continue;
            }
            events.push_back(in);
        }
    }
    return app::RenderShot(router, w, h, argv[3], events) ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // Test hooks: --inspect <dir> [out.txt] writes what the launcher sees in a game folder; --start <host|solo> [out.txt]
    // starts the current folder through the normal launch path and writes its error (empty on success).
    if (argc >= 3 && wcscmp(argv[1], L"--inspect") == 0) {
        game::Check c = game::Inspect(argv[2]);
        const wchar_t* kinds[] = {L"missing", L"us10", L"us10_compact", L"modern64", L"other"};
        std::string text = "files=" + std::to_string(c.files ? 1 : 0) + "\nexe=" + WideToUtf8(c.exe) +
                           "\nkind=" + WideToUtf8(kinds[(int)c.exeKind]) + "\nmodern64=" + (c.modern64 ? "1" : "0") +
                           "\nmod=" + c.mod + "\nloader=" + (c.loader == game::Loader::Present ? "present" : c.loader == game::Loader::Original ? "original" : "missing") +
                           "\nwritable=" + (c.writable ? "1" : "0") + "\n";
        std::wstring out = argc >= 4 ? argv[3] : paths::Data() + L"inspect.txt";
        WriteFileBytes(out, text.data(), text.size(), false);
        return 0;
    }
    if (argc >= 2 && wcscmp(argv[1], L"--start") == 0) {
        settings::Load();
        game::Recheck();
        launch::Mode mode = argc >= 3 && wcscmp(argv[2], L"host") == 0 ? launch::Mode::Host
                            : argc >= 3 && wcscmp(argv[2], L"join") == 0 ? launch::Mode::Join : launch::Mode::Solo;
        std::wstring err = launch::Start(mode);
        std::string text = WideToUtf8(err) + "\n";
        std::wstring out = argc >= 4 ? argv[3] : paths::Data() + L"start.txt";
        WriteFileBytes(out, text.data(), text.size(), false);
        return err.empty() ? 0 : 1;
    }
    // Test hook: --update-test <url> <zip-size> <version> <dir> [out.txt] runs one archive through the normal update
    // path (download ranges, CRC, file writes, obsolete manifest cleanup, loader rules) and writes "ok" or the error.
    if (argc >= 6 && wcscmp(argv[1], L"--update-test") == 0) {
        std::string error;
        const uint64_t size = _wcstoui64(argv[3], nullptr, 10);
        bool ok = update::ApplyForTest(argv[5], WideToUtf8(argv[2]), size, WideToUtf8(argv[4]), error);
        std::string text = ok ? "ok\n" : "error: " + error + "\n";
        std::wstring out = argc >= 7 ? argv[6] : paths::Data() + L"update-test.txt";
        WriteFileBytes(out, text.data(), text.size(), false);
        return ok ? 0 : 1;
    }
    bool shot = argc > 1 && wcscmp(argv[1], L"--shot") == 0;
    i18n::Use(i18n::OfSystem(GetUserDefaultUILanguage()));  // until a game folder says its own

    // --link <sacoop://join?...>: an invite link from the browser. The game takes it when it runs, else the launcher does.
    std::string link = argc > 2 && wcscmp(argv[1], L"--link") == 0 ? WideToUtf8(argv[2]) : "";
    if (!link.empty() && invitelink::Send(invitelink::kGameWindow, link)) return 0;

    // one launcher at a time: a second start brings the first one forward
    HANDLE single = shot ? nullptr : CreateMutexW(nullptr, TRUE, L"SA-COOP-Launcher");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!link.empty()) invitelink::Send(app::kWindowClass, link);
        if (HWND other = FindWindowW(app::kWindowClass, nullptr)) {
            ShowWindow(other, IsIconic(other) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(other);
        }
        return 0;
    }
    log::Open(paths::Data() + (shot ? L"launcher-shot.log" : L"launcher.log"));  // not a second start's: the first one writes in it
    LOGI("SA:COOP launcher %s", COOP_VERSION_STR);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!gfx::Gfx().Init()) {
        MessageBoxW(nullptr, L"SA:COOP: the launcher could not load its fonts and pictures.", L"SA:COOP", MB_ICONERROR);
        return 1;
    }
    boot::Start();
    int code = 0;
    if (shot) {
        code = Shot(argc, argv);
    } else {
        invitelink::Register();
        invitelink::Keep(link);
        app::Router router;
        router.Open(boot::FirstPage());
        code = app::RunWindow(router);
    }
    boot::Stop();
    gfx::Gfx().Shutdown();
    LocalFree(argv);
    if (single) CloseHandle(single);
    return code;
}
