#include "shared/lib/core/Core.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#include "app/crash-handler/CrashHandler.h"
#include "app/patches/Patches.h"
#include "common/config/coop-ini/DefaultIni.h"
#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/session/Flow.h"
#include "features/steam-join/SteamJoin.h"
#include "features/anims/Emotes.h"
#include "features/story/contest/Contest.h"
#include "features/story/missions/Missions.h"
#include "features/lobby/Lobby.h"
#include "features/teleport/Teleport.h"
#include "pages/anims-menu/AnimsMenu.h"
#include "pages/connect-menu/ConnectMenu.h"
#include "pages/players-menu/PlayersMenu.h"
#include "pages/skins-menu/SkinsMenu.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/GameTarget.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"
#include "widgets/overlay/Overlay.h"

namespace coop::core {

namespace {
std::vector<Module*>& Modules() {
    static std::vector<Module*> m;
    return m;
}


using VoidFn = void(__cdecl*)();
using MenuProcessFn = void(__fastcall*)(void* self, void* edx);
VoidFn g_origGameProcess = nullptr;
MenuProcessFn g_origMenuProcess = nullptr;
VoidFn g_origDebugTextIngame = nullptr;
VoidFn g_origDebugTextMenu = nullptr;
VoidFn g_origShutDownForRestart = nullptr;
VoidFn g_origInitWhenRestarting = nullptr;
bool g_restarting = false;  // between CGame::ShutDownForRestart and InitialiseWhenRestarting
int g_initDepth = 0;        // inside CGame::InitialiseWhenRestarting

uint32_t g_lastCommonFrame = 0xFFFFFFFF;
bool g_pendingAutoConnect = false;
bool g_gameStarted = false;
uint32_t g_frameNo = 0;

// ----- save file redirection -----
std::string g_redirectPath;  // ANSI path; when set, slot kRedirectSlot maps to this file
using GenFilenameFn = void(__fastcall*)(void*, void*, int, char*);
GenFilenameFn g_origGenerateGameFilename = nullptr;

void __fastcall HookGenerateGameFilename(void* self, void* edx, int slot, char* out) {
    if (slot == flow::kRedirectSlot && !g_redirectPath.empty()) {
        strncpy(out, g_redirectPath.c_str(), 259);
        out[259] = 0;
        return;
    }
    g_origGenerateGameFilename(self, edx, slot, out);
}

void CommonFrame();

// A frame of over half a second, or over 0.7 s from the last one (the 1-2 s lags players report), goes into the log
// with where its time went: our modules before or after the game's own process, the game's process (its streaming,
// its scripts), or neither (drawing, a world load)
uint64_t g_lastFrameMs = 0;  // when the last frame (or the menu's) began

// The frames' time over half a minute online, in the log: a host's frame rate halved while a partner played and came back
// during a story mission (chat of 07.12), and the log said nothing of where the time went. Our modules by name, our
// drawing, the game's own process (its scripts, streaming and world, with our hooks in it) and the rest (the game's
// drawing, other plugins, the wait for the screen).
struct FrameTime {
    uint64_t since = 0;
    uint32_t frames = 0;
    double gap = 0, ours = 0, game = 0, draw = 0;  // ms
    std::vector<double> modules;                   // ms, in Modules() order
} g_frameTime;

void RunModules(bool pre, const char*& slowest, uint64_t& slowestMs) {
    std::vector<double>& spent = g_frameTime.modules;
    if (spent.size() != Modules().size()) spent.assign(Modules().size(), 0.0);
    size_t i = 0;
    for (auto* m : Modules()) {
        double a = NowSeconds();
        if (pre) m->OnPreProcess();
        else m->OnPostProcess();
        double d = (NowSeconds() - a) * 1000.0;
        spent[i++] += d;
        if (d > (double)slowestMs) slowestMs = (uint64_t)d, slowest = m->Name();
    }
}

void NoteFrameTime(double gap, double ours, double game) {
    FrameTime& f = g_frameTime;
    uint64_t now = NowMs();
    if (!Net().Online() || gap <= 0.0 || gap > 1000.0) {  // offline, or a pause, a load: not a frame's time
        if (!Net().Online()) f.since = 0;
        return;
    }
    if (!f.since) {
        std::vector<double> keep = std::move(f.modules);
        f = {}, f.since = now, f.modules = std::move(keep);
        std::fill(f.modules.begin(), f.modules.end(), 0.0);
        return;
    }
    ++f.frames, f.gap += gap, f.ours += ours, f.game += game;
    if (now - f.since < 30000) return;
    std::string top;
    std::vector<size_t> order(f.modules.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return f.modules[a] > f.modules[b]; });
    for (size_t i = 0; i < order.size() && i < 3; ++i)
        top += Format("%s%s %.2f", i ? ", " : "", Modules()[order[i]]->Name(), f.modules[order[i]] / f.frames);
    double n = f.frames;
    LOGI("Frames over %.0f s: %.0f fps, %.1f ms each: ours %.2f (%s) and %.2f drawing, the game's process %.2f, the rest %.2f; "
         "%u other players%s",
         (now - f.since) / 1000.0, n * 1000.0 / f.gap, f.gap / n, f.ours / n, top.c_str(), f.draw / n, f.game / n,
         std::max(0.0, (f.gap - f.ours - f.draw - f.game) / n), (unsigned)Net().Peers().size(), IsOnMission() ? ", a mission on" : "");
    f.since = 0;
}

void __cdecl HookGameProcess() {
    ++g_frameNo;
    static double lastStart = 0.0;
    double s0 = NowSeconds(), frameGap = lastStart > 0.0 ? (s0 - lastStart) * 1000.0 : 0.0;
    lastStart = s0;
    uint64_t t0 = NowMs(), gap = g_lastFrameMs ? t0 - g_lastFrameMs : 0;
    g_lastFrameMs = t0;
    const char* slowest = "-";
    uint64_t slowestMs = 0;
    CommonFrame();
    RunModules(true, slowest, slowestMs);
    uint64_t t1 = NowMs();
    double s1 = NowSeconds();
    g_origGameProcess();
    double s2 = NowSeconds();
    uint64_t t2 = NowMs();
    // The frame a new game's player is made in (MAIN's CREATE_PLAYER): the game starts for the modules next frame
    // (OnGameStarted, G_RESYNC), and what they announced in this one was forgotten here and made twice there.
    if (g_gameStarted || !IsPlayerReady()) RunModules(false, slowest, slowestMs);
    uint64_t t3 = NowMs();
    if (IsPlayerReady()) NoteFrameTime(frameGap, (s1 - s0 + NowSeconds() - s2) * 1000.0, (s2 - s1) * 1000.0);
    if (IsPlayerReady() && (t3 - t0 > 500 || gap > 700))
        LOGW("Long frame: %u ms from the last one, %u ms its process: ours %u before the game's and %u after (slowest %s %u), "
             "the game's %u",
             (unsigned)gap, (unsigned)(t3 - t0), (unsigned)(t1 - t0), (unsigned)(t3 - t2), slowest, (unsigned)slowestMs,
             (unsigned)(t2 - t1));
}

void __fastcall HookMenuProcess(void* self, void* edx) {
    g_origMenuProcess(self, edx);
    g_lastFrameMs = NowMs();  // a pause in the menu is no lag
    // FrontendIdle: CGame::Process is not running
    if (game::GameState() != game::GAME_STATE_IDLE) {
        ++g_frameNo;
        CommonFrame();
    }
}

std::string g_screenshotPath, g_screenshotOverlayPath;
int g_screenshotScale = 2;
uint64_t g_screenshotAt = 0;
bool g_interfaceHidden = false;  // F7

void RenderOverlay() {
    auto& g = ui::Gfx();
    if (!g_screenshotPath.empty() && NowMs() >= g_screenshotAt) {  // before our overlay is drawn
        if (!g.SaveFrame(g_screenshotPath, g_screenshotScale)) LOGW("Screenshot %s failed", g_screenshotPath.c_str());
        g_screenshotPath.clear();
    }
    if (!g.Begin()) return;
    // a recording takes the game's picture alone: the modules still run (the cutscene partner is placed from here)
    bool clean = Cfg().cleanScreen;
    g.SetHidden(clean || g_interfaceHidden);
    ui::In().UpdateMouse(g.Width(), g.Height());
    if (IsPlayerReady()) {
        double a = NowSeconds();
        for (auto* m : Modules()) m->OnRender();
        g_frameTime.draw += (NowSeconds() - a) * 1000.0;
    }
    g.SetHidden(clean || (g_interfaceHidden && !ui::TheChat().IsOpen()));  // typed into after T: seen
    ui::TheChat().Render();
    g.SetHidden(clean || g_interfaceHidden);
    ui::RenderOverlay();  // after the chat: the contest's board on top hides the ends of its longest lines
    g.SetHidden(clean);   // the windows a key opens are drawn under F7 too
    ui::RenderPlayersMenu();
    ui::RenderAnimsMenu();
    ui::RenderSkinsMenu();
    ui::RenderConnectMenu();
    g.End();
#ifdef COOP_TESTBOT
    TestBotOnOverlay();
#endif
    ui::In().EndFrame();
    if (!g_screenshotOverlayPath.empty() && NowMs() >= g_screenshotAt) {  // with our overlay
        if (!g.SaveFrame(g_screenshotOverlayPath, g_screenshotScale)) LOGW("Screenshot %s failed", g_screenshotOverlayPath.c_str());
        g_screenshotOverlayPath.clear();
    }
}

bool g_overlayDrawn = false;  // by the game's own last 2D call this frame (DrawOverlayIfMissed clears it)

void __cdecl HookDebugTextIngame() {
    if (g_origDebugTextIngame) g_origDebugTextIngame();
    RenderOverlay();
    g_overlayDrawn = true;
}

void __cdecl HookDebugTextMenu() {
    if (g_origDebugTextMenu) g_origDebugTextMenu();
    RenderOverlay();
    g_overlayDrawn = true;
}

// The overlay is drawn from the game's last 2D call (Idle -> CDebug::DebugDisplayTextBuffer). A plugin that took that
// call without passing it on left a player with no chat, no F9 window and no invite code to give: then it is drawn
// right before the frame's camera update ends. (Drawn at IDirect3DDevice9::Present it ran outside any RenderWare
// camera and crashed the game on its loading screens, issue #46.)
using CameraEndUpdateFn = void*(__cdecl*)(void*);
CameraEndUpdateFn g_origEndUpdateIngame = nullptr, g_origEndUpdateMenu = nullptr;

void DrawOverlayIfMissed() {
    static bool said = false;
    if (!g_overlayDrawn) {
        if (!said) {
            said = true;
            LOGW("The overlay's draw call is not reached (another plugin took it): drawn as the frame ends instead");
        }
        RenderOverlay();
    }
    g_overlayDrawn = false;
}

void* __cdecl HookEndUpdateIngame(void* camera) {
    DrawOverlayIfMissed();
    return g_origEndUpdateIngame(camera);
}

void* __cdecl HookEndUpdateMenu(void* camera) {
    DrawOverlayIfMissed();
    return g_origEndUpdateMenu(camera);
}

void __cdecl HookShutDownForRestart() {
    LOGI("CGame::ShutDownForRestart");
    // A load or a new game while a cutscene is loaded (a partner's rejoin during the host's first mission, 10.11): the game
    // clears the players (CPlayerInfo::Clear) before the world, and CWorld::ClearForRestart then deletes the cutscene's
    // data, whose CCamera::RestoreWithJumpCut gave the camera back to the player just cleared (a null ped, 0x571B73). The
    // cutscene goes first, as a script's CLEAR_CUTSCENE ends it, while the player is still there.
    if (game::Ref<int32_t>(0xB5F84C) != 0 && game::FindPlayerPed(0)) {  // CCutsceneMgr::ms_cutsceneLoadStatus
        LOGI("A cutscene is loaded: its data goes before the restart");
        game::Call<0x4D5ED0>();  // CCutsceneMgr::DeleteCutsceneData
    }
    if (g_gameStarted) {
        g_gameStarted = false;
        for (auto* m : Modules()) m->OnGameShutdown();
        flow::OnGameShutdown();
    }
    // A load that fails restarts from inside InitialiseWhenRestarting (0x53C758) and runs the new game's scripts there
    // at once: holding them would leave the game without a player for good
    g_restarting = g_initDepth == 0;
    g_origShutDownForRestart();
}

// The game closes (WinMain after its loop: CGame::Shutdown done, then RwTerminate): what the mod made of RenderWare goes
// now, while the engine and its plugins are up. A skinned clump left to RwEngineStop is destroyed when the clump plugin
// closes, after the skin plugin freed its free list (_rwFreeListFreeReal on a null list, 0x801D58): the host's game
// crashed so on closing twice on 13.11, with own skins loaded, whose model info CModelInfo::ShutDown never sees.
// The game closes, its world still up (WinMain's call of CGame::Shutdown). The partner's profile goes to the server as
// it is now (the last one sent was up to 30 s old), and the connection ends as a leave: the others saw this player's
// copy stand for 15-20 s, till the timeout. The host's server is asked to stop (flow::OnGameExit).
void LeaveOnExit() {
    static bool done = false;
    if (std::exchange(done, true)) return;
    lobbyhost::Leave();
    if (Net().Online()) {
        if (IsPlayerReady()) SaveProfileNow();
        Net().Close();
    }
    flow::OnGameExit();
}

using GameShutdownFn = bool(__cdecl*)();
GameShutdownFn g_origGameShutdown = nullptr;
bool __cdecl HookGameShutdown() {
    LeaveOnExit();
    return g_origGameShutdown();
}

// MixSets' SkipShutdown takes WinMain's calls of CGame::Shutdown, of the audio's shutdown and of RwTerminate out (0x748E6B,
// 0x748E75, 0x748E82): with it the hook above never ran, a partner closing its game "lost connection" at the host's and
// the host's server was left to be killed (the bots' run of 18.11, MixSets in the game). A game closed from the menu's
// screen has no CGame::Shutdown either. The game's last event comes in both (WinMain -> RsEventHandler(rsTERMINATE)).
using EventFn = int(__cdecl*)(int, void*);
EventFn g_origTerminateEvent = nullptr;
int __cdecl HookTerminateEvent(int ev, void* param) {
    LeaveOnExit();
    return g_origTerminateEvent(ev, param);
}

VoidFn g_origShutdownRenderWare = nullptr;
void __cdecl HookShutdownRenderWare() {
    LOGI("CGame::ShutdownRenderWare: the game closes");
    for (auto* m : Modules()) m->OnGameExit();
    g_origShutdownRenderWare();
}

// F7 (03.11): the game's parts of the interface outside CHud::Draw (Players' hook hides its own), the zone's name and
// the radio station's, go the way its scripts hide them
VoidFn g_origHudAfterFade = nullptr;
void __cdecl HookHudAfterFade() {
    bool& noZone = game::Ref<bool>(0xBAA3F8);  // CHud::bScriptDontDisplayAreaName
    bool was = noZone;
    if (g_interfaceHidden) noZone = true;
    g_origHudAfterFade();
    noZone = was;
}

using RadioNameFn = void(__fastcall*)(void* self, void* edx);
RadioNameFn g_origRadioName = nullptr;
void __fastcall HookRadioName(void* self, void* edx) {  // only draws (a name set meanwhile shows when F7 is let go)
    if (!g_interfaceHidden) g_origRadioName(self, edx);
}

// CGenericGameStorage::GenericLoad: a host's world that came before the game had its own world is checked here
// (flow::LoadMayStart); a refused one fails as an unreadable save does ("load failed", then a new game)
using GenericLoadFn = bool(__cdecl*)(bool*);
GenericLoadFn g_origGenericLoad = nullptr;
bool __cdecl HookGenericLoad(bool* variablesLoaded) {
    if (!flow::LoadMayStart()) {
        *variablesLoaded = false;
        return false;
    }
    return g_origGenericLoad(variablesLoaded);
}

void __cdecl HookInitialiseWhenRestarting() {
    g_restarting = false;  // the new world's scripts run inside (they create the player for a new game)
    ++g_initDepth;
    g_origInitWhenRestarting();
    --g_initDepth;
}

void HandleChatSubmit(const std::string& text) {
    if (!text.empty() && text[0] == '/') {
        auto parts = Split(text.substr(1), ' ');
        std::vector<std::string> args;
        for (size_t i = 1; i < parts.size(); ++i)
            if (!parts[i].empty()) args.push_back(parts[i]);
        std::string cmd = parts.empty() ? "" : ToLower(parts[0]);
        if (cmd == "disconnect" || cmd == "quitcoop") {
            flow::Leave();
            return;
        }
        if (cmd == "coop" || cmd == "menu") {
            ShowConnectMenu(true);
            return;
        }
        if (cmd == "debug") {
            Cfg().debugOverlay = !Cfg().debugOverlay;
            return;
        }
        if (cmd == "anims") {  // the U window, or the animation of that number
            if (args.empty()) {
                if (!ui::IsAnimsMenuVisible()) ui::ToggleAnimsMenu();
                return;
            }
            const anims::Emote* e = anims::Find((uint16_t)std::clamp(atoi(args[0].c_str()), 0, 65535));
            std::string why;
            if (!e) ui::TheChat().AddError(Format(TR("Анимации с номером %s нет.",
                                                     "There is no animation with number %s."), args[0].c_str()));
            else if (!anims::Play(*e, why)) ui::TheChat().AddError(why);
            return;
        }
        for (auto* m : Modules())
            if (m->OnCommand(cmd, args)) return;
        if (Net().Online()) Net().SendChat(text);
        else ui::TheChat().AddError(TR("Вы не подключены к серверу.", "You are not connected to a server."));
        return;
    }
    if (Net().Online()) Net().SendChat(text), anims::ChatGesture();
    else ui::TheChat().AddError(TR("Вы не подключены. Нажмите F9, чтобы открыть окно SA:COOP.",
                                   "You are not connected. Press F9 to open the SA:COOP window."));
}

void CommonFrame() {
    Heartbeat();
    if (g_lastCommonFrame == g_frameNo) return;
    g_lastCommonFrame = g_frameNo;
#ifdef COOP_TESTBOT
    TestBotFrame();
#endif

    if (!ui::In().Installed()) {
        if (void* hwnd = game::GameWindow()) {
            ui::In().Install(hwnd);
            patches::FixPluginWrappers();  // the first frame: the ASI plugins are loaded
            ReclaimCrashFilter();
        }
    } else if (static uint64_t lastReclaim = 0; NowMs() - lastReclaim > 5000) {
        lastReclaim = NowMs();
        ReclaimCrashFilter();  // over a plugin that put its own on later (CrashHandler.h)
    }
    static uint64_t lastPlacement = 0;
    if (NowMs() - lastPlacement > 1000) {
        lastPlacement = NowMs();
        patches::ApplyWindowPlacement();
    }

    if (g_pendingAutoConnect && game::GameState() >= game::GAME_STATE_FRONTEND_IDLE) {
        g_pendingAutoConnect = false;
        auto& cfg = Cfg();
        if (cfg.wantsHost) flow::Host(cfg.loadSlot, (uint16_t)cfg.port, cfg.password);
        else flow::Join(cfg.host, (uint16_t)cfg.port, cfg.password);
    }

    // detect "game became playable" before this frame's messages: handled first, they made copies (trains, peds,
    // cars, fires) that every module's OnGameStarted then forgot, left in the world untracked
    if (!g_gameStarted && IsPlayerReady()) {
        g_gameStarted = true;
        LOGI("Game started (player ready)");
        // The scripts are held from CGame::ShutDownForRestart to InitialiseWhenRestarting. A load that went another way
        // (a plugin's) never let them go: no script ran, PSAVE1 left the loaded save's mission flag up, no story markers.
        if (g_restarting) {
            g_restarting = false;
            LOGW("The scripts were still held after the world load (no InitialiseWhenRestarting seen): let go");
        }
        g_redirectPath.clear();
        patches::FixPluginWrappers();  // and the ones loaded later
        flow::OnGameStarted();
        for (auto* m : Modules()) m->OnGameStarted();
    }

    Net().Update();
    flow::Update();
    steamjoin::Frame();

    ui::TheChat().ProcessInput();
    ui::ProcessConnectMenu();
}

std::wstring CoopDirFromModule(void* hModule) {
    std::wstring dir = ModuleDir(hModule);
    std::wstring lower = dir;
    CharLowerBuffW(lower.data(), (DWORD)lower.size());
    if (lower.size() >= 6 && lower.compare(lower.size() - 6, 6, L"\\coop\\") == 0) return dir;
    return dir + L"coop\\";
}

}  // namespace

