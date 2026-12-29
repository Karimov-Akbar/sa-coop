#include "app/crash-handler/CrashHandler.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"

namespace coop {

namespace {
#ifdef _WIN64
inline uintptr_t CtxIp(const CONTEXT& c) { return (uintptr_t)c.Rip; }
inline uintptr_t CtxSp(const CONTEXT& c) { return (uintptr_t)c.Rsp; }
inline uintptr_t CtxBp(const CONTEXT& c) { return (uintptr_t)c.Rbp; }
#else
inline uintptr_t CtxIp(const CONTEXT& c) { return (uintptr_t)c.Eip; }
inline uintptr_t CtxSp(const CONTEXT& c) { return (uintptr_t)c.Esp; }
inline uintptr_t CtxBp(const CONTEXT& c) { return (uintptr_t)c.Ebp; }
#endif

std::wstring g_crashPath;
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
volatile LONG g_firstChanceReports = 0, g_unhandledReports = 0;  // apart: first-chance ones used up the real crash's
volatile LONG g_inFilter = 0;
volatile LONG g_heartbeat = 0;
volatile LONG g_watchAll = 0;  // WatchAllModules
uintptr_t g_exeBase = 0, g_exeEnd = 0, g_selfBase = 0, g_selfEnd = 0;
DWORD g_mainThreadId = 0;
unsigned g_hangSeconds = 15;

bool DescribeAddress(uintptr_t addr, char* out, size_t outSize) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)addr, &mod) ||
        !mod) {
#ifdef _WIN64
        snprintf(out, outSize, "%016llX", (unsigned long long)addr);
#else
        snprintf(out, outSize, "%08X", (unsigned)addr);
#endif
        return false;
    }
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(mod, path, MAX_PATH);
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    std::string n = WideToUtf8(name);
#ifdef _WIN64
    if (mod == GetModuleHandleW(nullptr))
        snprintf(out, outSize, "%016llX (gta_sa.exe)", (unsigned long long)addr);
    else
        snprintf(out, outSize, "%016llX (%s+%llX)", (unsigned long long)addr, n.c_str(),
                 (unsigned long long)(addr - (uintptr_t)mod));
#else
    if (mod == GetModuleHandleW(nullptr))
        snprintf(out, outSize, "%08X (gta_sa.exe)", (unsigned)addr);
    else
        snprintf(out, outSize, "%08X (%s+%X)", (unsigned)addr, n.c_str(), (unsigned)(addr - (uintptr_t)mod));
#endif
    return true;
}

bool IsExecutable(uintptr_t addr) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((void*)addr, &mbi, sizeof(mbi))) return false;
    DWORD p = mbi.Protect & 0xFF;
    return mbi.State == MEM_COMMIT &&
           (p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY);
}

// Writes return-address-looking values of a stack (from its top at esp/rsp). One machine word a slot.
void WriteStack(FILE* f, const uint8_t* stack, size_t size, int most = 40) {
    int found = 0;
    for (size_t a = 0; a + sizeof(uintptr_t) <= size && found < most; a += sizeof(uintptr_t)) {
        uintptr_t v = *(const uintptr_t*)(stack + a);
        if (v < 0x401000 || !IsExecutable(v)) continue;
        char d[160];
        DescribeAddress(v, d, sizeof(d));
#ifdef _WIN64
        fprintf(f, "  [rsp+%03X] %s\r\n", (unsigned)a, d);
#else
        fprintf(f, "  [esp+%03X] %s\r\n", (unsigned)a, d);
#endif
        ++found;
    }
}

void ModuleRange(HMODULE mod, uintptr_t& base, uintptr_t& end) {
    MODULEINFO mi{};
    if (mod && GetModuleInformation(GetCurrentProcess(), mod, &mi, sizeof(mi)))
        base = (uintptr_t)mi.lpBaseOfDll, end = base + mi.SizeOfImage;
}

