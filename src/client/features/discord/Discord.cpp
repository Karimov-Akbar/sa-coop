// The player's status in Discord (09.12.2026): «SA:COOP», the mission by its title or free roam, host or whose game and
// how many play, the last mission passed over the picture, and two buttons for the friends who see it. Discord
// takes it from a local named pipe of its own (\\.\pipe\discord-ipc-N, frames of an opcode, a length and JSON): no
// library and no network. A thread of its own talks to the pipe, so Discord that is slow, closed or restarted never
// holds the game's frame; the game hands it the lines once a second. [discord] enabled = 0 in coop.ini turns it off.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/save/SaveTitle.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop::discord {

namespace {

constexpr const char* kAppId = "1580212574199353417";  // the «SA:COOP» application of the mod's owner
constexpr uint64_t kMenuAfterMs = 3000;   // no game frame for this long: the main menu (CGame::Process does not run there)
constexpr uint64_t kSendGapMs = 5000;     // Discord takes five updates in 20 s
constexpr uint64_t kRetryMs = 20000;      // Discord not running: tried again this often

struct Lines {
    std::string details, state;
    std::string story;  // over the picture: the last mission passed
    int64_t since = 0;  // unix seconds: the time Discord counts from
    bool operator==(const Lines& o) const {
        return details == o.details && state == o.state && story == o.story && since == o.since;
    }
};

std::mutex g_mutex;
Lines g_lines;
uint64_t g_seen = 0;  // the game's last frame that set the lines
std::atomic<bool> g_quit{false}, g_on{false}, g_done{false};

std::string Json(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if ((uint8_t)c < 32) out += ' ';
        else out += c;
    }
    return out;
}

int64_t UnixNow() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ull - 11644473600ull);
}

