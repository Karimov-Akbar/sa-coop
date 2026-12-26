#include "shared/lib/steam/Steam.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>
#include <set>

#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/lib/steam/NoOverlay.h"

namespace coop::steam {

namespace {

// The flat API of steam_api.dll of the Steamworks SDK 1.6x: cdecl on 32 bits, interfaces by their versions. Callback
// structures are checked by their size before they are read: another DLL with other layouts is refused, not misread.
using HSteamPipe = int32_t;
using SteamAPICall = uint64_t;
struct CallbackMsg {
    int32_t user;
    int32_t callback;
    uint8_t* param;
    int32_t size;
};

constexpr int kLobbyJoinRequested = 333;  // GameLobbyJoinRequested_t {lobby, friend}: 16 bytes
constexpr int kLobbyEnter = 504;          // LobbyEnter_t {lobby, permissions, locked, response}: 24 bytes
constexpr int kLobbyCreated = 513;        // LobbyCreated_t {result, lobby}: 16 bytes
constexpr int kCallCompleted = 703;       // SteamAPICallCompleted_t {call, callback, size}: 16 bytes
constexpr int kSessionRequest = 1251;     // SteamNetworkingMessagesSessionRequest_t {identity}: 136 bytes
constexpr int kSessionFailed = 1252;      // SteamNetworkingMessagesSessionFailed_t
constexpr int kIdentitySize = 136;        // SteamNetworkingIdentity: type, size, the 128-byte union at 8
constexpr int kIdentitySteamId = 16;      // k_ESteamNetworkingIdentityType_SteamID
// SteamNetworkingMessage_t::m_identityPeer on 32 bits, right after data, size and connection: SteamNetworkingIdentity is
// packed to 1 byte. Read at 16 (as if 8-aligned), the sender came out as (8, its account) and every message was dropped:
// no friend ever got in through Steam (10.12).
constexpr int kPeerAt = 12;
constexpr int kSendFlags = 1 | 32;        // unreliable, no Nagle (ENet orders and resends itself), restart a broken session
constexpr int kLobbyPrivate = 0;          // k_ELobbyTypePrivate: only the invited join, nobody finds it

#define STEAM_FN(name, ...)       \
    using name##Fn = __VA_ARGS__; \
    name##Fn name = nullptr;
struct Api {
    HMODULE dll = nullptr;
    STEAM_FN(initFlat, int(__cdecl*)(char*))
    STEAM_FN(isRunning, bool(__cdecl*)())
    STEAM_FN(shutdown, void(__cdecl*)())
    STEAM_FN(pipe, HSteamPipe(__cdecl*)())
    STEAM_FN(dispatchInit, void(__cdecl*)())
    STEAM_FN(runFrame, void(__cdecl*)(HSteamPipe))
    STEAM_FN(nextCallback, bool(__cdecl*)(HSteamPipe, CallbackMsg*))
    STEAM_FN(freeCallback, void(__cdecl*)(HSteamPipe))
    STEAM_FN(callResult, bool(__cdecl*)(HSteamPipe, SteamAPICall, void*, int, int, bool*))
    STEAM_FN(matchmakingIface, void*(__cdecl*)())
    STEAM_FN(friendsIface, void*(__cdecl*)())
    STEAM_FN(userIface, void*(__cdecl*)())
    STEAM_FN(utilsIface, void*(__cdecl*)())
    STEAM_FN(messagesIface, void*(__cdecl*)())
    STEAM_FN(netUtilsIface, void*(__cdecl*)())
    STEAM_FN(createLobby, SteamAPICall(__cdecl*)(void*, int, int))
    STEAM_FN(joinLobby, SteamAPICall(__cdecl*)(void*, uint64_t))
    STEAM_FN(leaveLobby, void(__cdecl*)(void*, uint64_t))
    STEAM_FN(setLobbyData, bool(__cdecl*)(void*, uint64_t, const char*, const char*))
    STEAM_FN(getLobbyData, const char*(__cdecl*)(void*, uint64_t, const char*))
    STEAM_FN(lobbyOwner, uint64_t(__cdecl*)(void*, uint64_t))
    STEAM_FN(lobbyMembers, int(__cdecl*)(void*, uint64_t))
    STEAM_FN(lobbyMember, uint64_t(__cdecl*)(void*, uint64_t, int))
    STEAM_FN(inviteDialog, void(__cdecl*)(void*, uint64_t))
    STEAM_FN(personaName, const char*(__cdecl*)(void*))
    STEAM_FN(friendName, const char*(__cdecl*)(void*, uint64_t))
    STEAM_FN(steamId, uint64_t(__cdecl*)(void*))
    STEAM_FN(overlayEnabled, bool(__cdecl*)(void*))
    STEAM_FN(sendToUser, int(__cdecl*)(void*, const void*, const void*, uint32_t, int, int))
    STEAM_FN(receive, int(__cdecl*)(void*, int, void**, int))
    STEAM_FN(acceptSession, bool(__cdecl*)(void*, const void*))
    STEAM_FN(closeSession, bool(__cdecl*)(void*, const void*))
    STEAM_FN(releaseMessage, void(__cdecl*)(void*))
    STEAM_FN(setSteamId64, void(__cdecl*)(void*, uint64_t))
    STEAM_FN(initRelay, void(__cdecl*)(void*))
};
#undef STEAM_FN

std::recursive_mutex g_lock;  // the callbacks on the game's thread and the bridges' sends on theirs
Api g_api;
bool g_ready = false, g_told = false;
uint64_t g_retryAt = 0;  // Steam started after the game: looked for again a minute later
// Every SteamAPI_InitFlat that fails leaves 32 MB of the game's address space reserved (Steam's client loads and goes, its
// block stays): once a minute without Steam, the game was out of memory after 55 minutes (23.12). So it is tried again
// only while Steam runs, and 4 times at most (then 2, 4 and 8 minutes apart: a login may take its time) until Steam restarts.
constexpr int kMaxRetries = 4;
int g_retries = 0;
uint64_t g_initAt = 0;    // the next SteamAPI_InitFlat; g_retryAt is the next look at whether Steam runs
DWORD g_steamPid = 0;     // of the Steam the retries were counted for

DWORD SteamPid() {
    DWORD pid = 0, size = sizeof pid;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, nullptr, &pid, &size);
    return pid;
}
HSteamPipe g_pipe = 0;
void *g_matchmaking = nullptr, *g_friends = nullptr, *g_user = nullptr, *g_utils = nullptr, *g_messages = nullptr;
uint64_t g_me = 0;
bool g_layoutBad = false;  // a message's peer was not where this build reads it: the DLL is another one

// the hosted game's lobby
uint64_t g_lobby = 0;
SteamAPICall g_creating = 0;
uint64_t g_createAt = 0;  // a lobby Steam did not make (it is offline) is asked for again after a while, not every frame
std::string g_code, g_password;
int g_places = 4;
std::set<uint64_t> g_members;
uint64_t g_membersAt = 0;
// a friend's lobby this player is joining: LobbyEnter_t comes as the call's result and as a callback, the first counts
uint64_t g_joining = 0, g_joined = 0;
SteamAPICall g_joinCall = 0;
std::function<void(const Invite&)> g_onInvite;
std::vector<Invite> g_invites;  // handed to the mod after the lock
std::set<uint64_t> g_refused;  // sessions asked by players of no lobby of ours (told in the log once)

// The start failed in the game with "No SteamUser023" while Steam ran logged in, and the same code with the same files
// started as Spacewar outside the game (10.12): what stands for Steam in the game's process goes to the log, once.
// "No SteamUser023" is the first name steam_api.dll asks steamclient.dll about (Steam_IsKnownInterface).
void TellWhy() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{};
        me.dwSize = sizeof me;
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
            std::wstring name = me.szModule;
            for (auto& c : name) c = (wchar_t)towlower(c);
            if (name.find(L"steam") == std::wstring::npos && name.find(L"tier0") == std::wstring::npos &&
                name.find(L"vstdlib") == std::wstring::npos && name.find(L"overlay") == std::wstring::npos)
                continue;
            LOGI("Steam: in the game %s at %p (%lu bytes)", WideToUtf8(me.szExePath).c_str(), (void*)me.modBaseAddr,
                 (unsigned long)me.modBaseSize);
            using KnownFn = bool(__cdecl*)(const char*);
            if (auto known = (KnownFn)GetProcAddress(me.hModule, "Steam_IsKnownInterface"))
                LOGI("Steam:   it knows SteamUser023 %d, SteamClient023 %d, SteamClient017 %d", known("SteamUser023"),
                     known("SteamClient023"), known("SteamClient017"));
        }
        CloseHandle(snap);
    }
    char dir[MAX_PATH] = {};
    GetDllDirectoryA(MAX_PATH, dir);
    LOGI("Steam: the DLL directory is '%s'", dir);
    for (const char* v : {"SteamAppId", "SteamGameId", "SteamClientLaunch", "SteamOverlayGameId", "SteamTenfoot", "SteamEnv"}) {
        char value[128] = {};
        if (GetEnvironmentVariableA(v, value, sizeof value)) LOGI("Steam: %s=%s", v, value);
    }
}