void WriteReport(EXCEPTION_POINTERS* ep, bool firstChance) {
    if (InterlockedIncrement(firstChance ? &g_firstChanceReports : &g_unhandledReports) > (firstChance ? 6 : 2)) return;
    FILE* f = _wfopen(g_crashPath.c_str(), L"ab");
    if (!f) return;
    auto* er = ep->ExceptionRecord;
    auto* ctx = ep->ContextRecord;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char where[160];
    DescribeAddress((uintptr_t)er->ExceptionAddress, where, sizeof(where));
    fprintf(f, "\r\n==== %s %s - %04d-%02d-%02d %02d:%02d:%02d - %s ====\r\n", COOP_NAME, COOP_VERSION_STR, st.wYear,
            st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, firstChance ? "first-chance" : "UNHANDLED");
    fprintf(f, "Exception %08X at %s\r\n", (unsigned)er->ExceptionCode, where);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        fprintf(f, "  %s address %08X\r\n", er->ExceptionInformation[0] ? "write to" : "read from",
                (unsigned)er->ExceptionInformation[1]);
#ifdef _WIN64
    fprintf(f, "RAX=%016llX RBX=%016llX RCX=%016llX RDX=%016llX\r\nRSI=%016llX RDI=%016llX RBP=%016llX RSP=%016llX\r\n"
               "R8 =%016llX R9 =%016llX R10=%016llX R11=%016llX\r\nR12=%016llX R13=%016llX R14=%016llX R15=%016llX\r\n"
               "RIP=%016llX EFL=%08X\r\n",
            (unsigned long long)ctx->Rax, (unsigned long long)ctx->Rbx, (unsigned long long)ctx->Rcx,
            (unsigned long long)ctx->Rdx, (unsigned long long)ctx->Rsi, (unsigned long long)ctx->Rdi,
            (unsigned long long)ctx->Rbp, (unsigned long long)ctx->Rsp, (unsigned long long)ctx->R8,
            (unsigned long long)ctx->R9, (unsigned long long)ctx->R10, (unsigned long long)ctx->R11,
            (unsigned long long)ctx->R12, (unsigned long long)ctx->R13, (unsigned long long)ctx->R14,
            (unsigned long long)ctx->R15, (unsigned long long)ctx->Rip, (unsigned)ctx->EFlags);
#else
    fprintf(f, "EAX=%08X EBX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X\r\nEBP=%08X ESP=%08X EIP=%08X EFL=%08X\r\n",
            (unsigned)ctx->Eax, (unsigned)ctx->Ebx, (unsigned)ctx->Ecx, (unsigned)ctx->Edx, (unsigned)ctx->Esi,
            (unsigned)ctx->Edi, (unsigned)ctx->Ebp, (unsigned)ctx->Esp, (unsigned)ctx->Eip, (unsigned)ctx->EFlags);
#endif
    fprintf(f, "Probable call stack (return addresses on the stack):\r\n");
    // the handler runs on the faulting thread: its stack lies between NT_TIB::StackLimit and StackBase. A stack pointer
    // off it (the crash itself broke it) is not read: the read faulted in here, and the whole report was lost.
    auto* tib = (NT_TIB*)NtCurrentTeb();
#ifdef _WIN64
    uintptr_t base = (uintptr_t)tib->StackBase, limit = (uintptr_t)tib->StackLimit, sp = (uintptr_t)ctx->Rsp;
#else
    uintptr_t base = (uintptr_t)tib->StackBase, limit = (uintptr_t)tib->StackLimit, sp = CtxSp(*ctx);
#endif
    if (sp >= limit && sp < base) WriteStack(f, (const uint8_t*)sp, std::min<uintptr_t>(base, sp + 4096) - sp);
    else fprintf(f, "  ESP is not on the thread's stack\r\n");
    fclose(f);
    LOGE("Exception %08X at %s (%s) - see crash.log", (unsigned)er->ExceptionCode, where,
         firstChance ? "first-chance" : "unhandled");
}

