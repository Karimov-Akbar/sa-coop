#include "app/patches/Patches.h"
#include "app/patches/MusicBuffer.h"

#include <d3d9.h>
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::patches {

namespace {

// ---------------------------------------------------------------- mouse / focus
using MenuFn = void(__fastcall*)(void*, void*);
MenuFn g_origCentreMouse = nullptr;
void __fastcall HookCentreMousePointer(void* self, void* edx) {
    // Running in background: never steal the OS cursor from other applications.
    if (!game::IsForeground() || ui::In().MouseCaptured()) return;
    g_origCentreMouse(self, edx);
}

using MouseSetPosFn = void(__cdecl*)(void*);
MouseSetPosFn g_origIdleMouseSetPos = nullptr;
void __cdecl HookIdleMouseSetPos(void* pos) {
    // Idle() puts the OS cursor in the middle of the window every frame in game: not while our menu uses the
    // mouse, and not in the background (it would drag the cursor away from other applications).
    if (!game::IsForeground() || ui::In().MouseCaptured()) return;
    g_origIdleMouseSetPos(pos);
}

using PadFn = void(__fastcall*)(void*, void*);
PadFn g_origUpdateMouse = nullptr;
bool g_buttonsWaitUp = false;  // a window let the mouse go: its buttons reach the game once they are let go
void __fastcall HookUpdateMouse(void* self, void* edx) {
    if (ui::In().MouseCaptured()) {
        g_buttonsWaitUp = true;
        if (ui::In().CursorFromGameMouse()) {  // exclusive fullscreen: our cursor moves by the game's reading of the mouse
            g_origUpdateMouse(self, edx);
            auto* s = (uint8_t*)game::ResolveKey(0xB73418);  // CPad::NewMouseControllerState, the game's menu settings' inversion undone
            const uint8_t* mpsh = (const uint8_t*)game::ResolveKey(0xBA6744);  // CMousePointerStateHelper: two bools
            float sx = mpsh[0] ? -1.0f : 1.0f, sy = mpsh[1] ? -1.0f : 1.0f;
            ui::In().FeedGameMouse(
                game::Field<float>(s, GAME_FIELD_OFFSET("CMouseControllerState", "m_AmountMoved", 0x0C)) * sx,
                game::Field<float>(s, GAME_FIELD_OFFSET("CMouseControllerState", "m_AmountMoved", 0x0C) + game::kVecY) * sy, s[0] != 0,
                s[3] ? 1 : s[4] ? -1 : 0);
        }
        memset((void*)game::ResolveKey(0xB73418), 0, GAME_CLASS_SIZE("CMouseControllerState", 0x14));  // CPad::NewMouseControllerState
        memset((void*)game::ResolveKey(0xB7342C), 0, GAME_CLASS_SIZE("CMouseControllerState", 0x14));  // CPad::OldMouseControllerState
        return;
    }
    g_origUpdateMouse(self, edx);
    // A window's buttons act on the press, and the window closed with the button still down: the game took it for a new
    // press, and "Play" in the U window threw a punch before the animation (03.11)
    auto* s = (uint8_t*)game::ResolveKey(0xB73418);  // lmb, rmb, mmb, wheel up and down, side buttons 1 and 2
    if (g_buttonsWaitUp && (s[0] || s[1] || s[2] || s[5] || s[6])) memset(s, 0, 7);
    else g_buttonsWaitUp = false;
}

// ---------------------------------------------------------------- pause
// Audio asks IsForegroundApp() (0x746060): the stream thread (CAEStreamThread::MainLoop) pauses when the window
// is not focused. In background mode that would freeze loading screens (the loading tune never finishes,
// CAudioEngine::InitialisePostLoading waits for it forever). CAEAudioHardware::Service asks too, but throws the
// answer away (eax is overwritten at 0x4D987A): its redirect changes nothing.
bool __cdecl AudioIsForegroundApp() { return true; }

// WinMain runs a frame (RsEventHandler(rsIDLE, TRUE) -> Idle) only while the window is in the foreground. Running in the
// background it drew on, and in exclusive fullscreen an alt-tab loses the D3D device: what was drawn then left the
// screen corrupted after the return and the game crashed in d3d9 later. While the device is lost a frame is processed
// without drawing (Idle with no argument returns before the rendering), and RenderWare resets the device on the first
// drawn frame as it does after the game's own pause.
using RsEventFn = int(__cdecl*)(int, void*);
RsEventFn g_origIdleEvent = nullptr;
int __cdecl HookIdleEvent(int event, void* param) {
    auto* dev = (IDirect3DDevice9*)game::D3DDevice();
    if (dev && dev->TestCooperativeLevel() == D3DERR_DEVICELOST) param = nullptr;
    return g_origIdleEvent(event, param);
}

using VoidFn = void(__cdecl*)();
VoidFn g_origStartUserPause = nullptr;

// Two copies of the game on one PC (multi_instance): a pad plugin reading XInput (GInput) feeds every copy, focused or
// not, and the player of the other window jumped and walked along. Only the focused window's player takes the pads.
// Typing in the chat or a window of ours, no key plays the game, whatever brings it to the pad: the window procedure
// keeps the key messages from the game, and still Shift with Alt (the keyboard's layout) or a space in the chat made CJ
// jump with jump on that key (30.10).
VoidFn g_origUpdatePads = nullptr;
void __cdecl HookUpdatePads() {
    g_origUpdatePads();
    if (ui::In().KeyboardCaptured()) {
        game::GetPad(0)->NewState = game::CControllerState{};
#ifdef COOP_TESTBOT
        core::TestBotOnUpdatePads();  // the test driver's injected pad state still reaches the game in tests
#endif
        return;
    }
    if (Cfg().multiInstance && GetForegroundWindow() != (HWND)game::GameWindow()) {
        for (int i = 0; i < 2; ++i) game::GetPad(i)->NewState = game::CControllerState{};
#ifdef COOP_TESTBOT
        core::TestBotOnUpdatePads();
#endif
        return;
    }
#ifdef COOP_TESTBOT
    core::TestBotOnUpdatePads();
#endif
    core::PadAnswers();  // read, and not yet taken by the game
}
// F1 plays the last seconds again (CReplay), F3 a replay saved on the disk: in a session it stopped this world alone, and
// the copy of the other player, a PLAYER1 ped with no clothes of its own in the recording, crashed the playback
// (29.10: CReplay::RestoreClothesDesc reading a missing record, 0x45C7D4).
using TriggerReplayFn = void(__cdecl*)(uint8_t, float, float, float, bool);
TriggerReplayFn g_origTriggerReplay = nullptr;
void __cdecl HookTriggerReplay(uint8_t camMode, float x, float y, float z, bool loadScene) {
    if (core::IsInCoopSession()) return;
    g_origTriggerReplay(camMode, x, y, z, loadScene);
}

void __cdecl HookStartUserPause() {
    // In a co-op session the world is shared: the pause menu must not freeze it.
    if (Cfg().noPauseMenu && core::IsInCoopSession()) return;
    g_origStartUserPause();
}

// The menu stops the radio as it closes and as it leaves the audio page, counting on the pause: under it
// CAERadioTrackManager::StopRadio keeps the car's radio playing. Unpaused it stopped it, and the radio stayed silent
// until the player got in again. With the car's radio on the stop is skipped; on foot it still ends the page's preview.
using StopRadioFn = void(__fastcall*)(void*, void*, void*, bool);
StopRadioFn g_origMenuStopRadio = nullptr;
void __fastcall HookMenuStopRadio(void* audio, void* edx, void* settings, bool duringPause) {
#ifdef _WIN64
    bool radioOn = game::CallMethod<0x4E9800, bool>(audio);  // CAudioEngine::IsVehicleRadioActive
#else
    bool radioOn = game::Call<0x4E9800, bool>();             // IsVehicleRadioActive
#endif
    if (Cfg().noPauseMenu && core::IsInCoopSession() && radioOn) return;
    g_origMenuStopRadio(audio, edx, settings, duringPause);
}

#ifdef _WIN64
// CAERadioTrackManager::CheckForStationRetuneDuringPause is inlined in sa_modern; apply the pause-mode retune steps
// through the layout fields and the emitted radio methods.
void CheckForStationRetuneDuringPauseCompat(void* radio) {
    using IsRadioOnFn = uint8_t(__fastcall*)(void*);
    using StartRadioFn = void(__fastcall*)(void*, int8_t, int8_t, float, uint8_t);
    using StopRadioFn = void(__fastcall*)(void*, void*, uint8_t);
    using EventFn = void(__fastcall*)(void*, int, float, float);
    static const IsRadioOnFn isRadioOn = reinterpret_cast<IsRadioOnFn>(game::binding::Symbol("?IsRadioOn@CAERadioTrackManager@@QEAAEXZ"));
    static const StartRadioFn startRadio = reinterpret_cast<StartRadioFn>(game::binding::Symbol("?StartRadio@CAERadioTrackManager@@QEAAXCCME@Z"));
    static const StopRadioFn stopRadio = reinterpret_cast<StopRadioFn>(game::binding::Symbol("?StopRadio@CAERadioTrackManager@@QEAAXPEAUtVehicleAudioSettings@@E@Z"));
    static const EventFn reportEvent = reinterpret_cast<EventFn>(game::binding::Symbol("?ReportFrontendAudioEvent@CAudioEngine@@QEAAXHMM@Z"));
    static const uint32_t* pauseMs = reinterpret_cast<const uint32_t*>(game::binding::Symbol("CTimer::m_snTimeInMillisecondsPauseMode"));
    static void* const audio = reinterpret_cast<void*>(game::binding::Symbol("AudioEngine"));
    if (!radio || !startRadio || !stopRadio || !isRadioOn) return;
    auto* r = static_cast<uint8_t*>(radio);
    int active = GAME_FIELD_OFFSET("CAERadioTrackManager", "m_ActiveSettings", 196);
    int stationOff = active + GAME_FIELD_OFFSET("tRadioSettings", "StationID", 37);
    int bassSetOff = active + GAME_FIELD_OFFSET("tRadioSettings", "BassSetting", 38);
    int bassFactorOff = active + GAME_FIELD_OFFSET("tRadioSettings", "BassFactor", 40);
    int8_t& station = game::Field<int8_t>(r, stationOff);
    int8_t& bassSetting = game::Field<int8_t>(r, bassSetOff);
    float& bassFactor = game::Field<float>(r, bassFactorOff);
    int8_t& retune = game::Field<int8_t>(r, GAME_FIELD_OFFSET("CAERadioTrackManager", "m_nRetuneStationID", 120));
    uint32_t& retuneTime = game::Field<uint32_t>(r, GAME_FIELD_OFFSET("CAERadioTrackManager", "m_nRetuneTimeMs", 92));
    if (station == 0 && isRadioOn(radio)) return;  // RS_POLICE_BAND
    auto event = [&](int id) { if (reportEvent && audio) reportEvent(audio, id, 0.0f, 1.0f); };
    if (retune == 0) {  // RS_OFF
        event(38);  // AUDIO_EVENT_FRONTEND_RADIO_CLICK_OFF
        event(35);  // AUDIO_EVENT_FRONTEND_RADIO_RETUNE_STOP
        startRadio(radio, 13, bassSetting, bassFactor, 0);  // RS_OFF
        retune = -1;
    } else if (retune >= 0) {
        if (station == 13) {
            event(37);  // AUDIO_EVENT_FRONTEND_RADIO_CLICK_ON
            station = -1;
        } else {
            stopRadio(radio, nullptr, 1);
        }
        event(34);  // AUDIO_EVENT_FRONTEND_RADIO_RETUNE_START
        uint32_t now = pauseMs ? *pauseMs : 0;
        if (now - retuneTime > 700) {
            startRadio(radio, retune, bassSetting, bassFactor, 0);
            retune = -1;
        }
    }
}
#endif

// With no_pause_menu the game runs on under the menu, and the radio retunes only as by the car's wheel
// (CheckForStationRetune): a station picked on the menu's audio page, the radio off too, never came. Under the open menu
// it is applied as on a pause.
using RetuneFn = void(__fastcall*)(void*, void*);
RetuneFn g_origRetune = nullptr;
void __fastcall HookCheckForStationRetune(void* radio, void* edx) {
    if (Cfg().noPauseMenu && core::IsInCoopSession() && game::MenuActive()) {  // FrontEndMenuManager.m_bMenuActive
#ifdef _WIN64
        CheckForStationRetuneDuringPauseCompat(radio);
#else
        game::CallMethod<0x4EB890>(radio);  // CAERadioTrackManager::CheckForStationRetuneDuringPause
#endif
        return;
    }
    g_origRetune(radio, edx);
}

// ---------------------------------------------------------------- video mode / windowed / intro
struct RwVideoMode {
    int width, height, depth, flags, refRate, format;
};
constexpr int rwVIDEOMODEEXCLUSIVE = 1;

// A frameless window may take the whole screen (the taskbar too), a framed one keeps to the work area
RECT WindowArea() {
    RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (!Cfg().borderless) SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    return area;
}

LONG WindowStyle() {
    return Cfg().borderless ? WS_POPUP | WS_VISIBLE : WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE;
}

void AdjustWindow(HWND hwnd, int w, int h) {
    auto& cfg = Cfg();
    LONG style = WindowStyle();
    SetWindowLongW(hwnd, GWL_STYLE, style);
    SetWindowLongW(hwnd, GWL_EXSTYLE, 0);
    if (!cfg.windowTitle.empty()) SetWindowTextW(hwnd, Utf8ToWide(cfg.windowTitle).c_str());
    RECT rc{0, 0, (LONG)w, (LONG)h};
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    RECT work = WindowArea();
    int x = cfg.windowX, y = cfg.windowY;
    if (x < 0 || y < 0) {
        x = work.left + ((work.right - work.left) - ww) / 2;
        y = work.top + ((work.bottom - work.top) - wh) / 2;
    }
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(hwnd, HWND_NOTOPMOST, x, y, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

// Picks the largest size with the requested aspect that fits into the work area together with the frame.
void FitToWorkArea(int& w, int& h) {
    RECT work = WindowArea();
    RECT frame{0, 0, 100, 100};
    AdjustWindowRectEx(&frame, WindowStyle() & ~WS_VISIBLE, FALSE, 0);
    int maxW = (work.right - work.left) - ((frame.right - frame.left) - 100);
    int maxH = (work.bottom - work.top) - ((frame.bottom - frame.top) - 100);
    if (w <= maxW && h <= maxH) return;
    float k = std::min((float)maxW / (float)w, (float)maxH / (float)h);
    w = (int)(w * k) & ~1;
    h = (int)(h * k) & ~1;
}

bool g_windowedActive = false;

// SetVideoMode (0x745C70) is called by CMenuManager::Initialise with the resolution saved in
// gta_sa.set and by the resolution option; it would switch RW back to an exclusive mode.
using SetVideoModeFn = void(__cdecl*)(int);
SetVideoModeFn g_origSetVideoMode = nullptr;
void __cdecl HookSetVideoMode(int mode) {
    if (g_windowedActive) {
        LOGI("SetVideoMode(%d) ignored in windowed mode", mode);
        return;
    }
    g_origSetVideoMode(mode);
}

using SelectDeviceFn = int(__cdecl*)();
SelectDeviceFn g_origSelectDevice = nullptr;
int __cdecl HookSelectDevice() {
    auto& cfg = Cfg();
    if (cfg.width > 0 && cfg.height > 0 && !cfg.windowed) {
        int n = game::Call<0x7F2CC0, int>();  // RwEngineGetNumVideoModes
        for (int i = 1; i < n; ++i) {
            RwVideoMode vm{};
            game::Call<0x7F2CF0, void*>(&vm, i);  // RwEngineGetVideoModeInfo
            if (vm.width == cfg.width && vm.height == cfg.height && vm.depth == 32) {
                game::Ref<int32_t>(game::addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "m_PrefsResolutionDisp", 0xD8)) = i;  // m_nDisplayVideoMode
                game::Ref<int32_t>(game::addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "m_PrefsResolution", 0xD4)) = i;  // m_nPrefsVideoMode
                LOGI("Video mode forced to #%d (%dx%d)", i, cfg.width, cfg.height);
                break;
            }
        }
    }
    int r = g_origSelectDevice();
    if (r && cfg.windowed) {
        // RenderWare's video mode 0 is the native windowed mode of the D3D9 driver: switching to it
        // before RwEngineStart makes RW create a windowed device by itself.
        RwVideoMode vm0{};
        game::Call<0x7F2CF0, void*>(&vm0, 0);
        if (!(vm0.flags & rwVIDEOMODEEXCLUSIVE)) {
            // mode 0 reports the "desktop" size, which GetAdapterDisplayMode (hooked) replaced
            // with the requested window size
            int w = vm0.width, h = vm0.height;
            if (game::Call<0x7F2D50, int>(0)) {  // RwEngineSetVideoMode(0)
                game::ScreenWidthRef() = w;  // RsGlobal.maximumWidth
                game::ScreenHeightRef() = h;  // RsGlobal.maximumHeight
                void* ps = game::RsGlobalPs();
                if (ps) game::Field<int32_t>(ps, GAME_FIELD_OFFSET("psGlobalType", "fullScreen", 0x08)) = 0;  // fullScreen = FALSE
                if (HWND hwnd = (HWND)game::GameWindow()) AdjustWindow(hwnd, w, h);
                LOGI("Windowed mode %dx%d", w, h);
                g_windowedActive = true;
            } else {
                LOGW("RwEngineSetVideoMode(0) failed, staying fullscreen");
            }
        } else {
            LOGW("RW video mode 0 is exclusive, windowed mode unavailable");
        }
        if (!g_windowedActive && cfg.windowedStrict) {
            LOGE("windowed_strict: windowed mode could not be applied, quitting before the screen is taken");
            TerminateProcess(GetCurrentProcess(), 3);
        }
    }
    if (cfg.skipIntro && game::GameState() == game::GAME_STATE_INITIAL) {
        game::Ref<int32_t>(game::addr::GameState) = game::GAME_STATE_FRONTEND_LOADING;
    }
    if (!r) LOGE("The game found no video mode to start with (psSelectDevice): it closes");
    return r;
}

// RsRwInitialize starts Direct3D here, and the game ends without a word when it fails: a partner's game closed half a
// second after every start following a crash in the video driver (#156), and the log stopped at the mod's start.
using EngineStartFn = int(__cdecl*)();
EngineStartFn g_origEngineStart = nullptr;
int __cdecl HookEngineStart() {
    int ok = g_origEngineStart();
    if (!ok) LOGE("Direct3D did not start (RwEngineStart): the game closes");
    return ok;
}

// ---------------------------------------------------------------- windowed: fake desktop size
// RenderWare's windowed video mode (#0) uses the desktop resolution reported by
// IDirect3D9::GetAdapterDisplayMode. Reporting the requested window size instead makes RW create a
// windowed device of exactly that size with all internal structures consistent.
int g_winW = 0, g_winH = 0;
using GetAdapterDisplayModeFn = HRESULT(WINAPI*)(IDirect3D9*, UINT, D3DDISPLAYMODE*);
using Direct3DCreate9Fn = IDirect3D9*(WINAPI*)(UINT);
GetAdapterDisplayModeFn g_origGetAdapterDisplayMode = nullptr;
Direct3DCreate9Fn g_origD3DCreate = nullptr;

HRESULT WINAPI HookGetAdapterDisplayMode(IDirect3D9* d3d, UINT adapter, D3DDISPLAYMODE* mode) {
    HRESULT hr = g_origGetAdapterDisplayMode(d3d, adapter, mode);
    if (SUCCEEDED(hr) && mode && g_winW > 0) {
        mode->Width = (UINT)g_winW;
        mode->Height = (UINT)g_winH;
    }
    return hr;
}

IDirect3D9* WINAPI HookDirect3DCreate9(UINT sdk) {
    IDirect3D9* d3d = g_origD3DCreate(sdk);
    if (d3d && !g_origGetAdapterDisplayMode) {
        void** vt = *reinterpret_cast<void***>(d3d);
        g_origGetAdapterDisplayMode =
            (GetAdapterDisplayModeFn)mem::SwapVTable(vt, 8, (void*)&HookGetAdapterDisplayMode);
    }
    return d3d;
}

// _psGrabScreen (a camera's photo, the screenshot key) in a window copies the whole screen (GetFrontBufferData, a surface
// the size of the display) and reads the window's part of it from GetWindowRect: frame and title included. A window as
// big as the screen ran past the copy (1936 of 1920 wide), the unchecked LockRect failed, and the game crashed on the
// photo. The part read is the client area, inside its monitor.
BOOL WINAPI GrabWindowRect(HWND hwnd, RECT* r) {
    POINT tl{0, 0};
    RECT c{};
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (!GetClientRect(hwnd, &c) || !ClientToScreen(hwnd, &tl) ||
        !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi))
        return GetWindowRect(hwnd, r);
    LONG w = mi.rcMonitor.right - mi.rcMonitor.left, h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    LONG x = tl.x - mi.rcMonitor.left, y = tl.y - mi.rcMonitor.top;
    *r = {std::clamp(x, 0L, w), std::clamp(y, 0L, h), std::clamp(x + c.right, 0L, w), std::clamp(y + c.bottom, 0L, h)};
    if (r->right - r->left < 1 || r->bottom - r->top < 1) *r = {0, 0, w, h};  // off its monitor: all of it
    return TRUE;
}

// CClothes::ConstructPedModel asks for the walk set of the body it builds (fat, muscular) and lets the other one go
// (RequestMotionGroupAnims, by this game's stats). For the other player's copy those stats hold its muscle (MuscleFrom):
// a fat CJ's set was let go for a muscular copy, the streaming dropped it while our player stood, and the next step read
// an empty walk set (crashes in CTaskSimplePlayerOnFoot::PlayerControlZelda, 0x68861B). Ours is asked for again at once.
VoidFn g_origMotionAnims = nullptr;
void RequestOwnMotionGroupAnims() {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    int group = me ? game::Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "m_motionAnimGroup", 0x4D4)) : 0;  // CPed::m_nAnimGroup
    const char* block = group == 55 ? "fat" : group == 56 ? "muscular" : nullptr;  // ANIM_GROUP_FAT, ANIM_GROUP_MUSCULAR
    if (int i = block ? game::Call<0x4D3990, int>(block) : -1; i >= 0)  // CAnimManager::GetAnimationBlockIndex
        game::RequestModel(game::IfpBase() + i, 2 | 0x10);                 // GAME_REQUIRED, PRIORITY_REQUEST
}
void __cdecl HookRequestMotionGroupAnims() {
    g_origMotionAnims();
    RequestOwnMotionGroupAnims();
}

