#include "entities/session/Flow.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/save/SaveCheck.h"
#include "common/lib/save/SaveTitle.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "common/lib/firewall/Firewall.h"
#include "shared/lib/steam/Steam.h"
#include "shared/ui/chat/Chat.h"

namespace coop::flow {

using namespace proto;

namespace {
Phase g_phase = Phase::Idle;
std::string g_error;
int g_hostSlot = 0;          // slot chosen for hosting (0 = current game)
uint16_t g_port = 7788;
std::string g_password, g_hostAddr;
std::string g_hostToken;  // what our server takes for its host's word (Hello::hostToken)
bool g_isHosting = false;
uint64_t g_phaseTime = 0;
int g_connectAttempts = 0;
// partner: the way back after its connection dropped (no kick, no stop of the host's server, not its own leaving): the
// same code or address again, for a minute. The host's world loads anew, as at any join.
std::string g_rejoinArg, g_rejoinPassword;
uint16_t g_rejoinPort = 0;
uint64_t g_rejoinUntil = 0, g_rejoinAt = 0;
bool g_rejoining = false;  // the Connecting phase is such an attempt: its failure waits for the next one

void ForgetRejoin() {
    g_rejoinArg.clear();
    g_rejoinUntil = 0;
    g_rejoining = false;
}

HANDLE g_serverProcess = nullptr;
HANDLE g_serverJob = nullptr;

bool g_worldUploadPending = false;  // host: a partner asked for a fresh world
bool g_keepSent = false;            // host: the stored world goes out meanwhile, a fresh one once it can be saved
bool g_prologue = false;            // host: a new game's prologue runs (it cannot be saved)
bool g_afterPrologue = false;       // host: and is over, no save of this game has gone out yet
bool g_prologueWait = false;        // partner: the host plays a new game's prologue
bool g_worldNone = false;           // partner: the server has no world for us yet (the host is still in the menu)
uint64_t g_gameStartedAt = 0, g_snapshotTriedAt = 0;
bool g_follower = false;            // partner: in a new game of its own next to the host, until its first save
bool g_progressUpload = false;      // host: the next snapshot goes to the partners in the game as well
// host: ... and so does the one of a game just loaded (another save from the pause menu): the game loads it inside one
// frame, the server sees no change of our status, and the partners stayed in the world the host had left (the bots'
// check of 18.11: the snapshot went up, nobody got it)
bool g_loadedUpload = false;
std::vector<uint8_t> g_pendingWorld;  // partner: the host's world after its progress, loaded at a safe moment
// The game's first start in this process lives a few seconds of game time before the mod loads another world over it:
// mods set themselves up in it, and CLEO+'s IS_GAME_FIRST_START is true in that start only. A follower's new game got
// the host's world in its first frame (11.12): Busy Pedestrians never loaded its models, took the addresses of an older
// run of the game from its ini, and the game fell in CLEO+ at the first prop it gave a passer-by. Its scripts wait up to
// 1 s before they look.
constexpr uint32_t kFirstStartMs = 3000;
bool g_firstStartLived = false;
uint32_t g_startedGameMs = 0;          // game time at the last start
std::vector<uint8_t> g_youngWorld;     // follower: the host's world that came in the first start's first seconds
uint64_t g_youngSince = 0;
uint64_t g_pendingSince = 0, g_pendingToldMs = 0;  // partner: when it came, when the log last said what holds it
bool g_pendingProgress = true;                     // ... and it is our game's progress (OnWorldReceived)
uint64_t g_reloadFadeMs = 0;                       // partner: when the screen began to go black for that load
SavedSpot g_spot;
bool g_hasSpot = false;

void SetPhase(Phase p) {
    g_phase = p;
    g_phaseTime = NowMs();
}

std::wstring g_uncheckedWorld;  // a host's world written while the game had none: checked when the game's load starts
std::string g_failAfterLoad;    // a host's world the game's load refused: told on the next frame, not from inside the loader
bool g_worldRefused = false;    // the last join ended at that check, and its player may say to load it (CanLoadAnyway)
bool g_trustWorld = false;      // and said so: this join's worlds load whatever the check finds

void Fail(const std::string& why) {
    g_uncheckedWorld.clear();
    g_error = why;
    g_hasSpot = false;  // a reload that failed: its spot is no use to the next world
    g_pendingWorld.clear();
    LOGW("Flow error: %s", why.c_str());
    ui::TheChat().AddError(why);
    Net().Disconnect();
    SetPhase(Phase::Idle);
}

// A server of this install left by an earlier game whose process hung after a crash holds the port: the new server
// cannot open it and this game would join the old one (a wrong password, an old world)
void StopLeftoverServers(const std::wstring& exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"coop-server.exe")) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
        if (!p) continue;
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, exe.c_str()) && TerminateProcess(p, 0))
            LOGW("A server left by an earlier game was stopped (pid %lu)", pe.th32ProcessID);
        CloseHandle(p);
    }
    CloseHandle(snap);
}

// Friends reach the server through Windows Firewall, and many could not ("the server does not answer", on a home
// network too): its "Windows Security Alert" stays behind the full-screen game, and cancelled or unseen it leaves rules
// that block coop-server.exe; ticked for private networks only, it does not let it through on a public one. The host
// is asked for Windows' permission (its UAC prompt) to allow the server on every network instead, at each start of the
// server while it is still kept out.
void LetServerThroughFirewall(const std::wstring& exe) {
    firewall::State state = firewall::Check(exe);
    LOGI("Windows Firewall for the server: %s", state == firewall::State::Allowed   ? "allowed"
                                                : state == firewall::State::Blocked ? "blocked"
                                                : state == firewall::State::NoRule  ? "no rule for it"
                                                                                    : "not readable");
    // What else may keep friends out, for the log of a join that failed from the internet only (07.12: a friend came in
    // through ZeroTier, never through the host's open port): an antivirus's own firewall, Windows' "block all incoming"
    if (std::string all = firewall::Firewalls(); !all.empty()) LOGI("Firewalls Windows knows: %s", all.c_str());
    if (firewall::BlocksAllInbound()) {
        LOGW("Windows Firewall blocks all incoming connections on this network");
        ui::TheChat().AddError(TR("В брандмауэре Windows включён пункт «Блокировать все входящие подключения». Пока "
                                  "он включён, друзья не смогут подключиться.",
                                  "Windows Firewall is set to block all incoming connections. Friends cannot connect "
                                  "until you turn that off."));
    }
    if (std::string tools = firewall::PacketChangers(); !tools.empty()) {
        LOGW("Running here: %s. It sends the packets of the ports it is set to its own way", tools.c_str());
        ui::TheChat().AddSystem(TR("У вас запущен zapret. Если друг не сможет подключиться, выключите zapret на "
                                   "время игры.",
                                   "zapret is running on this PC. If a friend cannot connect, turn it off while you "
                                   "play."));
    }
    if ((state != firewall::State::Blocked && state != firewall::State::NoRule) || !Cfg().firewallPrompt) return;
    ui::TheChat().AddSystem(TR("Брандмауэр Windows не пропускает друзей к серверу. Подтвердите запрос Windows, чтобы "
                               "разрешить coop-server.exe.",
                               "Windows Firewall is keeping your friends out. Confirm the Windows prompt to allow "
                               "coop-server.exe."));
    if (!firewall::AllowElevated(exe))
        ui::TheChat().AddError(TR("Без этого разрешения друг не подключится. Разрешите coop-server.exe в брандмауэре "
                                  "Windows вручную.",
                                  "Without this permission your friend cannot connect. Allow coop-server.exe in "
                                  "Windows Firewall manually."));
}

