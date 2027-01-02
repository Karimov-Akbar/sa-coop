// Test-only in-process driver for the x86-64 client (compiled only into the client64_test target).
// Commands are read from coop\test\cmd.txt on the game thread and answers written atomically to res.txt.
// No production file includes this code unless COOP_TESTBOT is defined by tools/build.py.
#include <windows.h>
#undef GetObject  // Win32 GDI alias conflicts with game::GetObject in the test driver

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "common/lib/save/SaveCheck.h"
#include "entities/mission/Mission.h"
#include "entities/profile/Profile.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "features/story/missions/Missions.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"
#include "features/anims/Emotes.h"
#include "features/money/Money.h"
#include "features/waypoint/Gps.h"
#include "pages/anims-menu/AnimsMenu.h"
#include "pages/connect-menu/ConnectMenu.h"
#include "pages/players-menu/PlayersMenu.h"
#include "pages/skins-menu/SkinsMenu.h"

#ifdef _WIN64
extern "C" bool CoopTestScriptArrayGuard();
#endif
extern "C" void* CoopStartScriptProbe();
namespace coop {
bool TestPickupTagSet(int index, void* entity, uint8_t alpha);
int TestPickupTagAlpha(int index);
bool TestPickupSendState();
int TestCheatMatch(const char* s);
}
#ifdef COOP_COVERAGE
extern "C" int __llvm_profile_write_file(void);
#endif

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
    {"m_bVehicleMouseLook", &game::CControllerState::m_bVehicleMouseLook},
};

std::wstring g_dir;
std::wstring g_cmd, g_res, g_resTmp, g_log;
uint64_t g_frames = 0;
uint64_t g_overlays = 0;
void* g_probeScript = nullptr;
std::vector<uint8_t> g_probeCode;
bool g_padActive = false;
int16_t g_padValues[sizeof(kPadFields) / sizeof(kPadFields[0])] = {};
bool g_init = false;
std::map<std::string, int> g_cmdCounts;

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

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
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

std::string Vec3Json(float x, float y, float z) {
    std::ostringstream o; o.setf(std::ios::fixed); o.precision(2);
    o << "[" << x << "," << y << "," << z << "]";
    return o.str();
}
int ActivePickups() {
    int n = 0;
    uintptr_t base = game::ResolveKey(0x9788C0);  // CPickups::aPickUps
    for (int i = 0; base && i < 620; ++i) {
        uintptr_t p = base + (uintptr_t)i * GAME_CLASS_SIZE("CPickup", 0x20);
        if (game::Field<uint8_t>((void*)p, GAME_FIELD_OFFSET("CPickup", "Type", 0x1C))) ++n;
    }
    return n;
}
int ActiveBlips() {
    int n = 0;
    uintptr_t base = game::ResolveKey(0xBA86F0);  // CRadar::ms_RadarTrace
    for (int i = 0; base && i < 175; ++i) {
        uintptr_t t = base + (uintptr_t)i * GAME_CLASS_SIZE("sRadarTrace", 0x28);
        uint8_t flags = game::Field<uint8_t>((void*)t, GAME_FIELD_OFFSET("sRadarTrace", "nBlipDisplayFlag", 0x26));
        if (flags & 0x3C) ++n;  // BlipType bits (2..5)
    }
    return n;
}
int PoolCount(uintptr_t ptrSlot, int elemSize, bool vehicle) {
    uintptr_t poolPtr = game::ResolveKey(ptrSlot);
    auto* pool = *(game::CPoolHeader**)poolPtr;
    if (!pool || !pool->objects || !pool->byteMap) return 0;
    int n = 0;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] & 0x80) continue;
        auto* p = (void*)(pool->objects + (size_t)i * elemSize);
        if (vehicle ? game::IsVehicleValid((game::CVehicle*)p) : game::IsPedValid((game::CPed*)p)) ++n;
    }
    return n;
}
#ifdef _WIN64
struct VorbisCallbacks {
    size_t(__cdecl* read)(void*, size_t, size_t, void*);
    int(__cdecl* seek)(void*, int64_t, int);
    int(__cdecl* close)(void*);
    long(__cdecl* tell)(void*);
};
struct VorbisBytes {
    const uint8_t* data;
    size_t size, at;
};
size_t __cdecl VorbisRead(void* to, size_t size, size_t count, void* from) {
    auto* b = (VorbisBytes*)from;
    size_t n = size ? std::min(count, (b->size - b->at) / size) : 0;
    memcpy(to, b->data + b->at, n * size);
    b->at += n * size;
    return n;
}
int __cdecl VorbisSeek(void* from, int64_t offset, int whence) {
    auto* b = (VorbisBytes*)from;
    int64_t at = whence == SEEK_SET ? offset : whence == SEEK_CUR ? (int64_t)b->at + offset : (int64_t)b->size + offset;
    if (at < 0 || at > (int64_t)b->size) return -1;
    b->at = (size_t)at;
    return 0;
}
int __cdecl VorbisClose(void*) { return 0; }
long __cdecl VorbisTell(void* from) { return (long)((VorbisBytes*)from)->at; }

std::string AudioProbeJson() {
    uintptr_t engine = game::ResolveKey(0xB6BC90);  // CAudioEngine AudioEngine
    bool engineOk = engine != 0;
    bool radioActive = false, retune = false;
    if (engineOk) {
        radioActive = game::CallMethod<0x4E9800, bool>((void*)engine);  // IsVehicleRadioActive
        retune = game::CallMethod<0x506FF0, bool>((void*)engine);       // IsRadioRetuneInProgress
    }
    std::wstring path = g_dir + L"vorbis_probe.ogg";
    std::string bytes;
    bool readOk = ReadFileAll(path, bytes) && bytes.size() >= 4 && memcmp(bytes.data(), "OggS", 4) == 0;
    int openErr = -9999, channels = 0, rate = 0, decoded = 0;
    double total = 0.0;
    bool vorbisSymbols = false;
    if (readOk) {
        bool ov = game::ResolveKey(0x818074) != 0 && game::ResolveKey(0x81806E) != 0 &&
                  game::ResolveKey(0x81807A) != 0 && game::ResolveKey(0x818062) != 0 &&
                  game::binding::Symbol("ov_read") != 0;
        vorbisSymbols = ov;
        if (ov) {
            alignas(8) uint8_t vf[0x400] = {};
            VorbisBytes from{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), 0};
            VorbisCallbacks cb{&VorbisRead, &VorbisSeek, &VorbisClose, &VorbisTell};
            openErr = game::Call<0x818074, int>((void*)&from, (void*)vf, (const char*)nullptr, 0L, cb);
            if (openErr == 0) {
                const int32_t* info = game::Call<0x81806E, const int32_t*>((void*)vf, -1);
                if (info) { channels = info[1]; rate = info[2]; }
                total = game::Call<0x81807A, double>((void*)vf, -1);
                using OvReadFn = int32_t(__cdecl*)(void*, char*, int, int, int, int, int*);
                static const OvReadFn ovRead = reinterpret_cast<OvReadFn>(game::binding::Symbol("ov_read"));
                char pcm[2048];
                int bitstream = 0;
                if (ovRead) decoded = ovRead((void*)vf, pcm, (int)sizeof(pcm), 0, 2, 1, &bitstream);
                game::Call<0x818062, int>((void*)vf);
            }
        }
    }
    std::ostringstream o;
    o << "{\"ok\":true,\"engine\":" << (engineOk ? "true" : "false")
      << ",\"radio_active\":" << (radioActive ? "true" : "false")
      << ",\"retune_in_progress\":" << (retune ? "true" : "false")
      << ",\"file_read\":" << (readOk ? "true" : "false")
      << ",\"vorbis_symbols\":" << (vorbisSymbols ? "true" : "false")
      << ",\"open_result\":" << openErr << ",\"channels\":" << channels << ",\"rate\":" << rate
      << ",\"time_total\":" << total << ",\"decoded_bytes\":" << decoded << "}";
    return o.str();
}
#endif

