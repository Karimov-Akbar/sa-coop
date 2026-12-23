#include "features/logs/Logs.h"

#include <windows.h>
#include <winevt.h>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/zip/Zip.h"

namespace coop::launcher::logs {

namespace {

// What Windows itself noted of these programs' crashes and hangs in its Application log: the exception, the module and
// the place in it, the time. The mod's crash.log has nothing of a crash before the mod stands, in a graphics driver's or
// an overlay's code at the start, or with the stack used up (#153, #156, a host's first start on 11.12.2026). The newest
// 40 of the last 60 days as XML, without the names of the Windows user and the PC; empty: none.
std::string WindowsCrashes(std::initializer_list<std::wstring> exes) {
    std::wstring names;
    for (const std::wstring& exe : exes)
        if (exe.find(L'\'') == std::wstring::npos) names += (names.empty() ? L"Data='" : L" or Data='") + exe + L"'";
    std::wstring query = L"*[System[Provider[@Name='Application Error' or @Name='Application Hang' or @Name='Windows Error Reporting']"
                         L" and TimeCreated[timediff(@SystemTime) <= 5184000000]] and EventData[" + names + L"]]";
    EVT_HANDLE found = EvtQuery(nullptr, L"Application", query.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!found) return Format("The Application log did not open: error %lu\n", GetLastError());
    std::string out;
    EVT_HANDLE event = nullptr;
    for (DWORD n = 0, count = 0; count < 40 && EvtNext(found, 1, &event, 2000, 0, &n) && n; ++count) {
        DWORD size = 0, properties = 0;
        EvtRender(nullptr, event, EvtRenderEventXml, 0, nullptr, &size, &properties);
        std::wstring xml(size / sizeof(wchar_t) + 1, L'\0');
        if (size && size < (1 << 20) && EvtRender(nullptr, event, EvtRenderEventXml, size, xml.data(), &size, &properties))
            out += WideToUtf8(xml.c_str()) + "\r\n\r\n";
        EvtClose(event);
    }
    EvtClose(found);
    wchar_t home[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);  // C:\Users\name
    std::string user = WideToUtf8(home);
    user = user.substr(user.find_last_of('\\') + 1);
    for (size_t at = 0; !user.empty() && (at = out.find("\\" + user + "\\", at)) != std::string::npos; at += 2)
        out.replace(at + 1, user.size(), "~");
    for (size_t at = 0; (at = out.find("<Computer>", at)) != std::string::npos; ++at)  // the PC's name, the user's number
        if (size_t end = out.find("</System>", at); end != std::string::npos) out.erase(at, end - at);
    return out;
}

}  // namespace

std::wstring Collect() {
    const std::wstring& dir = game::CurrentDir();
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::wstring day = MonthDay(st.wDay, st.wMonth);
    std::wstring path = paths::Desktop() + TR(L"SA-COOP логи ", L"SA-COOP logs ") + day + L".zip";
    if (FileExists(path)) {
        wchar_t clock[16];
        swprintf(clock, 16, L" %02u-%02u", st.wHour, st.wMinute);
        path = path.substr(0, path.size() - 4) + clock + L".zip";
    }
    zip::Writer zip;
    if (!zip.Open(path)) return L"";
    int added = 0;
    auto add = [&](const std::wstring& file, const std::string& name) {
        std::vector<uint8_t> data;
        if (!file.empty() && ReadFileBytes(file, data) && zip.Add(name, std::string_view((const char*)data.data(), data.size()))) ++added;
    };
    if (!dir.empty()) {
        std::wstring coop = game::CoopDir(dir);
        for (const char* name : {"coop.log", "coop.old.log", "coop.old2.log", "coop.old3.log", "crash.log", "crash.old.log"})
            add(coop + Utf8ToWide(name), name);
        for (const char* name : {"server.log", "server.old.log", "server.old2.log", "server.old3.log"})
            add(coop + L"server-data\\" + Utf8ToWide(name), name);
    }
    add(paths::Data() + L"launcher.log", "launcher.log");
    const game::Check& c = game::Current();
    if (std::string crashes = WindowsCrashes({c.exe.empty() ? L"gta_sa.exe" : c.exe, L"coop-server.exe", L"SA-COOP.exe"}); !crashes.empty())
        zip.Add("windows-crashes.xml.txt", crashes);
    OSVERSIONINFOW os{sizeof os};
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);  // GetVersionEx lies to programs without a manifest entry
    if (auto fn = (RtlGetVersion)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) fn(&os);
    std::string info = Format("launcher %s\nmod %s\nexe %s (%s)\nloader %d\nsamp %d\nwindows %lu.%lu.%lu\n", COOP_VERSION_STR,
                              c.mod.c_str(), WideToUtf8(c.exe).c_str(),
                              c.exeKind == game::Exe::Us10 ? "1.0 US" : c.exeKind == game::Exe::Us10Compact ? "1.0 US compact" : "other",
                              (int)c.loader, (int)c.samp, os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber);
    zip.Add("info.txt", info);
    if (!zip.Close() || !added) {
        DeleteFileW(path.c_str());
        return L"";
    }
    LOGI("Logs: %d files in %s", added, WideToUtf8(path).c_str());
    return path;
}

}  // namespace coop::launcher::logs
