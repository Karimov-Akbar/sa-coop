#include "common/lib/log/Log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace coop::log {

static std::mutex g_mutex;
static FILE* g_file = nullptr;
static bool g_console = false;
static Level g_min = Level::Debug;
static void (*g_sink)(Level, const char*) = nullptr;

void Open(const std::wstring& path, bool alsoConsole) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) fclose(g_file);
    // The last run's log stays as *.old.log: a game restarted after a crash wrote over the log the report needed. Two runs
    // further back stay too (*.old2.log, *.old3.log): with one kept, a session's log was gone after two more starts (22.12)
    size_t dot = path.rfind(L'.');
    auto named = [&](const wchar_t* tag) {  // coop.log -> coop.old.log
        std::wstring n = path;
        return n.insert(dot == std::wstring::npos ? n.size() : dot, tag);
    };
    MoveFileExW(named(L".old2").c_str(), named(L".old3").c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExW(named(L".old").c_str(), named(L".old2").c_str(), MOVEFILE_REPLACE_EXISTING);
    MoveFileExW(path.c_str(), named(L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfopen(path.c_str(), L"wb");
    if (g_file) fputs("\xEF\xBB\xBF", g_file);  // UTF-8 BOM so Notepad shows Cyrillic correctly
    g_console = alsoConsole;
}

void SetMinLevel(Level lvl) { g_min = lvl; }
void SetSink(void (*sink)(Level, const char*)) { g_sink = sink; }

void Write(Level lvl, const char* fmt, ...) {
    if (lvl < g_min) return;
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    static const char* names[] = {"DBG", "INF", "WRN", "ERR"};
    char line[4300];
    snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             names[(int)lvl], msg);

    // a fault in here with the lock held, reported by the crash handler on the same thread, waited for itself
    static thread_local bool writing = false;
    if (writing) return;
    writing = true;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) {
        fputs(line, g_file);
        fflush(g_file);
    }
    if (g_console) {
        // Console output in UTF-8 (the server sets the console code page to UTF-8).
        fputs(line, stdout);
        fflush(stdout);
    }
    if (g_sink) g_sink(lvl, line);
    writing = false;
}

}  // namespace coop::log
