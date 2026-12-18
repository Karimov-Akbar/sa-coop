#include "features/invite-link/InviteLink.h"

#include <windows.h>

#include <utility>

#include "common/api/lobby/Lobby.h"
#include "common/lib/log/Log.h"

namespace coop::launcher::invitelink {

namespace {
std::string g_link;
}

void Register() {
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    const std::wstring key = L"Software\\Classes\\sacoop";
    auto set = [](const std::wstring& at, const wchar_t* name, const std::wstring& value) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, at.c_str(), name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    };
    // --link first: whatever a page puts into its link, the launcher reads the argument after it as a link and no other
    if (!set(key, nullptr, L"URL:SA:COOP") || !set(key, L"URL Protocol", L"") ||
        !set(key + L"\\shell\\open\\command", nullptr, L"\"" + std::wstring(self) + L"\" --link \"%1\""))
        LOGW("Invite links: sacoop: is not registered");
}

bool Send(const wchar_t* windowClass, const std::string& link) {
    HWND window = FindWindowW(windowClass, nullptr);
    if (!window) return false;
    COPYDATASTRUCT data{lobby::kLinkMessage, (DWORD)link.size(), (void*)link.data()};
    DWORD_PTR took = 0;
    if (!SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG, 3000, &took) || !took) return false;
    if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
    SetForegroundWindow(window);
    return true;
}

void Keep(const std::string& link) { g_link = link; }
bool Waiting() { return !g_link.empty(); }
std::string Take() { return std::exchange(g_link, {}); }

}  // namespace coop::launcher::invitelink
