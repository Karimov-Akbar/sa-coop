#include "features/steam-invite/SteamInvite.h"

#include <windows.h>

#include <cstring>
#include <string>
#include <utility>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/coop-config/CoopConfig.h"
#include "entities/game/Game.h"

namespace coop::launcher::steaminvite {

namespace {

constexpr int kLobbyJoinRequested = 333;  // GameLobbyJoinRequested_t {lobby, friend}: 16 bytes
struct CallbackMsg {
    int32_t user;
    int32_t callback;
    uint8_t* param;
    int32_t size;
};

struct Api {
    HMODULE dll = nullptr;
    int(__cdecl* initFlat)(char*) = nullptr;
    void(__cdecl* shutdown)() = nullptr;
    int32_t(__cdecl* pipe)() = nullptr;
    void(__cdecl* dispatchInit)() = nullptr;
    void(__cdecl* runFrame)(int32_t) = nullptr;
    bool(__cdecl* nextCallback)(int32_t, CallbackMsg*) = nullptr;
    void(__cdecl* freeCallback)(int32_t) = nullptr;
};
Api g_api;
bool g_ready = false, g_told = false;
ULONGLONG g_retryAt = 0;
int32_t g_pipe = 0;

template <class F>
bool Resolve(F& fn, const char* name) {
    fn = (F)GetProcAddress(g_api.dll, name);
    return fn != nullptr;
}

bool Start() {
    if (g_ready) return true;
    if (GetTickCount64() < g_retryAt) return false;
    g_retryAt = GetTickCount64() + 60000;  // Steam not running: once a minute, as the mod
    if (!g_api.dll) {
        std::wstring dll = game::CoopDir(game::CurrentDir()) + L"steam_api.dll";
        if (game::CurrentDir().empty() || !FileExists(dll)) return false;
        SetEnvironmentVariableW(L"SteamAppId", L"480");  // Spacewar: as the mod does (shared/lib/steam/Steam.cpp)
        SetEnvironmentVariableW(L"SteamGameId", L"480");
        g_api.dll = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!g_api.dll) return false;
        if (!Resolve(g_api.initFlat, "SteamAPI_InitFlat") || !Resolve(g_api.shutdown, "SteamAPI_Shutdown") ||
            !Resolve(g_api.pipe, "SteamAPI_GetHSteamPipe") || !Resolve(g_api.dispatchInit, "SteamAPI_ManualDispatch_Init") ||
            !Resolve(g_api.runFrame, "SteamAPI_ManualDispatch_RunFrame") ||
            !Resolve(g_api.nextCallback, "SteamAPI_ManualDispatch_GetNextCallback") ||
            !Resolve(g_api.freeCallback, "SteamAPI_ManualDispatch_FreeLastCallback")) {
            LOGW("Steam: the game's steam_api.dll lacks a function, invites are the game's only");
            FreeLibrary(g_api.dll);
            g_api = Api{};
            g_retryAt = ~0ull;
            return false;
        }
    }
    char err[1024] = {};
    if (int r = g_api.initFlat(err); r != 0) {  // k_ESteamAPIInitResult_OK
        if (!std::exchange(g_told, true)) LOGI("Steam: not started for invites (%d: %s)", r, err);
        return false;
    }
    g_api.dispatchInit();
    g_pipe = g_api.pipe();
    g_ready = true;
    LOGI("Steam: the launcher takes invites as Spacewar (480) while no game runs");
    return true;
}

}  // namespace

void Stop() {
    if (!g_ready) return;
    g_api.shutdown();
    g_ready = false;
    LOGI("Steam: the launcher let Steam go");
}

uint64_t Tick(bool gameRunning) {
    if (gameRunning || !coopcfg::GetBool("steam", "enabled", true)) {
        Stop();
        return 0;
    }
    if (!Start()) return 0;
    uint64_t lobby = 0;
    g_api.runFrame(g_pipe);
    CallbackMsg cb{};
    while (g_api.nextCallback(g_pipe, &cb)) {
        if (cb.callback == kLobbyJoinRequested && cb.size == 16) memcpy(&lobby, cb.param, 8);
        g_api.freeCallback(g_pipe);
    }
    if (lobby) LOGI("Steam: an invite accepted here, the game starts and joins the friend's lobby");
    return lobby;
}

}  // namespace coop::launcher::steaminvite