void RegisterModule(Module* m) { Modules().push_back(m); }

bool IsInCoopSession() { return Net().Online(); }

bool IsInGame() { return game::GameState() == game::GAME_STATE_IDLE; }

bool IsPlayerReady() { return IsInGame() && game::FindPlayerPed(0) != nullptr; }

bool IsRestarting() { return g_restarting; }

bool IsOnMission() {
    int32_t off = game::Ref<int32_t>(0xA476AC);  // CTheScripts::OnAMissionFlag (offset in script space)
    if (off <= 0 || off > 200000) return false;
    return game::Ref<int32_t>(game::addr::ScriptSpace + (uintptr_t)off) != 0;
}

void PeerResynced(uint8_t id) {
    for (auto* m : Modules()) m->OnPeerResync(id);
}

void Notify(const std::string& utf8, uint32_t argb) { ui::TheChat().Add(utf8, argb); }
void RequestScreenshot(const std::string& bmpPath, bool withOverlay, int scale, uint32_t delayMs) {
    (withOverlay ? g_screenshotOverlayPath : g_screenshotPath) = bmpPath;
    g_screenshotScale = std::max(scale, 1);
    g_screenshotAt = NowMs() + delayMs;
}

void ShowConnectMenu(bool show) { ui::SetConnectMenuVisible(show); }
bool ConnectMenuVisible() { return ui::IsConnectMenuVisible(); }
bool InterfaceHidden() { return g_interfaceHidden; }