// CClothes::ConstructPedModel builds the player's clump on its model's texture dictionary. With that one gone (a mod's
// streaming in a player's build) CClothesBuilder::CreateSkinnedClump went through a null one: the game crashed on the
// balaclava of "Home Invasion" (RwTexDictionaryForAllTextures, 0x7F3737). The model stays as it was then.
// CClothesBuilder::ConstructTextures takes each clothing texture of the player through this: the texture's TXD of
// player.img is loaded into a spare slot and its first texture laid onto the one built so far. A TXD that did not load
// (probably its name missing from player.img: RequestTxd then finds no entry and asks for whatever its stack held, a
// guess from the code) left the slot empty,
// and GetFirstTexture crashed on it (RwTexDictionaryForAllTextures, 0x7F3737: twice for the partner of #145 as the mod
// rebuilt its CJ, 17.11). That layer is skipped as an empty one (-1) is: the chain goes on with the next.
using TxdTextureFn = void*(__cdecl*)(void*, int, uint32_t, int*);
TxdTextureFn g_origTxdTexture = nullptr;
void* __cdecl HookTxdTexture(void* dst, int txd, uint32_t nextKey, int* nextTxd) {
    if (txd != -1) {
        game::Call<0x40EA10>(true);  // CStreaming::LoadAllRequestedModels, as the game's own does first
        auto* txds = game::Ref<game::CPoolHeader*>(0xC8800C);  // CTxdStore::ms_pTxdPool
        bool there = txds && txd >= 0 && txd < txds->size && txds->byteMap[txd] >= 0 &&
                     game::Ref<void*>((uintptr_t)txds->objects + (uintptr_t)txd * GAME_CLASS_SIZE("TxdDef", 0xC) +
                                      GAME_FIELD_OFFSET("TxdDef", "pTxd", 0x0));  // TxdDef::m_pRwDictionary
        if (!there) {
            static int told = 0;
            if (told++ < 5) LOGW("A clothing texture of the player did not load (TXD slot %d): left out (the game would have crashed)", txd);
            if (txd >= 0) game::Call<0x4089A0>(txd + 20000);  // CStreaming::RemoveModel: the slot is free for the next
            return g_origTxdTexture(dst, -1, nextKey, nextTxd);
        }
    }
    return g_origTxdTexture(dst, txd, nextKey, nextTxd);
}

// That guess holds (REA, 29.11): CClothesBuilder::RequestTxd (0x5A4220) leaves CDirectory::FindItem's answer unread and
// streams whatever its stack held for an offset and a size. Another time the streamer read that for ever: the game hung
// in CStreaming::ProcessLoadingChannel as the mod built the other player's copy (#163, a TXD slot of 298077540 sectors).
// A name player.img lacks is no texture (-1), as a key of 0 is: the callers skip it as an empty layer. The look itself is
// checked before it is put on (TakeOffUnknownClothes); this keeps the rest (a mod's clothes, a cheat) from hanging.
using RequestTxdFn = int(__cdecl*)(uint32_t);
RequestTxdFn g_origRequestTxd = nullptr;
int __cdecl HookRequestTxd(uint32_t key) {
    if (key && !game::ClothesPieceKnown(key, false)) {
        static int told = 0;
        if (told++ < 5) LOGW("Clothing texture %08X is not in player.img: left out (the game would have streamed nothing for ever)", key);
        return -1;
    }
    return g_origRequestTxd(key);
}

using ConstructPedModelFn = void(__cdecl*)(uint32_t, void*, const void*, bool);
ConstructPedModelFn g_origConstructPedModel = nullptr;
// A build of CJ's clothes was left out (a skin worn), but CClothes::RebuildPlayer still wrote that look as built
// (CClothes::PlayerClothes, 0xBC1C78, after the call). CClothesBuilder::CreateSkinnedClump builds nothing for a look the
// same as the old one (null at 0x5A6C2B: fat, muscle, models and textures all equal), so the next build of model 0 kept
// its clump as it was: in a game begun in a skin the prologue's build was left out, and after «CJ again» the player was
// model 0 with no clothes, invisible (11.12, a player's video). That next build goes whole, as with no old look.
bool g_cjLeftOut = false;
void __cdecl HookConstructPedModel(uint32_t model, void* clothes, const void* old, bool cutscene) {
    // A skin worn instead of CJ (features/skins): CClothes::RebuildPlayer builds CJ's clothes into the player's own model,
    // and a shop, a haircut, the gym or a mission's dress (BUILD_PLAYER_MODEL) would have built them into that ped's, every
    // passer-by of the model in CJ's clothes. CJ's are built into his model alone; Dress() then puts the skin on again.
    if (!cutscene && model != 0) {
        static int told = 0;
        if (told++ < 3) LOGI("CJ's clothes not built into model %u: a skin is worn", model);
        g_cjLeftOut = true;
        return;
    }
    void* mi = game::ModelInfoOf(model);
    auto* txds = game::Ref<game::CPoolHeader*>(0xC8800C);  // CTxdStore::ms_pTxdPool
    int slot = mi ? game::Field<int16_t>(mi, GAME_FIELD_OFFSET("CBaseModelInfo", "m_txdIndex", 0x0A)) : -1;   // m_nTxdIndex
    void* dict = txds && slot >= 0 && slot < txds->size && txds->byteMap[slot] >= 0
                     ? game::Ref<void*>((uintptr_t)txds->objects + (uintptr_t)slot * GAME_CLASS_SIZE("TxdDef", 0xC) +
                                        GAME_FIELD_OFFSET("TxdDef", "pTxd", 0x0))  // TxdDef::m_pRwDictionary
                     : nullptr;
    if (!dict) {
        static bool told = false;
        if (!told) LOGW("Player model %u has no texture dictionary (slot %d): not rebuilt", model, slot);
        told = true;
        return;
    }
    // The cutscene CJ takes the textures model 0 left in the dictionary they share, by the slot's name (0x5A6B3F): an
    // accessory with no texture there got no material, and building its mesh crashed (#72). It goes without that one.
    if (cutscene && clothes) {
        auto* desc = (const uint32_t*)clothes;  // CPedClothesDesc: m_anModelKeys[10], m_anTextureKeys[18], fat, muscle
        uint32_t safe[0x78 / 4];
        bool cut = false;
        // necklace, watch, glasses, hat, extra1: models 5-9 (4 is the shoes), textures 13-17. Models 4-8 took off the
        // neighbour's: no "extra1" cost the host's hat in every cutscene, no "necklace" the shoes (30.10)
        static const char* const kAccessoryNames[5] = {"necklace", "watch", "glasses", "hat", "extra1"};
        for (int i = 0; i < 5; ++i) {
            const char* name = kAccessoryNames[i];
            if (!desc[5 + i] || game::Call<0x7F39F0, void*>(dict, name)) continue;  // RwTexDictionaryFindNamedTexture
            if (!cut) memcpy(safe, desc, sizeof safe), cut = true;
            safe[5 + i] = safe[10 + 13 + i] = 0;
            LOGW("Cutscene CJ: no \"%s\" texture for its accessory, built without it", name);
        }
        if (cut) return g_origConstructPedModel(model, safe, old, cutscene);
    }
    if (!cutscene && std::exchange(g_cjLeftOut, false)) {
        LOGI("CJ's clothes built whole: a build of them was left out while a skin was worn");
        old = nullptr;
    }
    g_origConstructPedModel(model, clothes, old, cutscene);
#ifdef _WIN64
    // RequestMotionGroupAnims is inlined into ConstructPedModel in sa_modern, so request our own walk set here.
    RequestOwnMotionGroupAnims();
#endif
}