// The game left its main loop (RsGlobal.quit): what breaks now breaks in the teardown, after CGame::FinalShutdown.
// Plugins that keep the players alive past it (MixSets' SkipShutdown, a GPS mod's ~CPlayerPed) crashed there on the
// freed texture pool, ten "crashes" in one player's report that were the game closing.
bool Quitting() {
#ifdef _WIN64
    return false;  // TODO(x64): read the game's quit flag once addresses come from the build's symbols
#else
    return game::RsGlobalQuit() != 0;
#endif
}

LONG WINAPI VectoredHandler(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (Quitting()) return EXCEPTION_CONTINUE_SEARCH;
    // the game's and ours only: drivers and plugins take and handle their own (IsBadReadPtr), the reports ran out on them.
    // While the mod has the game do something its player did not ask for (WatchAllModules), any module's is told too.
    uintptr_t at = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    bool ours = (at >= g_exeBase && at < g_exeEnd) || (at >= g_selfBase && at < g_selfEnd) || g_watchAll;
    if (ours && (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                 code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION || code == STATUS_HEAP_CORRUPTION)) {
        WriteReport(ep, true);
    }
    // A stack overflow is the end of the process wherever it happens, and the filter below may get no stack to write with:
    // told now, from any module, in the room InstallCrashHandler keeps for it. A host's game closed on a bike with no
    // crash.log and no line in its log (#153); a run-away recursion between two plugins' hooks would look like that.
    if (code == EXCEPTION_STACK_OVERFLOW) WriteReport(ep, true);
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* ep) {
    // a plugin's filter put over ours may call ours as its previous one (ReclaimCrashFilter): no loop
    if (InterlockedExchange(&g_inFilter, 1)) return EXCEPTION_CONTINUE_SEARCH;
    if (Quitting()) {
        LOGW("The game crashed while closing (exception %08X): it was closing anyway", (unsigned)ep->ExceptionRecord->ExceptionCode);
        TerminateProcess(GetCurrentProcess(), 0);
    }
    WriteReport(ep, false);
    LONG r = g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
    // nobody took it: Windows Error Reporting comes next, and its window may never show for a fullscreen game. The game
    // was gone while its process stayed, with the server it started still on the port (the next game connected to that
    // old server: "wrong password"). The report is written: the process ends here.
    if (r == EXCEPTION_CONTINUE_SEARCH) TerminateProcess(GetCurrentProcess(), ep->ExceptionRecord->ExceptionCode);
    return r;
}

// CStreaming's two read channels (ms_channel 0x8E4A60, 0x98 bytes each; ms_channelError 0x8E4B90) and the first
// model each one reads (CStreamingInfo 0x14 bytes from 0x8E4CC0: img +7, sector +8, size +0xC). A read that keeps
// failing holds the game in CStreaming::RetryLoadFile for good: these name the file it waits for.
void WriteStreaming(FILE* f) {
#ifdef _WIN64
    // The legacy 1.0 US streaming globals do not exist in the x64 address space; reading them in a crash handler
    // would fault recursively. sa_modern's streaming state is reachable by name, but a crash report must not depend
    // on resolver state.
    fprintf(f, "Streaming: x64 build (legacy channel globals unavailable)\r\n");
    return;
#else
    fprintf(f, "Streaming: channel error %d\r\n", *(volatile int32_t*)0x8E4B90);
    for (int c = 0; c < 2; ++c) {
        auto* ch = (volatile const uint8_t*)(0x8E4A60 + c * 0x98);
        int model = *(volatile const int32_t*)ch;
        fprintf(f, "  channel %d: state %d, sector %08X, %d sectors, tries %d, status %d, model %d", c,
                *(volatile const int32_t*)(ch + 0x80), (unsigned)*(volatile const int32_t*)(ch + 0x88),
                *(volatile const int32_t*)(ch + 0x8C), *(volatile const int32_t*)(ch + 0x90), *(volatile const int32_t*)(ch + 0x94),
                model);
        // where the game reads the table (a limit adjuster moves it, #82; Game.cpp's LoadStates, without its log line)
        static const uint8_t kCmp[] = {0x80, 0x3C, 0x95};  // cmp byte [edx*4 + disp32], imm8 at 0x47EFFF
        uintptr_t table = memcmp((const void*)0x47EFFF, kCmp, sizeof kCmp) ? 0x8E4CC0 : *(const uint32_t*)0x47F002 - 0x10;
        if (model >= 0 && model < game::ResourceCount()) {
            auto* info = (volatile const uint8_t*)(table + (uintptr_t)model * GAME_CLASS_SIZE("CStreamingInfo", 0x14));
            fprintf(f, " (img %u, sector %d, size %d, state %u)", info[7], *(volatile const int32_t*)(info + GAME_FIELD_OFFSET("CStreamingInfo", "m_cdPosn", 0x08)),
                    *(volatile const int32_t*)(info + GAME_FIELD_OFFSET("CStreamingInfo", "m_cdSize", 0x0C)), info[GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10)]);
        }
        fprintf(f, "\r\n");
    }
