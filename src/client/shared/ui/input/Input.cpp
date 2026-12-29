#include "shared/ui/input/Input.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

#include "common/api/lobby/Lobby.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::ui {

Input& In() {
    static Input i;
    return i;
}

std::string AnswerHint(const char* yes, const char* no) {
    if (game::PadControls())
        return no ? Format(TR("Вправо на крестовине - %s, влево - %s", "D-pad right: %s, left: %s"), yes, no)
                  : Format(TR("Вправо на крестовине - %s", "D-pad right: %s"), yes);
    return no ? Format(TR("Y - %s, N - %s", "Y: %s, N: %s"), yes, no) : Format(TR("Y - %s", "Y: %s"), yes);
}

static WNDPROC g_origProc = nullptr;

// The window has its focus back (the game's MainWndProc on WM_SETFOCUS, 0x748063): the game asks for its pause menu in the
// next frame (0x53BC60). In a co-op session that would stop the shared world for everyone, so only that request is dropped.
// WM_SETFOCUS itself goes on to the game and its DefWindowProc, where GInput learns the window is active again: kept from
// it, the pad stayed off after the first Alt+Tab in a session (#74, GInput's DisableOnFocusLost).
using VoidFn = void(__cdecl*)();
static VoidFn g_origFocusMenu = nullptr;
static bool g_focusMenuHooked = false;
static void __cdecl HookFocusMenu() {
    if (core::IsInCoopSession() && game::GameState() == game::GAME_STATE_IDLE) return;
    g_origFocusMenu();
}

static LRESULT CALLBACK CoopWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // run_in_background: sa_modern's window procedure sets ForegroundApp = FALSE and pauses the game when the
    // window loses focus (WM_KILLFOCUS / WM_ACTIVATE WA_INACTIVE in osw.cpp), and WinMain then sleeps instead of
    // simulating. In a co-op session the world must keep running while the window is not focused (a second client,
    // or playing alongside another window): keep the game thinking it is active. The game still gets its normal
    // activation calls for the active side, and mouse/key messages simply stop arriving while unfocused.
    if (Cfg().runInBackground) {
        if (msg == WM_KILLFOCUS) return 0;
        if (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) wp = MAKEWPARAM(WA_ACTIVE, HIWORD(wp));
    }
    if (In().OnMessage(msg, wp, lp)) return msg == WM_COPYDATA;  // the launcher asks whether its link was taken
    return CallWindowProcW(g_origProc, hwnd, msg, wp, lp);
}

void Input::Install(void* hwnd) {
    if (m_hwnd || !hwnd) return;
    m_hwnd = hwnd;
    g_origProc = (WNDPROC)SetWindowLongPtrW((HWND)hwnd, GWLP_WNDPROC, (LONG_PTR)&CoopWndProc);
    LOGI("Window procedure subclassed (hwnd %p)", hwnd);
#ifdef _WIN64
    g_focusMenuHooked = mem::RedirectCallIn("?MainWndProc@@YA_JPEAUHWND__@@I_K_J@Z", "?InitAfterLostFocus@CGame@@SAXXZ", 0,
                                            &HookFocusMenu, &g_origFocusMenu, "MainWndProc WM_SETFOCUS -> InitAfterLostFocus");
#else
    g_focusMenuHooked = mem::RedirectCallFn(0x748063, &HookFocusMenu, &g_origFocusMenu);
#endif
    ChangeWindowMessageFilterEx((HWND)hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);  // a game run as administrator, the launcher not
}

void Input::ClearGameKeys() {
    // the new, old and the "temp" state the window messages write and the pads copy every frame: a key held when the
    // chat opened would stay down there for good
    game::Call<0x53F1E0>();  // CPad::ClearKeyBoardHistory
    // also release the pad buttons of the local player
    game::CPad* pad = game::GetPad(0);
    memset(&pad->NewState, 0, sizeof(pad->NewState));
    memset(&pad->OldState, 0, sizeof(pad->OldState));
}

void Input::SetKeyboardCapture(bool on) {
    if (on && !m_kbCapture) ClearGameKeys();
    m_kbCapture = on;
}

// In exclusive fullscreen the game holds the mouse in DirectInput's exclusive mode (its play: diMouseInit(fullscreen and no
// menu)): Windows' cursor stands still, and ours (GetCursorPos) froze on the F9 window with the invite code (issue #66).
// Ours then moves by the game's own reading of the mouse. Taking the game's device into the shared mode while ours was out
// and back left it unacquired: the camera stood still after the window closed, and after joining, till an alt-tab.
static bool GameMouseExclusive() {
    auto* ps = game::RsGlobalPs();  // RsGlobal.ps
    return ps && game::Field<int32_t>(ps, GAME_FIELD_OFFSET("psGlobalType", "fullScreen", 0x08)) && !game::MenuActive();  // fullScreen, no menu of the game's
}

bool Input::CursorFromGameMouse() const { return m_mouseCapture && GameMouseExclusive(); }