#ifdef _WIN64
using PsGrabScreenFn = void*(*)(void*);
PsGrabScreenFn g_origPsGrabScreen = nullptr;
void* HookPsGrabScreen(void* camera) {
    void* ps = game::RsGlobalPs();
    uint8_t* full = ps ? &game::Field<uint8_t>(ps, GAME_FIELD_OFFSET("psGlobalType", "fullScreen", 0x08)) : nullptr;
    bool forced = false;
    if (full && !*full) {
        HWND hwnd = (HWND)game::Field<void*>(ps, GAME_FIELD_OFFSET("psGlobalType", "hWnd", 0x00));
        RECT r{};
        MONITORINFO mi{sizeof mi};
        if (hwnd && GetWindowRect(hwnd, &r) &&
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) &&
            (r.left < mi.rcMonitor.left || r.top < mi.rcMonitor.top || r.right > mi.rcMonitor.right || r.bottom > mi.rcMonitor.bottom)) {
            *full = 1;  // the window extends past its monitor: read the whole front buffer instead of an out-of-bounds rect
            forced = true;
        }
    }
    void* image = g_origPsGrabScreen(camera);
    if (forced) *full = 0;
    return image;
}
#else
void InstallGrabScreenFix() {
    static const uint8_t was[] = {0xFF, 0x15, 0xF0, 0x82, 0x85, 0x00};  // call [__imp_GetWindowRect]
    if (!mem::Check(0x74530B, was, sizeof was)) return LOGW("Screen grab fix skipped: unexpected bytes at 0x74530B");
    uint8_t call[6] = {0xE8, 0, 0, 0, 0, 0x90};
    int32_t rel = (int32_t)((uintptr_t)&GrabWindowRect - (0x74530B + 5));
    memcpy(call + 1, &rel, 4);
    mem::Write(0x74530B, call, sizeof call);
}
#endif
#ifdef _WIN64
void InstallGrabScreenFix() {
    uintptr_t fn = game::binding::Symbol("?psGrabScreen@@YAPEAURwImage@@PEAURwCamera@@@Z");
    if (fn) mem::Hook(fn, (void*)&HookPsGrabScreen, (void**)&g_origPsGrabScreen, "psGrabScreen");
    else LOGW("Screen grab fix: psGrabScreen is missing from this build");
}
#endif

void InstallWindowedMode() {
    auto& cfg = Cfg();
    g_winW = cfg.width > 0 ? cfg.width : 1280;
    g_winH = cfg.height > 0 ? cfg.height : 720;
    FitToWorkArea(g_winW, g_winH);
    HMODULE d3d9 = GetModuleHandleW(L"d3d9.dll");
    if (!d3d9) d3d9 = LoadLibraryW(L"d3d9.dll");
    void* fn = d3d9 ? (void*)GetProcAddress(d3d9, "Direct3DCreate9") : nullptr;
    if (!fn) {
        LOGW("Windowed mode: Direct3DCreate9 not found");
        return;
    }
    mem::Hook((uintptr_t)fn, (void*)&HookDirect3DCreate9, (void**)&g_origD3DCreate, "Direct3DCreate9");
    LOGI("Windowed mode requested: %dx%d", g_winW, g_winH);
}

// ---------------------------------------------------------------- user files directory
// The game builds "<Documents>\GTA San Andreas User Files". Several mods (SilentPatch, RepairGTA)
// re-implement InitUserDirectories, so instead of hooking it we make the whole process see another
// "Documents" folder: SHGetFolderPathA/W, SHGetKnownFolderPath and the "Personal" shell folder value.
std::wstring g_docsW;  // fake Documents folder (contains "GTA San Andreas User Files")
std::string g_docsA;

using SHGetFolderPathWFn = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
using SHGetFolderPathAFn = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPSTR);
using SHGetKnownFolderPathFn = HRESULT(WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);
using RegQueryValueExAFn = LSTATUS(WINAPI*)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
using RegQueryValueExWFn = LSTATUS(WINAPI*)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
SHGetFolderPathWFn g_origSHGetFolderPathW = nullptr;
SHGetFolderPathAFn g_origSHGetFolderPathA = nullptr;
SHGetKnownFolderPathFn g_origSHGetKnownFolderPath = nullptr;
RegQueryValueExAFn g_origRegQueryValueExA = nullptr;
RegQueryValueExWFn g_origRegQueryValueExW = nullptr;

HRESULT WINAPI HookSHGetFolderPathW(HWND h, int csidl, HANDLE t, DWORD f, LPWSTR path) {
    if ((csidl & 0xFF) == CSIDL_PERSONAL && path) {
        wcsncpy(path, g_docsW.c_str(), MAX_PATH - 1);
        path[MAX_PATH - 1] = 0;
        return S_OK;
    }
    return g_origSHGetFolderPathW(h, csidl, t, f, path);
}

HRESULT WINAPI HookSHGetFolderPathA(HWND h, int csidl, HANDLE t, DWORD f, LPSTR path) {
    if ((csidl & 0xFF) == CSIDL_PERSONAL && path) {
        strncpy(path, g_docsA.c_str(), MAX_PATH - 1);
        path[MAX_PATH - 1] = 0;
        return S_OK;
    }
    return g_origSHGetFolderPathA(h, csidl, t, f, path);
}

HRESULT WINAPI HookSHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD f, HANDLE t, PWSTR* out) {
    if (out && IsEqualGUID(id, FOLDERID_Documents)) {
        size_t bytes = (g_docsW.size() + 1) * sizeof(wchar_t);
        auto* p = (PWSTR)CoTaskMemAlloc(bytes);
        if (!p) return E_OUTOFMEMORY;
        memcpy(p, g_docsW.c_str(), bytes);
        *out = p;
        return S_OK;
    }
    return g_origSHGetKnownFolderPath(id, f, t, out);
}

LSTATUS WINAPI HookRegQueryValueExA(HKEY k, LPCSTR name, LPDWORD r, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (name && _stricmp(name, "Personal") == 0 && size) {
        DWORD need = (DWORD)g_docsA.size() + 1;
        if (type) *type = REG_SZ;
        if (!data) {
            *size = need;
            return ERROR_SUCCESS;
        }
        if (*size < need) {
            *size = need;
            return ERROR_MORE_DATA;
        }
        memcpy(data, g_docsA.c_str(), need);
        *size = need;
        return ERROR_SUCCESS;
    }
    return g_origRegQueryValueExA(k, name, r, type, data, size);
}

LSTATUS WINAPI HookRegQueryValueExW(HKEY k, LPCWSTR name, LPDWORD r, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (name && _wcsicmp(name, L"Personal") == 0 && size) {
        DWORD need = (DWORD)((g_docsW.size() + 1) * sizeof(wchar_t));
        if (type) *type = REG_SZ;
        if (!data) {
            *size = need;
            return ERROR_SUCCESS;
        }
        if (*size < need) {
            *size = need;
            return ERROR_MORE_DATA;
        }
        memcpy(data, g_docsW.c_str(), need);
        *size = need;
        return ERROR_SUCCESS;
    }
    return g_origRegQueryValueExW(k, name, r, type, data, size);
}

std::string ToAnsi(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 1, 'X');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}

template <typename F>
void HookExport(const wchar_t* dll, const char* name, F detour, F* orig) {
    HMODULE m = GetModuleHandleW(dll);
    if (!m) m = LoadLibraryW(dll);
    void* fn = m ? (void*)GetProcAddress(m, name) : nullptr;
    if (fn) mem::Hook((uintptr_t)fn, (void*)detour, (void**)orig, name);
}

void SetUserDir(const std::wstring& dirIn) {
    std::wstring base = dirIn;
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (base.empty()) return;
    std::wstring userFiles = base + L"\\GTA San Andreas User Files";
    EnsureDirectory(userFiles);
    CreateDirectoryW((userFiles + L"\\Gallery").c_str(), nullptr);
    CreateDirectoryW((userFiles + L"\\User Tracks").c_str(), nullptr);
    // seed settings from the real profile (read before the hooks are installed)
    wchar_t docs[MAX_PATH];
    if (!FileExists(userFiles + L"\\gta_sa.set") && SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs))) {
        std::wstring src = std::wstring(docs) + L"\\GTA San Andreas User Files\\gta_sa.set";
        CopyFileW(src.c_str(), (userFiles + L"\\gta_sa.set").c_str(), TRUE);
    }
    g_docsW = base;
    g_docsA = ToAnsi(base);
    HookExport(L"shell32.dll", "SHGetFolderPathW", &HookSHGetFolderPathW, &g_origSHGetFolderPathW);
    HookExport(L"shell32.dll", "SHGetFolderPathA", &HookSHGetFolderPathA, &g_origSHGetFolderPathA);
    HookExport(L"shell32.dll", "SHGetKnownFolderPath", &HookSHGetKnownFolderPath, &g_origSHGetKnownFolderPath);
    HookExport(L"advapi32.dll", "RegQueryValueExA", &HookRegQueryValueExA, &g_origRegQueryValueExA);
    HookExport(L"advapi32.dll", "RegQueryValueExW", &HookRegQueryValueExW, &g_origRegQueryValueExW);
    LOGI("Documents folder redirected to: %s", WideToUtf8(base).c_str());
}

// ---------------------------------------------------------------- multi-instance isolation
// modloader shares state through a named file mapping; a second game copy would open the first
// copy's mapping (with pointers valid only there) and crash. With multi_instance enabled every named
// mapping gets a per-process suffix.
using CreateFileMappingAFn = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCSTR);
using CreateFileMappingWFn = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCWSTR);
using OpenFileMappingAFn = HANDLE(WINAPI*)(DWORD, BOOL, LPCSTR);
using OpenFileMappingWFn = HANDLE(WINAPI*)(DWORD, BOOL, LPCWSTR);
CreateFileMappingAFn g_origCreateFileMappingA = nullptr;
CreateFileMappingWFn g_origCreateFileMappingW = nullptr;
OpenFileMappingAFn g_origOpenFileMappingA = nullptr;
OpenFileMappingWFn g_origOpenFileMappingW = nullptr;

std::string UniqueA(LPCSTR name) { return std::string(name) + "#sacoop" + std::to_string(GetCurrentProcessId()); }
std::wstring UniqueW(LPCWSTR name) { return std::wstring(name) + L"#sacoop" + std::to_wstring(GetCurrentProcessId()); }

// Only the objects of the game and of its plugins (from its folder) get the suffix. A program hooked into the game from
// outside opens its object by name from its own process: OBS's game capture never found its CaptureHook_* mapping.
bool FromGameFolder(void* caller) {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)caller,
                            &mod) ||
        !GetModuleFileNameW(mod, path, MAX_PATH))
        return true;
    static const std::wstring dir = ModuleDir();
    return _wcsnicmp(path, dir.c_str(), dir.size()) == 0;
}

HANDLE WINAPI HookCreateFileMappingA(HANDLE f, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origCreateFileMappingA(f, sa, prot, hi, lo, name);
    return g_origCreateFileMappingA(f, sa, prot, hi, lo, UniqueA(name).c_str());
}
HANDLE WINAPI HookCreateFileMappingW(HANDLE f, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCWSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origCreateFileMappingW(f, sa, prot, hi, lo, name);
    return g_origCreateFileMappingW(f, sa, prot, hi, lo, UniqueW(name).c_str());
}
HANDLE WINAPI HookOpenFileMappingA(DWORD access, BOOL inherit, LPCSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origOpenFileMappingA(access, inherit, name);
    return g_origOpenFileMappingA(access, inherit, UniqueA(name).c_str());
}
HANDLE WINAPI HookOpenFileMappingW(DWORD access, BOOL inherit, LPCWSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origOpenFileMappingW(access, inherit, name);
    return g_origOpenFileMappingW(access, inherit, UniqueW(name).c_str());
}

using CreateSemaphoreAFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, LONG, LONG, LPCSTR);
using CreateEventAFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCSTR);
using CreateMutexAFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
CreateSemaphoreAFn g_origCreateSemaphoreA = nullptr;
CreateEventAFn g_origCreateEventA = nullptr;
CreateMutexAFn g_origCreateMutexA = nullptr;

// gta_sa.exe creates the streaming semaphore with the global name "CdStream": two game copies would
// share one kernel object and steal each other's read requests (the second copy hangs while loading).
HANDLE WINAPI HookCreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG init, LONG max, LPCSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origCreateSemaphoreA(sa, init, max, name);
    return g_origCreateSemaphoreA(sa, init, max, UniqueA(name).c_str());
}
HANDLE WINAPI HookCreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origCreateEventA(sa, manual, initial, name);
    return g_origCreateEventA(sa, manual, initial, UniqueA(name).c_str());
}
HANDLE WINAPI HookCreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL owner, LPCSTR name) {
    if (!name || !FromGameFolder(__builtin_return_address(0))) return g_origCreateMutexA(sa, owner, name);
    return g_origCreateMutexA(sa, owner, UniqueA(name).c_str());
}