class Pipe {
public:
    ~Pipe() { Close(); }
    bool Open() {
        for (int i = 0; i < 10 && m_pipe == INVALID_HANDLE_VALUE; ++i) {
            std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
            m_pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (m_pipe == INVALID_HANDLE_VALUE) return false;
        if (!Write(0, Format("{\"v\":1,\"client_id\":\"%s\"}", kAppId))) return Close(), false;
        // its READY (or an error, when the application is unknown) comes within a moment
        for (int i = 0; i < 40 && !g_quit; ++i) {
            int op = 0;
            std::string body;
            if (Read(op, body)) {
                if (op == 1 && body.find("\"READY\"") != std::string::npos) return true;
                LOGW("Discord: the status was refused (%.120s)", body.c_str());
                return Close(), false;
            }
            if (m_pipe == INVALID_HANDLE_VALUE) return false;
            Sleep(50);
        }
        return Close(), false;
    }
    void Close() {
        if (m_pipe != INVALID_HANDLE_VALUE) CloseHandle(m_pipe);  // Discord drops the status with the pipe
        m_pipe = INVALID_HANDLE_VALUE;
    }
    bool IsOpen() const { return m_pipe != INVALID_HANDLE_VALUE; }

    bool Write(int op, const std::string& json) {
        std::string frame(8, '\0');
        uint32_t head[2] = {(uint32_t)op, (uint32_t)json.size()};
        memcpy(frame.data(), head, 8);
        frame += json;
        DWORD done = 0;
        if (WriteFile(m_pipe, frame.data(), (DWORD)frame.size(), &done, nullptr) && done == frame.size()) return true;
        Close();
        return false;
    }

    // one frame when a whole one is there (never blocks); answers Discord's pings, closes on its goodbye
    bool Read(int& op, std::string& body) {
        DWORD avail = 0;
        if (!PeekNamedPipe(m_pipe, nullptr, 0, nullptr, &avail, nullptr)) return Close(), false;
        uint32_t head[2];
        DWORD got = 0;
        if (avail < 8 || !PeekNamedPipe(m_pipe, head, 8, &got, nullptr, nullptr) || got < 8 || avail < 8 + head[1]) return false;
        if (head[1] > 64 * 1024) return Close(), false;
        std::string frame(8 + head[1], '\0');
        if (!ReadFile(m_pipe, frame.data(), (DWORD)frame.size(), &got, nullptr) || got != frame.size()) return Close(), false;
        op = (int)head[0];
        body = frame.substr(8);
        if (op == 3) Write(4, body);  // PING -> PONG
        if (op == 2) Close();         // CLOSE
        return true;
    }

    void Drain() {
        int op;
        std::string body;
        while (IsOpen() && Read(op, body)) {
        }
    }

    bool SetActivity(const Lines* lines) {
        static int nonce = 0;
        std::string activity = "null";
        if (lines) {
            std::string state = lines->state.empty() ? "" : ",\"state\":\"" + Json(lines->state) + "\"";
            std::string story = lines->story.empty() ? std::string("SA:COOP ") + COOP_VERSION_STR : lines->story;
            activity = Format("{\"details\":\"%s\"%s,\"timestamps\":{\"start\":%lld},"
                              "\"assets\":{\"large_image\":\"logo\",\"large_text\":\"%s\"}}",
                              Json(lines->details).c_str(), state.c_str(), (long long)lines->since, Json(story).c_str());
        }
        return Write(1, Format("{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,\"activity\":%s},\"nonce\":\"%d\"}",
                               GetCurrentProcessId(), activity.c_str(), ++nonce));
    }

private:
    HANDLE m_pipe = INVALID_HANDLE_VALUE;
};

void Thread() {
    Pipe pipe;
    Lines sent;
    bool shown = false;
    uint64_t lastTry = 0, lastSend = 0;
    while (!g_quit) {
        Sleep(250);
        uint64_t now = NowMs();
        if (!g_on) {
            if (pipe.IsOpen()) pipe.SetActivity(nullptr), pipe.Close(), shown = false;
            continue;
        }
        if (!pipe.IsOpen()) {
            shown = false;
            if (lastTry && now - lastTry < kRetryMs) continue;
            lastTry = now;
            if (!pipe.Open()) continue;
            LOGI("Discord: the status is shown");
        }
        pipe.Drain();
        Lines lines;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            lines = g_lines;
            if (now - g_seen > kMenuAfterMs) lines.details = TR("В главном меню", "In the main menu"), lines.state.clear(), lines.story.clear();
        }
        if (lines.details.empty() || (shown && lines == sent) || now - lastSend < kSendGapMs) continue;
        if (pipe.SetActivity(&lines)) sent = lines, shown = true, lastSend = now;
    }
    if (pipe.IsOpen() && pipe.SetActivity(nullptr)) LOGI("Discord: the status is taken back");
    g_done = true;
}

// Outside a mission: how the player gets about and where (09.12: «Свободная игра» told the friends nothing)
std::string Doing() {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    if (!me) return TR("Свободная игра", "Free roam");
    if (me->AreaCode() != 0) return TR("В помещении", "Indoors");
    std::string how = TR("Пешком", "On foot");
    if (game::CVehicle* v = me->VehicleIfIn()) {
        if (v->Driver() != me) {
            how = TR("Едет пассажиром", "Riding as a passenger");
        } else {
            switch (v->VehicleSubClass()) {
            case game::VEHICLE_TYPE_BIKE: how = TR("Едет на мотоцикле", "Riding a motorbike"); break;
            case game::VEHICLE_TYPE_BMX: how = TR("Едет на велосипеде", "Riding a bicycle"); break;
            case game::VEHICLE_TYPE_HELI:
            case game::VEHICLE_TYPE_FHELI: how = TR("Летит на вертолёте", "Flying a helicopter"); break;
            case game::VEHICLE_TYPE_PLANE:
            case game::VEHICLE_TYPE_FPLANE: how = TR("Летит на самолёте", "Flying a plane"); break;
            case game::VEHICLE_TYPE_BOAT: how = TR("На лодке", "On a boat"); break;
            case game::VEHICLE_TYPE_TRAIN: how = TR("Ведёт поезд", "Driving a train"); break;
            default: how = TR("За рулём", "Driving"); break;
            }
        }
    }
    // CTheZones::m_CurrLevel: the game keeps the player's city there itself (CTheZones::Update, every 5 s)
    switch (game::Ref<uint8_t>(0xBA6718)) {
    case 1: return how + TR(" в Лос-Сантосе", " in Los Santos");
    case 2: return how + TR(" в Сан-Фиерро", " in San Fierro");
    case 3: return how + TR(" в Лас-Вентурасе", " in Las Venturas");
    default: return how + TR(" за городом", " in the countryside");
    }
}

