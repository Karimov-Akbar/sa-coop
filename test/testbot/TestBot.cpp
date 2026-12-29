// Test-only in-process driver for the x86-64 client (compiled only into the client64_test target).
// Commands are read from coop\test\cmd.txt on the game thread and answers written atomically to res.txt.
// No production file includes this code unless COOP_TESTBOT is defined by tools/build.py.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::core {

namespace {

struct PadField {
    const char* name;
    int16_t game::CControllerState::*member;
};
constexpr PadField kPadFields[] = {
    {"LeftStickX", &game::CControllerState::LeftStickX}, {"LeftStickY", &game::CControllerState::LeftStickY},
    {"RightStickX", &game::CControllerState::RightStickX}, {"RightStickY", &game::CControllerState::RightStickY},
    {"LeftShoulder1", &game::CControllerState::LeftShoulder1}, {"LeftShoulder2", &game::CControllerState::LeftShoulder2},
    {"RightShoulder1", &game::CControllerState::RightShoulder1}, {"RightShoulder2", &game::CControllerState::RightShoulder2},
    {"DPadUp", &game::CControllerState::DPadUp}, {"DPadDown", &game::CControllerState::DPadDown},
    {"DPadLeft", &game::CControllerState::DPadLeft}, {"DPadRight", &game::CControllerState::DPadRight},
    {"Start", &game::CControllerState::Start}, {"Select", &game::CControllerState::Select},
    {"ButtonSquare", &game::CControllerState::ButtonSquare}, {"ButtonTriangle", &game::CControllerState::ButtonTriangle},
    {"ButtonCross", &game::CControllerState::ButtonCross}, {"ButtonCircle", &game::CControllerState::ButtonCircle},
    {"ShockButtonL", &game::CControllerState::ShockButtonL}, {"ShockButtonR", &game::CControllerState::ShockButtonR},
};

std::wstring g_dir;
std::wstring g_cmd, g_res, g_resTmp, g_log;
uint64_t g_frames = 0;
uint64_t g_overlays = 0;
bool g_padActive = false;
int16_t g_padValues[sizeof(kPadFields) / sizeof(kPadFields[0])] = {};
bool g_init = false;

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string JsonEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '\\' || c == '"') { o += '\\'; o += c; }
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", (unsigned char)c); o += b; }
        else o += c;
    }
    return o;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