// The game's cheat codes with a T after their first letter (the letter codes and the phrases of the same hashes, all
// checked against CCheat::m_aCheatHashKeys): the chat key T in the middle of one is the code's (issue #69)
const char* const kCheatsWithT[] = {
    "AFPHULTL", "AIWPRTON", "AQTBCODX", "ATTACKOFTHEVILLAGEPEOPLE", "BETTERSTAYINDOORS", "BGKGTJH", "BMTPWHR",
    "BRINGITON", "BTCDBCB", "CANTSEEWHEREIMGOING", "CELEBRITYSTATUS", "CHITTYCHITTYBANGBANG", "CPKTNWT", "CRAZYTOWN",
    "DONTBRINGONTHENIGHT", "DONTTRYANDSTOPME", "EEGCYXT", "FLYINGTOSTUNT", "FOOOXFT", "FVTMNBZ", "GHOSTTOWN",
    "HITTHEROADJACK", "ICANGOALLNIGHT", "ITSALLBULL", "IWANTTOHOVER", "JQNTDMH", "JUMPJET", "JUSTTRYANDSTOPME",
    "LETSGOBASEJUMPING", "MANFROMATLANTIS", "MONSTERMASH", "NATURALTALENT", "NIGHTPROWLER", "NINJATOWN", "NOONECANHURTME",
    "NOONECANSTOPUS", "NOTFORPUBLICROADS", "NUTTERSTOYS", "PINKISTHENEWCOOL", "PLEASANTLYWARM", "PPGWJHT",
    "PROFESSIONALSKIT", "ROCKETMAN", "ROCKETMAYHEM", "SCOTTISHSUMMER", "SLOWITDOWN", "SOLONGASITSBLACK", "SPEEDITUP",
    "STATEOFEMERGENCY", "STAYINANDWATCHTV", "STICKLIKEGLUE", "STINGLIKEABEE", "STOPPICKINGONME", "SURROUNDEDBYNUTTERS",
    "TIMEJUSTFLIESBY", "TIMETOKICKASS", "TOODAMNHOT", "TURNDOWNTHEHEAT", "TURNUPTHEHEAT", "VPJTQWV", "WANRLTW",
    "WHERESTHEFUNERAL", "WHOATEALLTHEPIES", "YLTEICZ"};