template <class F>
bool Resolve(F& fn, const char* name) {
    fn = (F)GetProcAddress(g_api.dll, name);
    if (!fn) LOGW("Steam: steam_api.dll has no %s", name);
    return fn != nullptr;
}

void Identity(uint8_t (&buf)[kIdentitySize], uint64_t id) {
    memset(buf, 0, sizeof buf);
    g_api.setSteamId64(buf, id);
}

void PutLobbyData() {
    if (!g_lobby) return;
    g_api.setLobbyData(g_matchmaking, g_lobby, "sacoop", COOP_VERSION_STR);
    g_api.setLobbyData(g_matchmaking, g_lobby, "protocol", std::to_string((unsigned)kProtocolVersion).c_str());
    g_api.setLobbyData(g_matchmaking, g_lobby, "code", g_code.c_str());
    g_api.setLobbyData(g_matchmaking, g_lobby, "password", g_password.c_str());
}

// the game of the lobby we are in, as its host wrote it there
void TakeInvite(uint64_t lobby) {
    Invite inv;
    auto data = [lobby](const char* key) {
        const char* v = g_api.getLobbyData(g_matchmaking, lobby, key);
        return std::string(v ? v : "");
    };
    inv.code = data("code"), inv.password = data("password");
    inv.protocol = atoi(data("protocol").c_str());
    inv.host = g_api.lobbyOwner(g_matchmaking, lobby);
    inv.closed = inv.host == g_me;  // the host left it: Steam makes a member still there the owner
    LOGI("Steam: in the friend's lobby (SA:COOP %s, protocol %d%s)", data("sacoop").c_str(), inv.protocol, inv.closed ? ", its host is gone" : "");
    g_invites.push_back(inv);
}