void Input::FeedGameMouse(float dx, float dy, bool lmb, int wheel) {
    m_gameX += dx * 1.25f, m_gameY += dy * 1.25f;
    m_gameLmb = lmb;
    m_state.wheel += wheel;  // the window gets no wheel messages either
    m_typed.wheel += wheel;
}

void Input::SetMouseCapture(bool on) {
    if (on == m_mouseCapture) return;
    m_mouseCapture = on;
    if (on) {
        // put the cursor in the middle so the user sees it
        RECT rc;
        if (m_hwnd && GetClientRect((HWND)m_hwnd, &rc)) {
            POINT p{(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
            ClientToScreen((HWND)m_hwnd, &p);
            SetCursorPos(p.x, p.y);
        }
    }
}

void Input::EndFrame() {
    m_state.keyDowns.clear();
    m_state.chars.clear();
    m_state.lmbPressed = false;
    m_state.lmbReleased = false;
    m_state.wheel = 0;
}

void Input::UpdateMouse(float bbW, float bbH) {
    if (!m_hwnd) return;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient((HWND)m_hwnd, &p);
    RECT rc;
    GetClientRect((HWND)m_hwnd, &rc);
    float cw = (float)(rc.right - rc.left), ch = (float)(rc.bottom - rc.top);
    if (cw <= 0 || ch <= 0) return;
    bool fromGame = CursorFromGameMouse();
    if (fromGame && !m_fromGame) m_gameX = (float)p.x, m_gameY = (float)p.y, m_gameLmb = false;  // ours starts where Windows' stands
    m_fromGame = fromGame;
    if (fromGame) {
        m_gameX = std::clamp(m_gameX, 0.0f, cw - 1.0f), m_gameY = std::clamp(m_gameY, 0.0f, ch - 1.0f);
        p.x = (LONG)m_gameX, p.y = (LONG)m_gameY;
    }
    m_state.mouseX = (float)p.x * bbW / cw;
    m_state.mouseY = (float)p.y * bbH / ch;
    // Ctrl alone: AltGr is Ctrl with Alt to Windows, and the characters it types (@ { } [ ] \ on a German layout, @ # on
    // a French one) were dropped as a Ctrl shortcut's
    m_state.ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0 && !(GetKeyState(VK_MENU) & 0x8000);
    m_state.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    bool down = fromGame ? m_gameLmb : (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 && game::IsForeground();
    if (down && !m_state.lmb) m_state.lmbPressed = true;
    if (!down && m_state.lmb) m_state.lmbReleased = true;
    m_state.lmb = down;
}

bool Input::OnMessage(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            int vk = (int)wParam;
            m_state.keyDowns.push_back(vk);
            if (m_typed.keyDowns.size() < 256) m_typed.keyDowns.push_back(vk);  // no game step to take them (a menu)
            // Global hotkeys are handled by the core; it tells us whether to swallow the key.
            bool consumed = core::OnKeyDown(vk, (lParam & (1 << 30)) != 0);
            if (consumed) return true;
            if (m_kbCapture) {
                // keep Alt+F4 / Alt+Tab working
                if (msg == WM_SYSKEYDOWN && (vk == VK_F4 || vk == VK_TAB)) return false;
                return true;
            }
            return false;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP:
            return false;  // releases reach the game even while we type: nothing it does starts on a release
        case WM_CHAR:
            if (m_kbCapture) {
                wchar_t c = (wchar_t)wParam;
                if (c >= 0x20 && c != 0x7F) {
                    m_state.chars.push_back(c);
                    if (m_typed.chars.size() < 256) m_typed.chars.push_back(c);
                }
                return true;
            }
            return false;
        case WM_MOUSEWHEEL:
            m_state.wheel += GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            m_typed.wheel += GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            return m_mouseCapture;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
            return m_mouseCapture;
        case WM_SETFOCUS:
            // Vanilla opens the pause menu when the window regains focus; in co-op that would pause the shared world
            // for everyone. Its request is dropped where the game makes it (HookFocusMenu); if another mod took that
            // call, the message is kept from the game as before and only the foreground flag comes back.
            if (!g_focusMenuHooked && core::IsInCoopSession() && game::GameState() == game::GAME_STATE_IDLE) {
                game::Ref<uint8_t>(game::addr::ForegroundApp) = 1;
                return true;
            }
            return false;
        case WM_COPYDATA: {  // any program of this user can send one: the text is read as a link or not at all
            auto* c = (const COPYDATASTRUCT*)lParam;
            return c && c->dwData == lobby::kLinkMessage && c->lpData && c->cbData <= 1024 &&
                   core::OnInviteLink(std::string((const char*)c->lpData, c->cbData));
        }
        case WM_SETCURSOR:
            if (m_mouseCapture && LOWORD(lParam) == HTCLIENT) {
                SetCursor(nullptr);  // we draw our own cursor
                return true;
            }
            return false;
        default:
            return false;
    }
}

}  // namespace coop::ui