// ... and the ones with a U anywhere (the U window): the same check against the hashes, the letter codes and the phrases
const char* const kCheatsWithU[] = {
    "AEDUWNV", "AFPHULTL", "AUIFRVQS", "BAGUVIX", "BGLUAWML", "BIFBUZZ", "BLUESUEDESHOES", "BUBBLECARS", "BUFFMEUP",
    "CELEBRITYSTATUS", "COXEFGU", "CWJXUOC", "DULLDULLDAY", "FLYINGTOSTUNT", "FOURWHEELFUN", "FULLCLIP", "GOODBYECRUELWORLD",
    "GUSNHDE", "IAMNEVERHUNGRY", "IOJUFZN", "ITSALLBULL", "JCNRUAD", "JUMPJET", "JUSTTRYANDSTOPME", "LETSGOBASEJUMPING",
    "LOVECONQUERSALL", "MUNASEF", "NATURALTALENT", "NOONECANHURTME", "NOONECANSTOPUS", "NOTFORPUBLICROADS", "NUTTERSTOYS",
    "OHDUDE", "OUIQDMW", "ROUGHNEIGHBOURHOOD", "RZHSUEW", "SCOTTISHSUMMER", "SPEEDITUP", "STICKLIKEGLUE",
    "SURROUNDEDBYNUTTERS", "THUGSARMOURY", "TIMEJUSTFLIESBY", "TRUEGRIME", "TURNDOWNTHEHEAT", "TURNUPTHEHEAT", "UBHYZHQ",
    "URKQSRK", "UZUMYMW", "WHERESTHEFUNERAL", "YSOHNUL"};
uint64_t g_lastLetterMs = 0;

// The key goes on a code being typed: the game's last keys (CCheat::m_CheatString, newest first) and this one begin one
// of the codes. Only right after another letter (one letter before it only within 0.4 s: S then T is also walking back
// and the chat), so a T long after is the chat again.
template <size_t N>
bool TypingCheat(int vk, const char* const (&codes)[N]) {
    if (vk < 'A' || vk > 'Z' || NowMs() - g_lastLetterMs > 1500) return false;
    const char* typed = (const char*)game::ResolveKey(0x969110);
    size_t n = strnlen(typed, 29);
    char tail[32];
    for (size_t k = n; k >= 1; --k) {  // the longest run of the last keys first
        for (size_t i = 0; i < k; ++i) tail[i] = (char)toupper((unsigned char)typed[k - 1 - i]);
        tail[k] = (char)vk;
        for (const char* code : codes)
            if (!strncmp(code, tail, k + 1)) return k >= 2 || NowMs() - g_lastLetterMs < 400;
    }
    return false;
}

// a code beginning with U and then this letter (UZUMYMW): the U window it opened a moment ago gives the letter to the game
bool StartsCodeWithU(int vk) {
    for (const char* code : kCheatsWithU)
        if (code[0] == 'U' && code[1] == vk) return true;
    return false;
}

// Y or N to the call in the middle of the screen, in the order the overlay shows them (Overlay.cpp)
bool AnswerCall(bool yes) {
    return contest::Key(yes ? 'Y' : 'N') || teleport::Key(yes) || anims::Key(yes) || SideCallKey(yes) || lobbyhost::Key(yes);
}

bool OnInviteLink(const std::string& text) {
    if (ui::Gfx().Failed()) return false;
    // these take the mouse and the keys too, and give them back as they close
    ui::SetPlayersMenuVisible(false);
    ui::SetAnimsMenuVisible(false);
    ui::SetSkinsMenuVisible(false);
    return ui::OpenInviteLink(text);
}

// Right and left on a pad's D-pad answer it too (10.11: a partner who played on a pad had the keyboard across the room).
// They are the game's own yes and no to people in the street (CONVERSATION_YES and NO), which Y and N set as well: a Y
// held past its answer in the window procedure (its repeats reach the game) is no second answer here. The button that
// answered is kept from the game until let go, as that Y is: no trip skip's yes with it.
int g_padAnswered = 0;  // 1 right, 2 left
void PadAnswers() {
    game::CPad* pad = game::GetPad(0);
    int16_t& right = pad->NewState.DPadRight;
    int16_t& left = pad->NewState.DPadLeft;
    int16_t& held = g_padAnswered == 1 ? right : left;
    if (g_padAnswered && held) {
        held = 0;
        return;
    }
    g_padAnswered = 0;
    bool yes = right && !pad->OldState.DPadRight, no = left && !pad->OldState.DPadLeft;
    // the pause menu's own (no_pause_menu runs the game under it), the box hidden under F9, or typing
    if (yes == no || !IsPlayerReady() || game::MenuActive() || ui::IsConnectMenuVisible() || ui::TheChat().IsOpen() ||
        GetAsyncKeyState('Y') < 0 || GetAsyncKeyState('N') < 0 || !AnswerCall(yes))
        return;
    (yes ? right : left) = 0;
    g_padAnswered = yes ? 1 : 2;
}