void Entered(uint64_t lobby, uint32_t response) {
    if (lobby != g_joining) return;  // our own lobby, made by HostLobby
    g_joining = 0;
    if (response != 1) {  // k_EChatRoomEnterResponseSuccess
        LOGW("Steam: the friend's lobby did not take us (%u)", response);
        Invite none;
        none.closed = true;
        g_invites.push_back(none);
        return;
    }
    g_joined = lobby;
    TakeInvite(lobby);
}

void JoinInvited(uint64_t lobby) {
    if (!lobby || lobby == g_lobby) return;
    if (lobby == g_joined) {  // invited again after a join that failed or a game left: we are its member still
        LOGI("Steam: an invite accepted, to the lobby we are in");
        TakeInvite(lobby);
        return;
    }
    if (g_joined) g_api.leaveLobby(g_matchmaking, g_joined), g_joined = 0;
    g_joining = lobby;
    g_joinCall = g_api.joinLobby(g_matchmaking, lobby);
    LOGI("Steam: an invite accepted, joining the lobby");
}

void Handle(const CallbackMsg& cb) {
    auto sized = [&cb](int size) {
        if (cb.size == size) return true;
        LOGW("Steam: callback %d of %d bytes, not %d: not read", cb.callback, cb.size, size);
        return false;
    };
    uint64_t lobby = 0;
    switch (cb.callback) {
    case kLobbyJoinRequested:  // the player accepted a friend's invite in Steam
        if (!sized(16)) return;
        memcpy(&lobby, cb.param, 8);
        JoinInvited(lobby);
        return;
    case kLobbyEnter: {
        if (!sized(24)) return;
        uint32_t response = 0;
        memcpy(&lobby, cb.param, 8);
        memcpy(&response, cb.param + 16, 4);
        Entered(lobby, response);
        return;
    }
    case kCallCompleted: {
        if (!sized(16)) return;
        SteamAPICall call = 0;
        int32_t expected = 0;
        memcpy(&call, cb.param, 8);
        memcpy(&expected, cb.param + 8, 4);
        bool failed = false;
        if (expected == kLobbyEnter && call == g_joinCall) {
            g_joinCall = 0;
            uint8_t entered[24] = {};
            if (g_api.callResult(g_pipe, call, entered, sizeof entered, kLobbyEnter, &failed) && !failed) {
                uint32_t response = 0;
                memcpy(&lobby, entered, 8);
                memcpy(&response, entered + 16, 4);
                Entered(lobby, response);
            } else if (g_joining) {
                Entered(g_joining, 0);  // Steam could not ask the lobby
            }
            return;
        }
        if (expected != kLobbyCreated) return;
        uint8_t created[16] = {};
        if (!g_api.callResult(g_pipe, call, created, sizeof created, kLobbyCreated, &failed) || failed) {
            if (call == g_creating) g_creating = 0, LOGW("Steam: the lobby was not made");
            return;
        }
        int32_t result = 0;
        memcpy(&result, created, 4);
        memcpy(&lobby, created + 8, 8);
        if (call != g_creating) {  // asked for a game that ended meanwhile
            if (result == 1) g_api.leaveLobby(g_matchmaking, lobby);
            return;
        }
        g_creating = 0;
        if (result != 1) {  // k_EResultOK
            LOGW("Steam: the lobby was not made (%d)", result);
            return;
        }
        g_lobby = lobby;
        PutLobbyData();
        LOGI("Steam: the game's lobby is made, friends can be invited");
        return;
    }
    case kSessionRequest: {  // a player's game opens a session with ours: only members of our lobby
        if (!sized(kIdentitySize)) return;
        int32_t type = 0;
        uint64_t from = 0;
        memcpy(&type, cb.param, 4);
        memcpy(&from, cb.param + 8, 8);
        g_membersAt = 0;  // a friend who entered the lobby a moment ago
        if (type == kIdentitySteamId && g_lobby && InLobby(from)) {
            g_api.acceptSession(g_messages, cb.param);
        } else if (g_refused.insert(from).second) {
            LOGW("Steam: a session asked by a player of no lobby of ours, not taken");
        }
        return;
    }
    case kSessionFailed:
        LOGW("Steam: a session with a player failed");
        return;
    default:
        return;
    }
}

