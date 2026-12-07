#include "common/lib/log/Log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "common/lib/util/Util.h"
#include <chrono>
#include <ctime>
#endif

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
    // the last run's log stays as *.old.log: a game restarted after a crash wrote over the log the report needed
    std::wstring old = path;
    size_t dot = old.rfind(L'.');
    old.insert(dot == std::wstring::npos ? old.size() : dot, L".old");  // coop.log -> coop.old.log
#ifdef _WIN32
    MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfopen(path.c_str(), L"wb");
#else
    const auto native = coop::NativePath(path);
    const auto previous = coop::NativePath(old);

    rename(native.c_str(), previous.c_str());
    g_file = fopen(native.c_str(), "wb");
#endif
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

#ifdef _WIN32
    SYSTEMTIME st;
    GetLocalTime(&st);

    const int hour = st.wHour;
    const int minute = st.wMinute;
    const int second = st.wSecond;
    const int millis = st.wMilliseconds;
#else
    using namespace std::chrono;

    const auto now = system_clock::now();
    const auto seconds = floor<std::chrono::seconds>(now);
    const auto timestamp = system_clock::to_time_t(seconds);

    std::tm local{};
    localtime_r(&timestamp, &local);

    const int hour = local.tm_hour;
    const int minute = local.tm_min;
    const int second = local.tm_sec;

    const int millis = static_cast<int>(
        duration_cast<milliseconds>(now - seconds).count()
    );
#endif
    static const char* names[] = {"DBG", "INF", "WRN", "ERR"};
    char line[4300];
    snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s %s\n", hour, minute, second, millis,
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