void IsolateInstance() {
    HookExport(L"kernel32.dll", "CreateSemaphoreA", &HookCreateSemaphoreA, &g_origCreateSemaphoreA);
    HookExport(L"kernel32.dll", "CreateEventA", &HookCreateEventA, &g_origCreateEventA);
    HookExport(L"kernel32.dll", "CreateMutexA", &HookCreateMutexA, &g_origCreateMutexA);
    HookExport(L"kernel32.dll", "CreateFileMappingA", &HookCreateFileMappingA, &g_origCreateFileMappingA);
    HookExport(L"kernel32.dll", "CreateFileMappingW", &HookCreateFileMappingW, &g_origCreateFileMappingW);
    HookExport(L"kernel32.dll", "OpenFileMappingA", &HookOpenFileMappingA, &g_origOpenFileMappingA);
    HookExport(L"kernel32.dll", "OpenFileMappingW", &HookOpenFileMappingW, &g_origOpenFileMappingW);
    LOGI("Multi-instance isolation enabled (named kernel objects are per process)");
}

}  // namespace

// Plugins built with an old "injector" (MixSets, Peds Extender, CLEO+ and others) save the registers for an inline hook
// with "add byte ptr [esp+0Ch], 4". When the stack pointer ends in FC the carry is lost, so a hook that edits its return
// address writes it 256 bytes off and returns into the middle of an instruction (Peds Extender at 6133DB while a train
// gets its driver). Our hooks make the stack deeper, which moves that into places it never was: the add and the sub
// become full-width (the same length, one byte each).
void FixPluginWrappers() {
    static const uint8_t kWrapper[] = {0x60, 0x80, 0x44, 0x24, 0x0C, 0x04, 0x9C, 0x54, 0xE8, 0, 0, 0, 0,  // call: any
                                       0x83, 0xC4, 0x04, 0x80, 0x6C, 0x24, 0x10, 0x04, 0x9D, 0x61, 0xC3};
    std::wstring dir = ModuleDir();  // the game's folder: plugins live under it
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    int fixed = 0;
    std::string where;
    MODULEENTRY32W me{};
    me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        if (me.hModule == GetModuleHandleW(nullptr) || _wcsnicmp(me.szExePath, dir.c_str(), dir.size()) != 0) continue;
        int before = fixed;
        uint8_t* base = me.modBaseAddr;
        auto* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
            if (!(sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            uint8_t* p = base + sec[s].VirtualAddress;
            for (size_t i = 0; i + sizeof kWrapper <= sec[s].Misc.VirtualSize; ++i) {
                size_t k = 0;
                while (k < sizeof kWrapper && (p[i + k] == kWrapper[k] || (k >= 9 && k <= 12))) ++k;
                if (k < sizeof kWrapper) continue;
                mem::Put<uint8_t>((uintptr_t)(p + i + 1), 0x83);   // add dword ptr [esp+0Ch], 4
                mem::Put<uint8_t>((uintptr_t)(p + i + 16), 0x83);  // sub dword ptr [esp+10h], 4
                ++fixed;
            }
        }
        if (fixed > before) where += Format(" %s:%d", WideToUtf8(me.szModule).c_str(), fixed - before);
    }
    CloseHandle(snap);
    if (fixed) LOGI("Fixed %d register wrappers of old plugins (lost carry in the saved stack pointer):%s", fixed, where.c_str());
}

namespace {
// ---------------------------------------------------------------- engine guards
// Stencil shadows (high shadow quality) of map objects: CStencilShadows::RenderForObject checks only the triangle count
// of the object's shadow mesh, and CCollisionData::RemoveCollisionVolumes (its col file streamed out) frees the mesh
// but keeps the counts. An object still on the shadow list then crashed the game at 0x40F64C, right after rocket
// blasts in two players' reports. The shadow keeps the triangle count of the mesh it was made for (+4), and later the
// mesh pointers were not even null but small offsets (0x3C0): the col data had been loaded anew. A shadow is drawn
// only from the mesh it was made for, inside its col data's own block (CFileLoader::LoadCollisionModelVer3 allocates
// one for the data and its arrays).
using StencilForObjectFn = bool(__cdecl*)(void*, void*);
StencilForObjectFn g_origStencilForObject = nullptr;
bool __cdecl HookStencilForObject(void* shadow, void* arg) {
    auto* owner = *(game::CEntity**)shadow;                                  // CStencilShadowObject::m_pOwner
    void* col = owner ? game::CallMethod<0x535300, void*>(owner) : nullptr;  // CEntity::GetColModel
    auto* data = col ? game::Field<uint8_t*>(col, GAME_FIELD_OFFSET("CColModel", "m_pColData", 0x2C)) : nullptr;           // CColModel::m_pColData
    if (data) {
        auto* verts = game::Field<uint8_t*>(data, GAME_FIELD_OFFSET("CCollisionData", "m_pTriCompressedShadVectorArray", 0x28));  // CCollisionData::m_pShadowVertices
        auto* tris = game::Field<uint8_t*>(data, GAME_FIELD_OFFSET("CCollisionData", "m_pShadTriangleArray", 0x2C));   // m_pShadowTriangles
        bool inside = verts > data && tris > data && verts - data < 0x100000 && tris - data < 0x100000;
        if (!inside || game::Field<uint32_t>(data, GAME_FIELD_OFFSET("CCollisionData", "m_nNoOfShadTriangles", 0x20)) != game::Field<uint16_t>(shadow, GAME_FIELD_OFFSET("CStencilShadowObject", "m_nNumShadowTriangles", 0x04))) return false;  // m_nNumShadowTriangles
    }
    return g_origStencilForObject(shadow, arg);
}

// CAEStreamThread::Service starts a track at the asked position modulo the track's length (0x4F1464): a track whose
// decoder opens but reports no length (a broken or emptied file of a game's audio) divided by zero in the audio
// thread, in both players' games at once (Ryder's barber shop). Such a track starts from its beginning.
// Here: eax = the length (GetStreamLengthMs), [esp+0x1C] = the asked position; on to 0x4F1466 with the cursor in edx.
#ifdef _WIN64
// x86-64 equivalent of the legacy mid-function division guard: the asked cursor modulo the track length,
// or zero when the decoder reported no length.
extern "C" uint32_t StreamCursorStub(uint32_t length, uint32_t asked) { return length ? asked % length : 0; }
#else
__attribute__((naked)) void StreamCursorStub() {
    __asm__ volatile(
        "movl %eax, %ecx\n\t"
        "movl 0x1c(%esp), %eax\n\t"
        "xorl %edx, %edx\n\t"
        "testl %ecx, %ecx\n\t"
        "jz 1f\n\t"
        "divl %ecx\n\t"
        "1:\n\t"
        "pushl $0x4F1466\n\t"
        "ret\n\t");
}
#endif /* _WIN64 */

}  // namespace
}  // namespace coop::patches

// CdStreamSync (0x406460, in HOODLUM's exe moved to 0x156CD80) waits for a channel's read with no deadline: it raises the channel's
// "waiting" flag (+0x0D) after it saw a read on (+0x04), and the reading thread lets the waiter go only if that flag was up
// when the read ended. A read that ended between the two left the game waiting for good (#31: a hang loading a save or
// walking out of CJ's house). The wait goes in slices and ends once the read is over.
extern "C" __attribute__((used)) unsigned long __cdecl CoopCdSyncWait(uint8_t* channel, void* sema) {
    for (int slices = 1;; ++slices) {
        DWORD r = WaitForSingleObject(sema, 100);
        if (r != WAIT_TIMEOUT) return r;
        if (!game::Field<int32_t>(channel, 4)) {
            static int told = 0;
            if (told++ < 5) LOGW("CdStreamSync: a read ended with its waiter not told, the game would have hung");
            return WAIT_OBJECT_0;
        }
        // a read that does not end at all (a freeze on a cutscene's black screen, 27.10): at least the log says so
        if (slices == 50) LOGW("CdStreamSync: a read of the game's files has taken 5 s and goes on");
    }
}
// in place of "call [WaitForSingleObject]" (the semaphore and INFINITE on the stack, the channel in esi)
#ifdef _WIN64
// x86-64 entry for the CdStreamSync wait loop: called with the channel and semaphore.
extern "C" __attribute__((used)) unsigned long __cdecl CoopCdSyncWaitStub(uint8_t* channel, void* sema) {
    return CoopCdSyncWait(channel, sema);
}
#else
extern "C" __attribute__((naked)) void CoopCdSyncWaitStub() {
    __asm__ volatile(
        "pushl 4(%esp)\n\t"
        "pushl %esi\n\t"
        "calll _CoopCdSyncWait\n\t"
        "addl $8, %esp\n\t"
        "ret $8\n\t");
}
#endif /* _WIN64 */

namespace coop::patches {
namespace {

// A mission may create a car of a model it requested a while before without checking that it is still there: OG Loc's
// chase asks for the Manana while loading its car recordings, lets it go later and creates three of them on a timer.
// A model not in memory crashed CVehicleModelInfo::CreateInstance (0x4C9691) in a host's game. It is loaded first.
using CreateCarForScriptFn = game::CVehicle*(__cdecl*)(int, game::CVector, uint8_t);
CreateCarForScriptFn g_origCreateCarForScript = nullptr;
game::CVehicle* __cdecl HookCreateCarForScript(int model, game::CVector pos, uint8_t missionCleanup) {
    if (!game::IsModelLoaded(model) && game::IsVehicleModel(model)) {
        LOGW("A script creates a car of model %d that is not in memory: loading it first", model);
        game::RequestModel(model, 0x10 /* PRIORITY_REQUEST: the car holds it, nothing keeps it after */);
        game::LoadAllRequestedModels(false);
    }
    game::CVehicle* v = g_origCreateCarForScript(model, pos, missionCleanup);
    // the police impound's cars: each game's IMPND makes them as its player comes near, and the copies of the other
    // game's stood on top of them (28.10)
    void* s = Net().Online() && !game::script::Running() ? CurrentScript() : nullptr;
    if (v && s && !_strnicmp(game::ScriptLabel(s), "impnd", 8)) Vehicles::Instance().KeepLocal(v);  // CRunningScript::m_szName
    // Another mod's script (Busy Pedestrian, Urbanize: CLEO scripts that park cars at fixed spots and send garbage trucks
    // out): each game makes its own, and the copies of the other game's stood inside them and blew up (30.10).
    // Its code lies outside main.scm's space and it is not a streamed script (m_bIsExternal), as in #36.
    if (v && s && !game::Field<uint8_t>(s, GAME_FIELD_OFFSET("CRunningScript", "bIsThisAStreamedScript", 0xC7))) {
        auto* ip = game::Field<uint8_t*>(s, GAME_FIELD_OFFSET("CRunningScript", "PCPointer", 0x14));  // CRunningScript::m_pCurrentIP
        if (ip < (uint8_t*)game::addr::ScriptSpace || ip >= (uint8_t*)game::addr::ScriptSpace + 200000 + 69000)
            Vehicles::Instance().KeepLocal(v);
    }
    return v;
}

// The commands that make and move script entities (CREATE_CAR, CREATE_CHAR, CREATE_OBJECT, SET_CHAR_COORDINATES,
// WARP_CHAR_FROM_CAR_TO_COORD) clear the spot of this game's random people and cars that collide with the entity, with
// whoever sits in them. Ours make and move the copies of another game's people and things: a copy deleted this game's
// taxi with its driver when the other player, riding in it here, snapped to its place or came back, and a prop in a
// hand cleared the people next to it. Those clear nothing. A copy of a car still clears its spot (two cars in one
// place threw each other away), and this game's own player does as the game's scripts do.
using ClearSpaceFn = void(__cdecl*)(const game::CVector&, game::CEntity*);
ClearSpaceFn g_origClearSpace = nullptr;
void __cdecl HookClearSpace(const game::CVector& pos, game::CEntity* entity) {
    if (game::script::Running() && entity && !entity->IsVehicle() && entity != (game::CEntity*)game::FindPlayerPed(0)) return;
    g_origClearSpace(pos, entity);
}

// A procedural object (the rocks, bushes and litter CPlantMgr lays on the ground: ProcObjectMan_c) deleted by anyone but
// its manager stayed on the manager's list, and when its ground went out of range ProcessTriangleRemoved (0x5A3F70)
// called the dead object's DeleteRwObject through the CPlaceable table its destructor left (#99: five crashes at
// 0x49646550 near Angel Pine, each time the breakable rock "rockbrkq"). Who deletes it is not known yet: its item leaves
// the list as the manager's own removal takes it off, and the deleting code's address goes to the log.
constexpr uintptr_t kProcObjMan = 0xBB7CB0;  // g_procObjMan: +0 matrices given out, +4 surface kinds, +8 those (0x48 each)
std::string CodeAt(void* addr) {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &mod) ||
        !GetModuleFileNameW(mod, path, MAX_PATH))
        return Format("%08X", (unsigned)(uintptr_t)addr);
    const wchar_t* name = wcsrchr(path, L'\\');
    return Format("%08X (%s+%X)", (unsigned)(uintptr_t)addr, WideToUtf8(name ? name + 1 : path).c_str(),
                  (unsigned)((uintptr_t)addr - (uintptr_t)mod));
}
void ForgetProcObject(void* object, void* by) {
    void* man = (void*)game::ResolveKey(kProcObjMan);
    if (!man) return;
    int surfaceOff = GAME_FIELD_OFFSET("ProcObjectMan_c", "m_procSurfaceInfos", 0x08);
    int itemsOff = GAME_FIELD_OFFSET("ProcObjectMan_c", "m_entityItems", 0x2408);
    int maxKinds = (itemsOff - surfaceOff) / GAME_CLASS_SIZE("ProcSurfaceInfo_c", 0x48);
    int kinds = std::min(game::Field<int32_t>(man, GAME_FIELD_OFFSET("ProcObjectMan_c", "m_numProcSurfaceInfos", 0x04)), maxKinds);
    for (int i = 0; i < kinds; ++i) {
        void* list = (void*)((uint8_t*)man + surfaceOff + (uintptr_t)i * GAME_CLASS_SIZE("ProcSurfaceInfo_c", 0x48) + GAME_FIELD_OFFSET("ProcSurfaceInfo_c", "m_entityList", 0x3C));
        for (void* item = game::Ref<void*>((uintptr_t)list + GAME_FIELD_OFFSET("List_c", "m_head", 0x00)); item; item = game::Field<void*>(item, GAME_FIELD_OFFSET("ListItem_c", "m_next", 4))) {
            if (game::Field<void*>(item, GAME_FIELD_OFFSET("EntityItem_c", "pData", 0x08)) != object) continue;
            game::CallMethod<0x4A8E30>(list, item);                            // List_c::RemoveItem
            game::CallMethod<0x4A8DF0>((void*)((uint8_t*)man + GAME_FIELD_OFFSET("ProcObjectMan_c", "m_entityPool", 0x4C08)), item);  // List_c::AddItem: the manager's free items
            game::Field<void*>(item, GAME_FIELD_OFFSET("EntityItem_c", "pData", 0x08)) = nullptr;
            if (uint16_t& temps = game::Ref<uint16_t>(0xBB4A70); temps) --temps;  // CObject::nNoTempObjects: counted it
            if (uint8_t& matrix = game::Field<uint8_t>(item, GAME_FIELD_OFFSET("EntityItem_c", "m_allocatedMatrix", 0x10)); matrix) {
                --game::Field<int32_t>(man, GAME_FIELD_OFFSET("ProcObjectMan_c", "m_numAllocatedMatrices", 0x00));
                matrix = 0;
            }
            static int told = 0;
            if (told++ < 5)
                LOGW("A procedural object (model %d) deleted by %s, not by its manager: off its list", game::Field<int16_t>(object, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22)),
                     CodeAt(by).c_str());
            return;
        }
    }
}
#ifdef _WIN64
using ObjectDeleteFn = void*(__fastcall*)(void*, int);
#else
using ObjectDeleteFn = void*(__fastcall*)(void*, void*, int);
#endif
ObjectDeleteFn g_origObjectDelete = nullptr;
void ObjectDeleteNote(void* object, int flags) {
    if (game::Field<uint32_t>(object, GAME_FIELD_OFFSET("CEntity", "m_nFlags", 0x1C)) & 0x04000000) ForgetProcObject(object, __builtin_return_address(0));  // m_bIsProcObject
    static int told = 0;
    if (!(flags & 1) && told++ < 5)  // destroyed and kept: the dead objects below
        LOGW("An object (model %d) destroyed without its slot given back, by %s", game::Field<int16_t>(object, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22)),
             CodeAt(__builtin_return_address(0)).c_str());
}
#ifdef _WIN64
void* __fastcall HookObjectDelete(void* object, int flags) {  // CObject deleting destructor (vtable slot 0): this RCX, flags RDX
    ObjectDeleteNote(object, flags);
    return g_origObjectDelete(object, flags);
}
#else
void* __fastcall HookObjectDelete(void* object, void* edx, int flags) {  // legacy thiscall: this ECX, dummy EDX, flags stack
    ObjectDeleteNote(object, flags);
    return g_origObjectDelete(object, edx, flags);
}
#endif