#endif
}

// Only the registers and a copy of the stack while it stands: it may hold the heap's, the CRT's or the loader's lock
// (a long load is where this trips), and the file and module calls after it waited for it forever.
bool Freeze(DWORD tid, CONTEXT& ctx, uint8_t* stack, size_t cap, size_t& size) {
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return false;
    size = 0;
    ctx = {};
    ctx.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(th) == (DWORD)-1) {
        CloseHandle(th);
        return false;
    }
    bool got = GetThreadContext(th, &ctx) != 0;
    MEMORY_BASIC_INFORMATION mbi{};
    uintptr_t sp = CtxSp(ctx);
    if (got && VirtualQuery((void*)sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        size = std::min<uintptr_t>((uintptr_t)mbi.BaseAddress + mbi.RegionSize - sp, cap);
        memcpy(stack, (void*)sp, size);
    }
    ResumeThread(th);
    CloseHandle(th);
    return got;
}

// The game's other threads, the tops of their stacks: a hang that is a wait for a lock another thread holds names that
// thread here. Three hangs of a partner (21.11, 0.3.4) stood in a file open of the game's CRT through modloader's
// std.asi, and the main thread's stack alone did not show what it waited for. Written after the main thread's report
// is closed: a thread that holds the loader's lock stops the module names below, and that report is on disk then.
void DumpOtherThreads(DWORD mainTid) {
    struct Shot {
        DWORD tid;
        uintptr_t eip;
        size_t size;
        uint8_t stack[2048];
    };
    static Shot shots[80];
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    for (BOOL ok = Thread32First(snap, &te); ok && n < 80; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == mainTid) continue;
        CONTEXT ctx;
        Shot& s = shots[n];
        if (!Freeze(te.th32ThreadID, ctx, s.stack, sizeof(s.stack), s.size)) continue;
        s.tid = te.th32ThreadID;
        s.eip = CtxIp(ctx);
        ++n;
    }
    CloseHandle(snap);
    FILE* f = _wfopen(g_crashPath.c_str(), L"ab");
    if (!f) return;
    fprintf(f, "Other threads: %d\r\n", n);
    fflush(f);
    for (int i = 0; i < n; ++i) {
        char where[160];
        DescribeAddress(shots[i].eip, where, sizeof(where));
        fprintf(f, " thread %u: EIP %s\r\n", (unsigned)shots[i].tid, where);
        WriteStack(f, shots[i].stack, shots[i].size, 10);
        fflush(f);
    }
    fclose(f);
}