bool ReadFileAll(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    out.clear();
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

void AppendLog(const std::string& line) {
    FILE* f = _wfopen(g_log.c_str(), L"ab");
    if (!f) return;
    fprintf(f, "%s\n", line.c_str());
    fclose(f);
}

void InitPaths() {
    if (g_init) return;
    g_init = true;
    g_dir = Cfg().coopDir + L"test\\";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    g_cmd = g_dir + L"cmd.txt";
    g_res = g_dir + L"res.txt";
    g_resTmp = g_dir + L"res.tmp";
    g_log = g_dir + L"testbot.log";
}

std::vector<std::string> Tokens(const std::string& line) {
    std::istringstream in(line);
    std::vector<std::string> v;
    std::string t;
    while (in >> t) v.push_back(t);
    return v;
}

bool ParseKV(const std::string& t, std::string& k, std::string& v) {
    size_t p = t.find('=');
    if (p == std::string::npos) return false;
    k = t.substr(0, p);
    v = t.substr(p + 1);
    return true;
}

float Farg(const std::string& s) { return strtof(s.c_str(), nullptr); }
int Iarg(const std::string& s) { return atoi(s.c_str()); }

void ApplyPad() {
    if (!g_padActive) return;
    auto* pad = game::GetPad(0);
    if (!pad) return;
    pad->NewState = game::CControllerState{};
    for (size_t i = 0; i < sizeof(g_padValues) / sizeof(g_padValues[0]); ++i)
        pad->NewState.*(kPadFields[i].member) = g_padValues[i];
}

std::string StateJson() {
    game::CPlayerPed* p = game::FindPlayerPed(0);
    game::CVehicle* veh = nullptr;
    int pedHandle = -1;
    float x = 0, y = 0, z = 0, health = 0, armour = 0, heading = 0, vx = 0, vy = 0, vz = 0, vspeed = 0;
    int pedState = 0, moveState = 0, vehHandle = -1, vehModel = 0, area = 0, money = 0;
    bool inVehicle = false;
    if (p) {
        pedHandle = game::GetPedRef(p);
        game::CVector pos = p->GetPosition();
        x = pos.x; y = pos.y; z = pos.z;
        health = p->Health(); armour = p->Armour(); heading = p->GetHeading();
        pedState = p->PedState(); moveState = p->MoveState();
        area = p->AreaCode();
        inVehicle = p->InVehicle();
        veh = veh ? veh : p->Vehicle();
    }
    if (veh) {
        vehHandle = game::GetVehicleRef(veh);
        vehModel = (int)veh->ModelIndex();
        game::CVector vp = veh->GetPosition();
        vx = vp.x; vy = vp.y; vz = vp.z;
        vspeed = veh->MoveSpeed().Length();
    }
    if (game::PlayerInfos()) money = game::PlayerInfos()[0].Money();
    auto& gfx = ui::Gfx();
    const bool online = Net().Online();
    std::ostringstream o;
    o.setf(std::ios::fixed); o.precision(3);
    o << "{\"ok\":true,\"data\":{"
      << "\"frames\":" << g_frames
      << ",\"now_ms\":" << NowMs()
      << ",\"game_state\":" << game::GameState()
      << ",\"menu_active\":" << (game::MenuActive() ? "true" : "false")
      << ",\"player_ready\":" << (IsPlayerReady() ? "true" : "false")
      << ",\"in_game\":" << (IsInGame() ? "true" : "false")
      << ",\"restarting\":" << (IsRestarting() ? "true" : "false")
      << ",\"in_prologue\":" << (InPrologue() ? "true" : "false")
      << ",\"on_mission\":" << (IsOnMission() ? "true" : "false")
      << ",\"in_coop\":" << (IsInCoopSession() ? "true" : "false")
      << ",\"online\":" << (online ? "true" : "false")
      << ",\"is_host\":" << (Net().IsHost() ? "true" : "false")
      << ",\"my_id\":" << (int)Net().MyId()
      << ",\"peers\":" << Net().Peers().size()
      << ",\"chat_open\":" << (ui::TheChat().IsOpen() ? "true" : "false")
      << ",\"connect_menu\":" << (ConnectMenuVisible() ? "true" : "false")
      << ",\"interface_hidden\":" << (InterfaceHidden() ? "true" : "false")
      << ",\"overlay_draws\":" << g_overlays
      << ",\"renderer_ready\":" << (gfx.Ready() ? "true" : "false")
      << ",\"renderer_failed\":" << (gfx.Failed() ? "true" : "false")
      << ",\"screen_w\":" << (int)gfx.Width()
      << ",\"screen_h\":" << (int)gfx.Height()
      << ",\"flow_phase\":" << (int)flow::GetPhase()
      << ",\"in_host_world\":" << (flow::InHostWorld() ? "true" : "false")
      << ",\"in_shared_world\":" << (flow::InSharedWorld() ? "true" : "false")
      << ",\"host_world_loading\":" << (flow::HostWorldLoading() ? "true" : "false")
      << ",\"is_follower\":" << (flow::IsFollower() ? "true" : "false")
      << ",\"can_load_anyway\":" << (flow::CanLoadAnyway() ? "true" : "false")
      << ",\"ped_handle\":" << pedHandle
      << ",\"x\":" << x << ",\"y\":" << y << ",\"z\":" << z
      << ",\"health\":" << health << ",\"armour\":" << armour << ",\"heading\":" << heading
      << ",\"ped_state\":" << pedState << ",\"move_state\":" << moveState << ",\"area\":" << area
      << ",\"money\":" << money
      << ",\"in_vehicle\":" << (inVehicle ? "true" : "false")
      << ",\"veh_handle\":" << vehHandle << ",\"veh_model\":" << vehModel
      << ",\"vx\":" << vx << ",\"vy\":" << vy << ",\"vz\":" << vz << ",\"vspeed\":" << vspeed
      << "}}";
    return o.str();
}

std::string ErrorJson(const std::string& msg) {
    return "{\"ok\":false,\"error\":\"" + JsonEscape(msg) + "\"}";
}

std::string Exec(const std::string& raw) {
    std::string line = Trim(raw);
    size_t nl = line.find('\n');
    if (nl != std::string::npos) line = Trim(line.substr(0, nl));
    if (line.empty()) return ErrorJson("empty command");
    size_t sp = line.find(' ');
    std::string cmd = line.substr(0, sp);
    std::string rest = sp == std::string::npos ? "" : Trim(line.substr(sp + 1));
    std::vector<std::string> tok = Tokens(rest);
    auto positional = [&]() { std::vector<std::string> o; for (auto& t : tok) if (!t.empty() && t.find('=') == std::string::npos) o.push_back(t); return o; };
    auto kv = [&](const std::string& k, std::string& v) { for (auto& t : tok) { std::string a, b; if (ParseKV(t, a, b) && a == k) { v = b; return true; } } return false; };
    game::CPlayerPed* p = game::FindPlayerPed(0);
    int ph = p ? game::GetPedRef(p) : -1;

    if (cmd == "ping") return "{\"ok\":true,\"pong\":true}";
    if (cmd == "state") return StateJson();
    if (cmd == "help") return "{\"ok\":true,\"commands\":\"ping state help new_game load_save skip_prologue pad_reset pad_set pad_clear teleport give_weapon select_weapon spawn_vehicle warp_vehicle spawn_ped spawn_object screenshot chat quit\"}";
    if (cmd == "skip_prologue") {  // test only: clear the intro mission flag so a partner can join a new game
        int cleared = 0;
        uintptr_t scriptsPtr = game::ResolveKey(0xA8B42C);
        void* sc = scriptsPtr ? *reinterpret_cast<void**>(scriptsPtr) : nullptr;
        for (int guard = 0; sc && guard < 512; ++guard) {
            const char* label = game::ScriptLabel(sc);
            if (label && _strnicmp(label, "intro", 5) == 0) {
                game::Field<uint8_t>(sc, GAME_FIELD_OFFSET("CRunningScript", "ThisMustBeTheOnlyMissionRunning", 0xDC)) = 0;
                ++cleared;
            }
            void* next = game::ScriptNext(sc);
            if (next == sc) break;
            sc = next;
        }
        game::Ref<int32_t>(0xA476AC) = 0;  // CTheScripts::OnAMissionFlag
        LOGI("testbot: skipped prologue (cleared %d intro script flag(s))", cleared);
        return std::string("{\"ok\":true,\"cleared\":") + std::to_string(cleared) + "}";
    }
    if (cmd == "load_anyway") {  // test only: repeat the join trusting the host's world (F9 "load anyway")
        bool can = flow::CanLoadAnyway();
        if (can) flow::LoadAnyway();
        return std::string("{\"ok\":true,\"started\":") + (can ? "true" : "false") + "}";
    }
    if (cmd == "new_game") { bool r = StartNewGame(); return std::string("{\"ok\":true,\"result\":") + (r ? "true" : "false") + "}"; }
    if (cmd == "load_save") {
        std::string slot;
        if (!kv("slot", slot)) return ErrorJson("load_save needs slot=");
        std::wstring path = SlotPath(Iarg(slot));
        bool r = LoadSaveFile(path);
        return std::string("{\"ok\":true,\"result\":") + (r ? "true" : "false") + ",\"path\":\"" + JsonEscape(Narrow(path)) + "\"}";
    }
    if (cmd == "pad_reset") {
        g_padActive = false;
        for (auto& v : g_padValues) v = 0;
        if (auto* pad = game::GetPad(0)) { pad->NewState = game::CControllerState{}; pad->OldState = game::CControllerState{}; }
        return "{\"ok\":true}";
    }
    if (cmd == "pad_set") {
        g_padActive = true;
        for (auto& t : tok) {
            std::string k, v;
            if (!ParseKV(t, k, v)) continue;
            bool found = false;
            for (size_t i = 0; i < sizeof(kPadFields) / sizeof(kPadFields[0]); ++i)
                if (k == kPadFields[i].name) { g_padValues[i] = (int16_t)Iarg(v); found = true; break; }
            if (!found) return ErrorJson("unknown pad field: " + k);
        }
        ApplyPad();
        return "{\"ok\":true}";
    }
    if (cmd == "pad_clear") {
        g_padActive = false;
        for (auto& v : g_padValues) v = 0;
        return "{\"ok\":true}";
    }
    if (cmd == "teleport") {
        auto a = positional();
        if (a.size() < 3) return ErrorJson("teleport needs x y z");
        if (!p || ph < 0) return ErrorJson("no player");
        float x = Farg(a[0]), y = Farg(a[1]), z = Farg(a[2]);
        if (p->InVehicle()) game::script::Cmd(0x0362).I(ph).F(x).F(y).F(z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        else game::script::Cmd(0x00A1).I(ph).F(x).F(y).F(z - 1.0f).Run();          // SET_CHAR_COORDINATES (feet)
        return "{\"ok\":true}";
    }
    if (cmd == "give_weapon") {
        auto a = positional();
        if (p) {
            std::string ammoS; int ammo = kv("ammo", ammoS) ? Iarg(ammoS) : 9999;
            if (!a.empty()) {
                int w = Iarg(a[0]);
                if (a.size() > 1) ammo = Iarg(a[1]);
                game::script::Cmd(0x01B2).I(ph).I(w).I(ammo).Run();  // GIVE_WEAPON_TO_CHAR
            }
        }
        return "{\"ok\":true}";
    }
    if (cmd == "select_weapon") {
        auto a = positional();
        if (!p || a.empty()) return ErrorJson("select_weapon needs weapon");
        game::script::Cmd(0x01B9).I(ph).I(Iarg(a[0])).Run();
        return "{\"ok\":true}";
    }
    if (cmd == "spawn_vehicle") {
        auto a = positional();
        if (a.size() < 4) return ErrorJson("spawn_vehicle needs model x y z [heading]");
        int model = Iarg(a[0]); float x = Farg(a[1]), y = Farg(a[2]), z = Farg(a[3]);
        float heading = a.size() > 4 ? Farg(a[4]) : 0.0f;
        game::LoadModelNow(model);
        int h = -1;
        game::script::Cmd(0x00A5).I(model).F(x).F(y).F(z).Out(&h).Run();
        if (h >= 0 && a.size() > 4) game::script::Cmd(0x0175).I(h).F(heading).Run();
        return "{\"ok\":true,\"handle\":" + std::to_string(h) + "}";
    }
    if (cmd == "warp_vehicle") {
        auto a = positional();
        if (!p || a.empty()) return ErrorJson("warp_vehicle needs handle");
        game::script::Cmd(0x036A).I(ph).I(Iarg(a[0])).Run();
        return "{\"ok\":true}";
    }
    if (cmd == "spawn_ped") {
        auto a = positional();
        if (a.size() < 5) return ErrorJson("spawn_ped needs pedtype model x y z");
        int pt = Iarg(a[0]), model = Iarg(a[1]);
        float x = Farg(a[2]), y = Farg(a[3]), z = Farg(a[4]);
        game::LoadModelNow(model);
        int h = -1;
        game::script::Cmd(0x009A).I(pt).I(model).F(x).F(y).F(z - 1.0f).Out(&h).Run();
        return "{\"ok\":true,\"handle\":" + std::to_string(h) + "}";
    }
    if (cmd == "spawn_object") {
        auto a = positional();
        if (a.size() < 4) return ErrorJson("spawn_object needs model x y z");
        int model = Iarg(a[0]); float x = Farg(a[1]), y = Farg(a[2]), z = Farg(a[3]);
        game::LoadModelNow(model);
        int h = -1;
        game::script::Cmd(0x0107).I(model).F(x).F(y).F(z).Out(&h).Run();
        return "{\"ok\":true,\"handle\":" + std::to_string(h) + "}";
    }
    if (cmd == "screenshot") {
        auto a = positional();
        if (a.empty()) return ErrorJson("screenshot needs name");
        std::string name = a[0];
        std::string ov, sc;
        bool overlay = kv("overlay", ov) && (ov == "1" || ov == "true");
        int scale = kv("scale", sc) ? std::max(1, Iarg(sc)) : 1;
        std::wstring wpath = g_dir + std::wstring(name.begin(), name.end());
        std::string path = Narrow(wpath);
        RequestScreenshot(path, overlay, scale, 0);
        return "{\"ok\":true,\"path\":\"" + JsonEscape(path) + "\"}";
    }
    if (cmd == "chat") {
        if (!rest.empty() && ui::TheChat().onSubmit) ui::TheChat().onSubmit(rest);
        return "{\"ok\":true}";
    }
    if (cmd == "quit") { TerminateProcess(GetCurrentProcess(), 0); return "{\"ok\":true}"; }
    return ErrorJson("unknown command: " + cmd);
}

}  // namespace

void TestBotOnUpdatePads() { ApplyPad(); }
void TestBotOnOverlay() { InitPaths(); ++g_overlays; }

void TestBotFrame() {
    InitPaths();
    ++g_frames;
    if (GetFileAttributesW(g_cmd.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    std::string req;
    if (!ReadFileAll(g_cmd, req)) return;  // leave it for the next frame (a transient sharing violation)
    if (req.empty()) return;
    DeleteFileW(g_cmd.c_str());
    AppendLog(std::to_string(g_frames) + " begin " + Trim(req).substr(0, 120));
    std::string resp;
    try { resp = Exec(req); }
    catch (...) { resp = ErrorJson("exception in command"); }
    AppendLog(std::to_string(g_frames) + " " + Trim(req).substr(0, 200) + " => " + resp.substr(0, 300));
    WriteFileAtomic(g_res, resp);
}

}  // namespace coop::core