// Why Windows did not start the server, in words. 4550-4583 are its code integrity policy: on Windows 11 that is Smart
// App Control, which runs no program without a digital signature (error 4551 in a player's report).
std::string StartError(DWORD err) {
    if (err == ERROR_VIRUS_INFECTED || err == ERROR_VIRUS_DELETED || err == ERROR_ACCESS_DENIED)
        return Format(TR("Антивирус не дал запустить coop-server.exe (ошибка %lu). Добавьте папку игры в исключения "
                         "антивируса.",
                         "Your antivirus blocked coop-server.exe (error %lu). Add the game folder to its exclusions."),
                      err);
    if (err >= 4550 && err <= 4583)
        return Format(TR("Windows заблокировала запуск сервера (ошибка %lu). Интеллектуальное управление "
                         "приложениями не запускает программы без цифровой подписи, а у coop-server.exe её нет. К "
                         "другу вы всё равно можете подключиться: для этого сервер не нужен.",
                         "Windows blocked the server (error %lu). Smart App Control does not run programs without a "
                         "digital signature, and coop-server.exe has none. You can still join a friend: you do not "
                         "need the server for that."),
                      err);
    if (err == ERROR_ACCESS_DISABLED_BY_POLICY)
        return Format(TR("Правила Windows запрещают запускать coop-server.exe (ошибка %lu). Это может быть групповая "
                         "политика, AppLocker или родительский контроль.",
                         "Windows rules do not allow coop-server.exe to run (error %lu). It may be a group policy, "
                         "AppLocker or parental controls."),
                      err);
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND || err == ERROR_BAD_EXE_FORMAT)
        return Format(TR("Файл coop\\coop-server.exe пропал или повреждён (ошибка %lu). Распакуйте архив мода заново.",
                         "coop\\coop-server.exe is missing or damaged (error %lu). Unpack the mod archive again."),
                      err);
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0,
                   (wchar_t*)&text, 0, nullptr);
    std::string why = text ? Trim(WideToUtf8(text)) : std::string();
    if (text) LocalFree(text);
    if (why.empty()) return Format(TR("Не удалось запустить сервер (ошибка %lu).", "Could not start the server (error %lu)."), err);
    return Format(TR("Не удалось запустить сервер (ошибка %lu: %s).", "Could not start the server (error %lu: %s)."), err, why.c_str());
}

// An argument as the server's C runtime reads it back (the rules of CommandLineToArgvW): a quote in it is \", the
// backslashes before a quote and before the closing one are doubled. A password with a quote in it, or one ending in a
// backslash, cut the command line short: the server started with another password and without the arguments after it.
std::wstring Quoted(const std::wstring& arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}

bool StartServerProcess(const std::wstring& worldPath, bool newGame) {
    auto& cfg = Cfg();
    std::wstring exe = cfg.coopDir + L"coop-server.exe";
    if (!FileExists(exe)) {
        Fail(TR("Нет файла coop\\coop-server.exe. Скорее всего, его удалил антивирус. Добавьте папку игры в "
                "исключения антивируса и распакуйте архив мода заново.",
                "coop\\coop-server.exe is missing. Your antivirus probably removed it. Add the game folder to its "
                "exclusions and unpack the mod archive again."));
        return false;
    }
    StopLeftoverServers(exe);
    LetServerThroughFirewall(exe);
    // the server's word for its host: 64 bits of the system's generator, new with every server
    std::random_device rd;
    g_hostToken = Format("%08x%08x", (unsigned)rd(), (unsigned)rd());
    std::wstring cmd = L"\"" + exe + L"\" --port " + std::to_wstring(g_port) + L" --data " +
                       Quoted(cfg.coopDir + Utf8ToWide(cfg.serverData)) + L" --name " + Quoted(Utf8ToWide(cfg.nickname)) +
                       L" --host " + Quoted(Utf8ToWide(cfg.nickname)) + L" --host-token " + Utf8ToWide(g_hostToken);
    if (!g_password.empty()) cmd += L" --password " + Quoted(Utf8ToWide(g_password));
    if (!worldPath.empty()) cmd += L" --world " + Quoted(worldPath);
    if (newGame) cmd += L" --new-game";
    cmd += cfg.friendlyFire ? L" --friendly-fire 1" : L" --friendly-fire 0";  // the checkbox wins over server.ini
    cmd += cfg.partnerTeleport ? L" --partner-teleport 1" : L" --partner-teleport 0";
    cmd += cfg.sharedLife ? L" --shared-life 1" : L" --shared-life 0";
    cmd += cfg.partnerCheats ? L" --partner-cheats 1" : L" --partner-cheats 0";
    cmd += L" --max " + std::to_wstring(cfg.maxPlayers);

    if (!g_serverJob) {
        g_serverJob = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_serverJob, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    // Started running, not suspended to be put in the job first: a process made suspended and resumed is how malware
    // hollows one out, and antiviruses watch for it. The server starts no process of its own before the job takes it.
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, cfg.coopDir.c_str(), &si, &pi)) {
        Fail(StartError(GetLastError()));
        return false;
    }
    // the server dies together with the game
    AssignProcessToJobObject(g_serverJob, pi.hProcess);
    CloseHandle(pi.hThread);
    g_serverProcess = pi.hProcess;
    LOGI("Local server started (pid %lu)", pi.dwProcessId);
    return true;
}

// Asked to stop first, by the event the server waits on (its main.cpp): killed outright it never took its port forward
// off the router, where it stood for an hour more, or for good on a router that gives no leases.
void StopServerProcess() {
    if (g_serverProcess) {
        wchar_t name[64];
        swprintf(name, 64, L"Local\\SA-COOP-stop-%lu", GetProcessId(g_serverProcess));
        if (HANDLE stop = OpenEventW(EVENT_MODIFY_STATE, FALSE, name)) {
            SetEvent(stop);
            CloseHandle(stop);
            WaitForSingleObject(g_serverProcess, 2000);
        }
        TerminateProcess(g_serverProcess, 0);
        CloseHandle(g_serverProcess);
        g_serverProcess = nullptr;
    }
}

bool ServerProcessAlive() {
    return g_serverProcess && WaitForSingleObject(g_serverProcess, 0) == WAIT_TIMEOUT;
}

void UploadWorld(const std::vector<uint8_t>& data, const std::string& label) {
    Writer b(C_WORLD_BEGIN);
    b.U32((uint32_t)data.size());
    b.U32(Crc32(data.data(), data.size()));
    b.Str(label, 128);
    Net().Send(CH_BULK, b);
    for (size_t off = 0; off < data.size(); off += kWorldChunk) {
        size_t n = std::min(kWorldChunk, data.size() - off);
        Writer c(C_WORLD_CHUNK);
        c.U32((uint32_t)off);
        c.Bytes(data.data() + off, n);
        Net().Send(CH_BULK, c);
    }
    Writer e(C_WORLD_END);
    Net().Send(CH_BULK, e);
    LOGI("World snapshot uploaded (%u bytes)", (unsigned)data.size());
}

bool SameMainScm(const std::vector<uint8_t>& save);  // below