// A ped getting into a car, the car deleted before its last step: CTaskComplexEnterCar::ControlSubTask aborts its child,
// but the set-in steps cannot be aborted, and their ProcessPed registers a reference on the car with no test (the steps
// before them return when it is gone). The game keeps a car someone is getting into (CVehicle::CanBeDeleted); a script
// or a network copy's removal does not ask. A passer-by crashed at 0x571B73 in CEntity::RegisterReference (15.11).
// Gone car, nothing to set in: the step ends. The parent, aborting, sets the ped out next with the same null car, whose
// first read of it is +0x594 (0x647D8E): for a ped not in a car only its own part of that step is done. Then the parent
// finishes and gives the ped its collision back (TASK_FINISHED tests the car).
#ifdef _WIN64
using CarStepFn = bool(__fastcall*)(void*, game::CPed*);
#else
using CarStepFn = bool(__fastcall*)(void*, void*, game::CPed*);
#endif
CarStepFn g_origSetInDriver = nullptr, g_origSetInPassenger = nullptr, g_origSetOut = nullptr;
bool CarGone(void* task, game::CPed* ped) {
    if (game::Field<void*>(task, GAME_FIELD_OFFSET("CTaskSimpleCarSetPedInAsDriver", "m_pTargetVehicle", 0x10))) return false;  // m_pTargetVehicle
    static int told = 0;
    if (told++ < 5) LOGW("A ped (model %d) was getting into a car deleted meanwhile: its entry ends", ped ? ped->ModelIndex() : -1);
    return true;
}
#ifdef _WIN64
bool __fastcall HookSetInDriver(void* task, game::CPed* ped) {  // CTaskSimpleCarSetPedInAsDriver::ProcessPed: this RCX, ped RDX
    return CarGone(task, ped) || g_origSetInDriver(task, ped);
}
bool __fastcall HookSetInPassenger(void* task, game::CPed* ped) {
    return CarGone(task, ped) || g_origSetInPassenger(task, ped);
}
bool __fastcall HookSetOut(void* task, game::CPed* ped) {
    if (!game::Field<void*>(task, GAME_FIELD_OFFSET("CTaskSimpleCarSetPedOut", "m_pTargetVehicle", 0x08)) && ped && !(game::Field<uint32_t>(ped, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C)) & 0x100)) {  // no car, not bInVehicle
        game::Call<0x64F680>(ped);        // CCarEnterExit::RemoveCarSitAnim
        game::CallMethod<0x5DED50>(ped);  // CPed::RestartNonPartialAnims
        return true;
    }
    return g_origSetOut(task, ped);
}
#else
bool __fastcall HookSetInDriver(void* task, void* edx, game::CPed* ped) {  // CTaskSimpleCarSetPedInAsDriver::ProcessPed
    return CarGone(task, ped) || g_origSetInDriver(task, edx, ped);
}
bool __fastcall HookSetInPassenger(void* task, void* edx, game::CPed* ped) {  // CTaskSimpleCarSetPedInAsPassenger::ProcessPed
    return CarGone(task, ped) || g_origSetInPassenger(task, edx, ped);
}
bool __fastcall HookSetOut(void* task, void* edx, game::CPed* ped) {  // CTaskSimpleCarSetPedOut::ProcessPed
    if (!game::Field<void*>(task, GAME_FIELD_OFFSET("CTaskSimpleCarSetPedOut", "m_pTargetVehicle", 0x08)) && ped && !(game::Field<uint32_t>(ped, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C)) & 0x100)) {  // no car, not bInVehicle
        game::Call<0x64F680>(ped);        // CCarEnterExit::RemoveCarSitAnim
        game::CallMethod<0x5DED50>(ped);  // CPed::RestartNonPartialAnims
        return true;
    }
    return g_origSetOut(task, edx, ped);
}
#endif

// A destroyed object left in the object pool: its slot still taken, its table the one its destructors leave (CPlaceable's).
// The population's next look at it called its Remove through that table and the game crashed at 0x42480000 (a player's
// eight crashes in a gym, 02.11; one in CWorld::ClearForRestart's DeleteAllMissionObjects on a load). Who leaves it is not
// known yet: its slot is given back as CPool::Delete gives it, and what it was goes to the log.
bool FreeIfDead(void* o) {
#ifdef _WIN64
    static const uintptr_t placeableVtable = game::binding::Symbol("??_7CPlaceable@@6B@");
    if (!placeableVtable || game::Field<uintptr_t>(o, 0) != placeableVtable) return false;  // CPlaceable's vtable
#else
    if (game::Field<uintptr_t>(o, 0) != 0x863C40) return false;  // CPlaceable's vtable
#endif
    game::CPoolHeader* pool = game::ObjectPool();
    ptrdiff_t off = (uint8_t*)o - pool->objects;
    int i = (int)(off / game::kObjectPoolElemSize);
    if (off < 0 || off % game::kObjectPoolElemSize || i >= pool->size || pool->byteMap[i] < 0) return false;
    static int told = 0;
    if (told++ < 5) {
        const auto& at = game::Field<game::CVector>(o, GAME_FIELD_OFFSET("CPlaceable", "m_transform", 0x04));  // CPlaceable::m_placement: where it was made, at least
        LOGW("A destroyed object (model %d, type %d, handle %d, near %.0f %.0f %.0f) was left in the object pool: its slot "
             "given back", game::Field<int16_t>(o, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22)), game::Field<uint8_t>(o, GAME_FIELD_OFFSET("CObject", "ObjectCreatedBy", 0x13C)), (i << 8) | (pool->byteMap[i] & 0x7F),
             at.x, at.y, at.z);
    }
    pool->byteMap[i] = (int8_t)(pool->byteMap[i] | 0x80);
    if (i < pool->firstFree) pool->firstFree = i;
    return true;
}

using ManageObjectFn = void(__cdecl*)(void*, const game::CVector&);
ManageObjectFn g_origManageObject = nullptr;
void __cdecl HookManageObject(void* object, const game::CVector& centre) {
    if (!FreeIfDead(object)) g_origManageObject(object, centre);
}

VoidFn g_origDeleteMissionObjects = nullptr;
void __cdecl HookDeleteAllMissionObjects() {  // a load's: every slot first
    game::CPoolHeader* pool = game::ObjectPool();
    for (int i = 0; i < pool->size; ++i)
        if (pool->byteMap[i] >= 0) FreeIfDead(pool->objects + (size_t)i * game::kObjectPoolElemSize);
    g_origDeleteMissionObjects();
}

// whose clump that animation data is (for the log)
std::string WhoseAnims(void* data) {
    game::CPoolHeader* pool = game::PedPool();
    uint32_t offset = game::Ref<uint32_t>(0xB5F878);  // the animation plugin's place in a clump (RpAnimBlendClumpGetData)
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* p = (game::CPed*)(pool->objects + (size_t)i * game::kPedPoolElemSize);
        auto* clump = (uint8_t*)p->RwObject();
        if (!clump || clump[0] != 2 /* rpCLUMP */ || game::Field<void*>(clump, offset) != data) continue;
        if (p == (game::CPed*)game::FindPlayerPed(0)) return "our player";
        if (RemotePlayer* rp = Players::Instance().FindByPed(p)) return Format("the copy of player %d", rp->id);
        return Format("a ped of model %d", p->ModelIndex());
    }
    return "a clump";
}

// RpAnimBlendClumpUpdateAnimations (0x4D34F0) gathers the nodes of a clump's animations and then calls a frame callback
// for each bone. A ped's root bone moves the ped by its animations (velocity extraction, 0x4D1680 and 0x4D1A50), and that
// reads the first animation's nodes with no check. When the last animations of a ped blend out and remove themselves in
// that same update, there are none, and the host's game crashed reading address 0x10 while its CJ slid to a car door
// that the other player's copy was opening (#116). Then the bones keep their pose and the ped is not moved by animation
// this frame; the next update finds the list empty and leaves the clump alone, as the game does.
using ForAllFramesFn = void(__fastcall*)(void*, void*, void*, void*);
ForAllFramesFn g_origForAllFrames = nullptr;
void __fastcall HookForAllFrames(void* data, void* edx, void* callback, void* update) {
    // the update's own callbacks: FrameUpdateCallBackSkinned, NonSkinned, CompressedSkinned, CompressedNonSkinned, Offscreen.
    // Only theirs is an AnimBlendUpdateData: RpAnimBlendClumpFindBone passes a bone's number (the stand's load crashed
    // reading address 5 when this read came first, 10.11)
#ifdef _WIN64
    static const uintptr_t kUpdate[] = {
        (uintptr_t)game::binding::Symbol("?FrameUpdateCallBackSkinned@@YAXPEAUAnimBlendFrameData@@PEAX@Z"),
        (uintptr_t)game::binding::Symbol("?FrameUpdateCallBackNonSkinned@@YAXPEAUAnimBlendFrameData@@PEAX@Z"),
        (uintptr_t)game::binding::Symbol("?FrameUpdateCallBackCompressedSkinned@@YAXPEAUAnimBlendFrameData@@PEAX@Z"),
        (uintptr_t)game::binding::Symbol("?FrameUpdateCallBackCompressedNonSkinned@@YAXPEAUAnimBlendFrameData@@PEAX@Z"),
        (uintptr_t)game::binding::Symbol("?FrameUpdateCallBackOffscreen@@YAXPEAUAnimBlendFrameData@@PEAX@Z"),
    };
#else
    static const uintptr_t kUpdate[] = {0x4D2B90, 0x4D30A0, 0x4D2E40, 0x4D32D0, 0x4D2E10};
#endif
    if (update && std::find(std::begin(kUpdate), std::end(kUpdate), (uintptr_t)callback) != std::end(kUpdate) &&
        !game::Field<void*>(update, GAME_FIELD_OFFSET("AnimBlendUpdateData", "apAnimBlendNodeArrays", 0x04))) {  // AnimBlendUpdateData::BlendNodeArrays[0]
        auto* shift = game::Field<float*>(data, GAME_FIELD_OFFSET("CAnimBlendClumpData", "m_pExtractedVelocity", 0x0C));     // CAnimBlendClumpData::m_PedPosition
        auto* frames = game::Field<uint8_t*>(data, GAME_FIELD_OFFSET("CAnimBlendClumpData", "m_pFrameDataArray", 0x10));  // m_FrameDatas: AnimBlendFrameData (0x18 bytes on 32-bit, 0x20 on x86-64), the flags first
        uint32_t n = game::Field<uint32_t>(data, GAME_FIELD_OFFSET("CAnimBlendClumpData", "m_numFrames", 0x08));    // m_NumFrameData
        bool moves = false;
        const int frameStride = GAME_CLASS_SIZE("AnimBlendFrameData", 0x18);
        for (uint32_t i = 0; shift && frames && i < n && !moves; ++i) moves = frames[(size_t)i * frameStride] & 0x08;  // HasVelocity
        if (moves) {  // the case that crashed: anything else goes on as the game does
            shift[0] = shift[1] = 0.0f;
            static int told = 0;
            if (told++ < 5)
                LOGW("All animations of %s ended in one update: its pose kept (the game would have crashed)", WhoseAnims(data).c_str());
            return;
        }
    }
    g_origForAllFrames(data, edx, callback, update);
}