bool OnKeyDown(int vk, bool repeat) {
    auto& cfg = Cfg();
    // before this key counts as the last letter (the codes' timing)
    bool typingU = !repeat && TypingCheat(vk, kCheatsWithU);
    bool typingCheat = vk == 'U' ? typingU : !repeat && TypingCheat(vk, kCheatsWithT);
    if (!repeat && vk >= 'A' && vk <= 'Z') g_lastLetterMs = NowMs();
    if (ui::IsConnectMenuVisible()) {
        if (!repeat && ui::ConnectMenuKey(vk)) return true;  // its keys page waits for a key
        if (vk == VK_ESCAPE || vk == VK_F9) {
            if (!repeat) ui::SetConnectMenuVisible(false);
            return true;
        }
        return true;  // the menu owns the keyboard while open
    }
    if (ui::IsPlayersMenuVisible()) {
        if (vk == VK_ESCAPE && !repeat && ui::ClosePlayersMenuStrip()) return true;  // a player's voice strip first
        if ((vk == VK_ESCAPE || vk == cfg.playerListKey) && !repeat) ui::SetPlayersMenuVisible(false);
        return true;  // its amount box takes the keys while it is open
    }
    if (ui::IsAnimsMenuVisible()) {
        // a cheat code typed on after its U (UZUMYMW, or BAGUVIX's U in the same frame as its G): closed, the letter goes on
        if (!repeat && vk >= 'A' && vk <= 'Z' && NowMs() - ui::AnimsMenuOpenedMs() < 600 &&
            (StartsCodeWithU(vk) || typingU)) {
            ui::SetAnimsMenuVisible(false);
            return false;
        }
        if (!repeat && (vk == 'Y' || vk == 'N') && anims::Key(vk == 'Y')) return true;  // the other player's call
        if ((vk == VK_ESCAPE || vk == 'U') && !repeat) ui::SetAnimsMenuVisible(false);
        return true;  // its list takes the keys while it is open
    }
    if (ui::IsSkinsMenuVisible()) {
        if ((vk == VK_ESCAPE || vk == cfg.skinsKey) && !repeat) ui::SetSkinsMenuVisible(false);
        return true;  // its list takes the keys while it is open
    }
    if (ui::TheChat().IsOpen()) return true;
    if (repeat) return false;
    if (vk == VK_ESCAPE && CutsceneSkipDecline()) return true;  // "watch on", not the pause menu
    if ((vk == 'Y' || vk == 'N') && !game::MenuActive() && AnswerCall(vk == 'Y')) return true;  // a call, a request
    if (vk == 'U' && !game::MenuActive() && !typingCheat && contest::Key(vk)) return true;  // a contest's challenge
    if (vk == VK_F9) {
        // a window that cannot be drawn would only take the mouse and the keys (#26)
        if (ui::Gfx().Failed()) {
            LOGW("F9: the interface could not be built for this screen, the window stays closed");
            return false;
        }
        ui::SetConnectMenuVisible(true);
        return true;
    }
    bool inMenu = game::MenuActive();
    if (vk == 'U' && !inMenu && IsPlayerReady() && !typingCheat) {
        ui::ToggleAnimsMenu();
        return false;  // U reaches the game too: a cheat code beginning with it goes on (the window gives way, above)
    }
    if (vk == cfg.skinsKey && !inMenu && IsPlayerReady()) {  // F4: no letter, a cheat code typed never opens it
        ui::ToggleSkinsMenu();
        return true;
    }
    if (vk == cfg.chatKey && !inMenu && (IsPlayerReady() || Net().Online()) && !typingCheat) {
        ui::TheChat().Open();
        MSG m;  // the key's own letter, queued already by TranslateMessage ("t", or "е" in a Russian layout)
        PeekMessageW(&m, nullptr, WM_CHAR, WM_CHAR, PM_REMOVE);
        return true;
    }
    if (vk == cfg.playerListKey && Net().Online()) {
        ui::TogglePlayersMenu();
        return true;
    }
    if (vk == cfg.passengerKey && !inMenu && IsPlayerReady()) {
        Players::Instance().TryEnterAsPassenger();
        return false;  // G still reaches the game (gang recruiting)
    }
    if (vk == VK_F7 && IsPlayerReady()) {  // last: a key of the F9 window set to F7 is its own
        g_interfaceHidden = !g_interfaceHidden;
        LOGI("F7: the interface %s", g_interfaceHidden ? "hidden" : "shown");
        return true;
    }
    return false;
}

// A slot's file as the game itself names it (C_PcSave::GenerateGameFilename: DefaultPCSaveFileName, the slot, ".b"),
// past our own redirection of slot 8. The folder used to be read from the game's buffer (gta_user_dir_path, 0xC92368),
// and with a build that keeps its saves elsewhere the F9 window showed every slot empty while the game's own menu had
// them (#144, 17.11; how that build moves them is not known: the name the game loads by holds whatever it did).
std::wstring SlotPath(int slot) {
    char name[MAX_PATH + 32] = {};
    if (g_origGenerateGameFilename) g_origGenerateGameFilename(nullptr, nullptr, slot - 1, name);
    else snprintf(name, sizeof name, "%s%d.b", (const char*)game::ResolveKey(0xC16F18), slot);  // not hooked yet: DefaultPCSaveFileName
    int n = MultiByteToWideChar(CP_ACP, 0, name, -1, nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, name, -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}

// the folder of the saves, with '\'; empty before the game has set its user files up
std::wstring UserFilesDir() {
    std::wstring p = SlotPath(1);
    size_t slash = p.find_last_of(L'\\');
    return slash == std::wstring::npos ? L"" : p.substr(0, slash + 1);
}

// false: the path has a character the system's code page has not (the game opens files by ANSI names)
static bool Ansi(const std::wstring& w, std::string& s) {
    BOOL bad = FALSE;
    int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, nullptr, 0, nullptr, &bad);
    s.assign(n, '\0');
    WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, s.data(), n, nullptr, &bad);
    s.resize(strlen(s.c_str()));
    return !bad;
}

// A game folder with such characters (a Cyrillic name on an English Windows): the 8.3 short name, which only a file
// that exists has, and only on a volume that keeps short names; else the path from the game's folder, the current one
// while the game runs (the mod's own folders are plain). With neither the game cannot open it, as before.
static std::string ToAnsiPath(const std::wstring& w) {
    std::string s, other;
    if (Ansi(w, s)) return s;
    wchar_t shortPath[MAX_PATH];
    if (DWORD n = GetShortPathNameW(w.c_str(), shortPath, MAX_PATH); n && n < MAX_PATH && Ansi(shortPath, other)) return other;
    const std::wstring& game = Cfg().gameDir;
    if (!game.empty() && !_wcsnicmp(w.c_str(), game.c_str(), game.size()) && Ansi(w.substr(game.size()), other)) return other;
    return s;
}