bool Started();

// Steam's overlay comes in with SteamAPI_Init: steam_api.dll loads the Steam folder's gameoverlayrenderer.dll itself when
// none is in the process (REA 13.12, the end of its init: LoadLibraryExW, then LoadLibraryExA, then once more by name, all
// through its two imports of KERNEL32). In a player's game the main thread ran out of its stack in it a second later, in
// the game's RenderWare start-up (C00000FD under a CRT write of gameoverlayrenderer.dll, 1.9 MB of stack deep, the same
// frames each time: 15 records on 11.12, two starts on 13.12); with Steam closed the game ran. Why it recurses there is not
// known (the record holds the stack's last 4 KB). A start that brings it in leaves coop\steam_overlay.txt
// (our process id) till the game has lived 10 s into its menu. One still there at the next start, of a process gone,
// turns the overlay off for good ([steam] overlay = 0): steam_api.dll's two imports then refuse it, and the invites go
// through Steam's friends window (steamjoin::Invite says so). The refusal: NoOverlay.h.
bool g_marked = false;      // our start wrote the mark
uint64_t g_overlayAt = 0;   // the overlay came in with it: the mark goes 10 s into the menu
bool g_overlayOff = false;  // turned off at this start
bool g_overlayChecked = false;

std::wstring OverlayMark() { return Cfg().coopDir + L"steam_overlay.txt"; }
bool OverlayIn() { return GetModuleHandleW(L"gameoverlayrenderer.dll") != nullptr; }

bool ProcessRuns(DWORD pid) {
    HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    DWORD code = 0;
    bool runs = h && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    if (h) CloseHandle(h);
    return runs;
}