// The game runs 96 scripts at most (CTheScripts::ScriptsArray, 0xE0 bytes each), and CTheScripts::StartNewScript takes the
// first idle one without a check: with none left it read address 4 and the game crashed (0x156A2A7 of the stub). The
// partner's game crashed so three times as a host's cutscene began (#145, 0.3.4): an object of the map made real there
// (CPopulation::ConvertToRealObject) started its script brain (CScriptsForBrains::StartNewStreamedScriptBrain). What
// filled the pool the logs did not show. A brain is the one start that can wait: its entity stays in the brains'
// waiting list (CScriptsForBrains::StartOrRequestNewStreamedScriptBrain put it there, flag 0x100000 of an object, 0x1000000
// of a ped), and CTheScripts::ProcessWaitingForScriptBrainArray tries it again every frame. So a brain does not take the
// last few slots: those stay for the story's own threads (START_NEW_SCRIPT, a mission's launch), which cannot wait.
constexpr int kScriptReserve = 8;
int IdleScripts() {
    int n = 0;
    for (void* s = game::Ref<void*>(0xA8B428); s && n < 96; s = game::ScriptNext(s)) ++n;  // CTheScripts::pIdleScripts
    return n;
}
using BrainStartFn = void(__fastcall*)(void*, void*, uint8_t, void*, uint8_t);
BrainStartFn g_origBrainStart = nullptr;
void __fastcall HookBrainStart(void* brains, void* edx, uint8_t index, void* entity, uint8_t flag) {
    if (int idle = IdleScripts(); idle < kScriptReserve) {
        static uint64_t toldMs = 0;
        if (NowMs() - toldMs > 10000) {
            toldMs = NowMs();
            std::string names;  // the pool's own threads: the active list has CLEO's scripts too, which are not in it
            const uintptr_t pool = game::ResolveKey(0xA8B430);
            for (void* s = game::Ref<void*>(0xA8B42C); s; s = game::ScriptNext(s))
                if (pool && (uintptr_t)s >= pool && (uintptr_t)s < pool + 96 * GAME_CLASS_SIZE("CRunningScript", 0xE0))
                    names += std::string(game::ScriptLabel(s), strnlen(game::ScriptLabel(s), 8)) + ' ';
            LOGW("Script brain %u waits: %d of 96 script slots left (the game would have crashed with none). The pool runs: %s",
                 index, idle, names.c_str());
        }
        return;
    }
    g_origBrainStart(brains, edx, index, entity, flag);
}

// A car part hangs on a frame of its car that the car's model names for its kind (CVehicle::AddUpgrade 0x6DFA20:
// CClumpModelInfo::GetFrameFromId with UpgradePosnDesc's frame id), and CVehicle::CreateUpgradeAtomic adds it there
// untested: a model without that frame crashed RwFrameAddChild (0x7F0BF7, reading 0x98 of a null frame). A player's game
// crashed so four times on 21.11 (0.3.4, a part put on by a script command) and twice on 26.11 as it drove up to its
// hideout garage (CStoredCar::RestoreCar giving the stored car its parts back). carmods.dat allows the part, the model of
// a car mod lacks its place. The part is left off; the game's own code after CreateUpgradeAtomic tests that frame too.
using AddUpgradeFn = void(__fastcall*)(game::CVehicle*, void*, int, int);
AddUpgradeFn g_origAddUpgrade = nullptr;
void __fastcall HookAddUpgrade(game::CVehicle* v, void* edx, int model, int kind) {
    int16_t carModel = game::Field<int16_t>(v, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22));
    void* mi = carModel >= 0 && carModel < game::ModelCount() ? ((void**)game::ModelInfoTable())[carModel] : nullptr;
    auto* structure = mi ? game::Field<uint8_t*>(mi, GAME_FIELD_OFFSET("CVehicleModelInfo", "m_pStructure", 0x5C)) : nullptr;  // CVehicleModelInfo::m_pVehicleStruct
    void* clump = game::Field<void*>(v, GAME_FIELD_OFFSET("CEntity", "m_pRwObject", 0x18));                         // CEntity::m_pRwClump
    if (structure && clump && kind >= 0 && kind < 18) {               // CVehicleStructure::m_aUpgrades[18] at +0xB4
        int frameId = game::Field<int32_t>(structure, GAME_FIELD_OFFSET("CVehicleModelInfo::CVehicleStructure", "m_upgrades", 0xB4) + kind * GAME_CLASS_SIZE("UpgradePosnDesc", 0x20) + GAME_FIELD_OFFSET("UpgradePosnDesc", "parentCompId", 0x1C));
        if (!game::Call<0x4C53C0, void*>(clump, frameId)) {  // CClumpModelInfo::GetFrameFromId
            static int told = 0;
            if (told++ < 5)
                LOGW("A car part (model %d, kind %d) has no frame %d on car model %d: left off (the game would have crashed)",
                     model, kind, frameId, carModel);
            return;
        }
    }
    g_origAddUpgrade(v, edx, model, kind);
}

// CVehicleAnimGroup::ComputeAnimDoorOffsets (0x6E3D10) remembers where a door's animation leaves a ped, from the last
// frame of that animation of the car's group, and reads the animation untested ([assoc+0x10]+4 at 0x6E3D9F). A group
// whose animation block is not in memory (a van's, a bike's: CAnimBlendAssocGroup::DestroyAssociations leaves it none)
// has no animation there, and a modded animation file can lack one. The Android port's game crashed so on 06.12: the
// warp of a dead copy out of its car (WARP_CHAR_FROM_CAR_TO_COORD flushes its tasks) ended a "slowly dragged out" task,
// whose last step places the body by the jack animation's offset (CTaskComplexCarSlowBeDraggedOut::MakeAbortable
// 0x64C600 on an immediate abort). Peds::ApplyMirror takes the same way here. Without the animation the offset is a zero
// one and is not remembered; the warp sets the body down where its owner's lies right after.
// A script of the game indexes its arrays by a variable's value (CRunningScript::ReadArrayInformation, 0x463CF0; every
// write goes through it: GetPointerToScriptVariable) and never compares the index with anything. The variables come with
// the host's world: a crafted world's index wrote wherever it pointed, into main.scm's code or the game's memory (the
// security check of 09.12). An index that would leave the array's own memory, the variables of main.scm for a global
// array or the thread's 34 locals (a mission's 1024) for a local one, is taken as 0. Every array of main.scm (13811
// accesses) and of script.img (1856) fits in that memory (scm_arrays.py in E:\GTA COOP Tests): no access of the game's
// own changes. CLEO's scripts are not in ScriptsArray and keep the game's way. The reads CollectParameters makes
// inline (0x464165) stay as they are: a read moves no memory.
constexpr uintptr_t kScriptsArray = 0xA8B430;  // CTheScripts::ScriptsArray: 96 CRunningScript of 0xE0
using game::ScriptVariables;
using ReadArrayFn = void(__fastcall*)(void*, void*, int32_t, uint16_t*, int32_t*);
ReadArrayFn g_origReadArray = nullptr;
void ReadArrayChecked(void* script, int32_t updateIP, uint16_t* outBase, int32_t* outIndex) {
    const uint8_t* ip = game::Field<const uint8_t*>(script, GAME_FIELD_OFFSET("CRunningScript", "PCPointer", 0x14));  // the array's 6 bytes, its parameter's type before them
    uint8_t type = ip ? ip[-1] : 0;
    g_origReadArray(script, nullptr, updateIP, outBase, outIndex);
    const uintptr_t scriptsArray = game::ResolveKey(kScriptsArray);
    if (!scriptsArray || (uintptr_t)script < scriptsArray || (uintptr_t)script >= scriptsArray + 96 * GAME_CLASS_SIZE("CRunningScript", 0xE0)) return;
    int64_t index = *outIndex, base = *outBase, element = 0, room = 0;
    switch (type) {
    case 0x07: element = 4, room = ScriptVariables(); break;  // global arrays: bytes of the variables
    case 0x0C: element = 8, room = ScriptVariables(); break;
    case 0x12: element = 16, room = ScriptVariables(); break;
    case 0x08: element = 1; break;  // local arrays: locals
    case 0x0D: element = 2; break;
    case 0x13: element = 4; break;
    default: return;
    }
    bool local = type == 0x08 || type == 0x0D || type == 0x13;
    if (local) room = game::ScriptMissionFlag(script) ? 1024 : 34;  // m_ThisMustBeTheOnlyMissionRunning: the mission's locals
    if (!room || (index >= 0 && base + (index + 1) * element <= room)) return;
    *outIndex = 0;
    static int told = 0;
    if (told++ < 10)
        LOGW("Script %.8s at %u: array index %lld past its memory, taken as 0", game::ScriptLabel(script),
             (unsigned)((uintptr_t)ip - game::addr::ScriptSpace), (long long)index);
}

}  // namespace
}  // namespace coop::patches

// The game's callers of ReadArrayInformation keep their CRunningScript in ECX across the call, which its own code never
// changes (0x464302: CollectNextParameterWithoutIncreasingPC writes [ecx+0x14] right after it; 0x46432C, 0x463DED and
// 0x464814 go on with it as well). A C++ hook does not keep ECX: a call out of it left 0xAB20 there, and the game wrote
// to 0xAB34 (10.12, test build 19; in build 18 ECX survived by chance). This stub keeps it and pops the three arguments
// as the game's own does (ret 0xC).
extern "C" __attribute__((used)) void __cdecl CoopReadArray(void* script, int32_t updateIP, uint16_t* outBase, int32_t* outIndex) {
    coop::patches::ReadArrayChecked(script, updateIP, outBase, outIndex);
}
#ifdef _WIN64
// x86-64 entry for CRunningScript::ReadArrayInformation (five x64 arguments, the second unused).
extern "C" __attribute__((used)) void CoopReadArrayStub(void* script, void*, int32_t updateIP,
                                                         uint16_t* outBase, int32_t* outIndex) {
    CoopReadArray(script, updateIP, outBase, outIndex);
}
#else
extern "C" __attribute__((naked)) void CoopReadArrayStub() {
    __asm__ volatile(
        "pushl %ecx\n\t"       // kept for the caller
        "pushl 16(%esp)\n\t"   // outIndex
        "pushl 16(%esp)\n\t"   // outBase
        "pushl 16(%esp)\n\t"   // updateIP
        "pushl %ecx\n\t"       // the script
        "calll _CoopReadArray\n\t"
        "addl $16, %esp\n\t"
        "popl %ecx\n\t"
        "ret $12\n\t");
}
#endif /* _WIN64 */

