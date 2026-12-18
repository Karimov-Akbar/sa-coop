#include "app/window/Window.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>

#include <algorithm>
#include <string>
#include <utility>

#include "app/boot/Boot.h"
#include "common/api/lobby/Lobby.h"
#include "common/lib/log/Log.h"
#include "entities/game/Game.h"
#include "entities/settings/Settings.h"
#include "features/invite-link/InviteLink.h"
#include "features/launch/Launch.h"
#include "features/steam-invite/SteamInvite.h"
#include "shared/lib/task/Task.h"

namespace coop::launcher::app {

namespace {

constexpr UINT WM_APP_WAKE = WM_APP + 1;
constexpr UINT_PTR kTimer = 1;
constexpr UINT_PTR kSteamTimer = 2;  // Steam's invites while no game runs (features/steam-invite), once a second
constexpr UINT_PTR kFrameTimer = 3;  // the frame a page asked for (Page::FrameAt), one at a time

HWND g_hwnd = nullptr;
Router* g_router = nullptr;
ui::Ui g_ui;
float g_k = 1;  // device px per canvas px
int g_hover = -2;
ui::Window g_hoverControl = ui::Window::None;
bool g_timer = false, g_tracking = false;
bool g_closing = false;  // closed while the game has not read coop.ini yet: hidden until it has

// The canvas is never under 1280x720: a wider or taller window shows more of it, the items stay where the mock-up has them.
void Canvas(int cw, int ch) {
    g_k = std::max(0.1f, std::min(cw / 1280.0f, ch / 720.0f));
    g_ui.W = cw / g_k;
    g_ui.H = ch / g_k;
}

UINT DpiOf(HWND hwnd) {
    using Fn = UINT(WINAPI*)(HWND);  // Windows 10's; before it the system's DPI
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (fn && hwnd) return fn(hwnd);
    HDC dc = GetDC(nullptr);
    UINT dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    return dpi ? dpi : 96;
}

ui::Input AtCursor() {
    ui::Input in;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(g_hwnd, &p);
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (PtInRect(&rc, p)) in.mx = p.x / g_k, in.my = p.y / g_k;
    in.ctrl = GetKeyState(VK_CONTROL) < 0;
    return in;
}

std::wstring Clipboard() {
    std::wstring out;
    if (!OpenClipboard(g_hwnd)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(h)) {
            out = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    for (auto& c : out)
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    while (!out.empty() && out.back() == L' ') out.pop_back();
    while (!out.empty() && out.front() == L' ') out.erase(out.begin());
    return out;
}

void Pass(const ui::Input& in, HDC target = nullptr) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;
    Canvas(cw, ch);
    ui::Input pass = in;
    // An invite link opened in the browser: its page over the first one. Not from a message that came to a page's folder
    // dialog, which runs inside that page's Frame: the page would go from under it.
    static bool inFrame = false;
    if (!inFrame && invitelink::Waiting()) {
        LOGI("An invite link: the page to join opens");
        g_router->Open(boot::FirstPage());
        g_router->Push(ui::PageId::Join);
        pass = ui::Input{};
    }
    for (int guard = 0; guard < 4; ++guard) {  // a page that changed draws once more, without the input that changed it
        gfx::Gfx().Begin(cw, ch, g_k);
        bool nested = std::exchange(inFrame, true);
        bool again = g_router->Frame(g_ui, pass);
        inFrame = nested;
        ui::Window cmd = g_router->Command();
        if (cmd == ui::Window::Close) {
            if (launch::Watching()) {
                g_closing = true;
                ShowWindow(g_hwnd, SW_HIDE);
            } else {
                DestroyWindow(g_hwnd);
            }
            return;
        }
        if (cmd == ui::Window::Minimize) ShowWindow(g_hwnd, SW_MINIMIZE);
        if (!again) break;
        ui::Input calm;
        calm.mx = in.mx, calm.my = in.my;
        pass = calm;
    }
    HDC dc = target ? target : GetDC(g_hwnd);
    gfx::Gfx().Present(dc);
    if (!target) ReleaseDC(g_hwnd, dc);
    bool want = g_router->Busy() || g_ui.Typing();  // the caret of a field, a download: frames on a timer
    if (want != g_timer) {
        if (want) SetTimer(g_hwnd, kTimer, 120, nullptr);
        else KillTimer(g_hwnd, kTimer);
        g_timer = want;
    }
    if (uint64_t at = g_router->FrameAt()) {
        uint64_t now = GetTickCount64();
        SetTimer(g_hwnd, kFrameTimer, (UINT)std::min<uint64_t>(at > now ? at - now : 0, 600000), nullptr);
    } else {
        KillTimer(g_hwnd, kFrameTimer);
    }
    g_hover = g_ui.HotIndexAt(in.mx, in.my);
}

// A Steam invite the player accepted while the launcher was open and no game ran: the game starts with the friend's
// lobby in SACOOP_STEAM_LOBBY, and the mod joins it from the main menu (features/steam-join of the client). Started as
// alone (auto_connect off for it): the invite is the way in. Then as the launcher's setting says after a start.
void SteamTick() {
    const std::wstring& dir = game::CurrentDir();
    uint64_t lobby = steaminvite::Tick(launch::Watching() || (!dir.empty() && game::Running(dir)));
    if (!lobby) return;
    steaminvite::Stop();
    SetEnvironmentVariableW(L"SACOOP_STEAM_LOBBY", std::to_wstring(lobby).c_str());
    std::wstring problem = launch::Start(launch::Mode::Solo);
    SetEnvironmentVariableW(L"SACOOP_STEAM_LOBBY", nullptr);
    if (!problem.empty()) {
        MessageBoxW(g_hwnd, problem.c_str(), L"SA:COOP", MB_ICONWARNING);
        return;
    }
    switch (settings::Get().after) {
    case settings::After::Minimize: ShowWindow(g_hwnd, SW_MINIMIZE); break;
    case settings::After::Close: PostMessageW(g_hwnd, WM_CLOSE, 0, 0); break;
    case settings::After::Stay: break;
    }
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wp) {  // the whole window is client: the launcher draws its own frame
            if (IsZoomed(hwnd)) {  // a maximized window hangs its frame past the screen: keep the client on it
                auto* p = (NCCALCSIZE_PARAMS*)lp;
                int fx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                int fy = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                p->rgrc[0].left += fx, p->rgrc[0].right -= fx, p->rgrc[0].top += fy, p->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;
    case WM_NCACTIVATE:
        return DefWindowProcW(hwnd, msg, wp, -1);  // no frame of Windows flashes over the launcher's
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (!IsZoomed(hwnd)) {
            int b = MulDiv(6, (int)DpiOf(hwnd), 96);
            bool l = pt.x < b, r = pt.x >= rc.right - b, t = pt.y < b, d = pt.y >= rc.bottom - b;
            if (t && l) return HTTOPLEFT;
            if (t && r) return HTTOPRIGHT;
            if (d && l) return HTBOTTOMLEFT;
            if (d && r) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (r) return HTRIGHT;
            if (t) return HTTOP;
            if (d) return HTBOTTOM;
        }
        float x = pt.x / g_k, y = pt.y / g_k;
        // the title band drags the window, except where something can be clicked
        if (y < 64 && g_ui.HotIndexAt(x, y) < 0 && g_ui.ControlAt(x, y) == ui::Window::None) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        auto* mm = (MINMAXINFO*)lp;
        int dpi = (int)DpiOf(hwnd);
        mm->ptMinTrackSize.x = MulDiv(960, dpi, 96);
        mm->ptMinTrackSize.y = MulDiv(540, dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        auto* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        Pass(AtCursor(), dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&t);
            g_tracking = true;
        }
        float x = GET_X_LPARAM(lp) / g_k, y = GET_Y_LPARAM(lp) / g_k;
        int hot = g_ui.HotIndexAt(x, y);
        ui::Window control = g_ui.ControlAt(x, y);
        if (hot != g_hover || control != g_hoverControl) {  // a pass only when what is under the mouse changes
            g_hoverControl = control;
            ui::Input in;
            in.mx = x, in.my = y, in.moved = true;
            Pass(in);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        if (g_hoverControl != ui::Window::None) {
            g_hoverControl = ui::Window::None;
            Pass(ui::Input{});
        }
        return 0;
    case WM_LBUTTONUP: {
        ui::Input in;
        in.mx = GET_X_LPARAM(lp) / g_k, in.my = GET_Y_LPARAM(lp) / g_k;
        in.moved = in.click = true;
        Pass(in);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        ui::Input in = AtCursor();
        in.wheel = GET_WHEEL_DELTA_WPARAM(wp) / 120.0f;
        Pass(in);
        return 0;
    }
    case WM_KEYDOWN: {
        ui::Input in = AtCursor();
        if (in.ctrl && wp == 'V') in.typed = Clipboard();
        else in.key = (int)wp;
        Pass(in);
        return 0;
    }
    case WM_CHAR: {
        wchar_t ch = (wchar_t)wp;
        if (ch >= 32 && ch != 127 && GetKeyState(VK_CONTROL) >= 0) {
            ui::Input in = AtCursor();
            in.typed.assign(1, ch);
            Pass(in);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == kSteamTimer) {
            SteamTick();
            return 0;
        }
        if (wp == kFrameTimer) {  // minimized or hidden it waits: the pass on its return sets it again
            KillTimer(hwnd, kFrameTimer);
            if (!g_closing && !IsIconic(hwnd) && IsWindowVisible(hwnd)) Pass(AtCursor());
            return 0;
        }
        [[fallthrough]];
    case WM_APP_WAKE:
        if (msg == WM_APP_WAKE) task::RunPosted();
        if (g_closing) {
            if (!launch::Watching()) DestroyWindow(hwnd);
            return 0;
        }
        Pass(AtCursor());
        return 0;
    case WM_COPYDATA: {  // a second start with an invite link: any program of this user can send one, the page checks it
        auto* c = (const COPYDATASTRUCT*)lp;
        if (!c || c->dwData != lobby::kLinkMessage || !c->lpData || c->cbData > 1024) return FALSE;
        invitelink::Keep(std::string((const char*)c->lpData, c->cbData));
        g_closing = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        return TRUE;
    }
    case WM_CLOSE:  // Alt+F4 and the taskbar: as the launcher's own cross
        if (launch::Watching()) {
            g_closing = true;
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;
    case WM_DESTROY:
        KillTimer(hwnd, kSteamTimer);
        KillTimer(hwnd, kFrameTimer);
        steaminvite::Stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void Wake() {
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_WAKE, 0, 0);
}

}  // namespace

int RunWindow(Router& router) {
    g_router = &router;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int dpi = (int)DpiOf(nullptr);
    int w = std::min(MulDiv(1280, dpi, 96), (int)(work.right - work.left));
    int h = std::min(MulDiv(720, dpi, 96), (int)(work.bottom - work.top));
    int x = work.left + (work.right - work.left - w) / 2, y = work.top + (work.bottom - work.top - h) / 2;
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, kWindowClass, L"SA:COOP",
                             WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX, x, y, w, h,
                             nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) {
        LOGE("CreateWindowEx failed: %lu", GetLastError());
        return 1;
    }
    ChangeWindowMessageFilterEx(g_hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);  // run as administrator, the browser's start is not
    const MARGINS shadow{1, 1, 1, 1};  // Windows draws its shadow around a window without a frame
    DwmExtendFrameIntoClientArea(g_hwnd, &shadow);
    SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    task::SetWake(&Wake);
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetTimer(g_hwnd, kSteamTimer, 1000, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    task::SetWake(nullptr);
    g_hwnd = nullptr;
    return 0;
}

bool RenderShot(Router& router, int w, int h, const wchar_t* png, const std::vector<ui::Input>& events) {
    g_router = &router;
    Canvas(w, h);
    // the first pass lays the page out, then each event as Pass makes it: once more after a change, without the input
    std::vector<ui::Input> passes{ui::Input{}};
    passes.insert(passes.end(), events.begin(), events.end());
    float mx = -1, my = -1;
    for (const ui::Input& event : passes) {
        ui::Input in = event;
        for (DWORD until = GetTickCount() + in.wait; in.wait && GetTickCount() < until; Sleep(50)) task::RunPosted();
        if (in.mx < 0) in.mx = mx, in.my = my;  // a key: the mouse stays where it was
        mx = in.mx, my = in.my;
        for (int guard = 0; guard < 4; ++guard) {
            gfx::Gfx().Begin(w, h, g_k);
            if (!router.Frame(g_ui, in)) break;
            in = ui::Input{};
            in.mx = mx, in.my = my;
        }
        task::RunPosted();
    }
    return gfx::Gfx().SavePng(png);
}

}  // namespace coop::launcher::app