// once a game, before the first SteamAPI_Init: a mark of a start that did not live is the overlay's last
void CheckOverlayMark() {
    if (std::exchange(g_overlayChecked, true) || !Cfg().steamOverlay || OverlayIn()) return;
    std::wstring mark = OverlayMark();
    if (!FileExists(mark)) return;
    DWORD pid = 0;
    if (FILE* f = _wfopen(mark.c_str(), L"rb")) {
        if (fscanf(f, "%lu", &pid) != 1) pid = 0;
        fclose(f);
    }
    if (pid != GetCurrentProcessId() && ProcessRuns(pid)) return;  // another window of this folder, just started
    DeleteFileW(mark.c_str());
    Cfg().steamOverlay = false;
    g_overlayOff = true;
    Ini ini;
    ini.Load(Cfg().iniPath);
    ini.Set("steam", "overlay", "0");
    ini.Save(Cfg().iniPath);
    LOGW("Steam: the last start that brought Steam's overlay in did not live into the menu: the overlay is off from now "
         "on ([steam] overlay = 0)");
}

// the overlay may come in with this SteamAPI_Init (it is loaded at its end, after a working pipe and user)
void MarkOverlay() {
    if (g_marked || !Cfg().steamOverlay || OverlayIn()) return;
    if (FILE* f = _wfopen(OverlayMark().c_str(), L"wb")) {
        fprintf(f, "%lu\n", GetCurrentProcessId());
        fclose(f);
        g_marked = true;
    }
}
void OverlayCame() {
    if (!g_marked || g_overlayAt) return;
    if (OverlayIn()) {
        g_overlayAt = NowMs();
        LOGI("Steam: its overlay came in, marked till the game lives 10 s into its menu");
    } else {
        DeleteFileW(OverlayMark().c_str());
        g_marked = false;
    }
}
void Unmark() {
    if (!std::exchange(g_marked, false)) return;
    g_overlayAt = 0;
    DeleteFileW(OverlayMark().c_str());
}

}  // namespace

void OverlayLived() {
    if (!g_overlayAt || NowMs() - g_overlayAt < 10000) return;
    Unmark();
    LOGI("Steam: the game lives with its overlay, the mark is gone");
}

bool OverlayTurnedOff() { return g_overlayOff; }

