// SA-COOP-x64: the 64-bit launcher/injector for sa_modern's x86-64 build.
// Starts gta_sa.exe suspended, loads coop64.dll through a remote LoadLibraryW call, then resumes the game.
// The legacy 32-bit vorbisFile.dll ASI loader cannot load a 64-bit DLL, so this helper is used beside it.
#include <windows.h>

#include <string>
#include <vector>

namespace {

void Print(const wchar_t* text) {
    HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    DWORD written = 0;
    WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return;
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, s.data(), n, nullptr, nullptr);
    WriteFile(out, s.data(), (DWORD)s.size(), &written, nullptr);
}

std::wstring DirOf(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : path.substr(0, slash + 1);
}

std::wstring FullPath(const std::wstring& relative) {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetFullPathNameW(relative.c_str(), (DWORD)(sizeof(buf) / sizeof(buf[0])), buf, nullptr);
    return n && n < sizeof(buf) / sizeof(buf[0]) ? std::wstring(buf, n) : relative;
}

std::wstring Quote(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out += c;
        }
    }
    out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

bool Inject(HANDLE process, const std::wstring& dll) {
    size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        Print((L"SA-COOP-x64: VirtualAllocEx failed (" + std::to_wstring(GetLastError()) + L")\n").c_str());
        return false;
    }
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, remote, dll.c_str(), bytes, &written) || written != bytes) {
        Print((L"SA-COOP-x64: WriteProcessMemory failed (" + std::to_wstring(GetLastError()) + L")\n").c_str());
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        return false;
    }
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    void* loadLibrary = (void*)GetProcAddress(kernel, "LoadLibraryW");
    HANDLE thread = CreateRemoteThread(process, nullptr, 0, (LPTHREAD_START_ROUTINE)loadLibrary, remote, 0, nullptr);
    if (!thread) {
        Print((L"SA-COOP-x64: CreateRemoteThread failed (" + std::to_wstring(GetLastError()) + L")\n").c_str());
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        return false;
    }
    WaitForSingleObject(thread, 15000);
    DWORD code = 0;
    bool loaded = GetExitCodeThread(thread, &code) && code != 0;
    CloseHandle(thread);
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    if (!loaded) {
        Print(L"SA-COOP-x64: LoadLibraryW in the game process failed\n");
        return false;
    }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    wchar_t module[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, module, MAX_PATH);
    std::wstring injectorDir = DirOf(module);
    std::wstring dll, game, rest;
    bool noWait = false;
    bool haveGame = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--no-wait") {
            noWait = true;
        } else if (a == L"--dll" && i + 1 < argc) {
            dll = argv[++i];
        } else if (!haveGame) {
            game = a;
            haveGame = true;
        } else {
            rest += L" " + Quote(a);
        }
    }
    if (game.empty()) game = injectorDir + L"gta_sa.exe";
    if (dll.empty()) dll = DirOf(game) + L"coop64.dll";
    dll = FullPath(dll);
    game = FullPath(game);
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Print((L"SA-COOP-x64: DLL not found: " + dll + L"\n").c_str());
        return 2;
    }
    if (GetFileAttributesW(game.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Print((L"SA-COOP-x64: game not found: " + game + L"\n").c_str());
        return 2;
    }
    std::wstring command = Quote(game) + rest;
    std::wstring workDir = DirOf(game);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    if (!CreateProcessW(game.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        Print((L"SA-COOP-x64: CreateProcessW failed (" + std::to_wstring(GetLastError()) + L")\n").c_str());
        return 3;
    }
    if (!Inject(pi.hProcess, dll)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 4;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    DWORD exitCode = 0;
    if (noWait) {
        CloseHandle(pi.hProcess);
        return 0;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    return (int)exitCode;
}