void OnOnline() {
    auto& net = Net();
    if (net.IsHost()) {
        // Our own game is the last one now: F9 offered to return to a friend this player had joined weeks before (22.12).
        // Not in Host(): a server that does not start leaves that way back. Not the first player of a dedicated server either,
        // it is host there too.
        if (auto& cfg = Cfg(); g_isHosting && !cfg.lastJoin.empty()) {
            cfg.lastHost.clear(), cfg.lastJoin.clear(), cfg.lastPassword.clear();
            SaveConnectSettings();
        }
        if (g_hostSlot > 0 && !core::IsInGame()) {
            ui::TheChat().AddSystem(Format(TR("Загружаем сохранение из слота %d...", "Loading the save from slot %d..."), g_hostSlot));
            // The host's own save goes through the same check as the host's world on a partner: one of another main.scm
            // crashed the host's game in its first scripts, before any session (16.11, 0x465F3F)
            std::vector<uint8_t> save;
            if (ReadFileBytes(core::SlotPath(g_hostSlot), save) && !SameMainScm(save)) {
                Fail(Format(TR("Сохранение в слоте %d сделано с другим файлом data\\script\\main.scm, и игра на нём "
                               "вылетит. Выберите другой слот или верните моды, с которыми вы сохранялись.",
                               "The save in slot %d was made with a different data\\script\\main.scm, and the game "
                               "would crash on it. Pick another slot or bring back the mods you saved with."),
                            g_hostSlot));
                return;
            }
            if (!core::LoadSaveFile(core::SlotPath(g_hostSlot))) {
                Fail(Format(TR("Не удалось загрузить сохранение из слота %d.", "Could not load the save from slot %d."), g_hostSlot));
                return;
            }
            SetPhase(Phase::LoadingWorld);
        } else if (g_hostSlot < 0 && !core::IsInGame()) {
            ui::TheChat().AddSystem(TR("Сервер запущен. Начинаем новую игру...",
                                       "The server is running. Starting a new game..."));
            core::StartNewGame();
            SetPhase(Phase::LoadingWorld);
        } else {
            SetPhase(core::IsInGame() ? Phase::Playing : Phase::Idle);
            if (!core::IsInGame())
                ui::TheChat().AddSystem(TR("Сервер запущен. Начните новую игру или загрузите сохранение.",
                                           "The server is running. Start a new game or load a save."));
            else g_worldUploadPending = true;  // give the server a fresh world
        }
    } else {
        // F9's «Вернуться к ...» after the partner left or closed the game: what got it in, and the host's name
        auto& cfg = Cfg();
        if (!g_rejoinArg.empty()) {
            cfg.lastHost = net.ServerName(), cfg.lastJoin = g_rejoinArg, cfg.lastPort = g_rejoinPort, cfg.lastPassword = g_rejoinPassword;
            SaveConnectSettings();
        }
        g_follower = g_prologueWait = g_worldNone = false;  // a new session: the server says again whether the host is in a prologue
        // what was waiting from a session that dropped is older than the world asked for now (it was loaded over it)
        g_pendingWorld.clear();
        g_youngWorld.clear();
        g_hasSpot = false;
        if (net.PhoneHost()) {  // no world of its can come: ours, the host's story put in it (host-vars)
            if (core::IsInGame()) {
                SetPhase(Phase::Playing);
                ui::TheChat().AddSystem(TR("Хост играет на телефоне. Вы останетесь в своём мире, а сюжет хоста "
                                           "появится в нём.",
                                           "The host is playing on a phone. You stay in your own world, and the "
                                           "host's story comes to you there."));
                return;
            }
            // From the menu our game starts by itself, as a PC host's partner's does with the host's world: our latest
            // save (one of another main.scm would crash, as the host's own check says), else a new game (25.11)
            int latest = 0;
            FILETIME newest{};
            for (int s = 1; s <= 8; ++s) {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                std::vector<uint8_t> save;
                if (!GetFileAttributesExW(core::SlotPath(s).c_str(), GetFileExInfoStandard, &fad) ||
                    CompareFileTime(&fad.ftLastWriteTime, &newest) <= 0 || !ReadFileBytes(core::SlotPath(s), save) ||
                    save.size() <= 0x200 || memcmp(save.data(), "BLOCK", 5) != 0 || !SameMainScm(save))
                    continue;
                latest = s, newest = fad.ftLastWriteTime;
            }
            if (latest && core::LoadSaveFile(core::SlotPath(latest))) {
                ui::TheChat().AddSystem(Format(TR("Хост играет на телефоне. Загружаем ваше сохранение из слота %d. "
                                                  "Сюжет хоста появится в нём.",
                                                  "The host is playing on a phone. Loading your save from slot %d. "
                                                  "The host's story will come to you there."),
                                               latest));
            } else {
                ui::TheChat().AddSystem(TR("Хост играет на телефоне. Начинаем новую игру. Сюжет хоста появится в ней.",
                                           "The host is playing on a phone. Starting a new game. The host's story "
                                           "will come to you there."));
                core::StartNewGame();
            }
            SetPhase(Phase::LoadingWorld);
            return;
        }
        ui::TheChat().AddSystem(TR("Запрашиваем мир у хоста...", "Requesting the host's world..."));
        Writer w(C_WORLD_REQUEST);
        net.Send(CH_BULK, w);
        SetPhase(Phase::WaitingWorld);
    }
}

}  // namespace

void SaveConnectSettings() {
    auto& cfg = Cfg();
    Ini ini;
    ini.Load(cfg.iniPath);
    ini.Set("player", "name", cfg.nickname);
    ini.Set("player", "language", i18n::Code(i18n::Current()));
    ini.Set("connect", "mode", cfg.wantsHost ? "host" : "join");  // the menu opens on the same tab next time
    ini.Set("connect", "host", cfg.host);
    ini.SetInt("connect", "port", cfg.port);
    ini.Set("connect", "password", cfg.password);
    ini.SetInt("connect", "friendly_fire", cfg.friendlyFire);
    ini.SetInt("connect", "partner_teleport", cfg.partnerTeleport);
    ini.SetInt("connect", "shared_life", cfg.sharedLife);
    ini.SetInt("connect", "partner_cheats", cfg.partnerCheats);
    ini.SetInt("connect", "max_players", cfg.maxPlayers);
    ini.Set("connect", "last_host", cfg.lastHost);
    ini.Set("connect", "last_join", cfg.lastJoin);
    ini.Set("connect", "last_password", cfg.lastPassword);
    ini.SetInt("connect", "last_port", cfg.lastPort);
    ini.Set("connect", "listed", cfg.listedCode);
    ini.SetInt("lobby", "public", cfg.lobbyPublic);
    ini.Set("lobby", "language", cfg.lobbyLanguage);
    ini.SetInt("keys", "chat", cfg.chatKey);  // the keys page
    ini.SetInt("keys", "enter_as_passenger", cfg.passengerKey);
    ini.SetInt("keys", "player_list", cfg.playerListKey);
    ini.SetInt("voice", "push_to_talk_key", cfg.voiceKey);
    ini.SetInt("voice", "enabled", cfg.voiceEnabled);
    ini.SetInt("voice", "always_on", cfg.voiceAlwaysOn);
    ini.SetInt("voice", "toggle", cfg.voiceToggle);
    // the radar's route switch for those whose coop.ini was made before it had one (a player looked for it, 07.11); only
    // when missing: the file's value is read at the start, an edit made since would be undone
    if (ini.Get("game", "gps").empty()) ini.SetInt("game", "gps", cfg.gps);
    ini.Save(cfg.iniPath);
}

Phase GetPhase() { return g_phase; }
const std::string& LastError() { return g_error; }

std::wstring PartnerWorldPath() { return Cfg().coopDir + L"world\\partner_world.b"; }

