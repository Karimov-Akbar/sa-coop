#include "shared/lib/shell/Shell.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace coop::launcher::shell {

std::wstring PickFolder(const std::wstring& start) {
    std::wstring out;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return out;
    DWORD options = 0;
    dlg->GetOptions(&options);
    dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!start.empty()) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
            dlg->SetFolder(item);
            item->Release();
        }
    }
    if (SUCCEEDED(dlg->Show(GetActiveWindow()))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                if (!out.empty() && out.back() != L'\\') out += L'\\';
            }
            CoTaskMemFree(path);
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

void Open(const std::wstring& urlOrPath) { ShellExecuteW(nullptr, L"open", urlOrPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

void ShowInExplorer(const std::wstring& file) {
    std::wstring args = L"/select,\"" + file + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

bool Restart(bool asAdmin) {
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    return (INT_PTR)ShellExecuteW(nullptr, asAdmin ? L"runas" : L"open", self, nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

std::wstring ClipboardText() {
    std::wstring out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(h)) {
            out.assign(p, wcsnlen(p, 512));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (size_t nl = out.find_first_of(L"\r\n"); nl != std::wstring::npos) out.resize(nl);
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\t')) out.pop_back();
    while (!out.empty() && (out.front() == L' ' || out.front() == L'\t')) out.erase(out.begin());
    return out;
}

}  // namespace coop::launcher::shell