bool ProbeScriptActive() {
    if (!g_probeScript) return false;
    for (void* s = game::Ref<void*>(0xA8B42C); s; s = game::ScriptNext(s))
        if (s == g_probeScript) return true;
    return false;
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
    int weaponType = -1, weaponAmmo = 0;
    float vehHealth = 0.0f;
    if (p) { weaponType = p->ActiveWeapon().type; weaponAmmo = p->ActiveWeapon().ammoInClip + p->ActiveWeapon().ammoTotal; }
    if (veh) vehHealth = veh->Health();
    auto& gfx = ui::Gfx();
    float fadeValue = 0.0f; int fadeStatus = -1;
    if (game::addr::TheCamera) {
        fadeValue = game::Field<float>((void*)game::addr::TheCamera, GAME_FIELD_OFFSET("CCamera", "m_fFloatingFade", 0xBFC));
        fadeStatus = fadeValue == 0.0f ? 0 : fadeValue == 255.0f ? 2 : 1;
    }
    const bool online = Net().Online();
    std::ostringstream remote;
    remote.setf(std::ios::fixed); remote.precision(2); remote << "[";
    bool rfirst = true;
    for (auto& [rid, rp] : Players::Instance().All()) {
        if (!rp.ped) continue;
        game::CVector rpos = rp.ped->GetPosition();
        if (!rfirst) remote << ",";
        rfirst = false;
        game::CVehicle* rv = rp.ped->Vehicle();
        game::CEntity* re = rp.ped->InVehicle() && rv ? (game::CEntity*)rv : (game::CEntity*)rp.ped;
        float mhead = -999.0f;
        if (game::CMatrix* mat = re ? re->Matrix() : nullptr) mhead = std::atan2(-mat->forward.x, mat->forward.y);
        int32_t rmoney = 0; bool hasMoney = coop::money::Of(rid, rmoney);
        remote << "{\"id\":" << (int)rid << ",\"ped\":" << rp.pedHandle << ",\"model\":" << (int)rp.ped->ModelIndex()
               << ",\"x\":" << rpos.x << ",\"y\":" << rpos.y << ",\"z\":" << rpos.z
               << ",\"money_known\":" << (hasMoney ? "true" : "false") << ",\"money\":" << rmoney
               << ",\"health\":" << rp.ped->Health() << ",\"area\":" << (int)rp.ped->AreaCode()
               << ",\"in_vehicle\":" << (rp.ped->InVehicle() ? "true" : "false")
               << ",\"veh\":" << (rv ? game::GetVehicleRef(rv) : -1)
               << ",\"rotation\":" << rp.state.rotation << ",\"ped_rotation\":" << rp.ped->CurrentRotation()
               << ",\"matrix_heading\":" << mhead
               << ",\"state_vx\":" << rp.state.vel.x << ",\"state_vy\":" << rp.state.vel.y
               << ",\"pad_lx\":" << (int)rp.state.pad.lx << ",\"pad_ly\":" << (int)rp.state.pad.ly
               << "}";
    }
    remote << "]";
    std::ostringstream o;
    o.setf(std::ios::fixed); o.precision(3);
    o << "{\"ok\":true,\"data\":{"
      << "\"frames\":" << g_frames
      << ",\"now_ms\":" << NowMs()
      << ",\"game_state\":" << game::GameState()
      << ",\"menu_active\":" << (game::MenuActive() ? "true" : "false")
      << ",\"fade_status\":" << fadeStatus << ",\"fade_value\":" << fadeValue
      << ",\"foreground\":" << (game::IsForeground() ? "true" : "false")
      << ",\"window_focus\":" << ((HWND)game::GameWindow() == GetForegroundWindow() ? "true" : "false")
      << ",\"controls_disabled\":" << (game::GetPad(0) ? game::GetPad(0)->DisablePlayerControls : 0)
      << ",\"player_ready\":" << (IsPlayerReady() ? "true" : "false")
      << ",\"in_game\":" << (IsInGame() ? "true" : "false")
      << ",\"restarting\":" << (IsRestarting() ? "true" : "false")
      << ",\"in_prologue\":" << (InPrologue() ? "true" : "false")
      << ",\"on_mission\":" << (IsOnMission() ? "true" : "false")
      << ",\"probe_script_active\":" << (ProbeScriptActive() ? "true" : "false")
      << ",\"in_coop\":" << (IsInCoopSession() ? "true" : "false")
      << ",\"online\":" << (online ? "true" : "false")
      << ",\"is_host\":" << (Net().IsHost() ? "true" : "false")
      << ",\"my_id\":" << (int)Net().MyId()
      << ",\"peers\":" << Net().Peers().size()
      << ",\"chat_open\":" << (ui::TheChat().IsOpen() ? "true" : "false")
      << ",\"connect_menu\":" << (ConnectMenuVisible() ? "true" : "false")
      << ",\"connect_page\":" << (ConnectMenuVisible() ? ui::TestConnectPage() : -1)
      << ",\"players_menu\":" << (ui::IsPlayersMenuVisible() ? "true" : "false")
      << ",\"players_gift_to\":" << (ui::IsPlayersMenuVisible() ? ui::TestPlayersGiftTo() : -1)
      << ",\"players_voice_for\":" << (ui::IsPlayersMenuVisible() ? ui::TestPlayersVoiceFor() : -1)
      << ",\"players_voice_pct\":" << (ui::IsPlayersMenuVisible() ? ui::TestPlayersVoicePct() : -1)
      << ",\"players_note\":\"" << JsonEscape(ui::TestPlayersNote()) << "\""
      << ",\"anims_menu\":" << (ui::IsAnimsMenuVisible() ? "true" : "false")
      << ",\"skins_menu\":" << (ui::IsSkinsMenuVisible() ? "true" : "false")
      << ",\"chat_lines\":" << ui::TheChat().TestLineCount()
      << ",\"chat_last\":\"" << JsonEscape(Utf8(ui::TheChat().TestLastLine())) << "\""
      << ",\"chat_last_color\":" << (unsigned)ui::TheChat().TestLastColor()
      << ",\"side_leading\":" << (coop::SideLeading() ? "true" : "false")
      << ",\"side_leader\":" << (int)coop::SideLeader()
      << ",\"side_call_open\":" << (coop::SideCallOpen() ? "true" : "false")
      << ",\"side_call_text\":\"" << JsonEscape([&]{ std::string h; return coop::SideCallText(h); }()) << "\""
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
      << ",\"model\":" << (p ? (int)p->ModelIndex() : 0)
      << ",\"emote_id\":" << (unsigned)anims::PlayingId()
      << ",\"emote_stage\":" << anims::TestEmoteStage()
      << ",\"emote_at\":" << anims::TestEmoteAt()
      << ",\"emote_total\":" << anims::TestEmoteTotal()
      << ",\"health\":" << health << ",\"armour\":" << armour << ",\"heading\":" << heading
      << ",\"ped_state\":" << pedState << ",\"move_state\":" << moveState << ",\"area\":" << area
      << ",\"money\":" << money
      << ",\"weapon_type\":" << weaponType << ",\"weapon_ammo\":" << weaponAmmo
      << ",\"pickup_count\":" << ActivePickups() << ",\"blip_count\":" << ActiveBlips()
      << ",\"ped_pool_count\":" << PoolCount(0xB74490, game::kPedPoolElemSize, false)
      << ",\"vehicle_pool_count\":" << PoolCount(0xB74494, game::kVehiclePoolElemSize, true)
      << ",\"remote\":" << remote.str()
      << ",\"in_vehicle\":" << (inVehicle ? "true" : "false")
      << ",\"veh_handle\":" << vehHandle << ",\"veh_model\":" << vehModel
      << ",\"vx\":" << vx << ",\"vy\":" << vy << ",\"vz\":" << vz << ",\"vspeed\":" << vspeed
      << ",\"veh_health\":" << vehHealth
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

    g_cmdCounts[cmd]++;
    if (cmd == "ping") return "{\"ok\":true,\"pong\":true}";
#ifdef COOP_COVERAGE
    if (cmd == "flush_coverage") {
        int r = __llvm_profile_write_file();
        return std::string("{\"ok\":true,\"written\":") + (r == 0 ? "true" : "false") + "}";
    }
#endif
#ifdef _WIN64
    if (cmd == "audio_probe") return AudioProbeJson();
    if (cmd == "script_array_guard")
        return std::string("{\"ok\":true,\"clamped\":") + (CoopTestScriptArrayGuard() ? "true" : "false") + "}";
    if (cmd == "true_area_probe") {
        if (!p) return ErrorJson("no player");
        auto* list = reinterpret_cast<game::CEntity**>(game::ResolveKey(0x96A738));  // CEntryExitManager::ms_visibleEntityList
        int32_t& count = game::Ref<int32_t>(0x96A7DC);                              // ms_numVisibleEntities
        int32_t& oldArea = game::Ref<int32_t>(0x96A734);                            // ms_oldAreaCode
        if (!list) return ErrorJson("visible entity list unresolved");
        int32_t wasCount = count, wasOld = oldArea;
        game::CEntity* wasFirst = count > 0 ? list[0] : nullptr;
        oldArea = 42;
        count = 1;
        list[0] = p;
        int area = (int)game::TrueArea(p);
        count = wasCount;
        oldArea = wasOld;
        if (wasCount > 0) list[0] = wasFirst;
        return std::string("{\"ok\":true,\"area\":") + std::to_string(area) + "}";
    }
#endif
    if (cmd == "coverage") {
        std::ostringstream o;
        o << "{\"ok\":true,\"frames\":" << g_frames << ",\"overlays\":" << g_overlays << ",\"commands\":{";
        bool first = true;
        for (auto& [k, v] : g_cmdCounts) {
            if (!first) o << ",";
            first = false;
            o << "\"" << JsonEscape(k) << "\":" << v;
        }
        o << "}}";
        return o.str();
    }
    if (cmd == "set_skin") {
        auto a = positional();
        int model = a.empty() ? 0 : Iarg(a[0]);
        Cfg().skin = model > 0 ? std::to_string(model) : std::string();
        bool set = model > 0 && p && Players::SetModel(p, model);
        return std::string("{\"ok\":true,\"skin\":\"") + JsonEscape(Cfg().skin) + "\",\"set\":" + (set ? "true" : "false") + "}";
    }
    if (cmd == "start_script_probe") {
        void* script = CoopStartScriptProbe();
        g_probeScript = script;
        return std::string("{\"ok\":true,\"started\":") + (script ? "true" : "false") + "}";
    }
    if (cmd == "load_cutscene") {
        auto a = positional();
        if (a.empty()) return ErrorJson("load_cutscene needs name");
        game::script::Cmd(0x02E4).S8(a[0].c_str()).Run();  // LOAD_CUTSCENE
        return "{\"ok\":true,\"name\":\"" + JsonEscape(a[0]) + "\"}";
    }
    if (cmd == "start_cutscene") { game::script::Cmd(0x02E7).Run(); return "{\"ok\":true}"; }
    if (cmd == "leave") { flow::Leave(); return "{\"ok\":true}"; }
    if (cmd == "join") {
        auto a = positional();
        std::string host = a.size() > 0 ? a[0] : "127.0.0.1";
        int port = a.size() > 1 ? Iarg(a[1]) : 7788;
        flow::Join(host, (uint16_t)port, "", 0);
        return "{\"ok\":true,\"host\":\"" + JsonEscape(host) + "\",\"port\":" + std::to_string(port) + "}";
    }
    if (cmd == "state") return StateJson();
    if (cmd == "script_global") {
        std::string ix, val;
        if (!kv("index", ix)) return ErrorJson("script_global needs index=");
        int g = Iarg(ix);
        uintptr_t addr = (uintptr_t)game::addr::ScriptSpace + (uintptr_t)(g * 4);
        if (kv("value", val)) game::Ref<int32_t>(addr) = Iarg(val);
        return "{\"ok\":true,\"value\":" + std::to_string(game::Ref<int32_t>(addr)) + "}";
    }
    if (cmd == "side_call") {
        std::string yes;
        bool ans = !kv("yes", yes) || Iarg(yes) != 0;
        bool r = coop::SideCallKey(ans);
        return std::string("{\"ok\":true,\"answered\":") + (r ? "true" : "false") + "}";
    }
    if (cmd == "side_call_withdraw") {
        coop::SideCallWithdraw();
        return "{\"ok\":true}";
    }
    if (cmd == "launch_mission") {
        std::string ix;
        if (!kv("index", ix)) return ErrorJson("launch_mission needs index=");
        game::script::Cmd(0x0417).I(Iarg(ix)).Run();
        return std::string("{\"ok\":true,\"index\":") + std::to_string(Iarg(ix)) + "}";
    }
    if (cmd == "explosion") {
        std::vector<std::string> pos = positional();
        if (pos.size() < 4) return ErrorJson("explosion needs x y z type");
        game::script::Cmd(0x020C).F((float)atof(pos[0].c_str())).F((float)atof(pos[1].c_str()))
            .F((float)atof(pos[2].c_str())).I((int)strtol(pos[3].c_str(), nullptr, 0)).Run();
        return "{\"ok\":true}";
    }
    if (cmd == "mission_wait") {
        std::string hint;
        std::string text = coop::MissionWaitText(hint);
        return "{\"ok\":true,\"text\":\"" + JsonEscape(text) + "\",\"hint\":\"" + JsonEscape(hint) + "\"}";
    }
    if (cmd == "contacts") {
        uintptr_t base = game::ResolveKey(0xBA86F0);
        std::ostringstream o;
        o << "{\"ok\":true,\"contacts\":[";
        bool first = true;
        for (int i = 0; base && i < 175; ++i) {
            uintptr_t t = base + (uintptr_t)i * GAME_CLASS_SIZE("sRadarTrace", 0x28);
            uint8_t remain = game::Field<uint8_t>((void*)t, GAME_FIELD_OFFSET("sRadarTrace", "bBlipRemain", 0x25));
            uint8_t disp = game::Field<uint8_t>((void*)t, GAME_FIELD_OFFSET("sRadarTrace", "nBlipDisplayFlag", 0x26));
            uint8_t sprite = game::Field<uint8_t>((void*)t, GAME_FIELD_OFFSET("sRadarTrace", "nBlipSprite", 0x24));
            if (!(remain & 2) || ((disp >> 2) & 0xF) != 5) continue;
            if (sprite == 31 || sprite == 32 || sprite == 35 || sprite == 54) continue;
            int posOff = GAME_FIELD_OFFSET("sRadarTrace", "position", 0x08);
            float x = game::Field<float>((void*)t, posOff);
            float y = game::Field<float>((void*)t, posOff + 4);
            float z = game::Field<float>((void*)t, posOff + 8);
            if (!first) o << ","; first = false;
            o << "{\"i\":" << i << ",\"sprite\":" << (int)sprite << ",\"x\":" << x << ",\"y\":" << y << ",\"z\":" << z << "}";
        }
        o << "]}";
        return o.str();
    }
    if (cmd == "help") return "{\"ok\":true,\"commands\":\"ping state help script_global side_call side_call_withdraw launch_mission mission_wait contacts coverage flush_coverage audio_probe script_array_guard true_area_probe set_skin start_script_probe load_cutscene start_cutscene leave join new_game load_save skip_prologue load_anyway pad_reset pad_set pad_clear teleport set_health add_money set_heading set_vehicle_health give_weapon select_weapon spawn_vehicle warp_vehicle spawn_ped ped_info spawn_object occupants radio_type vehicle_info find_vehicle delete_vehicle delete_ped delete_object spawn_pickup spawn_pickup_health explosion gps_route tag_set tag_get tag_send_state cheat_match enter_driver tip_vehicle anim_probe connect_menu connect_tab connect_open_games players_menu players_gift players_give_money players_give_weapon players_voice anims_menu anims_play arrow_angle skins_menu skins_toggle skins_wear radio_probe enter_passenger warp_passenger try_passenger save_check save_check_dir profile_apply profile_capture chat_open chat_close save_snapshot save_slot screenshot chat quit\"}";
    if (cmd == "skip_prologue") {  // test only: clear the intro mission flag so a partner can join a new game
        int cleared = 0;
        uintptr_t scriptsPtr = game::ResolveKey(0xA8B42C);
        void* sc = scriptsPtr ? *reinterpret_cast<void**>(scriptsPtr) : nullptr;
        using Process0To99Fn = int8_t(__thiscall*)(void*, int);
        Process0To99Fn process0To99 = nullptr;
#ifdef _WIN64
        process0To99 = reinterpret_cast<Process0To99Fn>(
            game::binding::Symbol("?ProcessCommands0To99@CRunningScript@@QEAACH@Z"));
#else
        if (void* handler = game::Ref<void*>(0x8A6168))  // the legacy processCommandFuncs table's first handler
            process0To99 = reinterpret_cast<Process0To99Fn>(handler);
#endif
        for (int guard = 0; sc && guard < 512; ++guard) {
            const char* label = game::ScriptLabel(sc);
            void* next = game::ScriptNext(sc);
            if (label && _strnicmp(label, "intro", 5) == 0) {
                if (process0To99) process0To99(sc, 0x004E);  // TERMINATE_THIS_SCRIPT: ends and unlists the intro
                else game::Field<uint8_t>(sc, GAME_FIELD_OFFSET("CRunningScript", "ThisMustBeTheOnlyMissionRunning", 0xDC)) = 0;
                ++cleared;
            }
            if (next == sc) break;
            sc = next;
        }
        game::Ref<int32_t>(0xA476AC) = 0;  // CTheScripts::OnMissionFlag
        // Terminating the intro script leaves its loaded cutscene, camera, interior visibility and controls behind.
        game::script::Cmd(0x02EA).Run();  // CLEAR_CUTSCENE: DeleteCutsceneData
        game::script::Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
        game::script::Cmd(0x04BB).I(0).Run();  // SET_AREA_VISIBLE 0
        if (game::CPlayerPed* me = game::FindPlayerPed(0)) {
            game::script::Cmd(0x0860).I(game::GetPedRef(me)).I(0).Run();  // SET_CHAR_AREA_VISIBLE 0
            game::Field<uint8_t>(me, GAME_FIELD_OFFSET("CEntity", "m_areaCode", 0x2F)) = 0;
        }
        game::Ref<int32_t>(0xB72914) = 0;  // CGame::currArea
        game::script::Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL on
        if (auto* pad = game::GetPad(0)) pad->DisablePlayerControls = 0;  // the intro left cutscene/script control bits
        // The intro script fades the screen to black; ending it early leaves DARK_SCREEN and the game skips drawing
        // the scene and HUD. Start a zero-length fade in so the camera clears the fade on the next processed frame.
#ifdef _WIN64
        {
            using FadeFn = void(__fastcall*)(void*, float, int16_t);
            static const FadeFn fade = reinterpret_cast<FadeFn>(game::binding::Symbol("?Fade@CCamera@@QEAAXMF@Z"));
            if (fade && game::addr::TheCamera) fade((void*)game::addr::TheCamera, 0.0f, 1);  // FADE_IN
        }
#else
        // legacy CCamera::Fade: two stack arguments (time float, dir int); the HOODLUM shim reads dir as a 16-bit word
        if (game::addr::TheCamera) game::CallMethod<0x50AC20>((void*)game::addr::TheCamera, 0.0f, (int)1);
#endif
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
    if (cmd == "save_check") {
        std::string path = Trim(rest);
        if (path.empty()) return ErrorJson("save_check needs a file path");
        std::wstring wp(path.begin(), path.end());
        std::vector<uint8_t> bytes;
        bool read = ReadFileBytes(wp, bytes);
        auto room = game::SaveRoom();
        std::string why = read ? coop::save::Check(bytes, room) : "cannot read file";
        std::ostringstream o;
        o << "{\"ok\":" << (read ? "true" : "false") << ",\"accepted\":" << (read && why.empty() ? "true" : "false")
          << ",\"why\":\"" << JsonEscape(why) << "\",\"bytes\":" << bytes.size()
          << ",\"script_space_at\":" << room.scriptSpaceAt << ",\"var_space\":" << room.varSpace
          << ",\"script_space\":" << room.scriptSpace << ",\"tags\":" << room.tags
          << ",\"ped_pool\":" << room.pedPool << ",\"object_pool\":" << room.objectPool
          << ",\"vehicle_pool\":" << room.vehiclePool << ",\"building_pool\":" << room.buildingPool
          << ",\"dummy_pool\":" << room.dummyPool << ",\"enex_pool\":" << room.enexPool
          << ",\"stunt_pool\":" << room.stuntJumpPool << ",\"garages_room\":" << room.garages
          << ",\"nav_zones\":" << room.navZones << ",\"zone_infos\":" << room.zoneInfos
          << ",\"map_zones\":" << room.mapZones << ",\"car_generators\":" << room.carGenerators
          << ",\"ipl_slots\":" << room.iplSlots << ",\"bought_items\":" << room.boughtItems
          << ",\"resource_count\":" << room.resources << "}";
        return o.str();
    }
    if (cmd == "profile_capture") {
        std::string path = Trim(rest);
        if (path.empty()) return ErrorJson("profile_capture needs a file path");
        std::vector<uint8_t> blob = coop::TestCaptureProfile();
        std::wstring wp(path.begin(), path.end());
        bool wrote = WriteFileBytes(wp, blob.data(), blob.size());
        return std::string("{\"ok\":") + (wrote ? "true" : "false") + ",\"bytes\":" + std::to_string(blob.size()) + "}";
    }
    if (cmd == "profile_apply") {
        std::string path = Trim(rest);
        if (path.empty()) return ErrorJson("profile_apply needs a file path");
        std::wstring wp(path.begin(), path.end());
        std::vector<uint8_t> bytes;
        bool read = ReadFileBytes(wp, bytes);
        bool ok = read && coop::TestApplyProfile(bytes);
        return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"bytes\":" + std::to_string(bytes.size()) + "}";
    }
    if (cmd == "save_check_dir") {
        std::string dirS = Trim(rest);
        if (dirS.empty()) return ErrorJson("save_check_dir needs a directory path");
        std::wstring dir(dirS.begin(), dirS.end());
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
        std::vector<std::string> accepted;
        std::vector<std::pair<std::string, std::string>> errors;
        int total = 0, filesRead = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"*.b").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string name = Utf8(fd.cFileName);
                std::vector<uint8_t> bytes;
                ++total;
                if (!ReadFileBytes(dir + fd.cFileName, bytes)) {
                    errors.push_back({name, "cannot read"});
                    continue;
                }
                ++filesRead;
                auto room = game::SaveRoom();
                std::string why = coop::save::Check(bytes, room);
                if (why.empty()) accepted.push_back(name);
                else if (errors.size() < 24) errors.push_back({name, why});
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::ostringstream o;
        o << "{\"ok\":true,\"total\":" << total << ",\"files_read\":" << filesRead
          << ",\"accepted_count\":" << accepted.size() << ",\"accepted\":[";
        for (size_t i = 0; i < accepted.size(); ++i) o << (i ? "," : "") << "\"" << JsonEscape(accepted[i]) << "\"";
        o << "],\"sample_errors\":[";
        for (size_t i = 0; i < errors.size(); ++i)
            o << (i ? "," : "") << "{\"file\":\"" << JsonEscape(errors[i].first) << "\",\"why\":\"" << JsonEscape(errors[i].second) << "\"}";
        o << "]}";
        return o.str();
    }
    if (cmd == "save_slot") {
        std::string slot;
        if (!kv("slot", slot)) return ErrorJson("save_slot needs slot=");
        std::wstring path = SlotPath(Iarg(slot));
        std::vector<uint8_t> bytes;
        bool saved = SaveWorldSnapshot(bytes);
        bool wrote = saved && WriteFileBytes(path, bytes.data(), bytes.size());
        return std::string("{\"ok\":true,\"saved\":") + (saved ? "true" : "false") +
               ",\"wrote\":" + (wrote ? "true" : "false") + ",\"bytes\":" + std::to_string(bytes.size()) +
               ",\"path\":\"" + JsonEscape(Narrow(path)) + "\"}";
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
        int area = a.size() > 3 ? Iarg(a[3]) : 0;  // teleport out of an interior unless requested (a network state area)
        game::Field<uint8_t>(p, GAME_FIELD_OFFSET("CEntity", "m_areaCode", 0x2F)) = (uint8_t)area;
        game::Ref<int32_t>(0xB72914) = area;  // CGame::currArea: PlayerArea reports it while the entity's own is 0
        return "{\"ok\":true}";
    }
    if (cmd == "give_weapon") {
        auto a = positional();
        if (p) {
            std::string ammoS; int ammo = kv("ammo", ammoS) ? Iarg(ammoS) : 9999;
            if (!a.empty()) {
                int w = Iarg(a[0]);
                if (a.size() > 1) ammo = Iarg(a[1]);
                int model = game::WeaponModelId(w);
                if (model > 0) game::LoadModelNow(model);  // the weapon model asks for its anim block
                game::script::Cmd(0x01B2).I(ph).I(w).I(ammo).Run();  // GIVE_WEAPON_TO_CHAR
            }
        }
        return "{\"ok\":true}";
    }
    if (cmd == "select_weapon") {
        auto a = positional();
        if (!p || a.empty()) return ErrorJson("select_weapon needs weapon");
        int model = game::WeaponModelId(Iarg(a[0]));
        if (model > 0) game::LoadModelNow(model);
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
    if (cmd == "set_health") {
        auto a = positional();
        if (p && !a.empty()) game::script::Cmd(0x0223).I(ph).I(Iarg(a[0])).Run();  // SET_CHAR_HEALTH
        return "{\"ok\":true}";
    }
    if (cmd == "add_money") {
        auto a = positional();
        if (!a.empty()) game::script::Cmd(0x0109).I(0).I(Iarg(a[0])).Run();  // ADD_SCORE
        return "{\"ok\":true}";
    }
    if (cmd == "set_heading") {
        auto a = positional();
        if (p && !a.empty()) game::script::Cmd(0x0173).I(ph).F(Farg(a[0])).Run();  // SET_CHAR_HEADING (degrees)
        return "{\"ok\":true}";
    }
    if (cmd == "set_vehicle_health") {
        auto a = positional();
        if (a.size() >= 2) game::script::Cmd(0x0224).I(Iarg(a[0])).I(Iarg(a[1])).Run();  // SET_CAR_HEALTH
        return "{\"ok\":true}";
    }
    if (cmd == "ped_info") {
        auto a = positional();
        int h = a.empty() ? -1 : Iarg(a[0]);
        game::CPed* q = h >= 0 ? game::GetPed(h) : nullptr;
        if (!p || !q) return ErrorJson("no such ped");
        game::CVector qp = q->GetPosition();
        std::ostringstream o; o.setf(std::ios::fixed); o.precision(2);
        o << "{\"ok\":true,\"data\":{\"handle\":" << h << ",\"x\":" << qp.x << ",\"y\":" << qp.y << ",\"z\":" << qp.z
          << ",\"health\":" << q->Health() << ",\"state\":" << (int)q->PedState() << ",\"area\":" << (int)q->AreaCode() << "}}";
        return o.str();
    }
    if (cmd == "radio_type") {
        auto a = positional(); if (a.size() < 2) return ErrorJson("radio_type needs handle type");
        game::CVehicle* v = game::GetVehicle(Iarg(a[0]));
        if (!v || !game::IsVehicleValid(v)) return ErrorJson("no such vehicle");
        uintptr_t audio = (uintptr_t)v + GAME_FIELD_OFFSET("CVehicle", "m_VehicleAudioEntity", 400) +
                          GAME_FIELD_OFFSET("CAEVehicleAudioEntity", "m_VehicleAudioSetting", 148);
        int off = GAME_FIELD_OFFSET("tVehicleAudioSettings", "RadioType", 27);
        int old = game::Field<uint8_t>((void*)audio, off);
        game::Field<uint8_t>((void*)audio, off) = (uint8_t)Iarg(a[1]);
        return std::string("{\"ok\":true,\"old\":") + std::to_string(old) + ",\"now\":" + std::to_string((int)game::Field<uint8_t>((void*)audio, off)) + "}";
    }
    if (cmd == "occupants") {
        auto a = positional(); if (a.empty()) return ErrorJson("occupants needs handle");
        game::CVehicle* v = game::GetVehicle(Iarg(a[0]));
        if (!v || !game::IsVehicleValid(v)) return ErrorJson("no such vehicle");
        auto pedObj = [&](game::CPed* pd) {
            std::ostringstream q;
            if (!pd) { q << "null"; return q.str(); }
            q << "{\"ptr\":\"" << [&]{ char pb[32]; snprintf(pb,sizeof pb,"0x%llX",(unsigned long long)(uintptr_t)pd); return std::string(pb); }()
              << "\",\"handle\":" << game::GetPedRef(pd) << ",\"model\":" << (int)pd->ModelIndex()
              << ",\"type\":" << (int)pd->PedType() << ",\"intel\":" << (pd->Intelligence() ? "true" : "false")
              << ",\"state\":" << (int)pd->PedState() << ",\"in_vehicle\":" << (pd->InVehicle() ? "true" : "false") << "}";
            return q.str();
        };
        std::ostringstream o;
        o << "{\"ok\":true,\"driver\":" << pedObj(v->Driver()) << ",\"passengers\":[";
        for (int i = 0; i < 8; ++i) { if (i) o << ","; o << pedObj(v->Passengers()[i]); }
        o << "]}";
        return o.str();
    }
    if (cmd == "vehicle_info") {
        auto a = positional();
        int h = a.empty() ? -1 : Iarg(a[0]);
        game::CVehicle* v = h >= 0 ? game::GetVehicle(h) : nullptr;
        if (!v || !game::IsVehicleValid(v)) return ErrorJson("no such vehicle");
        game::CVector vp = v->GetPosition();
        std::ostringstream o; o.setf(std::ios::fixed); o.precision(2);
        o << "{\"ok\":true,\"data\":{\"handle\":" << h << ",\"model\":" << (int)v->ModelIndex() << ",\"x\":" << vp.x
          << ",\"y\":" << vp.y << ",\"z\":" << vp.z << ",\"health\":" << v->Health() << ",\"speed\":" << v->MoveSpeed().Length() << "}}";
        return o.str();
    }
    if (cmd == "find_vehicle") {
        auto a = positional();
        if (a.size() < 4) return ErrorJson("find_vehicle needs model x y radius");
        int want = Iarg(a[0]); float wx = Farg(a[1]), wy = Farg(a[2]), wr = Farg(a[3]);
        game::CPoolHeader* pool = game::VehiclePool();
        int n = 0; float best = 1e9f; int bh = -1; float bx = 0, by = 0, bz = 0;
        if (pool && pool->objects && pool->byteMap) {
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] & 0x80) continue;
                auto* v = (game::CVehicle*)(pool->objects + (size_t)i * game::kVehiclePoolElemSize);
                if (!game::IsVehicleValid(v) || (int)v->ModelIndex() != want) continue;
                game::CVector vp = v->GetPosition();
                float d = std::sqrt((vp.x - wx) * (vp.x - wx) + (vp.y - wy) * (vp.y - wy));
                if (d <= wr) { ++n; if (d < best) { best = d; bh = game::GetVehicleRef(v); bx = vp.x; by = vp.y; bz = vp.z; } }
            }
        }
        std::ostringstream o; o.setf(std::ios::fixed); o.precision(2);
        o << "{\"ok\":true,\"count\":" << n << ",\"handle\":" << bh << ",\"x\":" << bx << ",\"y\":" << by << ",\"z\":" << bz << "}";
        return o.str();
    }
    if (cmd == "spawn_pickup") {
        auto a = positional();
        if (a.size() < 5) return ErrorJson("spawn_pickup needs model type x y z");
        int model = Iarg(a[0]), type = Iarg(a[1]);
        float x = Farg(a[2]), y = Farg(a[3]), z = Farg(a[4]);
        game::LoadModelNow(model);
        int h = -1;
        game::script::Cmd(0x0213).I(model).I(type).F(x).F(y).F(z).Out(&h).Run();  // CREATE_PICKUP
        return "{\"ok\":true,\"handle\":" + std::to_string(h) + "}";
    }
    if (cmd == "spawn_pickup_health") {
        auto a = positional();
        if (a.size() < 3) return ErrorJson("spawn_pickup_health needs x y z");
        static const int16_t* mi = reinterpret_cast<const int16_t*>(game::binding::Symbol("?MI_PICKUP_HEALTH@@3GA"));
        int model = mi ? *mi : 1240;
        float x = Farg(a[0]), y = Farg(a[1]), z = Farg(a[2]);
        game::LoadModelNow(model);
        int h = -1;
        game::script::Cmd(0x0213).I(model).I(2).F(x).F(y).F(z).Out(&h).Run();  // CREATE_PICKUP, PICKUP_ON_STREET
        return "{\"ok\":true,\"handle\":" + std::to_string(h) + ",\"model\":" + std::to_string(model) + "}";
    }
    if (cmd == "gps_route") {
        auto a = positional();
        if (a.size() < 5) return ErrorJson("gps_route needs fx fy fz tx ty");
        auto r = gps::DebugRoute(Farg(a[0]), Farg(a[1]), Farg(a[2]), Farg(a[3]), Farg(a[4]));
        std::ostringstream o;
        o << "{\"ok\":true,\"nodes\":" << r.nodes
          << ",\"first\":[" << r.firstX << "," << r.firstY << "]"
          << ",\"last\":[" << r.lastX << "," << r.lastY << "]"
          << ",\"max_step\":" << r.maxStep << ",\"length\":" << r.totalLength << "}";
        return o.str();
    }
    if (cmd == "tag_set") {
        auto a = positional();
        if (a.size() < 3) return ErrorJson("tag_set needs index objectHandle alpha");
        int index = Iarg(a[0]), handle = Iarg(a[1]), alpha = Iarg(a[2]);
        game::CObject* o = game::GetObject(handle);
        if (!o) return ErrorJson("tag_set: no live object for handle");
        if (!coop::TestPickupTagSet(index, o, (uint8_t)alpha)) return ErrorJson("tag_set failed");
        return std::string("{\"ok\":true,\"index\":") + std::to_string(index) + ",\"alpha\":" + std::to_string(alpha) + "}";
    }
    if (cmd == "tag_get") {
        auto a = positional();
        if (a.empty()) return ErrorJson("tag_get needs index");
        int index = Iarg(a[0]), alpha = coop::TestPickupTagAlpha(index);
        return std::string("{\"ok\":true,\"index\":") + std::to_string(index) + ",\"bound\":" + (alpha >= 0 ? "true" : "false") + ",\"alpha\":" + std::to_string(alpha) + "}";
    }
    if (cmd == "tag_send_state") {
        if (!coop::TestPickupSendState()) return ErrorJson("tag_send_state: not an online host in the shared world");
        return "{\"ok\":true,\"sent\":true}";
    }
    if (cmd == "cheat_match") {
        auto a = positional();
        if (a.empty()) return ErrorJson("cheat_match needs a string");
        int id = coop::TestCheatMatch(a[0].c_str());
        return std::string("{\"ok\":true,\"id\":") + std::to_string(id) + "}";
    }
    if (cmd == "connect_menu") {
        auto a = positional();
        bool show = !a.empty() && Iarg(a[0]) != 0;
        ShowConnectMenu(show);
        return "{\"ok\":true,\"visible\":" + std::string(ConnectMenuVisible() ? "true" : "false") + "}";
    }
    if (cmd == "connect_tab") {
        std::string tab;
        if (!kv("tab", tab)) return ErrorJson("connect_tab needs tab=");
        if (!ConnectMenuVisible()) ShowConnectMenu(true);
        ui::TestConnectTab(Iarg(tab));
        return "{\"ok\":true,\"page\":" + std::to_string(ui::TestConnectPage()) + "}";
    }
    if (cmd == "connect_open_games") {
        ShowConnectMenu(true);
        ui::TestConnectOpenGames();
        return "{\"ok\":true,\"page\":" + std::to_string(ui::TestConnectPage()) + "}";
    }
    if (cmd == "players_menu") {
        auto a = positional();
        bool show = !a.empty() && Iarg(a[0]) != 0;
        ui::SetPlayersMenuVisible(show);
        return "{\"ok\":true,\"visible\":" + std::string(ui::IsPlayersMenuVisible() ? "true" : "false") + "}";
    }
    if (cmd == "players_gift") {
        std::string to, amount;
        if (!kv("to", to) || !kv("amount", amount)) return ErrorJson("players_gift needs to= amount=");
        std::wstring wa(amount.begin(), amount.end());
        ui::TestGift((uint8_t)Iarg(to), wa);
        return "{\"ok\":true,\"gift_to\":" + std::to_string(ui::TestPlayersGiftTo()) + "}";
    }
    if (cmd == "players_give_money") {
        std::string to, amount;
        if (!kv("to", to) || !kv("amount", amount)) return ErrorJson("players_give_money needs to= amount=");
        std::wstring wa(amount.begin(), amount.end());
        bool ok = ui::TestGiveMoney((uint8_t)Iarg(to), wa);
        return std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
    }
    if (cmd == "players_give_weapon") {
        std::string to, gun, amount;
        if (!kv("to", to) || !kv("gun", gun) || !kv("amount", amount)) return ErrorJson("players_give_weapon needs to= gun= amount=");
        std::wstring wa(amount.begin(), amount.end());
        bool ok = ui::TestGiveWeapon((uint8_t)Iarg(to), Iarg(gun), wa);
        return std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
    }
    if (cmd == "players_voice") {
        std::string to, pct;
        if (!kv("to", to) || !kv("pct", pct)) return ErrorJson("players_voice needs to= pct=");
        ui::TestVoiceStrip((uint8_t)Iarg(to), Iarg(pct));
        return "{\"ok\":true,\"voice_for\":" + std::to_string(ui::TestPlayersVoiceFor()) + "}";
    }
    if (cmd == "anims_menu") {
        std::string emote;
        if (!kv("emote", emote)) return ErrorJson("anims_menu needs emote=");
        ui::TestAnimsMenu((uint16_t)Iarg(emote));
        return "{\"ok\":true,\"visible\":" + std::string(ui::IsAnimsMenuVisible() ? "true" : "false") + "}";
    }
    if (cmd == "anims_close") {
        ui::SetAnimsMenuVisible(false);
        return "{\"ok\":true,\"visible\":false}";
    }
    if (cmd == "anims_play") {
        std::string emote;
        if (!kv("emote", emote)) return ErrorJson("anims_play needs emote=");
        bool ok = ui::TestPlayEmote((uint16_t)Iarg(emote));
        std::string why = ok ? "" : anims::WhyNot();
        return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"why\":\"" + JsonEscape(why) + "\"}";
    }
    if (cmd == "skins_toggle") {
        bool handled = OnKeyDown(VK_F4, false);
        return std::string("{\"ok\":true,\"handled\":") + (handled ? "true" : "false") +
               ",\"visible\":" + (ui::IsSkinsMenuVisible() ? "true" : "false") + "}";
    }
    if (cmd == "radio_probe") {
        constexpr uintptr_t kRadio = 0x8CB6F8, kRadioCarSettings = 0xB6B99C, kUserTracksObj = 0xB6B970;
        uint8_t* r = (uint8_t*)game::ResolveKey(kRadio);
        int req = r ? (int)game::Field<int8_t>(r, 0x88 + 0x25) : -1;
        int act = r ? (int)game::Field<int8_t>(r, 0xC4 + 0x25) : -1;
        int mode = r ? game::Field<int32_t>(r, 0x68) : -1;
        uint8_t* settings = game::Ref<uint8_t*>(kRadioCarSettings);
        bool carRadio = settings && settings[0x1B] == 0;
        uint16_t numTracks = (uint16_t)game::Field<uint16_t>((const void*)game::ResolveKey(kUserTracksObj),
                                                             GAME_FIELD_OFFSET("CAEUserRadioTrackManager", "m_nNumTracks", 0x06));
        std::ostringstream o;
        o << "{\"ok\":true,\"requested_station\":" << req << ",\"active_station\":" << act
          << ",\"mode\":" << mode << ",\"car_radio\":" << (carRadio ? "true" : "false")
          << ",\"user_tracks\":" << numTracks << "}";
        return o.str();
    }
    if (cmd == "warp_passenger") {
        auto a = positional(); if (!p || a.empty()) return ErrorJson("warp_passenger needs handle [seat]");
        int h = Iarg(a[0]); int seat = a.size() > 1 ? Iarg(a[1]) : 0;
        game::script::Cmd(0x0430).I(ph).I(h).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        return std::string("{\"ok\":true,\"vehicle\":") + std::to_string(h) + ",\"seat\":" + std::to_string(seat) + "}";
    }
    if (cmd == "try_passenger") {
        if (!p) return ErrorJson("no player");
        Players::Instance().TryEnterAsPassenger();
        return "{\"ok\":true}";
    }
    if (cmd == "enter_passenger") {
        auto a = positional();
        if (!p || ph < 0 || a.empty()) return ErrorJson("enter_passenger needs vehicle handle [seat]");
        int h = Iarg(a[0]); int seat = a.size() > 1 ? Iarg(a[1]) : 1;
        game::script::Cmd(0x05CA).I(ph).I(h).I(10000).I(seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
        return std::string("{\"ok\":true,\"vehicle\":") + std::to_string(h) + ",\"seat\":" + std::to_string(seat) + "}";
    }
    if (cmd == "enter_driver") {
        auto a = positional();
        if (!p || ph < 0 || a.empty()) return ErrorJson("enter_driver needs vehicle handle");
        int h = Iarg(a[0]);
        game::script::Cmd(0x05CB).I(ph).I(h).I(10000).Run();  // TASK_ENTER_CAR_AS_DRIVER
        return std::string("{\"ok\":true,\"vehicle\":") + std::to_string(h) + "}";
    }
    if (cmd == "tip_vehicle") {
        auto a = positional();
        if (a.empty()) return ErrorJson("tip_vehicle needs vehicle handle");
        auto* v = game::GetVehicle(Iarg(a[0]));
        game::CMatrix* m = v ? v->Matrix() : nullptr;
        if (!m) return ErrorJson("tip_vehicle: no live vehicle/matrix");
        m->right.z = 1.0f;
        m->up.z = 0.0f;
        return std::string("{\"ok\":true,\"right_z\":") + std::to_string(m->right.z) + "}";
    }
    if (cmd == "anim_probe") {
        auto a = positional();
        if (a.empty()) return ErrorJson("anim_probe needs vehicle handle");
        auto* v = game::GetVehicle(Iarg(a[0]));
        if (!v) return ErrorJson("anim_probe: no live vehicle");
        auto* handling = game::Field<uint8_t*>(v, GAME_FIELD_OFFSET("CVehicle", "pHandling", 0x4A0));
        int ag = handling ? game::Field<uint8_t>(handling, GAME_FIELD_OFFSET("tHandlingData", "AnimGroup", 0xDE)) : -1;
        uintptr_t vgs = (uintptr_t)game::binding::Symbol("?m_vehicleAnimGroups@CVehicleAnimGroupData@@2PAVCVehicleAnimGroup@@A");
        if (!vgs || ag < 0 || ag >= 30) return ErrorJson("anim_probe: no handling/anim group");
        uint8_t* vg = (uint8_t*)(vgs + (size_t)ag * GAME_CLASS_SIZE("CVehicleAnimGroup", 0x94));
        int first = game::Field<int8_t>(vg, 0), second = game::Field<int8_t>(vg, 1), flags = game::Field<int32_t>(vg, 4);
        static const int kAlignAnims[4] = {351, 352, 353, 354};  // ANIM_VEH_ALIGN_LHS/RHS/HI_LHS/HI_RHS
        uintptr_t grpVar = (uintptr_t)game::binding::Symbol("?ms_aAnimAssocGroups@CAnimManager@@1PEAVCAnimBlendAssocGroup@@EA");
        uint8_t* groups = grpVar ? *(uint8_t**)grpVar : nullptr;
        std::ostringstream o;
        o << "{\"ok\":true,\"vehicle\":" << Iarg(a[0]) << ",\"handling\":" << (handling != nullptr)
          << ",\"anim_group\":" << ag << ",\"first\":" << first << ",\"second\":" << second << ",\"flags\":" << flags << ",\"groups\":" << (groups != nullptr) << ",\"entries\":[";
        for (int k = 0; k < 4; ++k) {
            int gid = game::CallMethod<0x6E3B00, int>((void*)vg, kAlignAnims[k]);
            if (k) o << ",";
            o << "{\"anim\":" << kAlignAnims[k] << ",\"group\":" << gid;
            if (groups && gid >= 0 && gid < 118) {
                uint8_t* g = groups + (size_t)gid * GAME_CLASS_SIZE("CAnimBlendAssocGroup", 0x14);
                uint8_t* block = game::Field<uint8_t*>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_pAnimBlock", 0x00));
                uint8_t* arr = game::Field<uint8_t*>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_aAssociationArray", 0x04));
                int count = game::Field<int32_t>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_numAssociations", 0x08));
                int idoff = game::Field<int32_t>(g, GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_idOffset", 0x0C));
                int idx = kAlignAnims[k] - idoff;
                uint8_t* assoc = arr && idx >= 0 && idx < count ? arr + (size_t)idx * GAME_CLASS_SIZE("CAnimBlendStaticAssociation", 0x14) : nullptr;
                uint8_t* hier = assoc ? game::Field<uint8_t*>(assoc, GAME_FIELD_OFFSET("CAnimBlendStaticAssociation", "m_pAnimBlendHierarchy", 0x10)) : nullptr;
                int loaded = block ? game::Field<uint8_t>(block, GAME_FIELD_OFFSET("CAnimBlock", "m_loaded", 0x10)) : 0;
                int nAnims = block ? game::Field<int32_t>(block, GAME_FIELD_OFFSET("CAnimBlock", "m_numAnims", 0x18)) : 0;
                char bn[25] = {};
                if (block) memcpy(bn, block, 24);
                o << ",\"count\":" << count << ",\"idoff\":" << idoff << ",\"idx\":" << idx
                  << ",\"block\":\"" << JsonEscape(bn) << "\",\"loaded\":" << loaded << ",\"block_anims\":" << nAnims
                  << ",\"assoc\":" << (assoc != nullptr) << ",\"hier\":" << (hier != nullptr);
            }
            o << "}";
        }
        o << "]}";
        return o.str();
    }
    if (cmd == "arrow_angle") {
        auto a = positional();
        if (a.size() < 4) return ErrorJson("arrow_angle needs heading top_down map_shown transform_heading");
        float angle = coop::ArrowAngle(Farg(a[0]), Iarg(a[1]) != 0, Iarg(a[2]) != 0, Farg(a[3]));
        std::ostringstream o; o.setf(std::ios::fixed); o.precision(5);
        o << "{\"ok\":true,\"angle\":" << angle << "}";
        return o.str();
    }
    if (cmd == "skins_menu") {
        std::string item;
        if (!kv("item", item)) return ErrorJson("skins_menu needs item=");
        ui::TestSkinsMenu(item);
        return "{\"ok\":true,\"visible\":" + std::string(ui::IsSkinsMenuVisible() ? "true" : "false") + "}";
    }
    if (cmd == "skins_wear") {
        std::string item;
        if (!kv("item", item)) return ErrorJson("skins_wear needs item=");
        bool ok = ui::TestWearSkin(item);
        return std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
    }
    if (cmd == "chat_open") { ui::TheChat().Open(); return "{\"ok\":true}"; }
    if (cmd == "chat_close") { ui::TheChat().Close(); return "{\"ok\":true}"; }
    if (cmd == "save_snapshot") {
        std::vector<uint8_t> bytes;
        bool ok = SaveWorldSnapshot(bytes);
        return "{\"ok\":true,\"saved\":" + std::string(ok ? "true" : "false") + ",\"bytes\":" + std::to_string(bytes.size()) + "}";
    }
    if (cmd == "delete_vehicle") {
        auto a = positional();
        if (!a.empty()) game::script::Cmd(0x00A6).I(Iarg(a[0])).Run();  // DELETE_CAR
        return "{\"ok\":true}";
    }
    if (cmd == "delete_ped") {
        auto a = positional();
        if (!a.empty()) game::script::Cmd(0x009B).I(Iarg(a[0])).Run();  // DELETE_CHAR
        return "{\"ok\":true}";
    }
    if (cmd == "delete_object") {
        auto a = positional();
        if (!a.empty()) game::script::Cmd(0x0108).I(Iarg(a[0])).Run();  // DELETE_OBJECT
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