std::string StatusText() {
    auto& net = Net();
    switch (g_phase) {
        case Phase::Idle:
            if (net.Online()) return net.IsHost() ? TR("Сервер запущен", "Server running") : TR("Подключено", "Connected");
            return g_error.empty() ? TR("Нет подключения", "Not connected") : g_error;
        case Phase::StartingServer:
            return TR("Запускаем сервер...", "Starting the server...");
        case Phase::Connecting: {
            if (g_isHosting) return TR("Запускаем сервер...", "Starting the server...");
            nat::Endpoint ep;
            uint64_t secret = 0;
            if (nat::ParseInviteCode(g_hostAddr, ep, secret)) return TR("Подключаемся по коду...", "Connecting by code...");
            return Format(TR("Подключаемся к %s:%u...", "Connecting to %s:%u..."), g_hostAddr.c_str(), g_port);
        }
        case Phase::WaitingWorld: {
            float p = net.WorldProgress();
            if (p >= 0) return Format(TR("Получаем мир хоста: %d%%", "Receiving the host's world: %d%%"), (int)(p * 100));
            return g_prologueWait ? TR("Хост проходит пролог", "The host is playing the prologue")
                                  : TR("Ждём мир хоста...", "Waiting for the host's world...");
        }
        case Phase::LoadingWorld:
            return TR("Загружаем мир...", "Loading the world...");
        case Phase::Playing:
            if (PhoneHost()) return TR("Хост на телефоне, вы в своём мире", "The host is on a phone, you are in your own world");
            return net.IsHost() ? TR("Вы хост", "You are the host") : TR("Вы в мире хоста", "You are in the host's world");
    }
    return "";
}

std::vector<SaveSlotInfo> ListSaveSlots() {
    std::vector<SaveSlotInfo> out;
    for (int s = 1; s <= 8; ++s) {
        SaveSlotInfo info;
        info.slot = s;
        std::vector<uint8_t> data;
        std::wstring path = core::SlotPath(s);
        if (FileExists(path) && ReadFileBytes(path, data) && data.size() > 0x200 && memcmp(data.data(), "BLOCK", 5) == 0) {
            info.exists = true;
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad);
            SYSTEMTIME st{};
            FILETIME local;
            FileTimeToLocalFileTime(&fad.ftLastWriteTime, &local);
            FileTimeToSystemTime(&local, &st);
            info.title = Format(TR("Слот %d · %02d.%02d.%04d, %02d:%02d", "Slot %d · %02d.%02d.%04d, %02d:%02d"), s, st.wDay,
                                st.wMonth, st.wYear, st.wHour, st.wMinute);
            if (std::string title = save::Title(data); !title.empty()) info.title += " · " + title;
        } else {
            info.title = Format(TR("Слот %d · пусто", "Slot %d · empty"), s);
        }
        out.push_back(info);
    }
    return out;
}

void Host(int slot, uint16_t port, const std::string& password) {
    auto& cfg = Cfg();
    ForgetRejoin();
    g_error.clear();
    g_worldRefused = false;
    g_isHosting = true;
    g_hostSlot = slot;
    g_port = port;
    g_password = password;
    cfg.wantsHost = true;
    cfg.port = port;
    cfg.password = password;
    SaveConnectSettings();
    std::wstring world;
    if (slot > 0) {
        world = core::SlotPath(slot);
        if (!FileExists(world)) {
            Fail(Format(TR("Слот %d пуст.", "Slot %d is empty."), slot));
            return;
        }
    } else if (slot == 0 && core::IsPlayerReady()) {
        std::vector<uint8_t> snap;
        if (core::SaveWorldSnapshot(snap)) world = Cfg().coopDir + L"world\\host_snapshot.b";
    }
    StopServerProcess();
    if (!StartServerProcess(world, slot < 0)) return;
    SetPhase(Phase::StartingServer);
    g_connectAttempts = 0;
}

namespace {
void JoinWith(const std::string& hostArg, uint16_t port, const std::string& password, bool again) {
    auto& cfg = Cfg();
    // "file:<path>": the invite code written by a server (dedicated servers, test setups)
    std::string host = hostArg;
    if (host.rfind("file:", 0) == 0) {
        std::vector<uint8_t> data;
        std::wstring path = Utf8ToWide(host.substr(5));
        if (path.size() < 2 || path[1] != L':') path = cfg.coopDir + path;
        if (ReadFileBytes(path, data)) host = Trim(std::string(data.begin(), data.end()));
    }
    g_error.clear();
    g_worldRefused = false;
    g_isHosting = false;
    // a code of 0.3.4 or older (12 characters): it was taken for a computer's name, and "the server's address was not
    // found" told the player nothing. That host's version would refuse us anyway.
    if (nat::IsOldInviteCode(host)) {
        Fail(TR("Это код от старой версии мода. Попросите хоста обновить мод и прислать новый код.",
                "This code is from an older version of the mod. Ask the host to update the mod and send a new code."));
        return;
    }
    // "address:port", as the host's window shows the one of its own network (30.11.2026): the port goes with it
    if (size_t colon = host.rfind(':'); colon != std::string::npos && colon > 0 && host.find(':') == colon &&
                                        colon + 1 < host.size() && host.find_first_not_of("0123456789", colon + 1) == std::string::npos) {
        int typed = atoi(host.c_str() + colon + 1);
        if (typed > 0 && typed <= 65535) port = (uint16_t)typed, host.resize(colon);
    }
    g_hostAddr = host;
    g_port = port;
    g_password = password;
    cfg.host = hostArg;  // keep "file:" so the next start reads a fresh code
    cfg.wantsHost = false;
    cfg.port = port;
    cfg.password = password;
    SaveConnectSettings();
    if (core::IsInGame() && !again) {
        ui::TheChat().AddSystem(TR("Подключаемся. Мир хоста загрузится вместо вашей текущей игры.",
                                   "Connecting. The host's world will replace your current game."));
    }
    Net().Connect(host, port, cfg.nickname, password, "");
    SetPhase(Phase::Connecting);
    g_connectAttempts = 1;
    g_rejoining = again;
}
}  // namespace

void Join(const std::string& hostArg, uint16_t port, const std::string& password, uint64_t steamHost) {
    ForgetRejoin();  // the player's own join ends a way back
    // Every join says its way. After a Steam invite that failed, the same code typed or got by an invite link went through
    // Steam again and never came to its own ways, ZeroTier among them (15.12).
    steam::SetRoute(steamHost ? hostArg : "", steamHost);
    g_rejoinArg = hostArg, g_rejoinPort = port, g_rejoinPassword = password;
    g_trustWorld = false;
    JoinWith(hostArg, port, password, false);
}

bool CanLoadAnyway() { return g_worldRefused && g_phase == Phase::Idle && !g_rejoinArg.empty(); }

void LoadAnyway() {
    if (!CanLoadAnyway()) return;
    std::string host = g_rejoinArg, password = g_rejoinPassword;  // Join clears them
    Join(host, g_rejoinPort, password, steam::RouteFor(host));
    g_trustWorld = true;
}

void Leave() {
    ForgetRejoin();
    SaveProfileNow();  // saved every 30 s otherwise: up to that much of the partner's progress was lost on leaving
    Net().Disconnect();
    StopServerProcess();
    g_isHosting = g_follower = g_prologueWait = g_worldNone = g_progressUpload = g_loadedUpload = g_hasSpot = false;
    g_pendingWorld.clear();
    g_youngWorld.clear();
    SetPhase(Phase::Idle);
    ui::TheChat().AddSystem(TR("Вы вышли из совместной игры.", "You have left the co-op game."));
}