namespace coop::patches {
namespace {

// CPools::GetPed, GetVehicle and GetObject (0x54FF90, 0x54FFF0, 0x550050) take a script's handle with no bound: its index
// (handle >> 8, negative too) read the byte map and returned an object anywhere in memory when the byte there matched.
// Handles come in the host's world with the variables (the security check of 09.12): one past the pool is none.
using PoolGetFn = void*(__cdecl*)(int32_t);
PoolGetFn g_origGetPed = nullptr, g_origGetVehicle = nullptr, g_origGetObject = nullptr;
bool InPool(uintptr_t pool, int32_t handle) {
    auto* header = game::Ref<game::CPoolHeader*>(pool);
    return handle >= 0 && header && (handle >> 8) < header->size;
}
void* __cdecl HookGetPed(int32_t handle) { return InPool(game::addr::PedPool, handle) ? g_origGetPed(handle) : nullptr; }
void* __cdecl HookGetVehicle(int32_t handle) { return InPool(game::addr::VehiclePool, handle) ? g_origGetVehicle(handle) : nullptr; }
void* __cdecl HookGetObject(int32_t handle) { return InPool(game::addr::ObjectPool, handle) ? g_origGetObject(handle) : nullptr; }

// On x86-64 the function returns CVector by value (hidden output pointer in RCX): this in RDX, door in R8.
bool DoorAnimInMemory(void* group, int door) {
    // the door's animation as the function's own table has it (0x6E3E08): in LHS 0, LHS 1, bike front, out LHS 0, LHS 1,
    // jacked LHS, RHS
    static const int kAnims[7] = {0x167, 0x169, 0x16B, 0x175, 0x177, 0x17A, 0x17B};
    if (door < 0 || door > 6) return true;
    const float* memo = (const float*)((const uint8_t*)group + GAME_FIELD_OFFSET("CVehicleAnimGroup", "m_offsets", 0x40) + door * GAME_CLASS_SIZE("CVector", 12));  // the remembered one goes back at once
    if (memo[0] != 0.0f || memo[1] != 0.0f || memo[2] != 0.0f) return true;
    int anim = kAnims[door];
    int assocGroup = game::CallMethod<0x6E3B00, int>(group, anim);  // CVehicleAnimGroup::GetGroup
    const uint8_t* groups = game::Ref<uint8_t*>(0xB4EA34);         // CAnimManager::ms_aAnimAssocGroups
    const uint8_t* g = groups && assocGroup >= 0 ? groups + assocGroup * GAME_CLASS_SIZE("CAnimBlendAssocGroup", 0x14) : nullptr;
    const uint8_t* anims = g ? game::Field<uint8_t*>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_aAssociationArray", 0x04)) : nullptr;
    uint32_t count = g ? game::Field<uint32_t>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_numAssociations", 0x08)) : 0;
    uint32_t first = g ? game::Field<uint32_t>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_idOffset", 0x0C)) : 0;
    if (anims && (uint32_t)anim >= first && (uint32_t)anim - first < count &&
        game::Field<void*>(anims + ((uint32_t)anim - first) * GAME_CLASS_SIZE("CAnimBlendStaticAssociation", 0x14),
                           GAME_FIELD_OFFSET("CAnimBlendStaticAssociation", "m_pAnimBlendHierarchy", 0x10)))  // its hierarchy
        return true;
    static int told = 0;
    if (told++ < 5)
        LOGW("Door offset %d of a vehicle group asked with its animation %d (group %d) not in memory: none (the game would have crashed)",
             door, anim, assocGroup);
    return false;
}
#ifdef _WIN64
// Member function returning CVector by value on MSVC x64: this in RCX, hidden output pointer in RDX, door/offsetType
// in R8, and the output pointer returned in RAX. A free function returning CVector instead puts the hidden output
// pointer in RCX and the explicit arguments in RDX/R8, so match the real register layout explicitly.
using DoorOffsetsFn = game::CVector*(__fastcall*)(void*, game::CVector*, int);
DoorOffsetsFn g_origDoorOffsets = nullptr;
game::CVector* __fastcall HookDoorOffsets(void* group, game::CVector* out, int door) {
    if (!out) return nullptr;
    if (!DoorAnimInMemory(group, door)) {
        *out = game::CVector(0.0f, 0.0f, 0.0f);
        return out;
    }
    return g_origDoorOffsets(group, out, door);
}
#else
using DoorOffsetsFn = game::CVector*(__fastcall*)(void*, void*, game::CVector*, int);
DoorOffsetsFn g_origDoorOffsets = nullptr;
game::CVector* __fastcall HookDoorOffsets(void* group, void* edx, game::CVector* out, int door) {
    if (!DoorAnimInMemory(group, door)) {
        *out = game::CVector(0.0f, 0.0f, 0.0f);
        return out;
    }
    return g_origDoorOffsets(group, edx, out, door);
}
#endif

// CPools::SaveObjectPool (0x5D4940, REA) writes every object of a mission's kind (CObject::m_nObjectType 2 at +0x13C):
// the copies of the other games' objects (a prop in the other player's hand, its mission's things, a pool table's balls)
// and our emotes' props are such, as CREATE_OBJECT makes them. Loaded, they stood about the host's world with no script
// to take them away. While the pool is written they are of a temporary kind (3); nothing else in a save points at an
// object (CPools::Save writes the people, the objects and nothing of their tasks here).
using SaveObjectsFn = bool(__cdecl*)();
SaveObjectsFn g_origSaveObjects = nullptr;
bool __cdecl HookSaveObjects() {
    std::vector<std::pair<uint8_t*, uint8_t>> kept;
    const int createdBy = GAME_FIELD_OFFSET("CObject", "ObjectCreatedBy", 0x13C);
    for (void* p : game::script::MadeObjects())
        if (auto* o = (uint8_t*)p; o[createdBy] == 2) kept.push_back({o, o[createdBy]}), o[createdBy] = 3;
    bool ok = g_origSaveObjects();
    for (auto& [o, type] : kept) o[createdBy] = type;
    if (!kept.empty()) LOGI("A save: %d objects of ours (copies, props) left out of it", (int)kept.size());
    return ok;
}

// CPedIntelligence::ProcessAfterPreRender calls CBike::FixHandsToBars (0x6B7F90) for every ped on a bike, and the first
// rider it comes to with the bike's flags up (+0x7B4, +0x7B5) gets its hands put on the handlebars, the flags cleared
// for the other one. Which comes first is the order of CWorld::ms_listMovingEntityPtrs: with two players on one bike
// the one behind held the bars about every other ride, till a drive-by moved it in that list (30.11.2026). Online, a
// rider that is not the bike's driver is left out and the flags stay for the driver.
using FixHandsFn = void(__fastcall*)(game::CVehicle*, void*, game::CPed*);
FixHandsFn g_origFixHands = nullptr;
void __fastcall HookFixHandsToBars(game::CVehicle* bike, void* edx, game::CPed* rider) {
    if (Net().Online() && rider && bike->Driver() != rider) return;
    g_origFixHands(bike, edx, rider);
}

// Pools that the streets of two or more players outgrow, made bigger right after CPools::Initialise and not by the sizes it
// pushes: a limit adjuster leaves a pool of another size as it is (III.VC.SA.LimitAdjuster 2.x: "changed by another mod?").
// With our pushes it kept our 2000 entry info nodes while it let the procedural objects grow to 16384, and a player's game
// fell on the first node it did not get (CPhysical::Add 0x544BC8, 21.12 and 22.12). Such a mod hooks the pool's New: then
// the pool is its own, even at the game's size (2.0.0-2.0.4 grow it later, in arrays not from the game's heap). Its 1.x take
// T's operator new instead and keep the things in blocks of their own: with our size on such a pool every load fell on the
// first node past the blocks (CPtrListDoubleLink::AddItem 0x53368B, 23.12.2026).
#ifndef _WIN64
struct BiggerPool {
    uintptr_t pool, ctor, newFn, opNew;  // CPools::ms_p*Pool, CPool<T>::CPool(size, name), CPool<T>::New, T's operator new
    int was, now;
    const char* name;
};
constexpr BiggerPool kBiggerPools[] = {
    // the map takes nearly all of the 10150 for good and every vehicle and ped model in memory one more: a ped model loaded
    // with the pool full crashed the partner's game (05.11, CPedModelInfo::CreateHitColModelSkinned does not check it)
    {0xB744A4, 0x5507C0, 0x40FB80, 0x40FC30, 10150, 20000, "col models"},
    // one for each world sector a moving thing lies in, for the peds, cars and objects of every player: the phone's game
    // with the same 500 used them up (12.12)
    {0xB7448C, 0x550320, 0x536D10, 0x536DC0, 500, 2000, "entry info nodes"},
    // CPhysical::Add takes one of these with each entry info node, and the dummies (up to 2500) theirs from the same pool
    {0xB74488, 0x550250, 0x5522E0, 0x5523C0, 3200, 6000, "double link nodes"},
};
#endif
using PoolsInitFn = void(__cdecl*)();
PoolsInitFn g_origPoolsInit = nullptr;
void __cdecl HookPoolsInit() {
    g_origPoolsInit();
#ifndef _WIN64
    static const uint8_t kNativeNew[] = {0x8B, 0x51, 0x08, 0x56};  // CPool<T>::New: mov edx, [ecx+8]; push esi
    for (const BiggerPool& b : kBiggerPools) {
        auto* p = game::Ref<game::CPoolHeader*>(b.pool);
        static const uint8_t kMovEcx[] = {0x8B, 0x0D};  // operator new: mov ecx, [the pool]; jmp New
        bool native = mem::Check(b.newFn, kNativeNew, sizeof kNativeNew) && mem::Check(b.opNew, kMovEcx, sizeof kMovEcx) &&
                      mem::Check(b.opNew + 2, &b.pool, sizeof b.pool);
        if (!p || p->size != b.was || !native) {
            LOGW("Pool of %s left as it is: %d places%s", b.name, p ? p->size : 0,
                 p && p->size == b.was ? ", another mod has its New" : "");
            continue;
        }
        // The old arrays, half a megabyte, are left behind: freeing them brought down every load of a player's game in the
        // heap (0.3.6.1, 23.12.2026), spoiled by another mod or not theirs.
        reinterpret_cast<void(__thiscall*)(void*, int, const char*)>(b.ctor)(p, b.now, b.name);  // empty: nothing is made yet
        LOGI("Pool of %s: %d places", b.name, b.now);
    }
#endif
}

}  // namespace

#ifdef _WIN64
// sa_modern reads its display mode from GTA San Andreas User Files\sa.ini (WindowMode/Resolution), not from the
// legacy video-mode list. Keep SA:COOP's windowed/size configuration effective there so the window and its size are
// what coop.ini asks for (and both clients can stay windowed while one is unfocused).
void ApplyModernDisplayConfig(const std::wstring& userDir) {
    auto& cfg = Cfg();
    if (!cfg.windowed || userDir.empty()) return;
    std::wstring dir = userDir;
    if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    std::wstring path = dir + L"GTA San Andreas User Files\\sa.ini";
    std::vector<uint8_t> bytes;
    std::string text;
    bool exists = FileExists(path) && ReadFileBytes(path, bytes);
    if (exists) text.assign(bytes.begin(), bytes.end());
    auto setKey = [&](const std::string& key, const std::string& val) {
        size_t sec = text.find("[Display]");
        if (sec == std::string::npos) {
            if (!text.empty() && text.back() != '\n') text += "\n";
            text += "[Display]\n" + key + "=" + val + "\n";
            return;
        }
        size_t cur = text.find('\n', sec);
        cur = cur == std::string::npos ? text.size() : cur + 1;
        while (cur < text.size()) {
            size_t end = text.find('\n', cur);
            size_t len = (end == std::string::npos ? text.size() : end) - cur;
            std::string line = text.substr(cur, len);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line[0] == '[') break;
            if (line.rfind(key + "=", 0) == 0) {
                std::string nl = key + "=" + val;
                if (len && text[cur + len - 1] == '\r') nl += "\r";
                text.replace(cur, len, nl);
                return;
            }
            if (end == std::string::npos) { cur = text.size(); break; }
            cur = end + 1;
        }
        if (text.empty() || text.back() != '\n') text += "\n";
        text.insert(cur, key + "=" + val + "\n");
    };
    // sa_modern only accepts resolutions its display lists; the legacy windowed hook sizes the window/device to
    // cfg.width x cfg.height afterwards, so only the window mode belongs in sa.ini.
    setKey("WindowMode", "windowed");
    if (!WriteFileBytes(path, text.data(), text.size()))
        LOGW("Windowed mode: could not update %s", WideToUtf8(path).c_str());
    else
        LOGI("Windowed mode: sa.ini WindowMode set to windowed (window %dx%d handled by the windowed hook)", cfg.width, cfg.height);
}
#endif

bool GameMouseEnabled() { return !ui::In().MouseCaptured(); }

void ApplyWindowPlacement() {
    if (!Cfg().windowed || g_winW <= 0) return;
    HWND hwnd = (HWND)game::GameWindow();
    if (!hwnd) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    if (Cfg().verboseLog) {
        static int dumps = 0;
        if (dumps++ < 12) {
            RECT wr;
            GetWindowRect(hwnd, &wr);
            LOGD("window: rect %ld,%ld %ldx%ld client %ldx%ld style %08lX RsGlobal %dx%d fullScreen %d",
                 wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top, rc.right, rc.bottom, style,
                 game::ScreenWidth(), game::ScreenHeight(), game::Field<int32_t>(game::RsGlobalPs(), GAME_FIELD_OFFSET("psGlobalType", "fullScreen", 0x08)));
        }
    }
    if (Cfg().windowedStrict) {
        RwVideoMode cur{};
        int idx = game::Call<0x7F2D20, int>();  // RwEngineGetCurrentVideoMode
        game::Call<0x7F2CF0, void*>(&cur, idx);
        if (cur.flags & rwVIDEOMODEEXCLUSIVE) {
            LOGE("windowed_strict: the game switched to an exclusive (fullscreen) mode, quitting");
            TerminateProcess(GetCurrentProcess(), 3);
        }
    }
    if (rc.right == g_winW && rc.bottom == g_winH && (style & WS_CAPTION) == (WindowStyle() & WS_CAPTION)) return;
    static int attempts = 0;
    if (++attempts > 5) return;  // something keeps resizing the window: stop fighting it
    LOGI("Window placement: client %ldx%ld style %08lX -> %dx%d", rc.right, rc.bottom, style, g_winW, g_winH);
    AdjustWindow(hwnd, g_winW, g_winH);
}

#ifdef _WIN64
bool __cdecl HookNotCoopGame() { return false; }
bool __cdecl HookPlayerAllowed(game::CPlayerPed*, game::CVector, float) { return true; }
uint8_t __cdecl HookNotTwoPlayerControls(game::CPlayerPed*) { return 0; }
using NotCoopFn = bool(__cdecl*)();
using AllowedFn = bool(__cdecl*)(game::CPlayerPed*, game::CVector, float);
using TwoPlayerControlsFn = uint8_t(__cdecl*)(game::CPlayerPed*);
NotCoopFn g_origNotCoopGame = nullptr;
AllowedFn g_origPlayerAllowed = nullptr;
TwoPlayerControlsFn g_origNotTwoPlayerControls = nullptr;
#endif