// The game opens its files by relative paths (CGame::Init2 reads ANIM\PED.IFP and crashes in RwStreamRead when it
// can't): a current folder left elsewhere by a plugin or a dialog crashed every start of a game on its loading screen
void KeepGameFolder() {
    std::string root = (const char*)game::ResolveKey(0xB71AE0);  // CFileMgr::ms_rootDirName: the folder the game started in, with '\'
    while (root.size() > 3 && root.back() == '\\') root.pop_back();
    char cur[MAX_PATH];
    DWORD n = GetCurrentDirectoryA(MAX_PATH, cur);
    if (!root.empty() && (n == 0 || n >= MAX_PATH || _stricmp(cur, root.c_str()) != 0)) {
        LOGW("The current folder was %s, not the game's %s: set back", n && n < MAX_PATH ? cur : "?", root.c_str());
        SetCurrentDirectoryA(root.c_str());
    }
    if (GetFileAttributesA("anim\\ped.ifp") == INVALID_FILE_ATTRIBUTES) LOGW("anim\\ped.ifp is missing: the game can't start");
}

// SA-MP's and open.mp's launchers start the game with their own arguments ("-c -n <nick> -h <ip> -p <port>") and put their
// samp.dll in it, and the ASI loader loads this mod there too: with its hooks under SA-MP's, SA-MP crashed (issue #121,
// 0x706611), and it ran again once the mod was taken out of the folder.
bool RunBySamp() {
    if (GetModuleHandleW(L"samp.dll")) return true;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool h = false, p = false, c = false;
    for (int i = 1; i < argc; ++i) {
        h = h || !wcscmp(argv[i], L"-h");
        p = p || !wcscmp(argv[i], L"-p");
        c = c || !wcscmp(argv[i], L"-c") || !wcscmp(argv[i], L"-n");
    }
    LocalFree(argv);
    return h && p && c;
}

bool LoadSaveFile(const std::wstring& path) {
    if (!FileExists(path)) {
        LOGE("LoadSaveFile: no file %s", WideToUtf8(path).c_str());
        return false;
    }
    g_redirectPath = ToAnsiPath(path);
    if (g_redirectPath.size() >= 250) {
        LOGE("Save path too long");
        g_redirectPath.clear();
        return false;
    }
    // a path from the game's folder (ToAnsiPath's last resort) opens only with that folder current, from here to the load
    if (g_redirectPath.size() < 2 || g_redirectPath[1] != ':') SetCurrentDirectoryW(Cfg().gameDir.c_str());
    const uintptr_t mm = game::addr::MenuManager;
    // CGenericGameStorage::CheckSlotDataValid(slot) — reads the file through GenerateGameFilename
    bool valid = game::Call<0x5D1380, bool>(flow::kRedirectSlot);
    if (!valid) {
        LOGE("Save file is not valid: %s", g_redirectPath.c_str());
        g_redirectPath.clear();
        return false;
    }
    game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "SelectedSlot", 0x15F)) = (uint8_t)flow::kRedirectSlot;  // m_SelectedSlot
    if (!game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "m_MainMenu", 0xE9))) {                            // !m_bMainMenuSwitch -> in game
        game::CallMethod<0x573330>((void*)mm);                        // DoSettingsBeforeStartingAGame
    }
    game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "m_bWantsToCloseMenu", 0x32)) = 1;        // front end closes
    game::Ref<uint8_t>(0xB72910) = 0;         // CGame::bMissionPackGame
    game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "WantsToLoad", 0x60)) = 1;        // load requested
    LOGI("Loading save %s", g_redirectPath.c_str());
    KeepGameFolder();
    return true;
}

bool StartNewGame() {  // what the menu's "Start new game, yes" does (MENU_ACTION_STANDARD_GAME)
    const uintptr_t mm = game::addr::MenuManager;
    g_redirectPath.clear();
    game::Ref<uint8_t>(0xB72910) = 0;       // CGame::bMissionPackGame
    game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "WantsToLoad", 0x60)) = 0;      // no save
    game::CallMethod<0x573330>((void*)mm);  // DoSettingsBeforeStartingAGame: m_bStartGameLoading
    game::Ref<uint8_t>(mm + GAME_FIELD_OFFSET("CMenuManager", "m_bWantsToCloseMenu", 0x32)) = 1;      // front end closes
    LOGI("Starting a new game");
    KeepGameFolder();
    return true;
}

bool InPrologue() {  // a new game's first mission ("INTRO"): it starts by itself and ends once CJ gets on the bike
    for (void* s = game::Ref<void*>(0xA8B42C); s; s = game::ScriptNext(s))  // CTheScripts::pActiveScripts
        if (game::ScriptMissionFlag(s) && !_strnicmp(game::ScriptLabel(s), "intro", 8)) return true;  // m_bIsMission, m_szName
    return false;
}

bool g_snapshot = false;
bool SavingSnapshot() { return g_snapshot; }

bool SaveWorldSnapshot(std::vector<uint8_t>& out) {
    // the game never saves with the player in a vehicle: loading such a save leaves no player
    if (!IsPlayerReady() || IsOnMission() || game::FindPlayerPed(0)->InVehicle()) return false;
    std::wstring tmp = Cfg().coopDir + L"world\\host_snapshot.b";
    EnsureDirectory(Cfg().coopDir + L"world");
    // there before its name is asked for: a short name is of a file that exists, and with none the first snapshot of a
    // game folder outside the code page never came (the partner waited for a world for ever)
    if (!FileExists(tmp)) WriteFileBytes(tmp, "", 0, false);
    std::string ansi = ToAnsiPath(tmp);
    if (ansi.size() >= 250) return false;
    // a path from the game's folder (ToAnsiPath's last resort) opens only with that folder current
    wchar_t was[MAX_PATH];
    DWORD wasLen = ansi.size() < 2 || ansi[1] != ':' ? GetCurrentDirectoryW(MAX_PATH, was) : 0;
    if (wasLen) SetCurrentDirectoryW(Cfg().gameDir.c_str());
    // CGenericGameStorage::ms_SaveFileName — GenericSave writes to this path
#ifdef _WIN64
    char* saveName = (char*)game::binding::Symbol("?ms_ValidSaveName@CGenericGameStorage@@0PADA");
#else
    char* saveName = (char*)0xC16DB8;
#endif
    char backup[260];
    if (!saveName) return false;
    memcpy(backup, saveName, sizeof(backup));
    strncpy(saveName, ansi.c_str(), 259);
    saveName[259] = 0;
    // GenericSave ends with CPad::UpdatePads (0x5D171F), a second update in this frame that ate the keys pressed just
    // now: the pads, the keyboard and the mouse are put back as they were (CPad::NewMouseControllerState and Old)
    const std::pair<uintptr_t, size_t> input[] = {{game::addr::Pads, 2 * sizeof(game::CPad)}, {game::addr::NewKeyState, 0x270},
                                                  {game::addr::OldKeyState, 0x270}, {game::ResolveKey(0xB73418), 0x28}};
    std::vector<uint8_t> kept;
    for (auto [at, size] : input) kept.insert(kept.end(), (uint8_t*)at, (uint8_t*)at + size);
    // A save its player did not ask for, at the first moment one may be made: a host's game closed with no report as CJ
    // got off the prologue's bike (#153), the moment of the first such save. If the game ends in it the log's last line
    // says so, and a fault in any plugin's part of it goes to crash.log.
    LOGI("World snapshot: saving the world for the partners");
    g_snapshot = true;
    WatchAllModules(true);
    bool ok = game::Call<0x5D13E0, bool>(0);  // CGenericGameStorage::GenericSave
    WatchAllModules(false);
    g_snapshot = false;
    if (wasLen && wasLen < MAX_PATH) SetCurrentDirectoryW(was);
    for (size_t pos = 0; auto [at, size] : input) memcpy((void*)at, kept.data() + pos, size), pos += size;
    memcpy(saveName, backup, sizeof(backup));
    if (!ok) {
        LOGW("GenericSave failed");
        return false;
    }
    return ReadFileBytes(tmp, out) && out.size() > 1024;
}