namespace {
void LoadHostWorld(std::vector<uint8_t> data);

bool FirstStartLived() {
    if (!g_firstStartLived && g_gameStartedAt && core::IsPlayerReady() && game::TimeMs() - g_startedGameMs >= kFirstStartMs)
        g_firstStartLived = true;
    return g_firstStartLived;
}

// a reload must not cut into anything: on foot, alive, no cutscene, no mission here or at the host's
int WantedLevel() {
    void* wanted = game::Call<0x56E230, void*>(-1);  // FindPlayerWanted
    return wanted ? game::Field<int32_t>(wanted, GAME_FIELD_OFFSET("CWanted", "m_WantedLevel", 0x2C)) : 0;  // CWanted::m_nWantedLevel
}

// Casino tables, the barber's chair, a meal, the gym's machines, basketball and the dance raise no mission flag: the
// world reloaded under them. The player's own control and its plain on-foot task (type 0) say it does nothing of that.
// Between basketball's throws its task is that plain one, and the world loaded in the middle of a contest: the ball and
// the challenge were gone (01.11). A contest's activity, or a contest asked or on, holds it too. So does a game of pool
// for two: between the shots the second player's control can be back, and after ten minutes of waiting the world loaded
// under it (05.11). And the other player's side job we help in: no mission flag here either.
// What keeps the host's world from loading now, or null. Stars wait (the host's world wipes the stars of a chase) unless
// anyStars: the forbidden territories of an old world give 4 that never fade.
const char* ReloadBlocker(bool anyStars) {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    if (!core::IsPlayerReady() || !me) return "no player";
    if (!FirstStartLived()) return "the game's first seconds";
    if (me->InVehicle()) return "in a vehicle";
    // riding a vehicle with no seat for him (features/aboard), or a mission's gunner: attached, not in it. The world loaded
    // in the middle of a flight and he came back at that height with no plane under him (10.11 audit)
    if (me->AttachedTo()) return "on a vehicle";
    if (me->Health() <= 0.0f) return "dead";
    if (game::Ref<uint8_t>(0xB5F851)) return "a cutscene";
    if (core::IsOnMission()) return "a mission here";
    if (HostMissionRecent(5000)) return "the host's mission";
    if (ContestActivity()) return "a contest";
    if (SideLeader() != 0xFF) return "the other player's side job";
    if (game::GetPad(0)->DisablePlayerControls != 0) return "no control";
    if (ActivePrimaryTaskType(me) != 0) return "busy";
    if (!anyStars && WantedLevel() != 0) return "wanted";
    return nullptr;
}

void SaveSpot() {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    game::CVector p = me->GetPosition();
    g_spot = {};
    g_spot.x = p.x, g_spot.y = p.y, g_spot.z = p.z;
    g_spot.heading = me->CurrentRotation();
    g_spot.area = me->AreaCode();
    // CPed::m_pEnex: the door it came in by (CEntryExit::TransitionFinished sets it, 0x4406DE). The door nearest the room
    // was taken after the reload, and a partner in the Binco of Ganton walked out in Las Venturas (12.11)
    void* door = g_spot.area != 0 ? game::Field<void*>(me, GAME_FIELD_OFFSET("CPed", "m_pLastEntryExit", 0x78C)) : nullptr;
    uintptr_t inside = door ? game::Ref<uintptr_t>((uintptr_t)door + GAME_FIELD_OFFSET("CEntryExit", "pLink", 0x38)) : 0;  // m_pLink
    if (door && game::Ref<int8_t>((uintptr_t)door + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) == 0 && inside && game::Ref<int8_t>(inside + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) == g_spot.area) {
        game::CVector d = game::DoorSpot(door);
        g_spot.byDoor = true, g_spot.doorX = d.x, g_spot.doorY = d.y;
    }
    g_spot.health = me->Health();
    g_spot.armour = me->Armour();
    g_spot.activeWeapon = me->ActiveWeapon().type;
    for (int i = 0; i < 13; ++i) g_spot.weapons[i] = me->Weapons()[i].type, g_spot.ammo[i] = me->Weapons()[i].ammoTotal;
    // the car comes back only if it is free, whole and this game's: a wreck would burn out again next to the partner,
    // and a car someone sits in, or the other player's, would stand twice
    game::CVehicle* car = Players::Instance().LastCar();
    NetVehicle* nv = car ? Vehicles::Instance().Find(car) : nullptr;
    bool empty = car && !car->Driver() && car->NumPassengers() == 0;
    if (empty && car->Status() != 5 && car->Health() >= 250.0f && !(nv && Vehicles::Instance().IsMirror(*nv)) &&
        (car->GetPosition() - p).Length() < 60.0f) {
        game::CVector c = car->GetPosition();
        game::CMatrix* m = car->Matrix();
        g_spot.carModel = car->ModelIndex();
        g_spot.carX = c.x, g_spot.carY = c.y, g_spot.carZ = c.z;
        g_spot.carHeading = m ? std::atan2(-m->forward.x, m->forward.y) : 0.0f;
        g_spot.carHealth = car->Health();
        memcpy(g_spot.carColors, car->Colors(), 4);
    }
    g_hasSpot = true;
}
}  // namespace

