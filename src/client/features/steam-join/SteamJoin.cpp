#include "features/steam-join/SteamJoin.h"

#include <windows.h>

#include <cstring>
#include <cwchar>
#include <memory>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/lib/steam/Steam.h"
#include "shared/lib/steam/SteamWay.h"
#include "shared/ui/chat/Chat.h"

namespace coop::steamjoin {

namespace {

std::unique_ptr<steam::Gate> g_gate;  // the hosted game's: its lobby's members to the server
int g_gatePort = 0;
bool g_listening = false;
bool g_invited = false;  // the join of an accepted invite is on its way

// The lobby's data comes from a Steam friend, the host: the code must be an invite code and the password a plain line,
// as an answer of the list of open games (lobby::OpenAnswer): both go into coop.ini
bool PlainLine(const std::string& s) {
    for (unsigned char c : s)
        if (c < 32 || c == 127) return false;
    return s.size() <= 64;
}

void Accepted(const steam::Invite& invite) {
    auto& chat = ui::TheChat();
    if (invite.closed) {  // an old invite in Steam's chat did nothing, and the player saw nothing (15.12)
        chat.AddError(TR("Не удалось войти по приглашению Steam. Возможно, друг закрыл игру или создал её заново. "
                         "Попросите новое приглашение.",
                         "Could not join by the Steam invite. Your friend may have closed the game or created it "
                         "again. Ask for a new invite."));
        steam::LeaveFriendsLobby();
        return;
    }
    bool same = steam::RouteFor(invite.code) != 0;  // of the game we are in through Steam, or on the way to
    if (same && flow::GetPhase() == flow::Phase::Connecting) return;  // accepted twice
    nat::Endpoint ep;
    uint64_t secret;
    if (invite.protocol != (int)kProtocolVersion) {
        chat.AddError(TR("У друга другая версия SA:COOP. Нужна одинаковая версия у обоих.",
                         "Your friend has a different version of SA:COOP. You both need the same one."));
        steam::LeaveFriendsLobby();
        return;
    }
    if (!nat::ParseInviteCode(invite.code, ep, secret) || !PlainLine(invite.password)) {
        LOGW("Steam: the friend's lobby holds no invite code, not joined");
        steam::LeaveFriendsLobby();
        return;
    }
    if (Net().Online()) {
        chat.AddError(TR("Вы уже в сетевой игре. Выйдите из неё командой /disconnect и примите приглашение ещё раз.",
                         "You are already in a network game. Leave it with /disconnect and accept the invite again."));
        if (!same) steam::LeaveFriendsLobby();  // the host's gate lets in the members of its lobby alone
        return;
    }
    chat.AddSystem(Format(TR("Steam: входим в игру игрока %s...",
                             "Steam: joining %s's game..."), steam::NameOf(invite.host).c_str()));
    LOGI("Steam: joining by the friend's invite");
    g_invited = true;
    flow::Join(invite.code, (uint16_t)Cfg().port, invite.password, invite.host);
}

// An invite's join that came to nothing leaves the lobby: the host can invite again, and the next way starts clean. One that
// got in keeps it for the way back.
void Settle() {
    if (!g_invited || flow::GetPhase() == flow::Phase::Connecting) return;
    g_invited = false;
    if (Net().Online()) return;
    steam::LeaveFriendsLobby();
    steam::SetRoute("", 0);
}

// GInput (a gamepad mod modloader loads) connects to Steam in its DllMain through SteamClient012 and keeps its pipe while
// the game runs. A second pipe of the process then gets no ISteamUser (ISteamClient::GetISteamUser), and the Steam way
// never started in a game with GInput (10.12: "No SteamUser023"; E:\GTA COOP Tests\unit\test_steam_ginput.cpp). Started
// first, ours works and GInput's comes second. The earliest point of the main thread out of the loader's lock is the
// game's CRT start-up: its call of GetCommandLineA (0x824675) comes before _cinit and WinMain, where modloader loads its
// plugins. Once: Frame tries again later, as before, if Steam is not up yet.
[[maybe_unused]] constexpr uintptr_t kCrtCommandLine = 0x824675;    // __CrtMain: call [__imp_GetCommandLineA]
constexpr uintptr_t kImpCommandLine = 0x858148;    // the game's import of GetCommandLineA
using CommandLineFn = char*(WINAPI*)();
char* WINAPI CrtCommandLine() {
    LOGI("Steam: started at the game's start-up, before the other plugins: %s", steam::Start() ? "yes" : "no");
    return mem::Get<CommandLineFn>(kImpCommandLine)();
}

// More places than the game has: a friend who left the game stays in the lobby for the way back, and in a game for two
// the next friend's invite found the lobby full (15.12). Who gets in is the server's to say.
constexpr int kLobbyPlaces = 16;

class Module : public coop::Module {
public:
    const char* Name() const override { return "SteamJoin"; }
    void OnInstallHooks() override {
        if (!Cfg().steamWay) return;
#ifdef _WIN64
        // sa_modern has no CRT GetCommandLineA call to patch; Steam starts with the first menu (Frame), as on a game
        // the legacy patch did not know.
        LOGI("Steam: x64 start-up patch skipped; Steam starts with the first menu");
        return;
#else
        static const uint8_t kCall[] = {0xFF, 0x15, 0x48, 0x81, 0x85, 0x00};  // call [0x858148]
        if (!mem::Check(kCrtCommandLine, kCall, sizeof kCall)) {
            LOGW("Steam: the game's start-up is not the one known, Steam starts with the first menu");
            return;
        }
        uint8_t patch[6] = {0xE8, 0, 0, 0, 0, 0x90};  // call rel32, nop
        int32_t rel = (int32_t)((uintptr_t)&CrtCommandLine - (kCrtCommandLine + 5));
        memcpy(patch + 1, &rel, 4);
        mem::Write(kCrtCommandLine, patch, sizeof patch);
#endif
    }
    void OnGameExit() override {
        g_gate.reset();
        steam::Stop();
    }
};
Module g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;

// A Steam invite the launcher took while no game ran: it started the game with the friend's lobby in SACOOP_STEAM_LOBBY.
// Joined once the main menu is up, as the start from coop.ini is (Core's auto-connect).
void LauncherInvite() {
    static bool done = false;
    if (done || game::GameState() < game::GAME_STATE_FRONTEND_IDLE) return;
    done = true;
    wchar_t v[32] = {};
    if (!GetEnvironmentVariableW(L"SACOOP_STEAM_LOBBY", v, 32)) return;
    SetEnvironmentVariableW(L"SACOOP_STEAM_LOBBY", nullptr);
    uint64_t lobby = wcstoull(v, nullptr, 10);
    if (!lobby) return;
    LOGI("Steam: the launcher took a friend's invite, joining its lobby");
    steam::AcceptInvite(lobby);
}

// The overlay was turned off at this start (steam::Start, a start with it died): the player hears why in the game
void TellOverlayOff() {
    static bool told = false;
    if (told || !steam::OverlayTurnedOff() || game::GameState() != game::GAME_STATE_IDLE) return;
    told = true;
    ui::TheChat().AddSystem(TR("В прошлый раз игра с оверлеем Steam закрылась при запуске. Теперь мод запускает "
                               "Steam без оверлея. Приглашайте друзей из окна друзей Steam.",
                               "Last time the game closed at startup with the Steam overlay on. The mod now starts "
                               "Steam without the overlay. Invite friends from the Steam friends window."));
}

}  // namespace

void Frame() {
    TellOverlayOff();
    if (!Cfg().steamWay || (!steam::Ready() && !steam::Start())) return;
    if (!g_listening) {
        g_listening = true;
        steam::OnInvite(Accepted);
    }
    if (game::GameState() >= game::GAME_STATE_FRONTEND_IDLE) steam::OverlayLived();
    LauncherInvite();
    steam::Pump();
    Settle();
    auto& net = Net();
    if (net.Online() && net.IsHost() && !net.InviteCode().empty()) {
        steam::HostLobby(net.InviteCode(), Cfg().password, kLobbyPlaces);
        if (steam::Lobby() && (!g_gate || g_gatePort != Cfg().port)) {
            g_gate = std::make_unique<steam::Gate>((uint16_t)Cfg().port);
            g_gatePort = Cfg().port;
        }
    } else {
        if (steam::Lobby()) steam::LeaveLobby();
        g_gate.reset();
    }
}

bool CanInvite() { return steam::Ready() && steam::Lobby() != 0 && Net().IsHost(); }

void Invite() {
    if (steam::InviteDialog()) return;
    // no overlay in the game (switched off, or Steam did not put it in): Steam's own window does it as well
    ui::TheChat().AddSystem(TR("Оверлей Steam здесь не открывается. Откройте список друзей в Steam, щёлкните друга "
                               "правой кнопкой мыши и выберите «Пригласить в игру».",
                               "The Steam overlay does not open here. Open your friends list in Steam, right-click a "
                               "friend and choose \"Invite to Game\"."));
}

}  // namespace coop::steamjoin