void Init(void* hModule) {
    auto& cfg = Cfg();
    std::wstring coopDir = CoopDirFromModule(hModule);
    EnsureDirectory(coopDir);
    if (!FileExists(coopDir + L"coop.ini")) coopini::WriteDefault(coopDir + L"coop.ini");
    cfg.Load(coopDir);  // reads -coopcfg; does not log
    std::wstring logPath = cfg.iniPath.substr(0, cfg.iniPath.size() - 4) + L".log";
    log::Open(logPath);
    LOGI("%s %s (protocol %u) loaded, coop dir: %s, config: %s", COOP_NAME, COOP_VERSION_STR, kProtocolVersion,
         WideToUtf8(coopDir).c_str(), WideToUtf8(cfg.iniPath).c_str());
    if (!cfg.verboseLog) log::SetMinLevel(log::Level::Info);
    if (RunBySamp()) {  // nothing of ours in SA-MP's game: not even the crash filter
        LOGI("The game is started by SA-MP or open.mp: SA:COOP stays off");
        return;
    }
    // Under modloader the mod's own files are the game's to it: the peds.ide of the skin packs took the place of
    // data\peds.ide and the game fell on its loading screen with no model of male01 (0x40890A, 17.11), 196 models of
    // the packs replaced the game's people of the same names and the pack rapping.ifp the game's RAPPING. Whatever
    // files the mod gets later, it has to lie in the game's own folder. The game is closed after the message: with the
    // mod off it went on and fell on that loading screen all the same, the packs still being modloader's (the stand,
    // 18.11). Ended at once: this is DllMain at the game's start, nothing is there to save yet, and the other plugins'
    // leaving code is not run under the loader's lock.
    if (std::wstring under = ModuleDir() + L"modloader\\"; !_wcsnicmp(coopDir.c_str(), under.c_str(), under.size())) {
        LOGE("SA:COOP lies in the modloader folder (%s): modloader takes its files for the game's. The game is closed.",
             WideToUtf8(coopDir).c_str());
        MessageBoxW(nullptr,
                    TR(L"SA:COOP лежит в папке modloader. Оттуда он не работает: modloader принимает файлы мода за "
                       L"файлы игры, и она вылетает при загрузке.\n\nПеренесите coop.asi и папку coop в папку игры, "
                       L"рядом с gta_sa.exe.\n\nИгра сейчас закроется.",
                       L"SA:COOP is in the modloader folder. It cannot run from there: modloader takes the mod's "
                       L"files for the game's own, and the game crashes while loading.\n\nMove coop.asi and the coop "
                       L"folder to the game folder, next to gta_sa.exe.\n\nThe game will now close."),
                    L"SA:COOP", MB_ICONWARNING);
        TerminateProcess(GetCurrentProcess(), 0);
        return;
    }
    InstallCrashHandler(coopDir);

#ifdef _WIN64
    // sa_modern target: the running executable is recognized by its build files (the symbols file next to it and
    // the layout file shipped under coop\layouts\<sha256>.txt). Until the x86-64 conversion of the client's hooks
    // and field accesses is complete, a recognized build is only recorded and the mod stays off, leaving the game
    // untouched; an unknown executable is refused with a message.
    game::GameTarget target;
    if (!game::DetectTarget(target, coopDir + L"layouts")) {
        LOGE("Unsupported game: %s", target.error.c_str());
        // English only for now: the x86-64 target is still a scaffold, and the translated message waits for it.
        MessageBoxW(nullptr,
                    L"SA:COOP does not support this game build yet.\n\nIt supports GTA San Andreas 1.0 US and "
                    L"sa_modern builds for which the mod has the build's symbols and layout files.\n\nThe mod is off "
                    L"for now.",
                    L"SA:COOP", MB_ICONWARNING);
        return;
    }
    game::binding::Stats stats = game::binding::Install(target);
    game::BindLegacyGlobals();
    LOGI("sa_modern build %s %s, base %016llX, sha256 %s", target.header.image.c_str(), target.header.kind.c_str(),
         (unsigned long long)target.moduleBase, target.header.sha256.c_str());
    LOGI("address catalog: %zu entries, %zu resolved, %zu missing", stats.entries, stats.resolved, stats.missing);
    LOGI("x86-64 target bound; continuing with the converted startup path");
#else
    // only gta_sa.exe 1.0 US is supported: every address in this mod is version specific
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    GetFileAttributesExW(exePath, GetFileExInfoStandard, &fad);
    LOGI("gta_sa.exe size: %u", (unsigned)fad.nFileSizeLow);
    // 1.0 US signature (both HOODLUM and "compact" executables share all addresses)
    if (*(uint32_t*)0x82457C != 0x94BF) {
        LOGE("Unsupported gta_sa.exe (size %u). SA:COOP requires GTA SA 1.0 US.", (unsigned)fad.nFileSizeLow);
        MessageBoxW(nullptr,
                    TR(L"SA:COOP работает только с GTA San Andreas версии 1.0 US.\nЕсли у вас игра из Steam или "
                       L"Rockstar Games Launcher, откатите её до 1.0 US\nпрограммой GTA SA Downgrader.\n\nСейчас мод "
                       L"выключен.",
                       L"SA:COOP only works with GTA San Andreas 1.0 US.\nIf your game is from Steam or the Rockstar "
                       L"Games Launcher, downgrade it to 1.0 US\nwith GTA SA Downgrader.\n\nThe mod is off for now."),
                    L"SA:COOP", MB_ICONWARNING);
        return;
    }
#endif

    if (!mem::Init()) return;

    // for everyone, not only with verbose_log: the reports of a game frozen on a black screen (#86, #87) came without the
    // place it stood, and the main thread's stack 15 s into a freeze goes to crash.log. Only with the mod on: in another
    // version of the game no hook of ours beats, and each start wrote a freeze that was not there (12.12, 1.01), reading
    // 1.0 US addresses meanwhile.
    StartHangDetector(15);

    patches::Apply();

    // frame hooks (call-site redirections; chain to whatever was there before)
#ifdef _WIN64
    // On x86-64 a call site is found by the names of its caller and callee; the fixed instruction addresses below
    // belong to the 1.0 US executable only. Commented-out hooks are not converted yet and stay off (their call is
    // not redirected): the two DebugDisplayTextBuffer redirections (the empty function is folded with other empty
    // functions by the linker, so a call cannot be told apart by bytes), Idle -> RwCameraEndUpdate (three copies
    // of the inlined call in Idle; the occurrence must be chosen from the source), and WinMain ->
    // RsEventHandler(rsTERMINATE) (ten RsEventHandler calls in WinMain; the one passing rsTERMINATE must be told
    // apart).
    mem::RedirectCallIn("?Idle@@YAXPEAX@Z", "?Process@CGame@@SAXXZ", 0, &HookGameProcess, &g_origGameProcess,
                        "Idle -> CGame::Process");
    mem::RedirectCallInShift<&HookMenuProcess>("?AppEventHandler@@YA?AW4RsEventStatus@@W4RsEvent@@PEAX@Z", "?Process@CMenuManager@@QEAAXXZ", 0,
                        &g_origMenuProcess, "AppEventHandler -> CMenuManager::Process");
    // FrontendIdle was inlined into AppEventHandler by the compiler; its RwCameraEndUpdate call lives there now.
    mem::RedirectCallIn("?AppEventHandler@@YA?AW4RsEventStatus@@W4RsEvent@@PEAX@Z", "RwCameraEndUpdate", 0,
                        &HookEndUpdateMenu, &g_origEndUpdateMenu, "AppEventHandler -> RwCameraEndUpdate");
    // Idle has three RwCameraEndUpdate calls; the last one is the end-of-frame call in DoRWStuffEndOfFrame, where
    // the legacy hook sat (DebugDisplayTextBuffer is folded/empty in sa_modern, so DrawOverlayIfMissed covers it).
    mem::RedirectCallIn("?Idle@@YAXPEAX@Z", "RwCameraEndUpdate", 2, &HookEndUpdateIngame, &g_origEndUpdateIngame,
                        "Idle -> RwCameraEndUpdate");
    mem::RedirectCallInShift<&HookRadioName>("?Render2dStuff@@YAXXZ", "?DisplayRadioStationName@CAudioEngine@@QEAAXXZ", 0,
                        &g_origRadioName, "Render2dStuff -> CAudioEngine::DisplayRadioStationName");
    mem::RedirectCallIn("WinMain", "?Shutdown@CGame@@SA_NXZ", 0, &HookGameShutdown, &g_origGameShutdown,
                        "WinMain -> CGame::Shutdown");
    // WinMain calls RsEventHandler(rsTERMINATE) on a failed renderer start and again in the final shutdown; the
    // legacy call was the final one (occurrence 1).
    mem::RedirectCallIn("WinMain", "?RsEventHandler@@YA?AW4RsEventStatus@@W4RsEvent@@PEAX@Z", 1, &HookTerminateEvent,
                        &g_origTerminateEvent, "WinMain -> RsEventHandler(rsTERMINATE)");
#else
    mem::RedirectCallFn(0x53E981, &HookGameProcess, &g_origGameProcess);      // Idle -> CGame::Process
    mem::RedirectCallFn(0x53E7A5, &HookMenuProcess, &g_origMenuProcess);      // FrontendIdle -> CMenuManager::Process
    mem::RedirectCallFn(0x53EBE4, &HookDebugTextIngame, &g_origDebugTextIngame);  // Idle -> DebugDisplayTextBuffer
    mem::RedirectCallFn(0x53E86C, &HookDebugTextMenu, &g_origDebugTextMenu);  // FrontendIdle -> DebugDisplayTextBuffer
    mem::RedirectCallFn(0x53EBF5, &HookEndUpdateIngame, &g_origEndUpdateIngame);  // Idle -> RwCameraEndUpdate
    mem::RedirectCallFn(0x53E87D, &HookEndUpdateMenu, &g_origEndUpdateMenu);      // FrontendIdle -> RwCameraEndUpdate
    mem::RedirectCallFn(0x53E4FA, &HookRadioName, &g_origRadioName);  // Render2dStuff -> DisplayRadioStationName
    mem::RedirectCallFn(0x748E6B, &HookGameShutdown, &g_origGameShutdown);  // WinMain -> CGame::Shutdown
    mem::RedirectCallFn(0x748E9C, &HookTerminateEvent, &g_origTerminateEvent);  // WinMain -> RsEventHandler(rsTERMINATE)
#endif
    mem::HookFn(0x58D490, &HookHudAfterFade, &g_origHudAfterFade, "CHud::DrawAfterFade");
    mem::HookFnShift<&HookGenerateGameFilename>(0x6190A0, &g_origGenerateGameFilename, "C_PcSave::GenerateGameFilename");
    mem::HookFn(0x53C550, &HookShutDownForRestart, &g_origShutDownForRestart, "CGame::ShutDownForRestart");
    mem::HookFn(0x53C680, &HookInitialiseWhenRestarting, &g_origInitWhenRestarting, "CGame::InitialiseWhenRestarting");
    mem::HookFn(0x5D17B0, &HookGenericLoad, &g_origGenericLoad, "CGenericGameStorage::GenericLoad");
    mem::HookFn(0x53BB80, &HookShutdownRenderWare, &g_origShutdownRenderWare, "CGame::ShutdownRenderWare");  // RwTerminate only

    for (auto* m : Modules()) {
        LOGI("Module: %s", m->Name());
        m->OnInstallHooks();
    }

    ui::TheChat().onSubmit = HandleChatSubmit;

    auto& net = Net();
    net.onOnline = [] {
        for (auto* m : Modules()) m->OnSessionStart();
    };
    net.onOffline = [](const std::string& reason) {
        if (!reason.empty()) ui::TheChat().AddError(reason);  // our own disconnects explain themselves
        for (auto* m : Modules()) m->OnSessionEnd();
    };
    net.onPeerJoin = [](uint8_t id) {
        ui::TheChat().AddSystem(Format(TR("%s подключается...", "%s is connecting..."), Net().PeerName(id).c_str()));
        for (auto* m : Modules()) m->OnPeerJoin(id);
    };
    net.onPeerLeave = [](uint8_t id) {
        for (auto* m : Modules()) m->OnPeerLeave(id);
    };
    net.onHostChanged = [](uint8_t id) {
        for (auto* m : Modules()) m->OnHostChanged(id);
    };
    net.onWorld = [](const std::vector<uint8_t>& data, const std::string& label) {
        // The label the host uploaded it with (flow::Update). Only the world of a save the host loaded is another one. A
        // fresh snapshot after the stored one (the host could not save in a car when we joined) is the game we play:
        // taken for another world, it reloaded ours the moment the host left its car (the bots' run of 18.11)
        flow::OnWorldReceived(data, label != "host loaded");
    };
    net.onWorldWanted = [] { flow::RequestFreshWorld(); };
    net.onWorldNewGame = [] { flow::OnNewGameFromHost(); };
    net.onWorldWait = [] { flow::OnHostInPrologue(); };
    net.onWorldNone = [] { flow::OnWorldNone(); };
    // Not the code itself: the chat's lines go to coop.log, which players post, and the code holds the host's address
    // and the name of its signalling channel. A stream shows the chat as well.
    net.onInvite = [](const std::string&) {
        if (Net().IsHost())
            ui::TheChat().AddSystem(TR("Код для друга готов. Откройте окно F9, чтобы скопировать его.",
                                       "The code for your friend is ready. Press F9 to copy it."));
    };

    // auto-connect (launcher / test setups) is performed on the first main-menu frame:
    // the user files directory and the network stack are not ready inside DllMain
    g_pendingAutoConnect = cfg.autoConnect;
    LOGI("Initialisation complete");
}

}  // namespace coop::core