void Update() {
    if (!g_failAfterLoad.empty()) Fail(std::exchange(g_failAfterLoad, std::string()));
    auto& net = Net();
    // report our status to the server (used for world hand-over and the player list)
    static int lastStatus = -1;
    int status = core::IsPlayerReady() ? STATUS_INGAME : (game::GameState() == game::GAME_STATE_IDLE ? STATUS_LOADING : STATUS_MENU);
    if (net.Online() && status != lastStatus) {
        Writer w(C_STATUS);
        w.U8((uint8_t)status);
        net.Send(CH_RELIABLE, w);
        lastStatus = status;
    }
    if (!net.Online()) lastStatus = -1;
    static bool wasOnline = false;
    bool online = net.Online();
    if (online && !wasOnline) {
        if (g_rejoining || g_rejoinUntil) LOGI("Rejoined the host");
        g_rejoinUntil = 0, g_rejoining = false;
        OnOnline();
    }
    if (!online && wasOnline && g_phase != Phase::Idle) {
        g_youngWorld.clear();
        SetPhase(Phase::Idle);
        g_error = net.FailReason();
        if (!g_isHosting && net.Dropped() && !g_rejoinArg.empty()) {
            g_rejoinUntil = NowMs() + 60000, g_rejoinAt = NowMs() + 3000;
            ui::TheChat().AddSystem(TR("Переподключаемся к хосту...", "Reconnecting to the host..."));
            LOGI("The connection dropped: rejoining for a minute");
        }
    }
    wasOnline = online;
    if (g_rejoinUntil && g_phase == Phase::Idle && !online && net.GetState() != Session::State::Connecting) {
        if (NowMs() >= g_rejoinUntil) {
            g_rejoinUntil = 0;
            LOGW("Rejoin gave up: %s", g_error.c_str());
            ui::TheChat().AddError(TR("Не удалось переподключиться к хосту. Если хост создал игру заново, попросите "
                                      "у него новый код.",
                                      "Could not reconnect to the host. If the host has created the game again, ask "
                                      "for a new code."));
        } else if (NowMs() >= g_rejoinAt) {
            JoinWith(g_rejoinArg, g_rejoinPort, g_rejoinPassword, true);
        }
    }
    // noted every frame while the first start lives, not only when a world comes
    bool firstStartLived = FirstStartLived();
    // a follower's: once the first start has lived, or a minute on if its new game never started
    if (!g_youngWorld.empty() && (firstStartLived || NowMs() - g_youngSince > 60000)) {
        std::vector<uint8_t> data = std::move(g_youngWorld);
        g_youngWorld.clear();
        LoadHostWorld(data);
    }
    // the screen went black for a reload of the host's world that is off now (the session dropped): back from black
    if (g_reloadFadeMs && (g_pendingWorld.empty() || g_phase != Phase::Playing) && core::IsPlayerReady()) {
        g_reloadFadeMs = 0;
        game::script::Cmd(0x016A).I(300).I(1).Run();  // DO_FADE in
    }

    switch (g_phase) {
        case Phase::StartingServer:
            if (!ServerProcessAlive()) {
                Fail(TR("Сервер не запустился: порт занят другой программой, или его остановил антивирус. "
                        "Подробности в файле coop\\server-data\\server.log (если игра стоит в Program Files, то в "
                        "%LOCALAPPDATA%\\SA-COOP\\server-data). Если файл пустой, добавьте папку игры в исключения "
                        "антивируса.",
                        "The server did not start: the port is in use, or an antivirus stopped it. For details see "
                        "coop\\server-data\\server.log (%LOCALAPPDATA%\\SA-COOP\\server-data if the game is in "
                        "Program Files). If the file is empty, add the game folder to the antivirus exclusions."));
                break;
            }
            if (NowMs() - g_phaseTime > 400) {
                net.Connect("127.0.0.1", g_port, Cfg().nickname, g_password, g_hostToken);
                SetPhase(Phase::Connecting);
                g_connectAttempts = 1;
            }
            break;
        case Phase::Connecting:
            if (net.GetState() == Session::State::Failed) {
                if (g_isHosting && g_connectAttempts < 5 && ServerProcessAlive()) {
                    ++g_connectAttempts;
                    net.Connect("127.0.0.1", g_port, Cfg().nickname, g_password, g_hostToken);
                } else if (g_rejoining) {
                    // an attempt of the way back: the next one in 5 s while the minute lasts, without a message each time
                    LOGI("Rejoin attempt failed: %s", net.FailReason().c_str());
                    g_rejoining = false;
                    g_error = net.FailReason();
                    net.Disconnect();
                    SetPhase(Phase::Idle);
                    g_rejoinAt = NowMs() + 5000;
                } else {
                    Fail(net.FailReason());
                }
            }
            break;
        case Phase::WaitingWorld:
            if (NowMs() - g_phaseTime > 120000 && net.WorldProgress() < 0 && !g_prologueWait && !g_worldNone)
                Fail(TR("Хост не прислал мир.", "The host did not send the world."));
            break;
        case Phase::LoadingWorld:
            break;
        case Phase::Playing:
            if (!g_pendingWorld.empty() && !net.IsHost()) {
                // The load holds the picture still for a second or so: players took it for a lag after every passed mission,
                // and behind a fade for a black screen out of nowhere. It waits for the next mission's start point, where the
                // screen goes dark for the mission anyway and the host's start waits for it, or ten minutes with no mission.
                // A world that is not our game's progress does not wait for a marker: the host loaded another save, and
                // the partner played the world it left for up to ten minutes, with another story and another game's
                // side jobs (18.11).
                const char* why = ReloadBlocker(NowMs() - g_pendingSince > 60000);
                if (!why && g_pendingProgress && !AtMissionMarker() && NowMs() - g_pendingSince < 600000)
                    why = "the next mission's start point";
                if (why) {
                    if (g_reloadFadeMs) g_reloadFadeMs = 0, game::script::Cmd(0x016A).I(300).I(1).Run();  // DO_FADE: not now
                    if (NowMs() - g_pendingToldMs > 30000) {
                        g_pendingToldMs = NowMs();
                        LOGI("The host's world waits: %s", why);
                    }
                    break;
                }
                // into black first: the load holds the picture still for a second or so, which players took for a lag
                if (!g_reloadFadeMs) {
                    g_reloadFadeMs = NowMs();
                    game::script::Cmd(0x016A).I(300).I(0).Run();  // DO_FADE out
                    break;
                }
                if (NowMs() - g_reloadFadeMs < 350) break;
                g_reloadFadeMs = 0;
                std::vector<uint8_t> data = std::move(g_pendingWorld);
                g_pendingWorld.clear();
                SaveSpot();
                SaveProfileNow();  // money, skills and look as they are now go on top of the new world
                ui::TheChat().AddSystem(g_pendingProgress
                                            ? TR("Хост продвинулся по сюжету. Загружаем его мир. Вы останетесь на "
                                                 "своём месте.",
                                                 "The host has moved on in the story. Loading their world. You will "
                                                 "stay where you are.")
                                            : TR("Мир хоста изменился. Загружаем его. Вы останетесь на своём месте.",
                                                 "The host's world has changed. Loading it. You will stay where you "
                                                 "are."));
                LoadHostWorld(data);
                if (g_phase != Phase::LoadingWorld) game::script::Cmd(0x016A).I(300).I(1).Run();  // it failed: back from black
            }
            break;
        default:
            break;
    }

    // host: deliver a fresh snapshot of the world when someone needs it. A new game's prologue is a mission and cannot
    // be saved: the host plays it alone, partners wait. Once it is over (CJ gets on the bike, still unsaveable) they
    // join in a new game of their own, and the first save goes to them.
    if (online && net.IsHost() && core::IsPlayerReady()) {
        bool prologue = core::InPrologue();
        if (prologue != g_prologue) {
            g_prologue = prologue;
            Writer w(prologue ? C_WORLD_NEWGAME : C_WORLD_FOLLOW);  // NEWGAME: the server's world is an older game's
            net.Send(CH_BULK, w);
            if (!prologue) g_worldUploadPending = g_afterPrologue = true;
            LOGI(prologue ? "New game: its prologue runs, partners wait for its end" : "The prologue is over: partners join");
        }
        // a new game launches its prologue in the first frames: no snapshot before it does
        if (g_worldUploadPending && !prologue && NowMs() - g_gameStartedAt > 5000 && NowMs() - g_snapshotTriedAt > 1000) {
            g_snapshotTriedAt = NowMs();
            std::vector<uint8_t> snap;
            if (core::SaveWorldSnapshot(snap)) {
                // the server passes the label on: "progress" loads at the next mission's start point, the others at once
                UploadWorld(snap, g_progressUpload ? "progress" : g_loadedUpload ? "host loaded" : "host snapshot");
                g_progressUpload = g_loadedUpload = false;
                g_worldUploadPending = g_keepSent = g_afterPrologue = false;
            } else if (g_afterPrologue && !g_keepSent) {  // the prologue's bike: who asks now joins in a new game
                Writer w(C_WORLD_FOLLOW);
                net.Send(CH_BULK, w);
                g_keepSent = true;
            } else if (!g_keepSent && (core::IsOnMission() || game::FindPlayerPed(0)->InVehicle())) {
                // no snapshot during a mission or in a vehicle: the stored world now, a fresh one once possible
                Writer w(C_WORLD_KEEP);
                net.Send(CH_BULK, w);
                g_keepSent = true;
            }
        }
    }
}

void RequestFreshWorld() {
    g_worldUploadPending = true;
    g_keepSent = false;  // a new request gets its own answer
}

// The server keeps us waiting for the host's game (it gives no stored world while the host is in the menu): no time
// limit then, as in the prologue. The partner gave up after 2 minutes, "the host never sent the world".
void OnWorldNone() {
    if (Net().IsHost()) return;
    g_worldNone = true;
    g_phaseTime = NowMs();
}