void DumpThread(DWORD tid, const char* why, bool others) {
    static uint8_t stack[8192];
    size_t size = 0;
    CONTEXT ctx;
    if (!Freeze(tid, ctx, stack, sizeof(stack), size)) return;
    char where[160];
    DescribeAddress(CtxIp(ctx), where, sizeof(where));
    if (FILE* f = _wfopen(g_crashPath.c_str(), L"ab")) {
        SYSTEMTIME st;
        GetLocalTime(&st);
#ifdef _WIN64
        fprintf(f, "\r\n==== %s %s - %04d-%02d-%02d %02d:%02d:%02d - main thread %s ====\r\nRIP %s RSP=%016llX RBP=%016llX\r\n",
                COOP_NAME, COOP_VERSION_STR, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, why, where,
                (unsigned long long)CtxSp(ctx), (unsigned long long)CtxBp(ctx));
#else
        fprintf(f, "\r\n==== %s %s - %04d-%02d-%02d %02d:%02d:%02d - main thread %s ====\r\nEIP %s ESP=%08X EBP=%08X\r\n",
                COOP_NAME, COOP_VERSION_STR, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, why, where,
                (unsigned)ctx.Esp, (unsigned)ctx.Ebp);
#endif
        // deeper than a crash's: 40 return addresses ended inside the CRT's file open, short of whoever called it (21.11)
        WriteStack(f, stack, size, 120);
        WriteStreaming(f);
        fclose(f);
    }
    LOGE("Main thread %s at %s - stack written to crash.log", why, where);
    if (others) DumpOtherThreads(tid);
}

DWORD WINAPI HangThread(void*) {
    LONG last = g_heartbeat;
    unsigned still = 0;
    bool reported = false;
    for (;;) {
        Sleep(1000);
        LONG now = g_heartbeat;
        if (now != last) {
            last = now;
            still = 0;
            reported = false;
            continue;
        }
        if (++still >= g_hangSeconds && !reported) {
            reported = true;
            // a minimized game waits in WinMain's loop and draws no frames: no hang, though it looked like one (#97)
            uintptr_t ps = (uintptr_t)game::RsGlobalPs();  // RsGlobal.ps, its window first
            HWND window = ps ? *(const HWND*)ps : nullptr;
            bool minimized = window && IsIconic(window);
            DumpThread(g_mainThreadId, minimized ? "not responding (its window minimized)" : "not responding", !minimized);
        }
    }
}
}  // namespace

void Heartbeat() { InterlockedIncrement(&g_heartbeat); }

void StartHangDetector(unsigned seconds) {
    g_hangSeconds = seconds;
    g_mainThreadId = GetCurrentThreadId();
    CreateThread(nullptr, 0, HangThread, nullptr, 0, nullptr);
}

void InstallCrashHandler(const std::wstring& coopDir) {
    g_crashPath = coopDir + L"crash.log";
    ModuleRange(GetModuleHandleW(nullptr), g_exeBase, g_exeEnd);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&InstallCrashHandler, &self);
    ModuleRange(self, g_selfBase, g_selfEnd);
    AddVectoredExceptionHandler(0, VectoredHandler);
    g_prevFilter = SetUnhandledExceptionFilter(UnhandledFilter);
    // After a stack overflow the handlers get the guard page alone (4 KB), and a report with its log line needs more (the
    // log's own buffers are 8 KB). This is the game's main thread (DllMain at its start): 64 KB of its 2 MB kept for them.
    ULONG keep = 64 * 1024;
    if (!SetThreadStackGuarantee(&keep)) LOGW("The main thread's stack for the crash report was not set aside (%lu)", GetLastError());
}

void WatchAllModules(bool on) { InterlockedExchange(&g_watchAll, on ? 1 : 0); }

void ReclaimCrashFilter() {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(UnhandledFilter);
    if (prev == UnhandledFilter) return;
    g_prevFilter = prev;  // theirs runs after ours
    static int told = 0;  // a plugin that takes it back as often as we do would fill the log
    if (told++ < 5) LOGI("A plugin had taken the crash filter: coop's runs first again");
}

}  // namespace coop