int WantedStars() {
    void* wanted = game::Call<0x56E230, void*>(-1);  // FindPlayerWanted
    return wanted ? std::clamp(game::Field<int32_t>(wanted, 0x2C), 0, 6) : 0;  // CWanted::m_nWantedLevel
}

class Module : public coop::Module {
public:
    const char* Name() const override { return "Discord"; }
    void OnInstallHooks() override {
        g_on = Cfg().discordStatus;
        g_lines.since = UnixNow();
        // Detached: a std::thread still joinable when the process ends aborts it (a dump of 1.9 GB each time), and not every
        // end of the game comes past OnQuit
        std::thread(Thread).detach();
    }
    void OnQuit() override {
        g_quit = true;
        // a Discord that hangs holds its pipe's write: the game's exit waits a second at most
        for (int i = 0; i < 20 && !g_done; ++i) Sleep(50);
        if (!g_done) LOGW("Discord: does not answer, the game closes without waiting for it");
    }
    void OnPostProcess() override {
        uint64_t now = NowMs();
        g_on = Cfg().discordStatus;
        if (now - m_last < 1000) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_seen = now;
            return;
        }
        m_last = now;
        bool online = Net().Online(), host = online && Net().IsHost();
        int players = online ? (int)Net().Peers().size() + 1 : 1;
        bool mission = core::IsOnMission() || (online && !host && !HostMissionName().empty());
        std::string title = MissionTitleShown();
        Lines lines;
        if (mission && !title.empty()) lines.details = Format(TR("Миссия «%s»", "Mission: %s"), title.c_str());
        else lines.details = mission ? TR("На миссии", "On a mission") : Doing();
        if (int stars = WantedStars()) {  // the wanted level as the game's stars
            lines.details += ' ';
            for (int i = 0; i < stars; ++i) lines.details += "\xE2\x98\x85";  // U+2605 BLACK STAR in UTF-8
        }
        if (!online) lines.state = TR("В одиночной игре", "Playing alone");
        else if (host) lines.state = Format(TR("Хост, игроков: %d из %d",
                                               "Hosting, %d of %d players"), players, Cfg().maxPlayers);
        else lines.state = Format(TR("В игре у %s, игроков: %d",
                                     "In %s's game, players: %d"), Net().PeerName(Net().HostId()).c_str(), players);
        // the story's progress: the last mission passed in the world played (the host's, for a partner)
        std::string passed((const char*)0xB78A00, strnlen((const char*)0xB78A00, 8));  // CStats::LastMissionPassedName
        if (const char* done = save::MissionTitle(passed)) lines.story = Format(TR("Последняя пройденная миссия: %s", "Last mission passed: %s"), done);
        // the clock counts from the start of the game alone or together: it starts again when that changes
        if (online != m_online) m_since = UnixNow(), m_online = online;
        lines.since = m_since ? m_since : UnixNow();
        if (!m_since) m_since = lines.since;
        std::lock_guard<std::mutex> lock(g_mutex);
        g_lines = lines;
        g_seen = now;
    }

private:
    uint64_t m_last = 0;
    int64_t m_since = 0;
    bool m_online = false;
};

Module g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;

}  // namespace

}  // namespace coop::discord