void OnHostInPrologue() {
    if (Net().IsHost() || g_prologueWait) return;
    g_prologueWait = true;
    g_pendingWorld.clear();  // the old game's progress is no world to load any more
    g_youngWorld.clear();
    g_hasSpot = false;
    g_phaseTime = NowMs();
    ui::TheChat().AddSystem(TR("Хост проходит пролог. Вы появитесь рядом с ним, когда CJ сядет на велосипед.",
                               "The host is playing the prologue. You will appear next to them when CJ gets on the "
                               "bike."));
}

void OnNewGameFromHost() {
    if (Net().IsHost()) return;
    ui::TheChat().AddSystem(TR("Хост прошёл пролог. Загружаемся. Вы появитесь рядом с ним.",
                               "The host has finished the prologue. Loading. You will appear next to them."));
    g_follower = true;
    g_prologueWait = false;
    core::StartNewGame();
    SetPhase(Phase::LoadingWorld);
}

bool IsFollower() { return g_follower && Net().Online() && !Net().IsHost(); }

bool PhoneHost() { return Net().PhoneHost() && !Net().IsHost(); }

// Our own world's story threads under a phone host's story values (24.11). They read the story's values and, on the
// host's (further on), did their steps once and ended: INT, which starts INTRO1, ends on $447 = 2 (both its missions
// passed), FLOW adds its start points and threads and ends, OPENUP opens the cities and ends, the MOB_* phone calls ring
// once; after the session our own world had none of them and its story stopped where it was. Standing still they keep
// their place for our own story, and a save of ours made meanwhile has them as they were. They are the threads that start
// the story's missions (the host's are the story meanwhile: CanPlayerStartMission), FLOW, INTROST, HELP, OPENUP, KEYCARD
// and the story's phone calls, found by the story's values they read and their ends (main.scm). Missions, side
// activities and the world's systems (the airports, the entrances, the properties, the collectibles, the gyms) run.
bool g_hostStoryOn = false;
void SetHostStoryOn(bool on) { g_hostStoryOn = on; }
bool HoldsOwnStory(const void* script) {
    static const char* const kOwnStory[] = {
        "int", "sweet", "crash", "ryder", "smoke", "strap", "cesar", "la1fin", "bcrash", "cat", "tru", "bcesar", "garage",
        "scrash", "wuzi", "synd", "steal", "zero", "desert", "casino", "vcrash", "doc", "heist", "mansion", "grove", "riot",
        "flow", "introst", "help", "openup", "keycard",
        "mob_la1", "mob_la2", "mob_cat", "mob_sf", "mob_veg", "mob_ran", "mob_gf",
    };
    if (!g_hostStoryOn || !PhoneHost() || game::ScriptMissionFlag(script)) return false;  // m_bIsMission: missions run
    const char* name = game::ScriptLabel(script);
    for (const char* n : kOwnStory)
        if (!strncmp(name, n, 8)) return true;
    return false;
}

bool InHostWorld() { return Net().Online() && g_phase == Phase::Playing && !g_prologueWait; }
bool HostWorldWaiting() { return !g_pendingWorld.empty(); }
bool HostWorldLoading() { return g_reloadFadeMs != 0 || g_phase == Phase::LoadingWorld; }

bool InSharedWorld() { return Net().Online() && (Net().IsHost() || InHostWorld()); }

// The story moved on in the host's game (a mission passed, the call that unlocks something after it): a new
// snapshot goes to the partners already playing, who load it, staying where they are.
void WorldProgressed() {
    if (!Net().Online() || !Net().IsHost()) return;
    g_worldUploadPending = g_progressUpload = true;
    LOGI("Story progress: the partners get the world again");
}

bool TakeSavedSpot(SavedSpot& out) {
    if (!g_hasSpot) return false;
    out = g_spot;
    g_hasSpot = false;
    return true;
}


namespace {
#pragma pack(push, 1)
struct ScmSizes {  // the story's sizes in main.scm's header and in a save (CTheScripts::Save), in this order
    uint32_t main, largestMission;
    uint16_t missions, exclusiveMissions;
    uint32_t largestMissionLocals;
};
#pragma pack(pop)

// The game puts a save's running scripts at their places in main.scm and never checks that the save comes from the same
// main.scm (CTheScripts::Load reads the sizes and drops them): a save of another main.scm crashes it in the first
// scripts it runs. The save must have this game's sizes: those of its loaded main.scm, or of one it may load.
bool SameMainScm(const std::vector<uint8_t>& save) {
    auto inSave = [&](const ScmSizes& s) {
        auto b = (const uint8_t*)&s;
        return std::search(save.begin(), save.end(), b, b + sizeof s) != save.end();
    };
    if (game::Ref<uint32_t>(0xA444C4) &&  // CTheScripts::MainScriptSize: the game has loaded its main.scm
        inSave({game::Ref<uint32_t>(0xA444C4), game::Ref<uint32_t>(0xA444C0), game::Ref<uint16_t>(0xA444BC),
                game::Ref<uint16_t>(0xA444B8), game::Ref<uint32_t>(0xA444B4)}))
        return true;
    std::vector<std::wstring> files = {Cfg().gameDir + L"data\\script\\main.scm"};
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(Cfg().gameDir + L"modloader", ec), end; !ec && it != end; it.increment(ec))
        if (!_wcsicmp(it->path().filename().c_str(), L"main.scm")) files.push_back(it->path().wstring());
    bool known = false;
    uint32_t globalsBytes = 0;
    for (const auto& f : files) {
        std::vector<uint8_t> scm;
        size_t pos = 0;  // main.scm opens with GOTOs over its variables and its models, to the missions' segment
        bool ok = ReadFileBytes(f, scm);
        uint32_t firstTarget = 0;
        for (int i = 0; i < 2 && ok; ++i) {
            ok = pos + 7 <= scm.size() && !memcmp(&scm[pos], "\x02\x00\x01", 3);
            if (ok) {
                pos = *(const uint32_t*)&scm[pos + 3];
                if (i == 0) firstTarget = (uint32_t)pos;
            }
        }
        ScmSizes s;
        if (!ok || pos + 8 + sizeof s > scm.size()) continue;
        memcpy(&s, &scm[pos + 8], sizeof s);  // past the segment's GOTO and its number
        if (inSave(s)) return true;
        known = true;
        globalsBytes = firstTarget;
    }
    if (!known) return true;
    // A build that normalises script offsets to PC 1.0's layout (sa_modern's MainScriptCodeDelta) makes a world from
    // a differently compiled main.scm safe to load when the global variable area, which SA:COOP's synced script
    // state addresses by offset, is the same. The save's SCRIPTS block starts with NumberOfBytesForGlobalVariables
    // right after its BLOCK tag; accept it when it matches this game's main.scm globals size.
    if (globalsBytes && save.size() > 9) {
        auto tag = std::search(save.begin() + 1, save.end(), (const uint8_t*)"BLOCK", (const uint8_t*)"BLOCK" + 5);
        if (tag != save.end() && (size_t)(save.end() - tag) >= 9) {
            uint32_t savedGlobals = 0;
            memcpy(&savedGlobals, &*(tag + 5), 4);
            if (savedGlobals == globalsBytes) return true;
        }
    }
    return false;
}