void Apply() {
    auto& cfg = Cfg();
#ifndef _WIN64
    static const uint8_t retFalse[] = {0x33, 0xC0, 0xC3};  // xor eax,eax; ret (legacy byte patch)
#endif

#ifdef _WIN64
    // Native 2-player (split screen) mode must never activate: our remote player is a CPlayerPed registered in
    // CWorld::Players[1] only while it is processed. The three legacy byte patches become entry hooks in the
    // named x86-64 functions; the detours ignore their arguments and return the same constants.
    mem::HookFn(0x441390, &HookNotCoopGame, &g_origNotCoopGame, "CGameLogic::IsCoopGameGoingOn");
    mem::HookFn(0x441E10, &HookPlayerAllowed, &g_origPlayerAllowed, "CGameLogic::IsPlayerAllowedToGoInThisDirection");
    mem::HookFn(0x442020, &HookNotTwoPlayerControls, &g_origNotTwoPlayerControls, "CGameLogic::IsPlayerUse2PlayerControls");
#else
    // Native 2-player (split screen) mode must never activate: our remote player is a CPlayerPed
    // registered in CWorld::Players[1] only while it is processed. CGameLogic::IsCoopGameGoingOn -> false
    mem::Write(0x441390, retFalse, sizeof(retFalse));
    // The split screen's leash, CGameLogic::IsPlayerAllowedToGoInThisDirection, held that registered copy 20 m from our
    // player: walking, swimming or driving away it stood still and slid after its owner, and a jump away (25 m) never
    // started, so a climb up a wall showed as a glide. Always allowed.
    static const uint8_t retTrue[] = {0xB0, 0x01, 0xC3};  // mov al,1; ret
    mem::Write(0x441E10, retTrue, sizeof(retTrue));
    // CGameLogic::IsPlayerUse2PlayerControls looks at both CWorld::Players itself, so the copy, processed in its slot,
    // aimed by the split screen's rules: crouched, the stick was turned by the camera onto the copy's own axes, a roll
    // to the side came out as a crouched step whenever the copy faced a few degrees off its owner's camera, and its aim
    // heading was set from the stick every frame, still or not (the copy shook while crouched and aiming). Never.
    mem::Write(0x442020, retFalse, sizeof(retFalse));
#endif

    if (cfg.multiInstance) {
#ifndef _WIN64
        mem::Write(0x7468E0, retFalse, sizeof(retFalse));  // IsAlreadyRunning -> false
#else
        // sa_modern's isAlreadyRunning uses AppClassName as the event/window class name. Give each instance its own
        // name so a second copy starts beside the first (the legacy byte patch at 0x7468E0 has no x64 equivalent).
        static char uniqueClass[96];
        snprintf(uniqueClass, sizeof uniqueClass, "Grand theft auto San Andreas %lu", (unsigned long)GetCurrentProcessId());
        auto* appClassName = reinterpret_cast<char**>(game::binding::Symbol("AppClassName"));
        if (appClassName && *appClassName) {
            *appClassName = uniqueClass;
            LOGI("Multi-instance: AppClassName is \"%s\"", uniqueClass);
        } else {
            LOGW("Multi-instance: AppClassName symbol not available");
        }
#endif
        IsolateInstance();
    }

#ifdef _WIN64
    // CPad::UpdatePads shares its body with FixPadsAfterSave (ICF folded), so calls cannot be told apart by
    // target; hooking the folded entry keeps the same UpdatePads prelude for every call.
    {
        uintptr_t updatePads = game::binding::Symbol("?UpdatePads@CPad@@SAXXZ");
        if (updatePads) mem::Hook(updatePads, (void*)&HookUpdatePads, (void**)&g_origUpdatePads, "CPad::UpdatePads");
        else LOGW("CPad::UpdatePads is missing from this build");
    }
#else
    mem::RedirectCallFn(0x53BEE6, &HookUpdatePads, &g_origUpdatePads);  // CGame::Process -> CPad::UpdatePads
#endif

    // CdStreamInit opens the IMG archives past Windows' file cache (FILE_FLAG_NO_BUFFERING when the disk's sector is 2 KB
    // or less). A player's clothes are built from pieces read one by one and let go at once (CClothesBuilder: up to 10
    // models and 18 textures of player.img), and the other player's copy is built again at each look it sends and at
    // each spawn: every time from the disk, a second or two on a hard disk. Through the cache they come from memory.
#ifdef _WIN64
    LOGI("Stream cache: sa_modern opens its images through the cache (no FILE_FLAG_NO_BUFFERING to patch)");
#else
    static const uint8_t kNoBuffering[] = {0xB8, 0x00, 0x00, 0x00, 0x20};  // mov eax, FILE_FLAG_NO_BUFFERING
    if (!cfg.streamCache) {
        LOGI("Stream cache off (coop.ini): the game reads its files as it does");
    } else if (mem::Check(0x406BC8, kNoBuffering, sizeof kNoBuffering)) {
        static const uint8_t kBuffered[] = {0xB8, 0x00, 0x00, 0x00, 0x00};
        mem::Write(0x406BC8, kBuffered, sizeof kBuffered);
    } else {
        LOGW("Stream cache patch skipped: unexpected bytes at 0x406BC8 (another mod has it)");
    }
#endif
    // Bigger pools, checked when they are made (HookPoolsInit). A hook of the call, not of the function: a limit adjuster
    // hooks CPools::Initialise itself, and the order of the two would depend on which plugin loads first.
#ifdef _WIN64
    mem::RedirectCallIn("?Init1@CGame@@SA_NPEBD@Z", "?Initialise@CPools@@SAXXZ", 0, &HookPoolsInit, &g_origPoolsInit,
                        "CGame::Init1 -> CPools::Initialise");
#else
    mem::RedirectCallFn(0x5BF85B, &HookPoolsInit, &g_origPoolsInit);  // CGame::Init1 -> CPools::Initialise
#endif
#ifdef _WIN64
    LOGI("CdStreamSync wait fix: sa_modern's CdStreamSync holds the stream lock; the legacy wait patch is not needed");
#else
    // HOODLUM's exe moved CdStreamSync out (0x406460: jmp 0x156CD80), the compact exe keeps it in place with the same
    // bytes; a player with the compact one hung there for good, the fix having been skipped (#177, 06.12)
    static const uint8_t kSyncMoved[] = {0xE9, 0x1B, 0x69, 0x16, 0x01};
    static const uint8_t kSyncHead[] = {0x8B, 0x44, 0x24, 0x04, 0x8B, 0x0D, 0xFC, 0x3F, 0x8E, 0x00, 0x8D, 0x04, 0x40, 0xC1, 0xE0, 0x04,
                                        0x56, 0x8D, 0x34, 0x01, 0xA1, 0xE4, 0x3F, 0x8E, 0x00, 0x85, 0xC0, 0x74, 0x20, 0x8B, 0x46, 0x04,
                                        0x85, 0xC0, 0x74, 0x10, 0xC6, 0x46, 0x0D, 0x01, 0x8B, 0x56, 0x14, 0x6A, 0xFF, 0x52};
    static const uint8_t kSyncWait[] = {0xFF, 0x15, 0x88, 0x80, 0x85, 0x00};  // call [__imp_WaitForSingleObject]
    uintptr_t syncWait = 0;
    if (mem::Check(0x406460, kSyncMoved, sizeof kSyncMoved)) syncWait = 0x156CDAE;
    else if (mem::Check(0x406460, kSyncHead, sizeof kSyncHead)) syncWait = 0x406460 + sizeof kSyncHead;
    if (syncWait && mem::Check(syncWait, kSyncWait, sizeof kSyncWait)) {
        uint8_t call[6] = {0xE8, 0, 0, 0, 0, 0x90};
        int32_t rel = (int32_t)((uintptr_t)&CoopCdSyncWaitStub - (syncWait + 5));
        memcpy(call + 1, &rel, 4);
        mem::Write(syncWait, call, sizeof call);
    } else {
        LOGW("CdStreamSync wait fix skipped: unexpected bytes at 0x406460 (another exe or mod)");
    }
#endif
    if (cfg.runInBackground) {
#ifdef _WIN64
        mem::RedirectCallIn("WinMain", "?RsEventHandler@@YA?AW4RsEventStatus@@W4RsEvent@@PEAX@Z", 7, &HookIdleEvent,
                            &g_origIdleEvent, "WinMain -> RsEventHandler(rsIDLE)");
#else
        // WinMain: "if (!ForegroundApp) { Sleep(100); continue; }" -> never sleep
        if (*(uint8_t*)0x748A8D == 0x0F && *(uint8_t*)0x748A8E == 0x84) mem::Nop(0x748A8D, 6);
        else LOGW("Background patch skipped: unexpected bytes at 0x748A8D (another mod?)");
        mem::RedirectCall(0x4D9875, (void*)&AudioIsForegroundApp, nullptr);  // CAEAudioHardware::Service
        mem::RedirectCall(0x4F15E1, (void*)&AudioIsForegroundApp, nullptr);  // CAEStreamThread::MainLoop
        mem::RedirectCallFn(0x748D9B, &HookIdleEvent, &g_origIdleEvent);    // WinMain -> RsEventHandler(rsIDLE)
#endif
    }
    // CMenuManager::CentreMousePointer by its calls (Initialise, ProcessPCMenuOptions), and SetVideoMode below too: Fusion Fix
    // looks for both functions by their first bytes at its start and reads address 0 when they are changed (#222)
#ifdef _WIN64
    // CentreMousePointer's ProcessPCMenuOptions call is inlined in sa_modern; hook its entry for all callers.
    {
        uintptr_t centre = game::binding::Symbol("?CentreMousePointer@CMenuManager@@QEAAXXZ");
        if (centre) mem::HookResolvedFnShift<&HookCentreMousePointer>(centre, &g_origCentreMouse, "CMenuManager::CentreMousePointer");
        else LOGW("CMenuManager::CentreMousePointer is missing from this build");
    }
    mem::RedirectCallIn("?Idle@@YAXPEAX@Z", "?RsMouseSetPos@@YAXPEAURwV2d@@@Z", 0, &HookIdleMouseSetPos,
                        &g_origIdleMouseSetPos, "Idle -> RsMouseSetPos");
#else
    for (uintptr_t at : {0x574519, 0x57D0A0}) mem::RedirectCallFn(at, &HookCentreMousePointer, &g_origCentreMouse);
    mem::RedirectCallFn(0x53E9F1, &HookIdleMouseSetPos, &g_origIdleMouseSetPos);  // Idle -> RsMouseSetPos
#endif
    mem::HookFnShift<&HookUpdateMouse>(0x53F3C0, &g_origUpdateMouse, "CPad::UpdateMouse");
    mem::HookFn(0x561AF0, &HookStartUserPause, &g_origStartUserPause, "CTimer::StartUserPause");
    mem::HookFn(0x4600F0, &HookTriggerReplay, &g_origTriggerReplay, "CReplay::TriggerPlayback");
#ifdef _WIN64
    mem::RedirectCallInShift<&HookMenuStopRadio>("?SwitchMenuOnAndOff@CMenuManager@@QEAAXXZ",
                                                 "?StopRadio@CAudioEngine@@QEAAXPEAUtVehicleAudioSettings@@E@Z", 0,
                                                 &g_origMenuStopRadio, "SwitchMenuOnAndOff -> StopRadio");
    mem::RedirectCallInShift<&HookMenuStopRadio>("?SwitchToNewScreen@CMenuManager@@QEAAXC@Z",
                                                 "?StopRadio@CAudioEngine@@QEAAXPEAUtVehicleAudioSettings@@E@Z", 0,
                                                 &g_origMenuStopRadio, "SwitchToNewScreen -> StopRadio");
    mem::RedirectCallInShift<&HookCheckForStationRetune>("?Service@CAERadioTrackManager@@QEAAXH@Z",
                                                          "?CheckForStationRetune@CAERadioTrackManager@@AEAAXXZ", 0,
                                                          &g_origRetune, "RadioTrackManager::Service -> CheckForStationRetune");
    mem::HookFn(0x746190, &HookSelectDevice, &g_origSelectDevice, "psSelectDevice");
    mem::RedirectCallIn("?RsRwInitialize@@YAHPEAX@Z", "RwEngineStart", 0, &HookEngineStart, &g_origEngineStart,
                        "RsRwInitialize -> RwEngineStart");
#else
    mem::RedirectCallFn(0x576C55, &HookMenuStopRadio, &g_origMenuStopRadio);  // CMenuManager::CheckForMenuClosing
    mem::RedirectCallFn(0x5737A5, &HookMenuStopRadio, &g_origMenuStopRadio);  // CMenuManager::SwitchToNewScreen
    mem::RedirectCallFn(0x4EB9F4, &HookCheckForStationRetune, &g_origRetune);   // CAERadioTrackManager::Service
    mem::HookFn(0x746190, &HookSelectDevice, &g_origSelectDevice, "psSelectDevice");
    mem::RedirectCallFn(0x619D2E, &HookEngineStart, &g_origEngineStart);  // RsRwInitialize -> RwEngineStart
#endif
    mem::HookFn(0x710310, &HookStencilForObject, &g_origStencilForObject, "CStencilShadows::RenderForObject");
    mem::HookFn(0x431F80, &HookCreateCarForScript, &g_origCreateCarForScript, "CCarCtrl::CreateCarForScript");
    mem::HookFn(0x486B00, &HookClearSpace, &g_origClearSpace, "CTheScripts::ClearSpaceForMissionEntity");
    InstallMusicBuffer();
#ifndef _WIN64
    if (!memcmp((void*)0x4F145C, "\x8B\xC8\x8B\x44\x24\x1C\x33\xD2\xF7\xF1", 10)) {  // CAEStreamThread::Service
        mem::Jump(0x4F145C, (void*)&StreamCursorStub);
        mem::Nop(0x4F1461, 5);
    } else {
        LOGW("Stream cursor guard skipped: unexpected bytes at 0x4F145C (another mod?)");
    }
    // CPickups::Load drops the object of a pickup in use and leaves an unused one's as the save has it: a pointer of the
    // game that saved it, which REMOVE_PICKUP on that place would delete. The unused ones' are dropped too (#218, 19.12)
    if (!memcmp((void*)0x5D35B8, "\x84\xC0\x74\x13\x83\x3E\x00", 7)) mem::Nop(0x5D35BA, 2);
    else LOGW("Unused pickups keep their objects after a load: unexpected bytes at 0x5D35B8 (another mod?)");
#endif
    InstallGrabScreenFix();
#ifndef _WIN64
    mem::RedirectCallFn(0x5A8235, &HookRequestMotionGroupAnims, &g_origMotionAnims);  // CClothes::ConstructPedModel
#endif
    mem::HookFn(0x5A81E0, &HookConstructPedModel, &g_origConstructPedModel, "CClothes::ConstructPedModel");
    mem::HookFn(0x5A5F70, &HookTxdTexture, &g_origTxdTexture, "GetTextureFromTxdAndLoadNextTxd");
    mem::HookFn(0x5A4220, &HookRequestTxd, &g_origRequestTxd, "CClothesBuilder::RequestTxd");
    g_origObjectDelete = (ObjectDeleteFn)mem::SwapVTableKey(0x866F60, 0, (void*)&HookObjectDelete, "CObject");  // CObject's vtable
    mem::HookFn(0x615DC0, &HookManageObject, &g_origManageObject, "CPopulation::ManageObject");
    mem::HookFn(0x5A1910, &HookDeleteAllMissionObjects, &g_origDeleteMissionObjects, "CObject::DeleteAllMissionObjects");
    mem::HookFnShift<&HookForAllFrames>(0x4CF190, &g_origForAllFrames, "CAnimBlendClumpData::ForAllFrames");
    mem::HookFnShift<&HookBrainStart>(0x46B270, &g_origBrainStart, "CScriptsForBrains::StartNewStreamedScriptBrain");
    mem::HookFnShift<&HookAddUpgrade>(0x6DFA20, &g_origAddUpgrade, "CVehicle::AddUpgrade");
#ifdef _WIN64
    mem::HookFn(0x6E3D10, &HookDoorOffsets, &g_origDoorOffsets, "CVehicleAnimGroup::ComputeAnimDoorOffsets");
#else
    mem::HookFnShift<&HookDoorOffsets>(0x6E3D10, &g_origDoorOffsets, "CVehicleAnimGroup::ComputeAnimDoorOffsets");
#endif
#ifdef _WIN64
    LOGI("Script array-bounds guard skipped: CRunningScript::ReadArrayInformation is inlined in sa_modern");
#else
    mem::HookFn(0x463CF0, (ReadArrayFn)(void*)&CoopReadArrayStub, &g_origReadArray, "CRunningScript::ReadArrayInformation");
#endif
#ifndef _WIN64
    mem::HookFn(0x54FF90, &HookGetPed, &g_origGetPed, "CPools::GetPed");
    mem::HookFn(0x54FFF0, &HookGetVehicle, &g_origGetVehicle, "CPools::GetVehicle");
    mem::HookFn(0x550050, &HookGetObject, &g_origGetObject, "CPools::GetObject");
#endif
    mem::HookFn(0x5D4940, &HookSaveObjects, &g_origSaveObjects, "CPools::SaveObjectPool");
    mem::HookFnShift<&HookFixHandsToBars>(0x6B7F90, &g_origFixHands, "CBike::FixHandsToBars");
    // through the tasks' tables, as the task manager calls them: scripts and SetPedInCarDirect call them straight with a car
    g_origSetInDriver = (CarStepFn)mem::SwapVTableKey(0x86EE28, 7, (void*)&HookSetInDriver, "CTaskSimpleCarSetPedInAsDriver");
    g_origSetInPassenger = (CarStepFn)mem::SwapVTableKey(0x86EE04, 7, (void*)&HookSetInPassenger, "CTaskSimpleCarSetPedInAsPassenger");
    g_origSetOut = (CarStepFn)mem::SwapVTableKey(0x86EEB8, 7, (void*)&HookSetOut, "CTaskSimpleCarSetPedOut");
    if (cfg.windowed) {
        InstallWindowedMode();
#ifndef _WIN64
        for (uintptr_t at : {0x574509, 0x57D096, 0x57D16E, 0x57D2B2}) mem::RedirectCallFn(at, &HookSetVideoMode, &g_origSetVideoMode);
#endif
    }


    std::wstring userDir = Utf8ToWide(cfg.userDir);
    if (!userDir.empty()) {
        if (userDir.size() > 1 && userDir[1] != L':' && userDir[0] != L'\\') userDir = cfg.coopDir + userDir;
        SetUserDir(userDir);
    }
#ifdef _WIN64
    ApplyModernDisplayConfig(userDir);
#endif
}

}  // namespace coop::patches