bool Start() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_ready || NowMs() < g_retryAt) return g_ready;
    g_retryAt = NowMs() + 60000;
    std::wstring dll = Cfg().coopDir + L"steam_api.dll";
    if (!FileExists(dll)) {
        if (!std::exchange(g_told, true)) LOGI("Steam: no coop\\steam_api.dll, the Steam way is off");
        return false;
    }
    if (g_api.dll) {  // loaded, Steam was not running then
        if (!g_api.isRunning()) return false;
        if (DWORD pid = SteamPid(); pid != g_steamPid) g_steamPid = pid, g_retries = 0, g_initAt = 0;
        if (g_retries >= kMaxRetries || NowMs() < g_initAt) return false;
        g_initAt = NowMs() + (60000ull << ++g_retries);
        char err[1024] = {};
        MarkOverlay();
        int r = g_api.initFlat(err);
        OverlayCame();
        if (r != 0) LOGI("Steam: runs, but did not start here (%d: %s), try %d of %d", r, err, g_retries, kMaxRetries);
        return r == 0 && Started();
    }
    CheckOverlayMark();
    // Spacewar (Valve's test application): Steam takes the AppID of a game it did not start from these
    SetEnvironmentVariableW(L"SteamAppId", L"480");
    SetEnvironmentVariableW(L"SteamGameId", L"480");
    g_api.dll = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_api.dll) {
        LOGW("Steam: steam_api.dll did not load (%lu)", GetLastError());
        return false;
    }
    int missing = 0;  // every one told in the log
    missing += !Resolve(g_api.initFlat, "SteamAPI_InitFlat");
    missing += !Resolve(g_api.isRunning, "SteamAPI_IsSteamRunning");
    missing += !Resolve(g_api.shutdown, "SteamAPI_Shutdown");
    missing += !Resolve(g_api.pipe, "SteamAPI_GetHSteamPipe");
    missing += !Resolve(g_api.dispatchInit, "SteamAPI_ManualDispatch_Init");
    missing += !Resolve(g_api.runFrame, "SteamAPI_ManualDispatch_RunFrame");
    missing += !Resolve(g_api.nextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    missing += !Resolve(g_api.freeCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    missing += !Resolve(g_api.callResult, "SteamAPI_ManualDispatch_GetAPICallResult");
    missing += !Resolve(g_api.matchmakingIface, "SteamAPI_SteamMatchmaking_v009");
    missing += !Resolve(g_api.friendsIface, "SteamAPI_SteamFriends_v018");
    missing += !Resolve(g_api.userIface, "SteamAPI_SteamUser_v023");
    missing += !Resolve(g_api.utilsIface, "SteamAPI_SteamUtils_v011");
    missing += !Resolve(g_api.messagesIface, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
    missing += !Resolve(g_api.netUtilsIface, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004");
    missing += !Resolve(g_api.createLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    missing += !Resolve(g_api.joinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    missing += !Resolve(g_api.leaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    missing += !Resolve(g_api.setLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    missing += !Resolve(g_api.getLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    missing += !Resolve(g_api.lobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    missing += !Resolve(g_api.lobbyMembers, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    missing += !Resolve(g_api.lobbyMember, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    missing += !Resolve(g_api.inviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");
    missing += !Resolve(g_api.personaName, "SteamAPI_ISteamFriends_GetPersonaName");
    missing += !Resolve(g_api.friendName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    missing += !Resolve(g_api.steamId, "SteamAPI_ISteamUser_GetSteamID");
    missing += !Resolve(g_api.overlayEnabled, "SteamAPI_ISteamUtils_IsOverlayEnabled");
    missing += !Resolve(g_api.sendToUser, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    missing += !Resolve(g_api.receive, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    missing += !Resolve(g_api.acceptSession, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    missing += !Resolve(g_api.closeSession, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
    missing += !Resolve(g_api.releaseMessage, "SteamAPI_SteamNetworkingMessage_t_Release");
    missing += !Resolve(g_api.setSteamId64, "SteamAPI_SteamNetworkingIdentity_SetSteamID64");
    missing += !Resolve(g_api.initRelay, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
    if (missing) {
        FreeLibrary(g_api.dll);
        g_api = Api{};
        return false;
    }
    if (!Cfg().steamOverlay && !nooverlay::Refuse(g_api.dll))
        LOGW("Steam: steam_api.dll's LoadLibraryExW and LoadLibraryExA not found: its overlay may come in");
    char err[1024] = {};
    MarkOverlay();
    int r = g_api.initFlat(err);
    OverlayCame();
    if (r != 0) {  // k_ESteamAPIInitResult_OK
        if (!std::exchange(g_told, true)) {
            LOGI("Steam: not started (%d: %s): Steam is not running, or not logged in", r, err);
            TellWhy();
        }
        return false;
    }
    if (!Cfg().steamOverlay)
        LOGI("Steam: no overlay as coop.ini has it (%d loads of it refused%s)", nooverlay::refused,
             OverlayIn() ? ", it came in anyway" : "");
    return Started();
}

namespace {
bool Started() {
    g_api.dispatchInit();
    g_pipe = g_api.pipe();
    g_matchmaking = g_api.matchmakingIface(), g_friends = g_api.friendsIface(), g_user = g_api.userIface();
    g_utils = g_api.utilsIface(), g_messages = g_api.messagesIface();
    void* netUtils = g_api.netUtilsIface();
    if (!g_matchmaking || !g_friends || !g_user || !g_utils || !g_messages || !netUtils) {
        LOGW("Steam: an interface is missing");
        g_api.shutdown();
        return false;
    }
    g_api.initRelay(netUtils);  // the relays' map warms up before a friend's way needs it
    g_me = g_api.steamId(g_user);
    g_ready = true;
    LOGI("Steam: started as Spacewar (480)");
    return true;
}
}  // namespace

bool Ready() { return g_ready; }

void AcceptInvite(uint64_t lobby) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_ready) JoinInvited(lobby);
}

void Stop() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    Unmark();  // a game closed is not a start that died
    if (!g_ready) return;
    LeaveLobby();
    if (g_joined) g_api.leaveLobby(g_matchmaking, g_joined), g_joined = 0;
    g_api.shutdown();
    g_ready = false;
    LOGI("Steam: stopped");
}

void Pump() {
    std::vector<Invite> invites;
    {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        if (!g_ready) return;
        g_api.runFrame(g_pipe);
        CallbackMsg cb{};
        while (g_api.nextCallback(g_pipe, &cb)) {
            Handle(cb);
            g_api.freeCallback(g_pipe);
        }
        invites.swap(g_invites);
    }
    for (const Invite& inv : invites)
        if (g_onInvite) g_onInvite(inv);
}

uint64_t Me() { return g_me; }

std::string NameOf(uint64_t id) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return "";
    const char* n = id == g_me ? g_api.personaName(g_friends) : g_api.friendName(g_friends, id);
    return n ? n : "";
}

void HostLobby(const std::string& code, const std::string& password, int places) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return;
    bool changed = code != g_code || password != g_password;
    g_code = code, g_password = password, g_places = places;
    if (g_lobby) {
        if (changed) PutLobbyData();
        return;
    }
    if (g_creating || NowMs() < g_createAt) return;
    g_createAt = NowMs() + 30000;
    g_creating = g_api.createLobby(g_matchmaking, kLobbyPrivate, places);
}

void LeaveLobby() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return;
    if (g_lobby) {
        g_api.leaveLobby(g_matchmaking, g_lobby);
        LOGI("Steam: the game's lobby is closed");
    }
    g_lobby = 0, g_creating = 0, g_createAt = 0;
    g_members.clear(), g_membersAt = 0;
}

uint64_t Lobby() { return g_lobby; }

bool InLobby(uint64_t player) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready || !g_lobby) return false;
    if (NowMs() - g_membersAt > 1000) {  // a bridge asks per packet: Steam is asked once a second
        g_membersAt = NowMs();
        g_members.clear();
        for (int i = 0, n = g_api.lobbyMembers(g_matchmaking, g_lobby); i < n && i < 16; ++i)
            g_members.insert(g_api.lobbyMember(g_matchmaking, g_lobby, i));
    }
    return player != g_me && g_members.count(player) != 0;
}

bool InviteDialog() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready || !g_lobby || !g_api.overlayEnabled(g_utils)) return false;
    g_api.inviteDialog(g_friends, g_lobby);
    return true;
}

void OnInvite(std::function<void(const Invite&)> handler) { g_onInvite = std::move(handler); }

namespace {
std::mutex g_routeLock;  // the game's thread sets it, the network's thread reads it
std::string g_routeCode;
uint64_t g_routeHost = 0;
}  // namespace

void SetRoute(const std::string& code, uint64_t host) {
    std::lock_guard<std::mutex> lock(g_routeLock);
    g_routeCode = code, g_routeHost = host;
}

uint64_t RouteFor(const std::string& code) {
    std::lock_guard<std::mutex> lock(g_routeLock);
    return !code.empty() && code == g_routeCode ? g_routeHost : 0;
}

void LeaveFriendsLobby() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (g_ready && g_joined) g_api.leaveLobby(g_matchmaking, g_joined);
    g_joined = 0;
}

bool Send(uint64_t to, const void* data, uint32_t len) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return false;
    uint8_t id[kIdentitySize];
    Identity(id, to);
    return g_api.sendToUser(g_messages, id, data, len, kSendFlags, 0) == 1;  // k_EResultOK
}

void Receive(std::vector<Message>& out) {
    out.clear();
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return;
    void* msgs[32];
    for (int n; (n = g_api.receive(g_messages, 0, msgs, 32)) > 0;) {
        for (int i = 0; i < n; ++i) {
            const uint8_t* m = (const uint8_t*)msgs[i];
            const void* data = *(void* const*)m;
            int32_t size = *(const int32_t*)(m + 4), type = *(const int32_t*)(m + kPeerAt), idSize = *(const int32_t*)(m + kPeerAt + 4);
            if (type == kIdentitySteamId && idSize == 8 && size >= 0 && data) {
                Message msg;
                memcpy(&msg.from, m + kPeerAt + 8, 8);
                msg.data.assign((const uint8_t*)data, (const uint8_t*)data + size);
                out.push_back(std::move(msg));
            } else if (!g_layoutBad) {
                g_layoutBad = true;
                LOGW("Steam: a message's sender is not where this build reads it (%d, %d): another steam_api.dll?", type, idSize);
            }
            g_api.releaseMessage(msgs[i]);
        }
        if (n < 32) break;
    }
}

void Forget(uint64_t peer) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (!g_ready) return;
    uint8_t id[kIdentitySize];
    Identity(id, peer);
    g_api.closeSession(g_messages, id);
}

}  // namespace coop::steam