// The game's loader takes a save's counts, sizes, handles and script offsets as they are: a host's world is walked first
// as it would read it (the security check of 09.12.2026: a stranger's host from the list of open games could write over
// the game's memory of whoever joined). A world of another game's limits fails here too, and one of the same modded game
// may (issue #218): a player who knows the host may load it all the same.
const char* WorldUnfit() {
    g_worldRefused = g_rejoinArg != Cfg().listedCode || steam::RouteFor(g_rejoinArg);
    if (g_worldRefused)
        return TR("Мир хоста не подходит к вашей игре. Скорее всего, у вас разные версии игры или разные моды. Если "
                  "вы знаете хоста, нажмите «Загрузить всё равно» в окне F9.",
                  "The host's world does not match your game. You probably have different game versions or different "
                  "mods. If you know the host, press \"Load anyway\" in the F9 window.");
    return TR("Мир хоста не подходит к вашей игре и не загрузится. У вас и у хоста должны быть одинаковая версия "
              "игры и одинаковые моды.",
              "The host's world does not match your game and will not load. You and the host need the same game "
              "version and the same mods.");
}
bool WorldFits(const std::vector<uint8_t>& data) {
    save::Room room = game::SaveRoom();
    std::string why = save::Check(data, room);
    if (!why.empty())
        LOGW("The host's world is %s: %s (here: tags %u, pools %u/%u/%u/%u, doors %u, resources %u)",
             g_trustWorld ? "unfit, loaded at the player's word" : "refused", why.c_str(), room.tags,
             room.pedPool, room.objectPool, room.buildingPool, room.dummyPool, room.enexPool, room.resources);
    return why.empty() || g_trustWorld;
}
std::vector<uint8_t> g_hostGarages;  // partner: which of the host's garages each of ours is; empty: the same ones
// the garages only the host's game has are taken out of its world (save::DropGarages)
bool FitGarages(std::vector<uint8_t>& data) {
    g_hostGarages.clear();
    if (!save::DropGarages(data, game::SaveRoom(), game::GarageNames(), g_hostGarages)) return false;
    LOGI("The host's world has garages this game has not: %zu of them kept, the others left out", g_hostGarages.size());
    return true;
}
// the game has its own world data: models, pools and tags come with CGame::Initialise, after the main menu's first game
bool GameHasWorld() { return game::PedPool() && game::ModelInfoOf(0); }

void LoadHostWorld(std::vector<uint8_t> data) {
    if (!SameMainScm(data)) {  // before the check, which fails such a world too: this says what is wrong
        Fail(TR("Мир хоста не загрузится: ваш файл data\\script\\main.scm отличается от файла хоста. У вас и у хоста "
                "должны быть одинаковая версия игры и одинаковые моды на сюжет.",
                "The host's world will not load: your data\\script\\main.scm differs from the host's. You both need "
                "the same game version and the same story mods."));
        return;
    }
    bool checked = GameHasWorld();
    if (checked) FitGarages(data);
    if (checked && !WorldFits(data)) return Fail(WorldUnfit());
    EnsureDirectory(Cfg().coopDir + L"world");
    std::wstring path = PartnerWorldPath();
    // An antivirus holding the file a moment, a folder with no write access (a game in Program Files, Windows' controlled
    // folder access): a few tries, then the user's own folder.
    bool written = false;
    for (int i = 0; i < 5 && !written; ++i) {
        written = WriteFileBytes(path, data.data(), data.size());
        if (!written) {
            LOGW("The world save did not go to %s (error %lu)", WideToUtf8(path).c_str(), GetLastError());
            Sleep(100);
        }
    }
    wchar_t local[MAX_PATH];
    if (DWORD n = written ? 0 : GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH); n && n < MAX_PATH) {
        std::wstring dir = std::wstring(local) + L"\\SA-COOP\\world\\";
        EnsureDirectory(dir);
        path = dir + L"partner_world.b";
        written = WriteFileBytes(path, data.data(), data.size());
        LOGI("The world save goes to %s instead: %s", WideToUtf8(path).c_str(), written ? "written" : "failed too");
    }
    if (!written) {
        Fail(TR("Не удалось записать мир хоста на диск.", "Could not write the host's world to the disk."));
        return;
    }
    ui::TheChat().AddSystem(g_follower ? TR("Пролог пройден. Загружаем мир хоста...",
                                            "The prologue is over. Loading the host's world...")
                                       : TR("Мир хоста получен. Загружаем...", "The host's world has arrived. Loading..."));
    g_follower = g_prologueWait = false;
    g_uncheckedWorld = checked ? L"" : path;
    if (!core::LoadSaveFile(path)) {
        g_uncheckedWorld.clear();
        Fail(TR("Мир хоста не загрузился. Скорее всего, у вас разные версии игры или разные моды.",
                "The host's world did not load. You probably have different game versions or different mods."));
        return;
    }
    SetPhase(Phase::LoadingWorld);
}
}  // namespace

bool LoadMayStart() {
    if (g_uncheckedWorld.empty()) return true;
    std::wstring path = std::move(g_uncheckedWorld);
    g_uncheckedWorld.clear();
    std::vector<uint8_t> data;
    bool read = ReadFileBytes(path, data);
    if (read && FitGarages(data) && !WriteFileBytes(path, data.data(), data.size())) read = false;
    if (read && WorldFits(data)) return true;
    g_failAfterLoad = WorldUnfit();  // the game says the load failed and starts over; the session ends next frame
    return false;
}

int HostGarage(int own) {
    if (Net().IsHost() || g_hostGarages.empty()) return own;
    return own >= 0 && own < (int)g_hostGarages.size() ? g_hostGarages[own] : -1;
}
int OwnGarage(int host) {
    if (Net().IsHost() || g_hostGarages.empty()) return host;
    auto it = std::find(g_hostGarages.begin(), g_hostGarages.end(), host);
    return it != g_hostGarages.end() ? (int)(it - g_hostGarages.begin()) : -1;
}

void OnWorldReceived(const std::vector<uint8_t>& data, bool progress) {
    if (Net().IsHost()) return;
    g_worldNone = false;
    if (g_phase == Phase::Playing && core::IsPlayerReady() && !g_follower) {  // at a safe moment (Update)
        g_pendingWorld = data;
        g_pendingProgress = progress;
        g_pendingSince = g_pendingToldMs = NowMs();
        LOGI(progress ? "The host's world came again (its progress, or a fresh one after the stored one): kept for the next mission's start point"
                      : "Another world of the host came (it loaded a save): loads as soon as nothing holds it");
        return;
    }
    if (g_follower && !FirstStartLived()) {  // its own new game is the first start and has only begun
        if (g_youngWorld.empty()) LOGI("The host's world came in the game's first seconds: it loads once the first start has lived %u ms", kFirstStartMs);
        g_youngWorld = data;
        g_youngSince = NowMs();
        return;
    }
    LoadHostWorld(data);
}

void OnGameStarted() {
    g_gameStartedAt = NowMs();
    g_startedGameMs = game::TimeMs();
    g_prologue = g_afterPrologue = g_progressUpload = false;  // another world: its own story, no progress of the one left
    if (g_phase == Phase::LoadingWorld || (Net().Online() && g_phase != Phase::Playing)) SetPhase(Phase::Playing);
    // the host's save carries the host's wanted level: the partner starts without it
    if (Net().Online() && !Net().IsHost()) game::script::Cmd(0x0110).I(0).Run();  // CLEAR_WANTED_LEVEL
    if (Net().Online() && Net().IsHost()) g_worldUploadPending = g_loadedUpload = true;
}

void OnGameShutdown() {
    if (g_phase == Phase::Playing) SetPhase(Phase::LoadingWorld);
}

void OnGameExit() { StopServerProcess(); }

}  // namespace coop::flow
