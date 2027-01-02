#include "entities/player/Players.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <cmath>

#include "common/api/protocol/Protocol.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/session/Flow.h"
#include "entities/skin/OwnSkins.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Anim.h"
#include "shared/game/Script.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"

#ifdef _WIN64
extern "C" bool CoopDriverDriveByStub(game::CPed* ped);
extern "C" bool CoopDriveByWeaponStub(void* info, game::CPed* ped);
extern "C" bool CoopRocketCrossHairStub(uint32_t gun, uint16_t mode);
extern "C" bool CoopModelWalkStub(game::CPed* ped);
#else
extern "C" void CoopDriverDriveByStub();
extern "C" void CoopDriveByWeaponStub();
extern "C" void CoopRocketCrossHairStub();
extern "C" void CoopModelWalkStub();
#endif

namespace coop {

using namespace game;
using game::script::Cmd;

Players& Players::Instance() {
    static Players p;
    return p;
}

namespace {
struct Reg {
    Reg() { core::RegisterModule(&Players::Instance()); }
} g_reg;

constexpr int kRemoteSlot = 1;  // CWorld::Players index used for the remote players while each is processed
// A CPlayerPed keeps its data in its slot's CPlayerInfo (the constructor takes CWorld::Players[n].m_PlayerData), and every
// copy is made in the one slot: a third player's copy would share the wanted level, clothes and look pitch of the second's.
// Each has a block of its own by its player's id. What the constructor allocates there stays for its next copy, as in a
// slot: the game frees a slot's data only at its exit (CWorld::ShutDown).
// CPlayerPedData is 0xAC bytes on 1.0 US and 0xD8 on sa_modern; the copy buffer fits the larger layout.
constexpr size_t kPlayerDataBuffer = 0x100;
alignas(8) uint8_t g_copyData[proto::kMaxPlayers][kPlayerDataBuffer];
size_t PlayerDataSize() { return (size_t)GAME_CLASS_SIZE("CPlayerPedData", 0xAC); }
void* SlotData() { return (uint8_t*)PlayerInfo(kRemoteSlot) + GAME_FIELD_OFFSET("CPlayerInfo", "PlayerPedData", 0x04); }
// A CPlayerPed takes one of the game's 8 ped groups and nothing gives it back when the ped goes: the copies share one (their
// group work runs in their own games, HookGroupBehaviour), or each new copy after a death held one more for good.
int g_copyGroup = -1;
// where a player who left was last seen (its copy goes in our OnPeerLeave, other modules' may come after it: WeInherit)
struct LeftAt {
    bool known = false;
    CVector pos;
    int8_t area = 0;
};
std::map<uint8_t, LeftAt> g_leftAt;
constexpr int kCellphone = 330;  // MODEL_CELLPHONE
constexpr float kTeleportDist = 5.0f;

// ------------------------------------------------------------------ context switching
// CStats::StatTypesInt (0xB79000, 223 ints) followed by CStats::StatTypesFloat (0xB79380, 82 floats): the remote
// player's skills, stamina, fat... while it is processed. Its running, swimming and shooting advance the progress
// counters after them (m_SprintStaminaCounter.. 0xB794D8, UpdateFatAndMuscleStats' state 0xB79534): those stay ours,
// and so do the stat update boxes (CStats::bShowUpdateStats, 0x8CDE56: "Stamina +", "Respect - Upgraded" texts).
constexpr uintptr_t kStatsBlock = 0xB79000;
constexpr size_t kStatsBlockSize = 0x4C8, kStatsKeptSize = 0x538;
constexpr uintptr_t kShowUpdateStats = 0x8CDE56;

// The remote player is a PLAYER1 ped as well, and what its processing does to the player's aim stays its own:
// CCamera::m_PlayerWeaponMode (cleared when it does not aim), m_vecAimingTargetCoors, and the lock-on crosshair
// CWeaponEffects gCrossHair[0] (the engine picks it by the ped type)
inline uintptr_t kCamWeaponMode() { return addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "PlayerWeaponMode", 0x830); }
inline uintptr_t kCamAimingCoors() { return addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_cvecAimingTargetCoors", 0x854); }
constexpr uintptr_t kCrossHair = 0xC8A838;  // gCrossHair (CWeaponEffects)
// Goggles it puts on switch the screen's night or thermal vision (CPed::AddGogglesModel points the ped's
// m_pGogglesState, +0x500, at CPostEffects::m_bNightVision / m_bInfraredVision): the screen is this game's player's
constexpr uintptr_t kVision = 0xC402B8;  // CPostEffects::m_bNightVision / m_bInfraredVision
// its sniper shots shake the camera (CamShakeNoPos: TheCamera +0x12C force, +0x5C start) and every gun the pads
inline uintptr_t kCamShake() { return addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_fCamShakeForce", 0x12C); }
inline uintptr_t kCamShakeStart() { return addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_uiCamShakeStart", 0x5C); }

// CPad::Mode, the control set. The game's is 0; GInput puts its second one here (ControlsSet=2, GTA IV's: a gun fires with
// R2 and aims with L2, R2 and L2 drive) and reads the buttons by it in the CPad functions it replaces.
uint16_t& PadMode(CPad* pad) { return Field<uint16_t>(pad, GAME_FIELD_OFFSET("CPad", "Mode", 0x10A)); }

struct LocalContext {
    uint8_t stats[kStatsKeptSize];
    uint8_t showUpdateStats;
    CPad pads[2];  // whole: buttons, controls, shake
    int8_t focus;
    CPlayerPed* slotPed;
    uint16_t camMode;
    uint8_t weaponMode[12], aimingCoors[12], crossHair[0x2C], vision[2];
    float shake;
    uint32_t shakeStart;
    float myHealth;  // an ambulance it gets into heals "the player" (CVehicle::SetDriver's freebies: Players[0])
    float fov, orientation, alpha, beta;
    CVector front, source, up;
    uint8_t mouse3rd;
    float chairX, chairY;
};

void SaveLocal(LocalContext& c) {
    game::ReadStatsBlock(c.stats, kStatsKeptSize);
    c.showUpdateStats = Ref<uint8_t>(kShowUpdateStats);
    memcpy(c.pads, GetPad(0), sizeof c.pads);
    c.focus = PlayerInFocus();
    c.slotPed = PlayerInfo(kRemoteSlot)->Ped();
    c.camMode = cam::Mode();
    memcpy(c.weaponMode, (void*)kCamWeaponMode(), sizeof c.weaponMode);
    memcpy(c.aimingCoors, (void*)kCamAimingCoors(), sizeof c.aimingCoors);
    memcpy(c.crossHair, (void*)game::ResolveKey(kCrossHair), sizeof c.crossHair);
    memcpy(c.vision, (void*)game::ResolveKey(kVision), sizeof c.vision);
    c.shake = Ref<float>(kCamShake());
    c.shakeStart = Ref<uint32_t>(kCamShakeStart());
    c.myHealth = PlayerInfo(0)->Ped() ? PlayerInfo(0)->Ped()->Health() : 0.0f;
    c.fov = cam::Fov();
    c.orientation = cam::Orientation();
    c.alpha = cam::Alpha();
    c.beta = cam::Beta();
    c.front = cam::Front();
    c.source = cam::Source();
    c.up = cam::Up();
    c.mouse3rd = cam::UseMouse3rdPerson();
    c.chairX = cam::CrosshairMultX();
    c.chairY = cam::CrosshairMultY();
}

void RestoreLocal(const LocalContext& c) {
    game::WriteStatsBlock(c.stats, kStatsKeptSize);
    Ref<uint8_t>(kShowUpdateStats) = c.showUpdateStats;
    memcpy(GetPad(0), c.pads, sizeof c.pads);
    PlayerInFocus() = c.focus;
    PlayerInfo(kRemoteSlot)->Ped() = c.slotPed;
    cam::Mode() = c.camMode;
    memcpy((void*)kCamWeaponMode(), c.weaponMode, sizeof c.weaponMode);
    memcpy((void*)kCamAimingCoors(), c.aimingCoors, sizeof c.aimingCoors);
    memcpy((void*)game::ResolveKey(kCrossHair), c.crossHair, sizeof c.crossHair);
    memcpy((void*)game::ResolveKey(kVision), c.vision, sizeof c.vision);
    Ref<float>(kCamShake()) = c.shake;
    Ref<uint32_t>(kCamShakeStart()) = c.shakeStart;
    if (PlayerInfo(0)->Ped()) PlayerInfo(0)->Ped()->Health() = c.myHealth;
    cam::Fov() = c.fov;
    cam::Orientation() = c.orientation;
    cam::Alpha() = c.alpha;
    cam::Beta() = c.beta;
    cam::Front() = c.front;
    cam::Source() = c.source;
    cam::Up() = c.up;
    cam::UseMouse3rdPerson() = c.mouse3rd;
    cam::CrosshairMultX() = c.chairX;
    cam::CrosshairMultY() = c.chairY;
}

bool EnteringCar(CPed* ped);

void ApplyRemote(RemotePlayer& rp) {
    if (rp.stats.size() == kStatsBlockSize) game::WriteStatsBlock(rp.stats.data(), kStatsBlockSize);  // its skills, stamina...
    Ref<uint8_t>(kShowUpdateStats) = 0;
    CPad* p0 = GetPad(0);
    CPad* p1 = GetPad(1);
    p0->NewState = p1->NewState = rp.padNew;
    p0->OldState = p1->OldState = rp.padOld;
    PadMode(p0) = PadMode(p1) = 0;  // its buttons come as the game's own set has them (OwnPad), whichever set ours is
    // its owner's activity holds it (a fall, a parachute, a script's animation): there its pad moves nothing either. Nor in
    // a script person's place: the owner's buttons play the second player's pool there, not this ped
    if (rp.animHeld || rp.avatar >= 0) p0->NewState = p1->NewState = p0->OldState = p1->OldState = CControllerState{};
    p0->DisablePlayerControls = 0;
    memset(&p0->bApplyBrakes, 0, 8);
    PlayerInFocus() = (int8_t)kRemoteSlot;
    PlayerInfo(kRemoteSlot)->Ped() = rp.ped;
    memcpy(SlotData(), rp.ped->PlayerData(), (size_t)GAME_FIELD_OFFSET("CPlayerPedData", "m_pClothes", 0x04) + sizeof(void*));  // m_pWanted, m_pPedClothesDesc: FindPlayerWanted reads the slot's
    Field<uint8_t>(PlayerInfo(kRemoteSlot), GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) = rp.canDriveBy;
    const CameraState& c = rp.state.cam;
    cam::Mode() = c.mode;
    cam::WeaponMode() = c.weaponMode;
    cam::Fov() = c.fov;
    cam::Orientation() = c.orientation;
    cam::Alpha() = c.alpha;
    cam::Beta() = c.beta;
    cam::Front() = c.front;
    cam::Source() = rp.ped->GetPosition() + c.sourceOffset;
    cam::Up() = c.up;
    cam::UseMouse3rdPerson() = c.useMouse3rd ? 1 : 0;
    cam::CrosshairMultX() = c.chairX;
    cam::CrosshairMultY() = c.chairY;
    // A first-person aim (MODE_SNIPER, MODE_ROCKETLAUNCHER, MODE_M16_1STPERSON, MODE_CAMERA, MODE_ROCKETLAUNCHER_HS)
    // leaves the look pitch where a third-person aim left it, only CCam::Process_AimWeapon sets it: the copy held its
    // sniper rifle up while its owner aimed down (02.11). Its pitch is its camera's then.
    bool firstPerson = c.mode == 7 || c.mode == 8 || c.mode == 34 || c.mode == 46 || c.mode == 51;
    if (rp.ped->PlayerData())
        rp.ped->LookPitch() = firstPerson ? -std::atan2(c.front.z, std::hypot(c.front.x, c.front.y)) : c.lookPitch;
    // its sprint as long as its owner's, whatever its own sprint energy (CPlayerPedData::m_fTimeCanRun 0x18, spent by
    // the rules of the empty second slot, whose m_bDoesNotGetTired is not its owner's; SprintKeep.h). On its feet: in
    // the water and with a jetpack the key is another thing (CPedIntelligence::GetTaskSwim, GetTaskJetPack)
    if (rp.ped->PlayerData()) {
        void* mind = rp.ped->Intelligence();
        bool feet = rp.mode == RemotePlayer::Mode::OnFoot && mind && !CallMethod<0x601070, void*>(mind) &&
                    !CallMethod<0x601110, void*>(mind);
        sprint::Follow(rp.sprintKeep, Field<float>(rp.ped->PlayerData(), GAME_FIELD_OFFSET("CPlayerPedData", "m_fSprintEnergy", 0x18)), feet ? rp.state.moveState : 0,
                       rp.ped->MoveState(), feet && rp.padNew.ButtonCross != 0, NowMs());
    }
    // A task walks its owner (the walk-in through a shop's door, a script's go-to) while its pad is still: the copy slid
    // along standing and spun round. Its stick here is the one that walks it the same way: the game turns a player to
    // atan2(-x, -y) of the stick less the camera's orientation, a stick of 60 walks and of 120 runs (as fast as its owner
    // goes: its move state said run while the door's walk-in walked it). Not while the copy walks to a car door by its own
    // enter task (its owner's walks it there too): the stick broke that walk off, and the copy trod on the spot until the
    // warp a few seconds later (27.10).
    if ((rp.state.flags & OnFootState::F_TASK_WALK) && !rp.animHeld && rp.mode == RemotePlayer::Mode::OnFoot && !EnteringCar(rp.ped)) {
        float speed = rp.state.vel.Length2D();
        float stick = speed > 2.6f ? 120.0f : speed > 0.3f ? 60.0f : 0.0f;
        float a = rp.state.rotation + c.orientation;
        p0->NewState.LeftStickX = p1->NewState.LeftStickX = (int16_t)(-std::sin(a) * stick);
        p0->NewState.LeftStickY = p1->NewState.LeftStickY = (int16_t)(-std::cos(a) * stick);
        // Its steps with a two-handed gun up. The game hands the stick to the gun task as its move command, eased by 0.07
        // of the time step a call (CTaskSimpleUseGun::ControlGunMove 0x61E0C0: m_MoveCmd 0x14, m_HasMoveControl 0x0A), and
        // the task drops a command under 0.1 after each of its steps and plays the steps as fast as the command is long
        // (SetMoveAnim). A stick made here is a walk's 60: over some 35 frames a second the command never got past 0.1,
        // under that the steps went at half pace, and the copy of a phone's player slid after its owner with its gun up
        // (29.11). The command is set whole before the game's call, along its owner's velocity on the copy's own axes (x
        // to its right, -y ahead), as the phone does for its copies. Not an arm-aimed or a first-person gun (the gun's
        // flags at 0x18 of the task's weapon info at 0x30, bits 1 and 2): those walk by the camera.
        void* mind = rp.ped->Intelligence();
        void* gun = mind && stick > 0.0f ? CallMethod<0x600F70, void*>(mind) : nullptr;  // CPedIntelligence::GetTaskUseGun
        void* info = gun ? Field<void*>(gun, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_pWeaponInfo", 0x30)) : nullptr;
        if (info && !(Field<uint8_t>(info, GAME_FIELD_OFFSET("CWeaponInfo", "m_nFlags", 0x18)) & 6)) {
            float h = rp.state.rotation, vx = rp.state.vel.x, vy = rp.state.vel.y;
            float along = -std::sin(h) * vx + std::cos(h) * vy, aside = std::cos(h) * vx + std::sin(h) * vy;
            Field<float>(gun, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_vecMoveCommand", 0x14)) = aside / speed, Field<float>(gun, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_vecMoveCommand", 0x14) + game::kVecY) = -along / speed;
            Field<uint8_t>(gun, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_bMoveControl", 0x0A)) = 1;
        }
    }
}

// out of the copy's context: its lean-out clears CPlayerInfo::m_bCanDoDriveBy for that copy alone (HookGangDriveByProcess)
void LeaveRemote(RemotePlayer& rp, const LocalContext& saved) {
    rp.canDriveBy = Field<uint8_t>(PlayerInfo(kRemoteSlot), GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153));
    RestoreLocal(saved);
}

// A driver's drive-by (CVehicle::DoDriveByShootings: looking aside and firing out of the window) runs only for a car of
// STATUS_PLAYER, and the remote player's car is a mirror here: it runs for it under its pad and camera. The shots only
// show: the shooter's game reports its hits.
void DriveBy(CPlayerPed* ped) {
    CVehicle* v = ped->InVehicle() ? ped->Vehicle() : nullptr;
    if (!v || v->Driver() != ped) return;
    uint8_t& typeStatus = Field<uint8_t>(v, GAME_FIELD_OFFSET("CEntity", "m_info", 0x36));
    uint8_t saved = typeStatus;
    typeStatus &= 0x07;  // m_nStatus (bits 3..7): STATUS_PLAYER
    // The side comes from the car camera's looking left/right, and the camera is ours: its owner's camera sets it for the
    // call. Taken from its look buttons, the copy fired out of the window where its owner only looked aside (another
    // camera there, or drive-bys a mission's rule forbade, #30).
    const RemotePlayer* rp = Players::Instance().FindByPed(ped);
    if (!rp || rp->state.cam.driveByOff) {
        typeStatus = saved;
        return;
    }
    auto* camLook = (uint8_t*)(cam::Active() + GAME_FIELD_OFFSET("CCam", "LookingLeft", 0x08));
    uint8_t look[2] = {camLook[0], camLook[1]};
    camLook[0] = rp->state.cam.lookLeft;
    camLook[1] = rp->state.cam.lookRight;
    int clip = ped->ActiveWeapon().ammoInClip;
    CallMethod<0x741FD0>(v);
    camLook[0] = look[0], camLook[1] = look[1];
    typeStatus = saved;
    if (ped->ActiveWeapon().ammoInClip != clip) LOGD("Remote player drive-by: a shot");
}

// A passenger's drive-by is the game's split-screen mode's (CTaskSimpleCarDrive::ProcessPed 0x6449AB: a player in a
// passenger seat leans out of the window, CTaskSimpleGangDriveBy). In co-op it starts for a passenger holding the right
// mouse button (R1 on a pad) with any gun in hand, not only an SMG (the task takes any instant-hit weapon), and ends
// when the button is let go. The checks of the SMG slot and of the split-screen camera after the call are dropped.
// The player processed is the one in focus: the other player's copy is processed under its own pad, so its drive-by
// shows here too (its game folds the mouse button into R1, FillCommon).
// passengers whose drive-by this started (a mission's is left alone), and their CPlayerInfo::m_bCanDoDriveBy (+0x153) before
// it: the task clears it at its start (0x621AEF), and only its abort sets it again (0x62D336), not the let go below. Left
// at 0 it kept the SMG out of the player's hands at the next car entry (CPed::RemoveWeaponWhenEnteringVehicle, #42).
std::map<CPed*, uint8_t> g_ourDriveBy;
bool AimFromSeat(const CPad* pad) { return pad->NewState.RightShoulder1 || pad->NewState.m_bVehicleMouseLook; }

// our player leans out of a passenger's window (the right mouse button or R1 held)
// The mod shop's camera is its driver's (CARMOD1-3 run in the driver's game only, HookScriptProcess): a passenger of the
// other player's car kept the car's own camera in the shop's small room, pushed into the car by its walls
// (02.11). Meanwhile the passenger sees what the driver does, its fixed camera (MODE_FIXED) in the shop's area.
bool g_shopCamera = false;
CVector g_shopSrc, g_shopLook;
void PassengerShopCamera(CPlayerPed* me) {
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    const RemotePlayer* rp = v && v->Driver() && v->Driver() != me ? Players::Instance().FindByPed(v->Driver()) : nullptr;
    if (rp && rp->hasState && rp->ped && rp->state.cam.mode == 15 && v->AreaCode() != 0 && !SceneWatched()) {
        CVector src = rp->ped->GetPosition() + rp->state.cam.sourceOffset, look = src + rp->state.cam.front * 10.0f;
        if (!g_shopCamera || (src - g_shopSrc).Length() > 0.02f || (look - g_shopLook).Length() > 0.02f) {
            Cmd(0x015F).F(src.x).F(src.y).F(src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
            Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();                  // POINT_CAMERA_AT_POINT, a jump cut
            g_shopSrc = src, g_shopLook = look;
        }
        g_shopCamera = true;
    } else if (g_shopCamera) {
        g_shopCamera = false;
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    }
}

bool PassengerAiming() {
    CPlayerPed* me = FindPlayerPed(0);
    return Net().Online() && me && me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() != me && AimFromSeat(GetPad(0));
}
// In a car the mouse wheel and a pad's d-pad up and down are the radio (VEHICLE_RADIO_STATION_UP/DOWN set DPadUp and
// DPadDown). Leaning out of a passenger's window they go round the guns (PassengerWeaponWheel), and the radio
// (CAERadioTrackManager, its two calls) does not hear them meanwhile.
using StationFn = bool(__fastcall*)(CPad*, void*);
StationFn g_origNextStation = nullptr, g_origLastStation = nullptr;
bool __fastcall HookNextStation(CPad* pad, void* edx) { return !PassengerAiming() && g_origNextStation(pad, edx); }
bool __fastcall HookLastStation(CPad* pad, void* edx) { return !PassengerAiming() && g_origLastStation(pad, edx); }

// A gun to lean out of a window with: any instant-hit one, and a passenger's rocket launcher (#94; the players' choice of
// 01.11 gave rockets to passengers only).
constexpr int WEAPON_RLAUNCHER = 35, WEAPON_RLAUNCHER_HS = 36;
bool DriveByGun(int type, bool passenger) {
    void* info = type ? Call<0x743C60, void*>(type, (uint8_t)1) : nullptr;  // CWeaponInfo::GetWeaponInfo
    return info && (Field<int32_t>(info, 0) == 1 || (passenger && (type == WEAPON_RLAUNCHER || type == WEAPON_RLAUNCHER_HS)));  // FIRE_INSTANT_HIT
}
bool Passenger(CPed* ped) { return ped && ped->InVehicle() && ped->Vehicle() && ped->Vehicle()->Driver() != ped; }

bool __cdecl PassengerDriveBy() {
    const CPad* pad = GetPad(0);
    CPlayerPed* ped = FindPlayerPed(-1);
    if (!Net().Online() || !ped || pad->DisablePlayerControls || !AimFromSeat(pad) || cam::Mode() == 0x37) return false;  // MODE_AIMWEAPON_FROMCAR
    const CWeapon& w = ped->ActiveWeapon();
    if (!DriveByGun(w.type, true) || w.ammoTotal <= 0) return false;
    void* playerInfo = CallMethod<0x609FF0, void*>(ped);  // CPlayerPed::GetPlayerInfoForThisPlayerPed
    g_ourDriveBy.try_emplace(ped, playerInfo ? Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) : (uint8_t)1);
    return true;
}

// The driver's lean-out is the game's own for the cheat "weapon aiming while driving" (OUIQDMW): with the cheat on,
// CTaskSimpleCarDrive::ProcessPed (0x6446B6) leans a player driving out with the SMG of its slot. In co-op it leans out
// while the driver holds the right mouse button (its look in a car; R1 is a pad's handbrake there, so not on a pad) with
// any instant-hit gun in hand, as a passenger does, and goes back in when it is let go (the players' choice of 01.11:
// to shoot freely from a motorbike). The other player's copy has no such button in its pad state: it leans
// out while its owner's camera aims from the car (MODE_AIMWEAPON_FROMCAR, which the lean-out gives a player's camera).
// The cheat itself as the game has it.
bool DriverAiming(CPed* ped) {
    if (ped == (CPed*)FindPlayerPed(0)) return GetPad(0)->NewState.m_bVehicleMouseLook;
    const RemotePlayer* rp = Players::Instance().FindByPed(ped);
    return rp && rp->hasState && rp->state.cam.mode == 0x37;
}
bool InDriveBy(CPed* ped) {
    void* intel = ped->Intelligence();
    return intel && CallMethod<0x681740, void*>(game::TaskManagerOf(intel), 1022);  // CTaskManager::FindActiveTaskByType: GANG_DRIVEBY
}
bool DriverDriveBy(CPed* ped) {  // the driver processed: ours, or the other player's copy under its own pad and camera
    if (Ref<uint8_t>(game::ResolveKey(0x969130) + 73)) return ped->Weapons()[4].type && ped->Weapons()[4].ammoTotal > 0;  // the cheat on: its SMG slot
    if (!Net().Online() || GetPad(0)->DisablePlayerControls || InDriveBy(ped) || !DriverAiming(ped)) return false;
    const CWeapon& w = ped->ActiveWeapon();
    if (!DriveByGun(w.type, false) || w.ammoTotal <= 0) return false;
    void* playerInfo = CallMethod<0x609FF0, void*>(ped);  // CPlayerPed::GetPlayerInfoForThisPlayerPed
    // a mission that took drive-bys away (SET_PLAYER_CAN_DO_DRIVE_BY) takes ours too; the copy goes by its owner's camera
    if (ped == FindPlayerPed(0) && playerInfo && !Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153))) return false;
    g_ourDriveBy.try_emplace(ped, playerInfo ? Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) : (uint8_t)1);
    return true;
}

// A skin's walk (11.11, the players' wish): CPlayerPed::ProcessAnimGroups gives a player its model's walk set each frame
// only as player 2, and only when no weapon, jetpack or balaclava has a set of the player's own; player 1 walked as CJ in
// any model. Our player and the others' copies here (made PLAYER1 for the enemies, Spawn) in a skin go player 2's way:
// the copies were left to the type alone till 12.11 and walked and ran as CJ in any skin. CJ's model has the player's set
// and keeps it. A set of ped.ifp alone: a skater's file comes and goes with its model.
bool UsesModelWalk(CPed* ped) {
    bool ours = ped == (CPed*)FindPlayerPed(0);
    const RemotePlayer* copy = ours ? nullptr : Players::Instance().FindByPed(ped);
    if (Field<int32_t>(ped, GAME_FIELD_OFFSET("CPed", "m_nPedType", 0x598)) != 1 && (!(ours || copy) || ped->ModelIndex() == 0)) return false;  // PLAYER2
    void* mi = ModelInfoOf(ped->ModelIndex());
    int set = mi ? Field<int32_t>(mi, GAME_FIELD_OFFSET("CPedModelInfo", "m_motionAnimGroup", 0x24)) : -1;  // CPedModelInfo::m_nAnimType
    bool own = PedWalkGroup(set);
    static int told[8] = {-2, -2, -2, -2, -2, -2, -2, -2};  // ours [0] and each copy's, logged as it changes
    int& last = told[copy ? 1 + copy->id % 7 : 0];
    if ((ours || copy) && last != (own ? set : -1)) {
        last = own ? set : -1;
        LOGI("%s walk in model %d: %s %d", copy ? Format("Player %d's", copy->id).c_str() : "Our", ped->ModelIndex(),
             own ? "its own set" : "CJ's, its set is not ped.ifp's:", set);
    }
    return own;
}

// The lean-out ends at once for a gun that is not instant-hit (0x62D3DF): a passenger's rocket launcher goes on
bool DriveByWeaponOk(void* info, CPed* ped) {
    if (!info || Field<int32_t>(info, 0) == 1) return true;  // the game's own test: none, or FIRE_INSTANT_HIT
    int type = ped->ActiveWeapon().type;
    return (type == WEAPON_RLAUNCHER || type == WEAPON_RLAUNCHER_HS) && Passenger(ped) &&
           (ped == (CPed*)FindPlayerPed(0) || Players::Instance().FindByPed(ped));
}

// CWeapon::FireProjectile fires a player's rocket only from a camera that aims it (MODE_ROCKETLAUNCHER and the other
// first-person ones), and leaning out it is MODE_AIMWEAPON_FROMCAR: for our passenger's shot (CTaskSimpleGangDriveBy::
// FireGun) it is MODE_ROCKETLAUNCHER, and the rocket goes where the camera looks. The other player's copy fires none
// here: its owner's game sends the rocket (Fire).
using WeaponFireFn = bool(__fastcall*)(void*, void*, CEntity*, CVector*, CVector*, CEntity*, CVector*, CVector*);
WeaponFireFn g_origDriveByFire = nullptr;
bool __fastcall HookDriveByFire(void* weapon, void* edx, CEntity* by, CVector* start, CVector* barrel, CEntity* target, CVector* at,
                                CVector* origin) {
    int type = Field<int32_t>(weapon, 0);  // CWeapon::m_eWeaponType
    uint16_t mode = cam::Mode();
    bool rocket = (type == WEAPON_RLAUNCHER || type == WEAPON_RLAUNCHER_HS) && by == (CEntity*)FindPlayerPed(0) && mode == 0x37;
    if (rocket) cam::Mode() = 8;  // MODE_ROCKETLAUNCHER
    bool fired = g_origDriveByFire(weapon, edx, by, start, barrel, target, at, origin);
    if (rocket) cam::Mode() = mode;
    return fired;
}

int WeaponModel(int weaponType);

using GangDriveByFn = bool(__fastcall*)(void*, void*, CPed*);
GangDriveByFn g_origGangDriveBy = nullptr;
bool __fastcall HookGangDriveByProcess(void* task, void* edx, CPed* ped) {
    if (!task || !ped) return g_origGangDriveBy(task, edx, ped);
    auto ours = g_ourDriveBy.find(ped);
    // The other player's copy leans out with its owner's gun: a pistol's model was not in memory here (a copy's guns come
    // without a blocking load), the task's start added none, and it fired from its fingers (issue #65). Our own player
    // with a rifle had none either: the task adds the models of the drive-by guns only.
    bool player = ped == (CPed*)FindPlayerPed(0) || Players::Instance().FindByPed(ped);
    // the gun's info the task keeps from its start: taken anew each step, as the gun in hand can change while leaning out
    // (PassengerWeaponWheel, the other player's copy following its owner's)
    if (player) Field<void*>(task, GAME_FIELD_OFFSET("CTaskSimpleGangDriveBy", "m_pWeaponInfo", 0x30)) = nullptr;  // CTaskSimpleGangDriveBy::m_pWeaponInfo
    auto gunInHand = [ped] {
        if (!ped || Field<void*>(ped, GAME_FIELD_OFFSET("CPed", "m_pWeaponClump", 0x4F4))) return;  // CPed::m_pWeaponObject
        if (int model = WeaponModel(ped->ActiveWeapon().type); model > 0) {
            if (IsModelLoaded(model)) CallMethod<0x5E5ED0>(ped, model);  // CPed::AddWeaponModel
            else RequestModel(model, 0);
        }
    };
    if (player) gunInHand();
#ifdef _WIN64
    // sa_modern's ProcessPed rejects a rocket launcher before the drive-by can run (the legacy build patched that test in
    // place). Temporarily present the rocket as instant-hit to the task, then restore the shared weapon info.
    void* patchInfo = nullptr;
    int32_t savedFire = 0;
    if (player && ped) {
        const int type = ped->ActiveWeapon().type;
        void* info = type ? Call<0x743C60, void*>(type, (uint8_t)1) : nullptr;  // CWeaponInfo::GetWeaponInfo
        if (info && Field<int32_t>(info, 0) != 1 && DriveByWeaponOk(info, ped)) {
            patchInfo = info;
            savedFire = Field<int32_t>(info, 0);
            Field<int32_t>(info, 0) = 1;  // FIRETYPE_INSTANT_HIT
        }
    }
#endif
    // let go: the task's own way out, command 7 (m_nNextCommand; a player's pad sets only 1 and 2 below 4). The rest of
    // the lean-out animation brings the passenger back in, and the task finishes when it is over. Finishing it at once
    // (m_bIsFinished) left the passenger leaning out of the window with the gun until two clicks.
    if (ours != g_ourDriveBy.end() && !(Passenger(ped) ? AimFromSeat(GetPad(0)) : DriverAiming(ped))) Field<int8_t>(task, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_nNextCommand", 0x0F)) = 7;
    bool done = g_origGangDriveBy(task, edx, ped);
#ifdef _WIN64
    if (patchInfo) Field<int32_t>(patchInfo, 0) = savedFire;
#endif
    if (player && !done) gunInHand();  // taken away in the task's own step: the frame is drawn with it (#35)
    // Our driver leaning out: the aim camera (CCam::Process_AimWeapon) takes a driver's aim back to the car's nose once
    // its idle timer (0xB6EC48, ms) is past 2 s with the aim within 30 degrees of it, or past 5 s. The timer stops only
    // for the stick of the split-screen mode, a shot resets it only below 2 s, and the mouse does neither: the camera
    // crept to the middle while the driver held the mouse still to shoot (01.11, again 02.11). Kept at 0 while leaning out.
    if (!done && ours != g_ourDriveBy.end() && ped == (CPed*)FindPlayerPed(0) && !Passenger(ped)) Ref<int32_t>(0xB6EC48) = 0;
    if (done && ours != g_ourDriveBy.end()) {
        if (void* playerInfo = CallMethod<0x609FF0, void*>(ped)) Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) = ours->second;
        g_ourDriveBy.erase(ours);
    }
    return done;
}

// The aim camera of a player in a vehicle (leaning out of a window) or tied onto one (the V view, Aboard). Its target is
// the ped, not the vehicle, and CCam::Process smooths a ped's place (0x5273E5): the speed it keeps is a frame's move over
// max(ms_fTimeStep, 1), too little above 50 frames a second, and a step under 0.2 (4 ms) starts the smoothing over. On foot
// nobody sees it. In a car at 12 m/s without the frame limiter the camera hung 20-30 cm behind, and where the frames came in
// pairs, a short one and a long one, it caught up at every other: the car jumped to and fro before the camera (#201). The
// ped's own place is taken, as on foot with the mouse: it is set after the vehicle's move (CWorld::Process).
using MouseCamFn = bool(__fastcall*)(void*, void*);
MouseCamFn g_origMouseCam = nullptr;
bool __fastcall HookMouseCam(void* cam, void* edx) {
    CPlayerPed* me = FindPlayerPed(-1);
    return g_origMouseCam(cam, edx) || (Net().Online() && me && (me->InVehicle() || me->AttachedTo()));
}

// The way back to the vehicle's own camera (CCamera::StartTransition, 1.35 s) glides from where the aim camera stood in the
// world: the car drove 5 m on before the camera caught up (#201). The places it glides from go along with the vehicle.
using CamControlFn = void(__fastcall*)(void*, void*);
CamControlFn g_origCamControl = nullptr;
void __fastcall HookCamControl(void* camera, void* edx) {
    constexpr uint16_t kLeaningOut = 0x37;  // MODE_AIMWEAPON_FROMCAR
    static uint16_t mode = 0;               // last frame's
    static uint32_t started = 0;            // CCamera::m_nTimeTransitionStart of the last glide
    static bool ours = false;               // it goes from or to the lean-out's camera
    static CVehicle* rode = nullptr;
    static CVector was;
    g_origCamControl(camera, edx);
    if (uint32_t t = Field<uint32_t>(camera, GAME_FIELD_OFFSET("CCamera", "m_uiTimeTransitionStart", 0x78)); t != started) started = t, ours = mode == kLeaningOut || cam::Mode() == kLeaningOut;
    mode = cam::Mode();
    CPlayerPed* me = FindPlayerPed(-1);
    CVehicle* v = Net().Online() && me && me->InVehicle() ? me->Vehicle() : nullptr;
    CVector now = v ? v->GetPosition() : CVector{}, step = now - was;
    if (v && v == rode && ours && Field<uint8_t>(camera, GAME_FIELD_OFFSET("CCamera", "m_uiTransitionState", 0x58)) && step.Length() < 5.0f)  // m_bTransitionState; no teleport
        for (int at : {GAME_FIELD_OFFSET("CCamera", "m_cvecStartingSourceForInterPol", 0x890), GAME_FIELD_OFFSET("CCamera", "m_cvecStartingTargetForInterPol", 0x89C),
                       GAME_FIELD_OFFSET("CCamera", "m_vecSourceWhenInterPol", 0x8D8), GAME_FIELD_OFFSET("CCamera", "m_vecTargetWhenInterPol", 0x8E4)})
            Field<CVector>(camera, at) = Field<CVector>(camera, at) + step;
    rode = v, was = now;
}

// A swimmer at the Skimmer, the Vortex, the Sea Sparrow or the Leviathan goes to the nearer of its two front doors
// (CTaskComplexEnterCar::CreateFirstSubTask, and again on the way: CTaskComplexGoToCarDoorAndStandStill), whatever seat it
// wants: a passenger swam to the pilot's door and went to pull the other player's copy out of it, and a pilot to the
// passenger's door with the other player in that seat. Neither got in, from a pier both did (a player's report, 08.11).
// A player's (ours or a copy) goes to the free front seat's door while the other front seat is taken.
using NearestDoorFn = bool(__cdecl*)(CPed*, CVehicle*, CVector*, int*);
NearestDoorFn g_origNearestDoor = nullptr;
bool __cdecl HookNearestCarDoor(CPed* ped, CVehicle* v, CVector* pos, int* door) {
    bool found = g_origNearestDoor(ped, v, pos, door);
    if (!found || !ped || !v || !ped->IsPlayer() || !(ped->PhysicalFlags() & 0x100) || (ped->PedFlags() & 1))  // bSubmergedInWater, bIsStanding
        return found;
    int model = v->ModelIndex();
    if ((model != 460 && model != 539 && model != 447 && model != 417) || (*door != 10 && *door != 8) || v->MaxPassengers() < 1)
        return found;
    bool pilots = *door == 10;  // CAR_DOOR_LF, the pilot's; CAR_DOOR_RF (8) is the first passenger's
    if (!(pilots ? v->Driver() : v->Passengers()[0]) || (pilots ? v->Passengers()[0] : v->Driver())) return found;
    *door = pilots ? 8 : 10;
    Call<0x64E740, CVector*>(pos, v, *door);  // CCarEnterExit::GetPositionToOpenCarDoor
    return true;
}

// Getting in, a ped stops the car for itself (CTaskComplexEnterCar::PrepareVehicleForPedEnter, 0x63AC10: the autopilot's
// cruise speed to 0, the old one kept in the task), and the task gives it back at its end only when the one who got in is
// no player (CreateSubTask's TASK_FINISHED, 0x63E7A2): in the game a player takes a driver's seat, or a passenger's in a
// script's car the script drives on. G seats a player beside any driver, and the passer-by at the wheel stood there for
// good, after the player got out too, till something scared it into driving (#182). Beside a passer-by of the street in a
// car of the street the speed comes back for a player too (ours, or the other player's character).
using EnterCarSubTaskFn = void*(__fastcall*)(void*, void*, int, CPed*);
EnterCarSubTaskFn g_origEnterCarSubTask = nullptr;
void* __fastcall HookEnterCarSubTask(void* task, void* edx, int type, CPed* ped) {
    void* sub = g_origEnterCarSubTask(task, edx, type, ped);
    if (type != 1302 || !ped || !ped->IsPlayer() || !ped->InVehicle()) return sub;  // TASK_FINISHED, a player got in
    auto* v = Field<CVehicle*>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_pTargetVehicle", 0x0C));  // CTaskComplexEnterCar::m_Car
    float speed = Field<float>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_fCruiseSpeed", 0x48));  // m_CruiseSpeed: -1 when the car had none to keep
    CPed* driver = v && ped->Vehicle() == v ? v->Driver() : nullptr;
    if (!driver || driver == ped || driver->IsPlayer() || speed < 1.0f || Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "AutoPilot", 0x390) + GAME_FIELD_OFFSET("CAutoPilot", "CruiseSpeed", 0x40)) != 0) return sub;
    // a mission's driver or car (and the other game's car: a mission one here) is its script's to drive on
    if (driver->CreatedBy() != 1 /* PED_GAME */ || (v->CreatedBy() != 1 && v->CreatedBy() != 3)) return sub;  // RANDOM, PARKED
    Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "AutoPilot", 0x390) + GAME_FIELD_OFFSET("CAutoPilot", "CruiseSpeed", 0x40)) = (uint8_t)std::min(speed, 255.0f);  // CAutoPilot::m_nCruiseSpeed
    LOGI("A player got in beside a passer-by at the wheel: its cruise speed %d back", (int)speed);
    return sub;
}

// A place by a player who swims, for ours to be put at (/tp, /tphere, a mission's follow, a respawn by the host). The
// game lets a person swim only within 3 m of the surface or once it touches water (CWaterLevel::GetWaterLevel 0x6EB690
// with physicalFlags.bTouchingWater, CPed::ProcessBuoyancy): ours put by a diver walked on the sea bed as on land (#214,
// a chat of 17.12). It goes up to the surface over that place and swims there. Only by a swimmer: a dry place under the
// sea's level (a tunnel) keeps its height. centre: the body's middle, as the states carry it; true: it went up.
static bool UpToSurface(const OnFootState& by, CVector& centre) {
    float level = 0.0f;
    if (!(by.flags & OnFootState::F_SWIMMING) ||
        !Call<0x6EB690, bool>(centre.x, centre.y, centre.z, &level, (uint8_t)1, (CVector*)nullptr) || level - centre.z <= 1.0f)
        return false;
    LOGI("By a swimming player %.1f m under the surface: put at the surface instead", level - centre.z);
    centre.z = level;
    return true;
}

// Two players dead or busted at about the same time come back at the same hospital or police station door, one inside
// the other: the one whose game was done first stood stuck in the other, still in its respawn view, until that ended.
// Ours comes back 1.5 m to the right when the other player's copy is at that door already (both at once: KeepApart).
// By the host for a partner killed or busted in its mission: on foot at its side, or beside its car, bike or quad on the
// ground (#178, 13.12: a partner who rode with the host or drove after it came back at the hospital, only a host on foot
// counted). Not by a host in the air, on the water or dead, nor 300 m from where we died: there is our place now.
bool ByTheHost(const RemotePlayer& host, const CVector& died, CVector& at, float& heading) {
    if ((died - host.ped->GetPosition()).Length() >= 300.0f) return false;
    if (host.mode == RemotePlayer::Mode::OnFoot) {
        if (host.state.flags & OnFootState::F_DEAD) return false;
        float h = host.state.rotation;
        at = host.state.pos + PartnerSide(h, Net().MyId(), 2.0f);
        CVector mid = at + CVector{0.0f, 0.0f, 1.0f};  // the respawn puts the body's middle 1 m over it (CPed::Teleport)
        if (UpToSurface(host.state, mid)) at = mid - CVector{0.0f, 0.0f, 1.0f};
        heading = h * 57.29578f;
        return true;
    }
    CVehicle* v = host.ped->InVehicle() ? host.ped->Vehicle() : nullptr;
    CMatrix* m = v ? v->Matrix() : nullptr;
    int type = v ? v->VehicleSubClass() : -1;
    if (!m || host.ped->Health() <= 0.0f ||
        (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK && type != VEHICLE_TYPE_QUAD && !v->IsBike()))
        return false;
    float h = std::atan2(-m->forward.x, m->forward.y);
    CVector q = v->GetPosition() + PartnerSide(h, Net().MyId(), 3.5f);
    bool found = false;
    float z = Call<0x5696C0, float>(q.x, q.y, q.z + 2.0f, &found, (CEntity**)nullptr);  // CWorld::FindGroundZFor3DCoord
    if (!found || std::fabs(z - q.z) > 3.0f) return false;  // no ground beside it here: the hospital, as before
    at = {q.x, q.y, z + 1.0f};
    heading = h * 57.29578f;
    return true;
}

using RestoreFn = void(__cdecl*)(CPlayerPed*, CVector, float);
RestoreFn g_origRestore = nullptr;
void __cdecl HookRestorePlayer(CPlayerPed* player, CVector pos, float heading) {
    // Killed or busted in the host's mission (its enemies go for every PLAYER1): back by the host, not at a hospital
    // across the map while the mission goes on
    if (Net().Online() && !Net().IsHost() && player == FindPlayerPed(0) && HostMissionRecent(0))
        if (const RemotePlayer* host = Players::Instance().Get(Net().HostId()); host && host->ped && host->hasState && host->state.area == 0)
            if (CVector at; ByTheHost(*host, player->GetPosition(), at, heading)) {
                pos = at;
                LOGI("Respawn by the host%s: its mission goes on", host->mode == RemotePlayer::Mode::OnFoot ? "" : ", beside its vehicle");
            }
    if (Net().Online() && player == FindPlayerPed(0))
        for (auto& [id, rp] : Players::Instance().All()) {
            if (!rp.ped) continue;
            CVector d = rp.ped->GetPosition() - pos;
            if (d.Length2D() > 1.5f || std::fabs(d.z) > 3.0f) continue;
            float h = heading * 0.0174533f;  // degrees: 0 faces north, the right is (cos, sin)
            pos = pos + CVector{std::cos(h), std::sin(h), 0.0f} * 1.5f;
            LOGI("Respawn 1.5 m aside: player %d stands at the door", id);
            break;
        }
    // A katana's forced kill takes the head off (CPed::RemoveBodyPart: bRemoveHead, m_nBodypartToRemove) and a respawn never
    // puts it back (CPlayerPed::SetInitialState leaves both): in single player no katana kills CJ so, but the other
    // player's copy is a PLAYER1 ped, whose katana does (29.10: both came back headless)
    if (player == FindPlayerPed(0) && (player->PedFlags() & 0x8000u)) {
        player->PedFlags() &= ~0x8000u;
        Field<int8_t>(player, GAME_FIELD_OFFSET("CPed", "m_nLimbRemoveIndex", 0x754)) = -1;  // as the constructor sets it
        LOGI("Respawn: the head is back");
    }
    g_origRestore(player, pos, heading);
}

// The copy dies by TASK_DIE, and that task always falls the same way (KO_shot_front): its owner fell otherwise (a
// spin, a skid back, hit in the face). Our TASK_DIE gets the owner's animation (G_PLAYER_DEATH) in its constructor.
int g_dieAnim = -1;  // set around our TASK_DIE: the default group's animation to fall with
int g_dieGroup = 0;  // ANIM_GROUP_DEFAULT, or the knife's when the copy lies in a stealth kill's KILL_KNIFE_PED_DIE
using DieCtorFn = void*(__fastcall*)(void*, void*, int, int, int, float, float, bool, bool, int, bool);
DieCtorFn g_origDieCtor = nullptr;
void* __fastcall HookDieCtor(void* task, void* edx, int weapon, int group, int anim, float delta, float speed, bool stealth,
                             bool falling, int dir, bool railing) {
    if (g_dieAnim >= 0) group = g_dieGroup, anim = g_dieAnim;
    return g_origDieCtor(task, edx, weapon, group, anim, delta, speed, stealth, falling, dir, railing);
}

// Both riders of a bike come off by one event each (CBike::DamageKnockOffRider: CEventKnockOffBike with the bike's speed,
// the impact and the side it came from), and CEventKnockOffBike::CalcForcesAndAnims (0x4B0020) throws the rider it is
// handled for. The rider behind ours is another player's copy: thrown here by our physics, while in its own game our
// bike is a copy that runs into nothing, so its player only saw ours fall and stepped off, and its copy here got up and
// was carried over to it (26.11). The event's numbers go to that player, whose game throws its own player with the same
// event (HandleKnockOff).
using KnockForcesFn = int32_t(__fastcall*)(void*, void*, CPed*);
KnockForcesFn g_origKnockForces = nullptr;
int32_t __fastcall HookKnockForces(void* ev, void* edx, CPed* ped) {
    Players::Instance().TellKnockOff(ev, ped);
    return g_origKnockForces(ev, edx, ped);
}

// DELETE_CHAR deletes whoever it is given (CTheScripts::RemoveThisPed). A mission that clears "the player's car" for
// the people it brings deletes its passengers: in "Sweet's Girl" the host rode with the partner driving, the host's own
// CJ was deleted, and the host's game crashed on its next look at him (the partner's screen stayed dark). A player, ours
// or the other one's copy, only gets out of the car; vanilla scripts never delete a player.
// Ours riding beside the other player moves to a free back seat instead (the mission frees seats 0 and 1 for its own
// people): put out, the host was no longer in the car, and Sweet and the girl, his group, got out after him again and
// again (28.10). The other one's copy is moved by its own game (YieldClaimedSeat).
using RemovePedFn = void(__cdecl*)(CPed*);
RemovePedFn g_origRemoveThisPed = nullptr;
void __cdecl HookDeleteChar(CPed* ped) {
    if (ped && ped->IsPlayer()) {
        int seat = -1;
        if (CVehicle* v = ped->InVehicle() ? ped->Vehicle() : nullptr) {
            if (ped == FindPlayerPed(0) && v->Driver() != ped)
                for (int s = std::min<int>(v->MaxPassengers(), 8) - 1; s >= 0 && seat < 0; --s)
                    if (!v->Passengers()[s]) seat = s;
            CVector p = ped->GetPosition();
            Cmd(0x0362).I(GetPedRef(ped)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            if (seat >= 0) Cmd(0x0430).I(GetPedRef(ped)).I(GetVehicleRef(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        }
        if (seat >= 0) LOGW("A script deleted a player (ours): moved to seat %d of its car instead", seat);
        else LOGW("A script deleted a player (%s): out of its car instead", ped == FindPlayerPed(0) ? "ours" : "a copy");
        return;
    }
    g_origRemoveThisPed(ped);
}

// The water under another player's copy tied onto a vehicle (features/aboard, a gunner): CPed::ProcessBuoyancy counts
// a player as on its boat when it stands in contact with it or a line down from it meets the boat, but the copy is tied
// on as a ped of the street (Missions), with its collision on and the boat's off for it, so it neither stands on it nor
// is ever in contact. Its water raised CEventInWater and a player's swim (14.11: standing on a fast boat or on waves, the
// copy went under the boat and behind it till its player sat or stood again; a likely cause, not seen in the game). Its
// attachment holds it, and its own game decides whether it is in the water: here there is none for it.
using BuoyancyFn = void(__fastcall*)(CPed*, void*);
BuoyancyFn g_origBuoyancy = nullptr;
void __fastcall HookPedBuoyancy(CPed* ped, void* edx) {
    if (ped && ped->AttachedTo() && ped != (CPed*)FindPlayerPed(0) && Players::Instance().FindByPed(ped)) {
        ped->PhysicalFlags() &= ~(CPhysical::PF_TOUCHING_WATER | CPhysical::PF_SUBMERGED_IN_WATER);
        return;
    }
    g_origBuoyancy(ped, edx);
}

using ProcessControlFn = void(__fastcall*)(CPlayerPed*, void*);
ProcessControlFn g_origProcessControl = nullptr;
bool g_inRemoteContext = false;

void __fastcall HookPlayerProcessControl(CPlayerPed* self, void* edx) {
    RemotePlayer* rp = g_inRemoteContext ? nullptr : Players::Instance().FindByPed(self);
    if (!rp) {
        g_origProcessControl(self, edx);
        return;
    }
    LocalContext saved;
    SaveLocal(saved);
    ApplyRemote(*rp);
    g_inRemoteContext = true;
    g_origProcessControl(self, edx);
    DriveBy(self);  // still under its pad and camera
    g_inRemoteContext = false;
    LeaveRemote(*rp, saved);
    // Aiming, the game turned the copy to where its owner's camera aims from where the copy stands: up to 7 degrees off.
    // A half turn on foot could also go round the other way. It faces as its owner.
    if (rp->mode == RemotePlayer::Mode::OnFoot && rp->hasState && !rp->animHeld && !self->InVehicle() &&
        !(rp->state.flags & OnFootState::F_DEAD) &&
        ((rp->state.pad.buttons & PadState::B_RS1) || std::fabs(WrapAngle(rp->state.rotation - self->CurrentRotation())) > 0.8f))
        self->CurrentRotation() = self->AimingRotation() = rp->state.rotation;
    Field<bool*>(self, GAME_FIELD_OFFSET("CPed", "m_pbGogglesEffect", 0x500)) = nullptr;  // CPed::m_pGogglesState: taking its goggles off must not switch ours off
}

// A player's gun on foot fires after the frame's processing (CTaskSimpleUseGun::SetPedPosition from
// CWorld::ProcessPedsAfterPreRender), not in its ProcessControl, and only while the gun's info its task took is that of
// the skill read then (CPed::GetWeaponSkill: a player's comes from CStats). The copy's was taken with its owner's skills
// and met ours there: with their skills for that gun apart (poor, gangster, hitman) the copy aimed and never fired, and
// neither player saw the other's shots (29.10). A shot due this frame fires in the copy's context: its skills,
// and where its owner aims instead of our camera.
using UseGunPositionFn = bool(__fastcall*)(void*, void*, CPed*);
UseGunPositionFn g_origUseGunPosition = nullptr;
bool __fastcall HookUseGunPosition(void* task, void* edx, CPed* ped) {
    // m_IsFiringGunRightHandThisFrame, m_IsFiringGunLeftHandThisFrame
    RemotePlayer* rp = g_inRemoteContext || !(Field<uint8_t>(task, GAME_FIELD_OFFSET("CTaskSimpleUseGun", "m_nFireGunThisFrame", 0x0D)) & 3) ? nullptr : Players::Instance().FindByPed(ped);
    if (!rp || !rp->ped) return g_origUseGunPosition(task, edx, ped);
    LocalContext saved;
    SaveLocal(saved);
    ApplyRemote(*rp);
    g_inRemoteContext = true;
    bool r = g_origUseGunPosition(task, edx, ped);
    g_inRemoteContext = false;
    LeaveRemote(*rp, saved);
    return r;
}

// The remote player's gang work (CPlayerPed::ProcessGroupBehaviour, called from its ProcessControl): recruiting this
// game's Grove members with its buttons, and the Grove gang's hate for cops from its wanted level here, which is not
// its real one. Its own game runs its gang.
using GroupBehaviourFn = void(__fastcall*)(CPlayerPed*, void*, CPad*);
GroupBehaviourFn g_origGroupBehaviour = nullptr;
void __fastcall HookGroupBehaviour(CPlayerPed* self, void* edx, CPad* pad) {
    if (!g_inRemoteContext) g_origGroupBehaviour(self, edx, pad);
}

// Its photos are its game's (a snapshot it gets there comes over as a pickup): here CWeapon::TakePhotograph flashed
// this screen, saved it to this player's gallery and paid this player for a snapshot in this view
using TakePhotoFn = bool(__fastcall*)(void*, void*, CEntity*, CVector*);
TakePhotoFn g_origTakePhoto = nullptr;
bool __fastcall HookTakePhotograph(void* weapon, void* edx, CEntity* owner, CVector* point) {
    return !g_inRemoteContext && g_origTakePhoto(weapon, edx, owner, point);
}

using GetInfoFn = CPlayerInfo*(__fastcall*)(CPlayerPed*, void*);
GetInfoFn g_origGetPlayerInfo = nullptr;
CPlayerInfo* __fastcall HookGetPlayerInfoForThisPlayerPed(CPlayerPed* self, void* edx) {
    if (Players::Instance().FindByPed(self)) return PlayerInfo(kRemoteSlot);
    return g_origGetPlayerInfo(self, edx);
}

// Every PLAYER1 ped gets real-time shadow number 0, and the remote player is one too (enemies attack it). The two
// players took that shadow from each other, and the one left holding it without owning it crashed the game when it was
// deleted: CPhysical::~CPhysical returns the shadow to its owner (a world load, the game's exit). The remote player
// takes a free shadow like any other ped.
using GetShadowFn = void*(__fastcall*)(void*, void*, CPed*);
GetShadowFn g_origGetShadow = nullptr;
void* __fastcall HookGetRealTimeShadow(void* manager, void* edx, CPed* e) {  // CRealTimeShadowManager::GetRealTimeShadow
    bool remote = e->IsPed() && e->PedType() == PED_TYPE_PLAYER1 && e != FindPlayerPed(0);
    if (remote) e->PedType() = PED_TYPE_PLAYER2;
    void* shadow = g_origGetShadow(manager, edx, e);
    if (remote) e->PedType() = PED_TYPE_PLAYER1;
    return shadow;
}

// Every vehicle's sound (CAEVehicleAudioEntity::Service) takes a PLAYER1 driver for the player: the remote player's
// car turned this game's radio on and took over the player's engine sounds, and with both players driving the two
// cars fought over one radio. For its sound the remote driver is not a player.
using VehicleAudioFn = void(__fastcall*)(void*, void*);
VehicleAudioFn g_origVehicleAudio = nullptr;
void __fastcall HookVehicleAudioService(void* audio, void* edx) {
    auto* veh = Field<CVehicle*>(audio, GAME_FIELD_OFFSET("CAEAudioEntity", "m_pGameEntity", 0x4));  // CAEAudioEntity::m_pEntity
    CPed* driver = veh ? veh->Driver() : nullptr;
    bool remote = driver && driver->PedType() == PED_TYPE_PLAYER1 && driver != FindPlayerPed(0);
    if (remote) driver->PedType() = PED_TYPE_PLAYER_NETWORK;
    g_origVehicleAudio(audio, edx);
    if (remote) driver->PedType() = PED_TYPE_PLAYER1;
}

// The other players' weapon icon goes next to the health bar over their heads. The HUD's sprite code draws it right
// after the HUD: the icons are textures of the weapon models' dictionaries ("<model>ICON"), the fist is a HUD sprite.
void DrawWeaponIcon(int weapon, float x, float y, float w, float h, uint8_t alpha) {
    if (weapon < 0 || !WeaponInTable(weapon)) return;  // from the network: a mod's weapon our table knows too (#143)
    struct { void* texture; } sprite{};  // CSprite2d
    void* info = Call<0x743C60, void*>(weapon, (uint8_t)1);  // CWeaponInfo::GetWeaponInfo, standard skill
    int model = info ? Field<int32_t>(info, GAME_FIELD_OFFSET("CWeaponInfo", "m_modelId", 0x0C)) : -1;     // m_nModelId1
    if (model <= 0) {
        sprite.texture = Ref<void*>(0xBAB1FC);  // CHud::Sprites[SPRITE_FIST]
    } else {
        void* mi = ModelInfoOf(model);
        auto* txds = Ref<CPoolHeader*>(0xC8800C);  // CTxdStore::ms_pTxdPool
        int slot = mi ? Field<int16_t>(mi, GAME_FIELD_OFFSET("CBaseModelInfo", "m_txdIndex", 0x0A)) : -1;  // m_nTxdIndex
        if (!txds || slot < 0 || slot >= txds->size || txds->byteMap[slot] < 0) return;
        void* dict = txds ? Ref<void*>((uintptr_t)txds->objects + (uintptr_t)slot * GAME_CLASS_SIZE("TxdDef", 0xC) +
                                       GAME_FIELD_OFFSET("TxdDef", "pTxd", 0x0))  // TxdDef::m_pRwDictionary
                           : nullptr;
        uint32_t key = Call<0x53CF70, uint32_t>(Field<uint32_t>(mi, GAME_FIELD_OFFSET("CBaseModelInfo", "m_hashKey", 0x04)), "ICON");  // CKeyGen::AppendStringToKey
        if (dict) sprite.texture = Call<0x734E50, void*>(dict, key);               // RwTexDictionaryFindHashNamedTexture
    }
    if (!sprite.texture) return;
    float rect[4] = {x, y + h, x + w, y};  // CRect: left, bottom, right, top
    CRGBA color{255, 255, 255, alpha};
    CallMethod<0x728350>(&sprite, rect, &color);  // CSprite2d::Draw(const CRect&, const CRGBA&)
}

// and its wanted level left of the health bar: the HUD's own stars (CHud::DrawWanted: "]" of FONT_GOTHIC in gold),
// smaller. CFont::DrawFonts prints them right after the HUD.
void DrawWantedStars(int level, float right, float midY, uint8_t alpha) {
    if (level <= 0) return;
    float scaleX = ScreenWidth() / 640.0f * 0.605f * 0.6f, scaleY = ScreenHeight() / 448.0f * 1.21f * 0.6f;
    CRGBA gold = Field<CRGBA>((const void*)game::ResolveKey(0xBAB22C), 6 * GAME_CLASS_SIZE("CRGBA", 4));  // CHudColours HudColour: HUD_COLOUR_GOLD
    gold.a = alpha;
    Call<0x7195C0>(false, false);          // CFont::SetBackground
    Call<0x719380>(scaleX, scaleY);        // CFont::SetScale
    Call<0x719610>(2);                     // CFont::SetAlignment: right
    Call<0x7195B0>(true);                  // CFont::SetProportional
    Call<0x719490>(0);                     // CFont::SetFontStyle: FONT_GOTHIC
    Call<0x719590>(1);                     // CFont::SetOutlinePosition
    CRGBA drop{0, 0, 0, alpha};
    Call<0x719510>((const void*)&drop);  // CFont::SetDropColor: CRGBA passed by reference (x64 needs an address)
    Call<0x719430>((const void*)&gold);  // CFont::SetColor: CRGBA passed by reference
    char text[8] = {}, gxt[8] = {};
    memset(text, ']', (size_t)std::min(level, 6));
    Call<0x718600>((const char*)text, gxt);              // AsciiToGxtChar
    Call<0x71A700>(right, midY - 8.0f * scaleY, (const char*)gxt);  // CFont::PrintString
}

using HudDrawFn = void(__cdecl*)();
HudDrawFn g_origHudDraw = nullptr;
void __cdecl HookHudDraw() {
    // F7 (03.11): the radar, money, health, weapon, stars and the car's name go the way the game's HUD switch and its
    // scripts hide them. The call itself runs: the shops' menus (CMenuSystem::Process), help boxes and mission texts.
    if (core::InterfaceHidden()) {
        uint8_t& hudOnByte = Ref<uint8_t>(addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "m_PrefsDisplayHud", 0x21));  // FrontEndMenuManager.m_bHudOn
        bool hudOn = hudOnByte != 0;
        bool& noRadar = Ref<bool>(0xBAA3FB);    // CHud::bScriptDontDisplayRadar
        bool& noCarName = Ref<bool>(0xBAA3F9);  // CHud::bScriptDontDisplayVehicleName
        bool a = hudOn, b = noRadar, c = noCarName;
        hudOnByte = 0, noRadar = true, noCarName = true;
        g_origHudDraw();
        hudOnByte = a ? 1 : 0, noRadar = b, noCarName = c;
        return;
    }
    g_origHudDraw();
    if (Net().Online() && !Cfg().cleanScreen) Players::Instance().DrawWeaponIcons();
}

// a colour for CHANGE_BLIP_COLOUR: the game's own (CRadar::GetRadarTraceColour: 0 red, 1 green, 2 blue, 3 white, 4
// yellow) or any other as RGBA (it takes a value over 8 as one); -1: none, or not one (64 bits: a red over 0x7F is an RGBA
// with the top bit set, it was taken for none)
int64_t BlipColour(const std::string& name) {
    static const std::pair<const char*, int> kNamed[] = {{"red", 0}, {"green", 1}, {"blue", 2}, {"white", 3}, {"yellow", 4}};
    for (auto& [n, c] : kNamed)
        if (name == n) return c;
    if (name.size() != 6 || name.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return -1;
    return (int64_t)((uint32_t)strtoul(name.c_str(), nullptr, 16) << 8 | 0xFF);
}

}  // namespace

// in the colour its player chose for itself. CRadar::GetRadarTraceColour: one of the game's (the allies' blue for none: a
// threat as a friend), or RGBA as it is
CRGBA MarkRgba(const std::string& colour) {
    int64_t c = BlipColour(colour);
    uint32_t rgba = c > 8 ? (uint32_t)c : Call<0x584770, uint32_t>((int)(c < 0 ? 7 : c), true, true);
    return CRGBA{(uint8_t)(rgba >> 24), (uint8_t)(rgba >> 16), (uint8_t)(rgba >> 8), 255};
}
CRGBA MarkRgba(const RemotePlayer& rp) { return MarkRgba(rp.markColour); }
bool MarkColourChosen(const std::string& colour) { return BlipColour(colour) >= 0; }

float ArrowAngle(float heading, bool topDown, bool mapShown, float transformHeading) {
    constexpr float kPi = 3.14159265f;
    return (topDown || mapShown) ? heading + kPi : heading - (transformHeading + kPi);
}

// The colour a player chose for its mark: its nickname, its mark and its waypoint in one colour, whose is whose (the
// players' wish, 10.11), the host's as well. None chosen: the host's light blue, a partner's light green.
uint32_t NameColour(uint8_t id) {
    const RemotePlayer* rp = id == Net().MyId() ? nullptr : Players::Instance().Get(id);
    std::string colour = id == Net().MyId() ? Cfg().markColour : rp ? rp->markColour : "";
    if (BlipColour(colour) < 0) return id == Net().HostId() ? 0xFF64B4FF : 0xFF78DC78;
    CRGBA c = MarkRgba(colour);
    return 0xFF000000u | (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b;
}

namespace {
// The other player on the radar and the map as an arrow turned with its heading, the way CRadar::DrawBlips draws the
// game's own player (the centre sprite, DrawRotatingRadarSprite), in its mark's colour: a dot did not tell where it went
// (asked for in the chat on October 25). Its blip stays for the rest, not drawn (CHANGE_BLIP_DISPLAY 0). Drawn from
// Waypoints' hook of CRadar::DrawBlips: a second hook of ours on it was refused (MH_ERROR_ALREADY_CREATED).
bool g_arrowHook = false;
bool Arrows() { return g_arrowHook && Cfg().partnerArrow; }
// DrawRotatingRadarSprite is fed a world heading resolved for the view. The pause map is north-up even
// when the gameplay camera's transform heading is stale (CRadar::CalculateCachedSinCos sets sin/cos to
// 0/1 when FrontEndMenuManager.DisplayingMap is set and leaves gTransformHeading untouched); the game's
// own map arrow therefore uses FindPlayerHeading + PI, not the radar-rotated formula. The old code only
// checked MODE_TOPDOWN, so on the map with a normal camera the remote arrows were rotated by the stale
// camera heading.
void DrawArrows() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!Arrows() || !Net().Online() || !me) return;
    // SCREEN_STRETCH_X(5), RsGlobal.maximumWidth: smaller than CJ's own arrow (8), which it looked bigger than (27.10)
    uint32_t size = (uint32_t)(game::ScreenWidth() / 640.0f * 5.0f);
    bool topDown = game::cam::Mode() == 1;  // TheCamera's active cam: MODE_TOPDOWN
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.blip || !rp.ped || !IsPedValid(rp.ped) || rp.ped->AreaCode() != PlayerArea(me)) continue;
        CRGBA colour = MarkRgba(rp);
        CEntity* e = rp.ped->InVehicle() && rp.ped->Vehicle() ? (CEntity*)rp.ped->Vehicle() : (CEntity*)rp.ped;
        if (CVehicle* toy = RemoteToy(rp)) e = toy;  // where its player looks from: its toy, not its CJ standing by (31.10)
        CMatrix* m = e->Matrix();
        if (!m) continue;
        CVector p = e->GetPosition();
        CVector2D world{p.x, p.y}, radar, screen;
        Call<0x583530>(&radar, &world);   // CRadar::TransformRealWorldPointToRadarSpace
        Call<0x5832F0, float>(&radar);    // CRadar::LimitRadarPoint: on the edge when farther
        Call<0x583480>(&screen, &radar);  // CRadar::TransformRadarPointToScreenSpace
        float heading = std::atan2(-m->forward.x, m->forward.y);  // CPlaceable::GetHeading
        bool mapShown = Ref<uint8_t>(addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "DisplayingMap", 0x59)) != 0;
        float angle = ArrowAngle(heading, topDown, mapShown, Ref<float>(0xBA8310));
        // CRadar::RadarBlipSprites[RADAR_SPRITE_CENTRE]
        #ifdef _WIN64
        void* sprite = (void*)((uint8_t*)game::binding::Symbol("?RadarBlipSprites@CRadar@@2PAVCSprite2d@@A") +
                               2 * GAME_CLASS_SIZE("CSprite2d", 4));  // RADAR_SPRITE_CENTRE
#else
        void* sprite = (void*)0xBAA258;
#endif
        Call<0x584850>(sprite, screen.x, screen.y, angle, size, size, &colour);  // CRadar::DrawRotatingRadarSprite
    }
}

// A save keeps every PLAYER1 ped on foot (CPools::SavePedPool), and the remote player is one: the host's saves and the
// worlds it sent carried a copy of the partner. Loading made every such ped a CPlayerPed of player 0 sharing its data,
// so a second CJ walked by this game's pad, took the player's clothes and cleared its crosshair. Saves leave the remote
// players out, and a save that has copies already loads only the story's CJ ($PLAYER_ACTOR, main.scm's $12).
using BoolFn = bool(__cdecl*)();
BoolFn g_origSavePedPool = nullptr, g_origLoadPedPool = nullptr;
bool __cdecl HookSavePedPool() {
    std::vector<CPed*> hidden;
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.ped && IsPedValid(rp.ped) && rp.ped->PedType() == PED_TYPE_PLAYER1) {
            rp.ped->PedType() = PED_TYPE_PLAYER_NETWORK;
            hidden.push_back(rp.ped);
        }
    bool ok = g_origSavePedPool();
    for (CPed* p : hidden) p->PedType() = PED_TYPE_PLAYER1;
    return ok;
}

int g_loadCount = 0, g_loadSeen = 0;  // CPools::LoadPedPool: its player peds (it loads no other ones)
CPlayerPed* g_loadKept = nullptr;
std::vector<CPlayerPed*> g_loadDropped;

using LoadDataFn = bool(__cdecl*)(void*, int);
LoadDataFn g_origLoadPedCount = nullptr;
bool __cdecl HookLoadPedCount(void* dst, int size) {  // CGenericGameStorage::LoadDataFromWorkBuffer: the count
    bool ok = g_origLoadPedCount(dst, size);
    g_loadCount = size == 4 ? *(int32_t*)dst : 0;
    g_loadSeen = 0;
    return ok;
}

using PlayerCtorFn = CPlayerPed*(__fastcall*)(CPlayerPed*, void*, int, bool);
PlayerCtorFn g_origLoadedPlayerCtor = nullptr;
CPlayerPed* __fastcall HookLoadedPlayerCtor(CPlayerPed* self, void* edx, int playerId, bool groupCreated) {
    ++g_loadSeen;
    // the one $PLAYER_ACTOR names, or the last as the game would have it
    bool keep = g_loadCount <= 1 ||
                (!g_loadKept && (GetPedRef(self) == Ref<int32_t>(addr::ScriptSpace + 12) || g_loadSeen >= g_loadCount));
    if (keep) {
        g_loadKept = self;
        return g_origLoadedPlayerCtor(self, edx, playerId, groupCreated);
    }
    g_loadDropped.push_back(self);  // a ped of player 1 with no group: nothing of player 0's is touched, it goes after
    return g_origLoadedPlayerCtor(self, edx, kRemoteSlot, true);
}

// The game's recruit at the group key (CPlayerPed::ProcessGroupBehaviour) asks only for a Grove member's ped type, and a
// copy of the other game's has it: it joined our group before its hand-over, then joined again with it, or stayed in the
// group while its owner moved it (#33). Another game's person comes with its hand-over (Peds::AskForTheirs).
using JoinGroupFn = void(__fastcall*)(CPlayerPed*, void*, CPed*);
JoinGroupFn g_origJoinGroup = nullptr, g_origJoinGroup2 = nullptr;
bool TheirCopy(CPed* ped) {
    NetPed* np = Net().Online() ? Peds::Instance().Find(ped) : nullptr;
    return np && np->owner != Net().MyId();
}
void __fastcall HookJoinGroup(CPlayerPed* self, void* edx, CPed* ped) {  // CPlayerPed::MakeThisPedJoinOurGroup
    if (!TheirCopy(ped)) g_origJoinGroup(self, edx, ped);
}
void __fastcall HookJoinGroup2(CPlayerPed* self, void* edx, CPed* ped) {
    if (!TheirCopy(ped)) g_origJoinGroup2(self, edx, ped);
}

// A save whose player had a weapon type no weapon has (slot 2 of a host's save, four times on loading it: something
// outside the mod wrote it) crashed the load in CStreaming::RequestModel (0x404C95): CPedSaveStructure::Extract took the
// model of its GetWeaponInfo, read past the table. The slot is left empty (type 0: Extract skips it). A weapon of a
// limit adjuster's table stays: it went with every load, in a game with no session too (issue #143).
using PedExtractFn = void(__fastcall*)(uint8_t*, void*, CPed*);
PedExtractFn g_origPedExtract = nullptr;
void __fastcall HookPedExtract(uint8_t* s, void* edx, CPed* ped) {
    for (int i = 0; i < 13; ++i)  // CPedSaveStructure::m_aWeapons: CWeapon, type first
        if (int32_t& type = Field<int32_t>(s, GAME_FIELD_OFFSET("CPedSaveStructure", "m_WeaponSlots", 0x14) + i * 0x1C); !WeaponInTable(type)) {
            LOGW("A loaded player had weapon type %d in slot %d: left out", type, i);
            type = 0;
        }
    if (int8_t& slot = Field<int8_t>(s, GAME_FIELD_OFFSET("CPedSaveStructure", "m_nCurrentWeapon", 0x181)); slot < -1 || slot > 12) slot = 0;  // the weapon in hand (SetCurrentWeapon)
    g_origPedExtract(s, edx, ped);
}

bool __cdecl HookLoadPedPool() {
    g_loadCount = g_loadSeen = 0;
    g_loadKept = nullptr;
    g_loadDropped.clear();
    bool ok = g_origLoadPedPool();
    if (g_loadKept && !g_loadDropped.empty()) {
        PlayerInfo(0)->Ped() = g_loadKept;  // every loaded player ped was made player 0 in turn
        for (CPlayerPed* p : g_loadDropped)
            if (IsPedValid(p)) {
                WorldRemove(p);
                CallVirtual<0, void>(p, 1u);  // scalar deleting destructor
            }
        LOGI("The save had %d player characters: the story's CJ stays, the copies are removed", g_loadCount);
    }
    g_loadDropped.clear();
    g_loadKept = nullptr;
    g_loadCount = 0;
    return ok;
}

// a player's jetpack is the simplest active task (CPedIntelligence::GetTaskJetPack)
bool HasJetpack(CPed* ped) { return ped->Intelligence() && CallMethod<0x601110, void*>(ped->Intelligence()); }

int WeaponModel(int weaponType) {
    int model = -1;
    Cmd(0x0781).I(weaponType).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    return model;
}

uint8_t ClampByte(float v) { return (uint8_t)std::clamp(v, 0.0f, 255.0f); }

constexpr int TASK_ENTER_CAR_AS_PASSENGER = 700;
constexpr int TASK_ENTER_CAR_AS_DRIVER = 701;
constexpr int TASK_LEAVE_CAR = 704;
// what the script commands (TASK_ENTER_CAR_AS_PASSENGER / _DRIVER, the G key's too) give: the plain one under it
constexpr int TASK_ENTER_CAR_AS_PASSENGER_TIMED = 712, TASK_ENTER_CAR_AS_DRIVER_TIMED = 713;

bool EnteringCar(CPed* ped) {
    int t = ActivePrimaryTaskType(ped);
    return t == TASK_ENTER_CAR_AS_PASSENGER || t == TASK_ENTER_CAR_AS_DRIVER || t == TASK_ENTER_CAR_AS_PASSENGER_TIMED ||
           t == TASK_ENTER_CAR_AS_DRIVER_TIMED;
}
constexpr uint64_t kEnterGraceMs = 4000;  // let the enter animation finish before warping

// A passenger keeps the gun it got in with (#83: in with an M4 on purpose, it sat with the Tec-9 or the Uzi). At the end
// of every get-in the game takes an SMG out for a driver's drive-by (CPed::RemoveWeaponWhenEnteringVehicle); a passenger
// leans out here with any instant-hit gun (PassengerDriveBy). With drive-bys off for the call the game puts the gun in hand
// away as in a car with no drive-by, and the lean-out brings it back (HookGangDriveByProcess). An SMG in hand, fists and
// melee weapons go the game's way.
using RemoveWeaponEnterFn = void(__fastcall*)(CPed*, void*, int);
RemoveWeaponEnterFn g_origRemoveWeaponEnter = nullptr;
void __fastcall HookRemoveWeaponEnter(CPed* ped, void* edx, int jetpack) {
    void* playerInfo = nullptr;
    if (Net().Online() && !jetpack && ped == (CPed*)FindPlayerPed(0)) {
        int task = ActivePrimaryTaskType(ped);
        const CWeapon& w = ped->ActiveWeapon();
        if ((task == TASK_ENTER_CAR_AS_PASSENGER || task == TASK_ENTER_CAR_AS_PASSENGER_TIMED) && DriveByGun(w.type, true) &&
            w.ammoTotal > 0 && w.type != 28 && w.type != 29 && w.type != 32)  // not the Uzi, MP5, Tec-9
            playerInfo = CallMethod<0x609FF0, void*>(ped);  // CPlayerPed::GetPlayerInfoForThisPlayerPed
    }
    uint8_t canDriveBy = playerInfo ? Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) : 0;  // CPlayerInfo::m_bCanDoDriveBy
    if (playerInfo) Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) = 0;
    g_origRemoveWeaponEnter(ped, edx, jetpack);
    if (playerInfo) {
        Field<uint8_t>(playerInfo, GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)) = canDriveBy;
        LOGI("In as a passenger with gun %d: kept in hand, no SMG instead", (int)ped->ActiveWeapon().type);
    }
}
// its car has gone on without it (on the move, or away): an enter animation would only run after it
bool CarGoneOn(CVehicle* v, CPed* ped, float maxSpeed = 3.0f) {
    return v->MoveSpeed().Length() * 50.0f > maxSpeed || (v->GetPosition() - ped->GetPosition()).Length() > 8.0f;
}
// A car its owner still walks up to (on foot: a jack of one rolling to a stop) is entered as there up to this speed. At
// 3 m/s the copy never went to the door, and the driver here, pulled out by the sync, played its jacked animation by a
// lamp post while the copy was warped in (28.10)
constexpr float kOwnerWalksUpSpeed = 8.0f;

uint8_t WantedLevel(CPlayerPed* me) {
    void* wanted = me->PlayerData() ? me->Wanted() : nullptr;
    return wanted ? (uint8_t)std::clamp(Field<int32_t>(wanted, GAME_FIELD_OFFSET("CWanted", "m_WantedLevel", 0x2C)), 0, 6) : 0;  // CWanted::m_nWantedLevel
}

// 0 only for the dead: the states of a driver and a passenger carry no flags, and their death is read from it
uint8_t HealthByte(CPlayerPed* me) { return me->Health() > 0.0f ? std::max<uint8_t>(ClampByte(me->Health()), 1) : 0; }

// Our player's buttons as the game's own control set has them. With GInput's second set they went over as they were, and
// each game read the other player's by its own set: the copy neither aimed nor fired on foot, so one gamepad in the
// game hid the shots of both (issue #217; from a vehicle the bullets go by G_BULLET). The game's own functions, GInput's
// then, say what the buttons do here.
PadState OwnPad(CPlayerPed* me) {
    CPad* pad = GetPad(0);
    PadState p = PadState::From(pad->NewState);
    if (PadMode(pad) == 0) return p;
    auto set = [&p](uint16_t button, bool down) { p.buttons = down ? p.buttons | button : p.buttons & ~button; };
    p.buttons &= ~(PadState::B_LS1 | PadState::B_LS2 | PadState::B_RS2);
    if (!me->InVehicle()) {
        void* info = Call<0x743C60, void*>(me->ActiveWeapon().type, (uint8_t)1);  // CWeaponInfo::GetWeaponInfo
        if (info && Field<int32_t>(info, 0) != 0)  // not a melee weapon: those hit with the same button in both sets
            set(PadState::B_CIRCLE, CallMethod<0x540180, int>(pad, (CPed*)me) != 0);  // CPad::GetWeapon
        set(PadState::B_RS1, CallMethod<0x540670, bool>(pad));                        // CPad::GetTarget
    } else if (me->Vehicle() && me->Vehicle()->Driver() == me) {  // a passenger leans out with R1 in both (AimFromSeat)
        set(PadState::B_CROSS, CallMethod<0x5403F0, int16_t>(pad) != 0);   // CPad::GetAccelerate
        set(PadState::B_SQUARE, CallMethod<0x540080, int16_t>(pad) != 0);  // CPad::GetBrake
        set(PadState::B_RS1, CallMethod<0x540040, int16_t>(pad) != 0);     // CPad::GetHandBrake
    }
    return p;
}

void FillCommon(OnFootState& st, CPlayerPed* me) {
    st.health = HealthByte(me);
    st.wanted = WantedLevel(me);
    st.armour = ClampByte(me->Armour());
    CWeapon& w = me->ActiveWeapon();
    st.weapon = w.type >= 0 && w.type <= 255 ? (uint8_t)w.type : 0;  // a limit adjuster's type past a byte: the fists
    st.ammo = (uint16_t)std::clamp(w.ammoTotal, 0, 65535);
    st.area = PlayerArea(me);
    CPad* pad = GetPad(0);
    if (pad->DisablePlayerControls == 0 && !game::MenuActive()) st.pad = OwnPad(me);
    // a passenger aims out of the window with the mouse's look button, which the pad state has not: R1 (PassengerDriveBy)
    if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() != me && pad->NewState.m_bVehicleMouseLook)
        st.pad.buttons |= PadState::B_RS1;
    CameraState& c = st.cam;
    c.mode = cam::Mode();
    c.weaponMode = cam::WeaponMode();
    c.fov = cam::Fov();
    c.front = cam::Front();
    c.sourceOffset = cam::Source() - me->GetPosition();
    c.up = cam::Up();
    c.orientation = cam::Orientation();
    c.alpha = cam::Alpha();
    c.beta = cam::Beta();
    c.lookPitch = me->PlayerData() ? me->LookPitch() : 0.0f;
    c.useMouse3rd = cam::UseMouse3rdPerson() != 0;
    const auto* look = (const uint8_t*)(cam::Active() + GAME_FIELD_OFFSET("CCam", "LookingLeft", 0x08));  // CCam::m_bLookingLeft, m_bLookingRight
    c.lookLeft = look[0] != 0, c.lookRight = look[1] != 0;
    c.driveByOff = !Field<uint8_t>(PlayerInfo(0), GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153));  // CPlayerInfo::m_bCanDoDriveBy
    c.chairX = cam::CrosshairMultX();
    c.chairY = cam::CrosshairMultY();
}

void WriteCommon(Writer& w, const OnFootState& st) {
    st.pad.Write(w);
    st.cam.Write(w);
    w.U8(st.health);
    w.U8(st.armour);
    w.U8(st.weapon);
    w.U16(st.ammo);
    w.I8(st.area);
    w.U8(st.wanted);
}

void ReadCommon(Reader& r, OnFootState& st) {
    st.pad.Read(r);
    st.cam.Read(r);
    st.health = r.U8();
    st.armour = r.U8();
    st.weapon = r.U8();
    st.ammo = r.U16();
    st.area = r.I8();
    st.wanted = r.U8();
}
}  // namespace

// A model in memory, else asked for (it comes in a few frames, and a later try uses it): LoadModelNow loads the whole
// streaming queue with it, and the other player's weapon or phone stood this game still for a second or more (issue #43)
bool ModelReady(int model) {
    if (IsModelLoaded(model)) return true;
    RequestModel(model, 0);
    return false;
}

// a go-to task walks the player (900-939: TASK_SIMPLE_GO_TO_POINT .. TASK_COMPLEX_GOTO_DOOR_AND_OPEN 932 ..), not its pad;
// so does an entrance to the end of its walk-in (CEntryExitManager::ms_exitEnterState): the fade-out walks it on under
// TASK_SIMPLE_UNINTERRUPTABLE with its pad back on, and the copy ran off by that stick and the door's fixed camera
bool TaskWalks(CPed* ped) {
    int t = ActivePrimaryTaskType(ped);
    // a step of a script's sequence (a scene's walk to the van) lies under the sequence: its simplest active task
    void* intel = ped ? ped->Intelligence() : nullptr;
    void* leaf = intel ? CallMethod<0x6819D0, void*>(game::TaskManagerOf(intel)) : nullptr;  // CTaskManager::GetSimplestActiveTask
    int l = leaf ? CallVirtual<4, int>(leaf) : -1;                                    // CTask::GetTaskType
    return (t >= 900 && t < 940) || (l >= 900 && l < 940) || (ped == FindPlayerPed(0) && Ref<int32_t>(0x96A7CC) != 0);
}

int ActivePrimaryTaskType(CPed* ped, void** taskOut) {
    if (taskOut) *taskOut = nullptr;
    void* intel = ped ? ped->Intelligence() : nullptr;
    if (!intel) return -1;
    uint8_t* tm = game::TaskManagerOf(intel);
    const int tasksOff = GAME_FIELD_OFFSET("CTaskManager", "m_tasks", 0x00);
    for (int i = 0; i < 5; ++i) {
        void* task = Field<void*>(tm, tasksOff + i * (int)sizeof(void*));  // CTaskManager::m_tasks: 5 primary slots
        if (!task) continue;
        if (taskOut) *taskOut = task;
        return CallVirtual<4, int>(task);  // CTask::GetTaskType
    }
    return -1;
}

void StopEntering(CVehicle* v) {
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        void* task = nullptr;
        int type = ActivePrimaryTaskType(ped, &task);
        bool entering = type == TASK_ENTER_CAR_AS_PASSENGER || type == TASK_ENTER_CAR_AS_DRIVER ||
                        type == TASK_ENTER_CAR_AS_PASSENGER_TIMED || type == TASK_ENTER_CAR_AS_DRIVER_TIMED;
        if (entering && Field<CVehicle*>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_pTargetVehicle", 0x0C)) == v) CallMethod<0x601640>(ped->Intelligence(), true);  // FlushImmediately
    }
}

int PassengerSeatOf(CVehicle* v, CPed* ped) {
    if (!v || !ped) return -2;
    if (v->Driver() == ped) return -1;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i] == ped) return i;
    return -2;
}

int SeatOfTargetDoor(int door) {
    switch (door) {
        case 11: return 1;  // rear left
        case 9: return 2;   // rear right
        default: return 0;  // front right (8) and anything else
    }
}

int SeatOrAny(CVehicle* v, int seat) { return v && seat >= 0 && seat < v->MaxPassengers() ? seat : -1; }

bool PlayerInSeat(CVehicle* v, int seat, bool beforeUs) {
    NetVehicle* nv = v ? Vehicles::Instance().Find(v) : nullptr;
    if (!nv) return false;
    int ours = PartnerRank(Net().MyId());
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && NowMs() - rp.stateRecvMs < 3000 && rp.mode == RemotePlayer::Mode::Passenger && rp.vehNetId == nv->netId &&
            rp.seat == seat && (!beforeUs || PartnerRank(id) < ours))
            return true;
    return false;
}

// The game whose player is near where the leaving one was: the host's, else the lowest id's; with nobody near, the host's
// (or with the host leaving, the lowest id's). Three or four players: the host's alone took what stood by a partner far
// from it, where it has none of it (FarFromUs keeps it out of the pools), and the other partner there lost its street
// (10.11 audit). Each game reckons it alike from the last states.
bool WeInherit(uint8_t leaving) {
    constexpr float kNear = 250.0f;  // the leaving game's people and cars stand within ~220 m of its player
    LeftAt at;
    if (const RemotePlayer* rp = Players::Instance().Get(leaving); rp && rp->hasState) at = {true, rp->state.pos, rp->state.area};
    else if (auto it = g_leftAt.find(leaving); it != g_leftAt.end()) at = it->second;
    uint8_t heir = 0xFF;
    auto take = [&](uint8_t id, const CVector& p, int8_t area) {
        if (id == leaving || area != at.area || (p - at.pos).Length2D() >= kNear) return;
        if (heir != Net().HostId() && (id == Net().HostId() || id < heir)) heir = id;
    };
    if (at.known) {
        // ours counts while our states go out, as the others' count while theirs come in: a game that had just loaded its
        // world counted itself, the others did not, and two games kept the same things (10.11 audit)
        if (CPlayerPed* me = core::IsPlayerReady() && Players::Instance().SentLately() ? FindPlayerPed(0) : nullptr)
            take(Net().MyId(), me->GetPosition(), me->AreaCode());
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.hasState && NowMs() - rp.stateRecvMs < 3000) take(id, rp.state.pos, rp.state.area);
    }
    if (heir == 0xFF && Net().HostId() != leaving) heir = Net().HostId();
    if (heir == 0xFF) {
        heir = Net().MyId();
        for (auto& [id, peer] : Net().Peers())
            if (id != leaving && id < heir) heir = id;
    }
    return heir == Net().MyId();
}

bool Players::SentLately() const { return NowMs() - m_lastSend < 3000; }

int PartnerRank(uint8_t id) {
    if (id == Net().HostId()) return -1;
    int rank = Net().MyId() != Net().HostId() && Net().MyId() < id;
    for (auto& [other, peer] : Net().Peers()) rank += other != Net().HostId() && other < id;
    return rank;
}

// The host took the first partner's place (rank -1 counted as 0) and stood inside it when both came to a third player's
// activity or vehicle (10.11 audit). The leader stands in the middle: its own place is free.
int PlaceRank(uint8_t id, uint8_t leader) {
    int rank = PartnerRank(id);
    if (rank < 0 && leader != 0xFF && leader != id) rank = PartnerRank(leader);
    return std::max(rank, 0);
}

CVector PartnerSide(float heading, uint8_t id, float apart, uint8_t leader) {
    int rank = PlaceRank(id, leader);
    float a = heading + (rank == 1 ? 3.14159265f : rank >= 2 ? -1.5707963f : 0.0f);
    return CVector{std::cos(a), std::sin(a), 0.0f} * apart;
}

float RemoteDistance(const CVector& p, int8_t area, uint8_t* who) {
    float best = 1e9f;
    for (auto& [id, rp] : Players::Instance().All())
        if (float d = (rp.state.pos - p).Length(); rp.hasState && rp.state.area == area && d < best) {
            best = d;
            if (who) *who = id;
        }
    return best;
}

bool FarFromUs(const CVector& at, int8_t area, float within) {
    CPlayerPed* me = FindPlayerPed(0);
    // (a cutscene takes our player away for its length: the street stays as it is)
    if (Net().Peers().size() < 2 || !me || Ref<uint8_t>(0xB5F851)) return false;
    CVehicle* toy = PlayerInfos()[0].RemoteVehicle();
    return area != PlayerArea(me) || ((at - me->GetPosition()).Length() > within && (!toy || (at - toy->GetPosition()).Length() > within));
}

// A partner flying a toy in Zero's missions saw no traffic and none of the host's targets: they were announced by
// the distance to its CJ, left on Zero's roof (31.10).
float RemoteViewDistance(const CVector& p, int8_t area) {
    float best = RemoteDistance(p, area);
    for (auto& [id, rp] : Players::Instance().All())
        if (CVehicle* toy = rp.hasState && rp.state.area == area ? RemoteToy(rp) : nullptr)
            best = std::min(best, (toy->GetPosition() - p).Length());
    return best;
}

CVehicle* RemoteToy(const RemotePlayer& rp) {
    NetVehicle* nv = rp.toyNetId ? Vehicles::Instance().Find(rp.toyNetId) : nullptr;
    return nv && IsVehicleValid(nv->veh) ? nv->veh : nullptr;
}

#ifdef _WIN64
using SimpleCarDriveProcessFn = bool(__fastcall*)(void*, void*, CPed*);
SimpleCarDriveProcessFn g_origSimpleCarDriveProcess = nullptr;
bool __fastcall HookSimpleCarDriveProcess(void* task, void* edx, CPed* ped) {
    bool patched = false;
    void* smg = nullptr;
    int32_t oldType = 0, oldAmmo = 0;
    uint8_t* cheat = nullptr;
    uint8_t oldCheat = 0;
    uint16_t oldMode = 0;
    bool modePatched = false;
    if (ped && Net().Online() && ped->IsPlayer()) {
        if (DriverDriveBy(ped)) {
            cheat = (uint8_t*)game::binding::Symbol("?m_aCheatsActive@CCheat@@1PAEA");
            if (cheat) oldCheat = cheat[73], cheat[73] = 1, patched = true;  // DRIVEBY_CHEAT
            CWeapon& slot = ped->Weapons()[4];  // WEAPONSLOT_TYPE_SMG
            if (slot.type == 0 || slot.ammoTotal <= 0) {
                smg = &slot;
                oldType = slot.type;
                oldAmmo = slot.ammoTotal;
                if (slot.type == 0) slot.type = 29;  // any SMG type
                if (slot.ammoTotal <= 0) slot.ammoTotal = 1;
                patched = true;
            }
        } else if (ped->Vehicle() && ped->Vehicle()->Driver() != ped && PassengerDriveBy()) {
            CWeapon& slot = ped->Weapons()[4];
            if (slot.type == 0 || slot.ammoTotal <= 0) {
                smg = &slot;
                oldType = slot.type;
                oldAmmo = slot.ammoTotal;
                if (slot.type == 0) slot.type = 29;
                if (slot.ammoTotal <= 0) slot.ammoTotal = 1;
                patched = true;
            }
            oldMode = cam::Mode();
            if (oldMode != 0x37) cam::Mode() = 0x37, modePatched = true;  // MODE_TWOPLAYER_IN_CAR_AND_SHOOTING
        }
    }
    bool result = g_origSimpleCarDriveProcess(task, edx, ped);
    if (modePatched) cam::Mode() = oldMode;
    if (smg) {
        CWeapon& slot = *(CWeapon*)smg;
        slot.type = oldType;
        slot.ammoTotal = oldAmmo;
    }
    if (cheat && patched) cheat[73] = oldCheat;
    return result;
}

using ProcessAnimGroupsFn = void(__fastcall*)(void*);
ProcessAnimGroupsFn g_origProcessAnimGroups = nullptr;
void __fastcall HookProcessAnimGroups(void* ped) {
    auto* p = (CPed*)ped;
    const int32_t saved = p ? p->PedType() : 0;
    if (p && UsesModelWalk(p)) p->PedType() = 1;  // PEDTYPE_PLAYER2: the model's own walk set
    g_origProcessAnimGroups(ped);
    if (p) p->PedType() = saved;
}

using DrawCrossHairsFn = void(__fastcall*)();
DrawCrossHairsFn g_origDrawCrossHairs = nullptr;
void __fastcall HookDrawCrossHairs() {
    CPed* p = (CPed*)FindPlayerPed(-1);
    int32_t saved = 0;
    bool rocket = false;
    if (p && cam::Mode() == 0x37) {
        CWeapon& w = p->ActiveWeapon();
        if (w.type == WEAPON_RLAUNCHER || w.type == WEAPON_RLAUNCHER_HS) {
            saved = w.type;
            w.type = 22;  // WEAPONTYPE_PISTOL: inside DrawCrossHairs' 3rd-person sight range
            rocket = true;
        }
    }
    g_origDrawCrossHairs();
    if (rocket) ((CPed*)FindPlayerPed(-1))->ActiveWeapon().type = saved;
}
#endif

// ------------------------------------------------------------------ module
void Players::OnInstallHooks() {
    mem::HookFnShift<&HookPlayerProcessControl>(0x60EA90, &g_origProcessControl, "CPlayerPed::ProcessControl");
    mem::HookFnShift<&HookPedBuoyancy>(0x5E1FA0, &g_origBuoyancy, "CPed::ProcessBuoyancy");
    mem::HookFnShift<&HookUseGunPosition>(0x624ED0, &g_origUseGunPosition, "CTaskSimpleUseGun::SetPedPosition");
    void* coopGame = nullptr;  // CGameLogic::IsCoopGameGoingOn, always false (Patches)
#ifdef _WIN64
    mem::RedirectCallIn("?ProcessPed@CTaskSimpleCarDrive@@UEAA_NPEAVCPed@@@Z", "?IsCoopGameGoingOn@CGameLogic@@SA_NXZ", 0,
                        (const void*)&PassengerDriveBy, &coopGame, "CTaskSimpleCarDrive::ProcessPed -> PassengerDriveBy");
#else
    mem::RedirectCall(0x644A1A, (const void*)&PassengerDriveBy, &coopGame);
#endif
#ifdef _WIN64
    {
        uintptr_t fn = game::binding::Symbol("?ProcessPed@CTaskSimpleCarDrive@@UEAA_NPEAVCPed@@@Z");
        if (fn) mem::HookResolvedFnShift<&HookSimpleCarDriveProcess>(fn, &g_origSimpleCarDriveProcess, "CTaskSimpleCarDrive::ProcessPed");
        else LOGW("CTaskSimpleCarDrive::ProcessPed is missing from this build");
        uintptr_t anim = game::binding::Symbol("?ProcessAnimGroups@CPlayerPed@@QEAAXXZ");
        if (anim) mem::Hook(anim, (void*)&HookProcessAnimGroups, (void**)&g_origProcessAnimGroups, "CPlayerPed::ProcessAnimGroups");
        else LOGW("CPlayerPed::ProcessAnimGroups is missing from this build");
        uintptr_t cross = game::binding::Symbol("?DrawCrossHairs@CHud@@SAXXZ");
        if (cross) mem::Hook(cross, (void*)&HookDrawCrossHairs, (void**)&g_origDrawCrossHairs, "CHud::DrawCrossHairs");
        else LOGW("CHud::DrawCrossHairs is missing from this build");
        if (!mem::RedirectCallInShift<&HookDriveByFire>("?FireGun@CTaskSimpleGangDriveBy@@QEAAXPEAVCPed@@@Z",
                                                        "?Fire@CWeapon@@QEAA_NPEAVCEntity@@PEAVCVector@@1011@Z", 0,
                                                        &g_origDriveByFire, "FireGun -> CWeapon::Fire"))
            LOGW("CTaskSimpleGangDriveBy::FireGun -> CWeapon::Fire not redirected");
    }
#else
    mem::Nop(0x644A27, 28);  // the SMG slot holds a weapon with ammo (PassengerDriveBy checks the gun in hand)
    mem::Nop(0x644A69, 6);   // jne: the camera is MODE_TWOPLAYER_IN_CAR_AND_SHOOTING
    // the driver's: the cheat's flag read becomes DriverDriveBy, and its SMG slot test goes (DriverDriveBy keeps it for the cheat)
    static const uint8_t kCheatRead[] = {0xA0, 0x79, 0x91, 0x96, 0x00};  // mov al, [CCheat::m_aCheatsActive + 73]
    static const uint8_t kSmgSlot[] = {0x8B, 0x86, 0x10, 0x06, 0x00, 0x00, 0x85, 0xC0, 0x0F, 0x84, 0x86, 0x00,
                                       0x00, 0x00, 0x8B, 0x86, 0x1C, 0x06, 0x00, 0x00, 0x85, 0xC0, 0x7E, 0x7C};
    if (mem::Check(0x6446B6, kCheatRead, sizeof kCheatRead) && mem::Check(0x6446C3, kSmgSlot, sizeof kSmgSlot)) {
        uint8_t call[5] = {0xE8};
        int32_t rel = (int32_t)((uintptr_t)&CoopDriverDriveByStub - (0x6446B6 + 5));
        memcpy(call + 1, &rel, 4);
        mem::Write(0x6446B6, call, sizeof call);
        mem::Nop(0x6446C3, sizeof kSmgSlot);
    } else {
        LOGW("Driver's drive-by: unexpected bytes at 0x6446B6 (another mod?), off");
    }
    // a passenger's rocket launcher: the lean-out's gun test and the camera of its shot
    static const uint8_t kGunTest[] = {0x85, 0xC0, 0x74, 0x09, 0x83, 0x38, 0x01, 0x0F, 0x85};  // test eax,eax; je; cmp [eax],1; jne
    if (mem::Check(0x62D3DB, kGunTest, sizeof kGunTest)) {
        uint8_t call[7] = {0xE8, 0, 0, 0, 0, 0x90, 0x90};
        int32_t rel = (int32_t)((uintptr_t)&CoopDriveByWeaponStub - (0x62D3DB + 5));
        memcpy(call + 1, &rel, 4);
        mem::Write(0x62D3DB, call, sizeof call);
        mem::RedirectCallFn(0x628328, &HookDriveByFire, &g_origDriveByFire);  // CTaskSimpleGangDriveBy::FireGun -> CWeapon::Fire
        // CHud::DrawCrossHairs draws the circle while leaning out for the guns 22-33, 37 and 38 only (0x58E1AE): a rocket
        // launcher's shot had no sight (01.11). With the camera aiming from the car, 35 and 36 too.
        static const uint8_t kSightGuns[] = {0x83, 0xF8, 0x25, 0x75, 0x15};  // cmp eax, 37; jne 0x58E1E1
        if (mem::Check(0x58E1C7, kSightGuns, sizeof kSightGuns)) mem::Jump(0x58E1C7, (void*)&CoopRocketCrossHairStub);
        else LOGW("Passenger's rockets: unexpected bytes at 0x58E1C7 (another mod?), no sight for them");
    } else {
        LOGW("Passenger's rockets: unexpected bytes at 0x62D3DB (another mod?), off");
    }
    // a skin's own walk set (UsesModelWalk): the test of player 2 becomes ours
    static const uint8_t kPlayer2Walk[] = {0x83, 0xBE, 0x98, 0x05, 0x00, 0x00, 0x01, 0x75, 0x13};  // cmp [esi+0x598], 1; jne 0x609A3B
    if (mem::Check(0x609A1F, kPlayer2Walk, sizeof kPlayer2Walk)) {
        uint8_t code[9] = {0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x13};  // call; test al, al; jz 0x609A3B
        int32_t rel = (int32_t)((uintptr_t)&CoopModelWalkStub - (0x609A1F + 5));
        memcpy(code + 1, &rel, 4);
        mem::Write(0x609A1F, code, sizeof code);
    } else {
        LOGW("A skin's walk: unexpected bytes at 0x609A1F (another mod?), CJ's walk in any skin");
    }
#endif
    mem::HookFnShift<&HookGangDriveByProcess>(0x62D3B0, &g_origGangDriveBy, "CTaskSimpleGangDriveBy::ProcessPed");
#ifdef _WIN64
    if (!mem::RedirectCallInShift<&HookMouseCam>("?Process@CCam@@QEAAXXZ", "?Using3rdPersonMouseCam@CCam@@QEAA_NXZ", 0,
                                                 &g_origMouseCam, "CCam::Process -> Using3rdPersonMouseCam") ||
        !mem::RedirectCallInShift<&HookCamControl>("?Process@CCamera@@QEAAXXZ", "?CamControl@CCamera@@QEAAXXZ", 0,
                                                   &g_origCamControl, "CCamera::Process -> CamControl"))
        LOGW("The aim camera in a car smooths as the game's: no call in CCam/CCamera");
#else
    if (!mem::RedirectCallFn(0x527404, &HookMouseCam, &g_origMouseCam) ||      // CCam::Process -> Using3rdPersonMouseCam
        !mem::RedirectCallFn(0x52B840, &HookCamControl, &g_origCamControl))  // CCamera::Process -> CamControl
        LOGW("The aim camera in a car smooths as the game's: no call at 0x527404 or 0x52B840 (another mod?)");
#endif
    mem::HookFn(0x6528F0, &HookNearestCarDoor, &g_origNearestDoor, "CCarEnterExit::GetNearestCarDoor");
    mem::HookFnShift<&HookEnterCarSubTask>(0x63E040, &g_origEnterCarSubTask, "CTaskComplexEnterCar::CreateSubTask");
    mem::HookFnShift<&HookRemoveWeaponEnter>(0x5E6370, &g_origRemoveWeaponEnter, "CPed::RemoveWeaponWhenEnteringVehicle");
#ifdef _WIN64
    if (!mem::RedirectCallInShift<&HookNextStation>("?CheckForStationRetune@CAERadioTrackManager@@AEAAXXZ",
                                                    "?NextStationJustUp@CPad@@QEAA_NXZ", 0, &g_origNextStation,
                                                    "CheckForStationRetune -> NextStationJustUp") ||
        !mem::RedirectCallInShift<&HookLastStation>("?CheckForStationRetune@CAERadioTrackManager@@AEAAXXZ",
                                                    "?LastStationJustUp@CPad@@QEAA_NXZ", 0, &g_origLastStation,
                                                    "CheckForStationRetune -> LastStationJustUp"))
        LOGW("The radio keeps the wheel for a passenger leaning out: no call in CheckForStationRetune");
#else
    if (!mem::RedirectCallFn(0x4EB72A, &HookNextStation, &g_origNextStation) ||  // CAERadioTrackManager -> CPad::NextStationJustUp
        !mem::RedirectCallFn(0x4EB753, &HookLastStation, &g_origLastStation))    // -> CPad::LastStationJustUp
        LOGW("The radio keeps the wheel for a passenger leaning out: no call at 0x4EB72A or 0x4EB753 (another mod?)");
#endif
    mem::HookFn(0x442060, &HookRestorePlayer, &g_origRestore, "CGameLogic::RestorePlayerStuffDuringResurrection");
    mem::HookFnShift<&HookDieCtor>(0x630040, &g_origDieCtor, "CTaskComplexDie::CTaskComplexDie");
    mem::HookFnShift<&HookKnockForces>(0x4B0020, &g_origKnockForces, "CEventKnockOffBike::CalcForcesAndAnims");
#ifdef _WIN64
    mem::RedirectCallIn("?ProcessCommands100To199@CRunningScript@@QEAACH@Z", "?RemoveThisPed@CTheScripts@@SAXPEAVCPed@@@Z",
                        0, &HookDeleteChar, &g_origRemoveThisPed, "DELETE_CHAR -> CTheScripts::RemoveThisPed");
#else
    mem::RedirectCallFn(0x4677A5, &HookDeleteChar, &g_origRemoveThisPed);  // DELETE_CHAR -> CTheScripts::RemoveThisPed
#endif
    mem::HookFnShift<&HookGetPlayerInfoForThisPlayerPed>(0x609FF0, &g_origGetPlayerInfo,
                "CPlayerPed::GetPlayerInfoForThisPlayerPed");
    mem::HookFnShift<&HookGetRealTimeShadow>(0x706970, &g_origGetShadow, "CRealTimeShadowManager::GetRealTimeShadow");
    mem::HookFnShift<&HookVehicleAudioService>(0x502280, &g_origVehicleAudio, "CAEVehicleAudioEntity::Service");
    mem::HookFn(0x58FAE0, &HookHudDraw, &g_origHudDraw, "CHud::Draw");
#ifdef _WIN64
    mem::RedirectCallInShift<&HookGroupBehaviour>("?ProcessControl@CPlayerPed@@UEAAXXZ",
                                                  "?ProcessGroupBehaviour@CPlayerPed@@QEAAXPEAVCPad@@@Z", 0,
                                                  &g_origGroupBehaviour, "CPlayerPed::ProcessControl -> ProcessGroupBehaviour");
    mem::RedirectCallInShift<&HookTakePhotograph>("?Fire@CWeapon@@QEAA_NPEAVCEntity@@PEAVCVector@@1011@Z",
                                                  "?TakePhotograph@CWeapon@@QEAA_NPEAVCEntity@@PEAVCVector@@@Z", 0,
                                                  &g_origTakePhoto, "CWeapon::Fire -> TakePhotograph");
    mem::RedirectCallIn("?GenericSave@CGenericGameStorage@@SA_NH@Z", "?SavePedPool@CPools@@SA_NXZ", 0,
                        &HookSavePedPool, &g_origSavePedPool, "GenericSave -> SavePedPool");
    mem::RedirectCallIn("?GenericLoad@CGenericGameStorage@@SA_NAEA_N@Z", "?LoadPedPool@CPools@@SA_NXZ", 0,
                        &HookLoadPedPool, &g_origLoadPedPool, "GenericLoad -> LoadPedPool");
    mem::RedirectCallInShift<&HookPedExtract>("?Load@CPed@@UEAA_NXZ", "?Extract@CPedSaveStructure@@QEAAXPEAVCPed@@@Z", 0,
                                              &g_origPedExtract, "CPed::Load -> CPedSaveStructure::Extract");
    mem::RedirectCallInShift<&HookJoinGroup>("?ProcessGroupBehaviour@CPlayerPed@@QEAAXPEAVCPad@@@Z",
                                             "?MakeThisPedJoinOurGroup@CPlayerPed@@QEAAXPEAVCPed@@@Z", 0,
                                             &g_origJoinGroup, "ProcessGroupBehaviour -> MakeThisPedJoinOurGroup (0)");
    // The first call was redirected above and no longer targets the callee, so occurrence 0 is the remaining
    // second call to MakeThisPedJoinOurGroup.
    mem::RedirectCallInShift<&HookJoinGroup2>("?ProcessGroupBehaviour@CPlayerPed@@QEAAXPEAVCPad@@@Z",
                                              "?MakeThisPedJoinOurGroup@CPlayerPed@@QEAAXPEAVCPed@@@Z", 0,
                                              &g_origJoinGroup2, "ProcessGroupBehaviour -> MakeThisPedJoinOurGroup (second)");
    mem::RedirectCallIn("?LoadPedPool@CPools@@SA_NXZ", "?LoadDataFromWorkBuffer@CGenericGameStorage@@SA_NPEAXH@Z", 0,
                        &HookLoadPedCount, &g_origLoadPedCount, "LoadPedPool -> LoadDataFromWorkBuffer (count)");
    mem::RedirectCallInShift<&HookLoadedPlayerCtor>("?LoadPedPool@CPools@@SA_NXZ", "??0CPlayerPed@@QEAA@H_N@Z", 0,
                                                    &g_origLoadedPlayerCtor, "LoadPedPool -> CPlayerPed ctor");
#else
    mem::RedirectCallFn(0x60F595, &HookGroupBehaviour, &g_origGroupBehaviour);  // CPlayerPed::ProcessControl
    mem::RedirectCallFn(0x74278B, &HookTakePhotograph, &g_origTakePhoto);      // CWeapon::Fire, the camera
    mem::RedirectCallFn(0x5D0880, &HookSavePedPool, &g_origSavePedPool);  // CPools::Save
    mem::RedirectCallFn(0x5D0890, &HookLoadPedPool, &g_origLoadPedPool);  // CPools::Load
    mem::RedirectCallFn(0x5D46A4, &HookPedExtract, &g_origPedExtract);    // CPed::Load: CPedSaveStructure::Extract
    mem::RedirectCallFn(0x60D411, &HookJoinGroup, &g_origJoinGroup);      // CPlayerPed::ProcessGroupBehaviour, recruit
    mem::RedirectCallFn(0x60D4D5, &HookJoinGroup2, &g_origJoinGroup2);
    mem::RedirectCallFn(0x5D2D95, &HookLoadPedCount, &g_origLoadPedCount);  // in CPools::LoadPedPool
    mem::RedirectCallFn(0x5D2E07, &HookLoadedPlayerCtor, &g_origLoadedPlayerCtor);
#endif
    Net().SetHandler(proto::G_PLAYER_ONFOOT, [](uint8_t from, Reader& r) { Instance().HandleOnFoot(from, r); });
    Net().SetHandler(proto::G_TELEPORT, [](uint8_t from, Reader& r) { Instance().HandleTeleport(from, r); });
    Net().nameColour = &NameColour;
    // the colour a player chose for its own mark: its arrow and blip here (the host picked the partner's before)
    Net().SetHandler(proto::G_MARK_COLOUR, [](uint8_t from, Reader& r) {
        std::string colour = ToLower(r.Str(8));
        if (!r.Ok() || from == Net().MyId() || (!colour.empty() && BlipColour(colour) < 0)) return;
        RemotePlayer& rp = Instance().Touch(from);
        if (rp.markColour == colour) return;
        rp.markColour = colour;
        if (rp.blip) Cmd(0x0165).I(rp.blip).I(colour.empty() ? 2 : (int)BlipColour(colour)).Run();  // CHANGE_BLIP_COLOUR
        LOGI("Player %d's mark: %s", from, colour.empty() ? "default" : colour.c_str());
    });
    Net().SetHandler(proto::G_PLAYER_DEATH, [](uint8_t from, Reader& r) {
        int16_t anim = r.I16();
        uintptr_t grp = Ref<uintptr_t>(game::ResolveKey(0xB4EA34));  // CAnimManager::ms_aAnimAssocGroups[0]: the default group (ped.ifp)
        int first = grp ? (int)Ref<uint32_t>(grp + GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_idOffset", 0x0C)) : 0, count = grp ? (int)Ref<uint32_t>(grp + GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_numAssociations", 0x08)) : 0;
        RemotePlayer* rp = Instance().Get(from);
        if (!r.Ok() || !rp || anim < first || anim >= first + count) return;
        rp->dieAnim = anim;
        rp->dieMs = NowMs();
    });
    Net().SetHandler(proto::G_PLAYER_DRIVER, [](uint8_t from, Reader& r) { Instance().HandleDriver(from, r); });
    Net().SetHandler(proto::G_PLAYER_PASSENGER, [](uint8_t from, Reader& r) { Instance().HandlePassenger(from, r); });
    Net().SetHandler(proto::G_PLAYER_ENTER_CAR, [](uint8_t from, Reader& r) { Instance().HandleEnterCar(from, r); });
    Net().SetHandler(proto::G_PLAYER_EXIT_CAR, [](uint8_t from, Reader& r) { Instance().HandleExitCar(from, r); });
    Net().SetHandler(proto::G_TAKE_WHEEL, [](uint8_t from, Reader& r) { Instance().HandleTakeWheel(from, r); });
    Net().SetHandler(proto::G_KNOCK_OFF, [](uint8_t from, Reader& r) { Instance().HandleKnockOff(from, r); });
}

// CEventKnockOffBike (0x3C bytes): move speed 0x0C, impact velocity 0x18, damage intensity 0x24, force 0x28, the side it
// came from 0x34, bit 0 of 0x35 its victim is the driver, bit 1 forced, type 0x36, the vehicle 0x38
void Players::TellKnockOff(void* ev, CPed* ped) {
    RemotePlayer* rp = Net().Online() ? FindByPed(ped) : nullptr;
    CVehicle* veh = Field<CVehicle*>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_pVehicle", 0x38));
    if (!rp || !veh || (Field<uint8_t>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_bWasDriver", 0x35)) & 1)) return;  // a copy at the wheel: its own game throws it
    NetVehicle* nv = Vehicles::Instance().Find(veh);
    if (!nv || Vehicles::Instance().IsMirror(*nv)) return;  // only off a vehicle this game runs
    const CVector &move = Field<CVector>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_vecColSpeed", 0x0C)), &impact = Field<CVector>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_vecColNormal", 0x18));
    Writer w(proto::G_KNOCK_OFF);
    w.U8(rp->id);
    w.U16(nv->netId);
    w.Vec({move.x, move.y, move.z});
    w.Vec({impact.x, impact.y, impact.z});
    w.F32(Field<float>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_fCollisionImpulse", 0x24)));
    w.F32(Field<float>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_fPedDamage", 0x28)));
    w.U8(Field<uint8_t>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_eWeaponUsed", 0x36)));
    w.U8(Field<uint8_t>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_nDirn", 0x34)));
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Player %d's copy is thrown off our vehicle %04X (type %d, side %d): told to its game", rp->id, nv->netId,
         Field<uint8_t>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_eWeaponUsed", 0x36)), Field<uint8_t>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_nDirn", 0x34)));
}

// The game that runs the bike we ride behind threw our copy off it there (TellKnockOff): our player comes off the same
// way here, by the game's own event with that game's numbers, forced (our player is "never knocked off" on a copy of
// another game's bike: OnPostProcess). Only on that player's vehicle, as its passenger; the numbers within what the
// game makes itself.
void Players::HandleKnockOff(uint8_t from, Reader& r) {
    uint8_t to = r.U8();
    uint16_t netId = r.U16();
    Vec3 move = r.Vec(), impact = r.Vec();
    float intensity = r.F32(), force = r.F32();
    uint8_t type = r.U8(), side = r.U8();
    if (!r.Ok() || to != Net().MyId() || !core::IsPlayerReady()) return;
    CPlayerPed* me = FindPlayerPed(0);
    NetVehicle* nv = Vehicles::Instance().Find(netId);
    CVehicle* v = nv && Vehicles::Alive(*nv) ? nv->veh : nullptr;
    auto sane = [](const Vec3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) + std::fabs(a.y) + std::fabs(a.z) < 15.0f; };
    bool known = type == 49 || type == 51 || type == 53 || type == 54 || type == 55;
    if (!me || !v || nv->owner != from || !me->InVehicle() || me->Vehicle() != v || v->Driver() == me || !me->Intelligence() ||
        !sane(move) || !sane(impact) || !(intensity >= 0.0f && intensity < 1.0e6f) || !(force >= 0.0f && force < 1.0e5f) || !known || side > 3)
        return;
    std::vector<uint8_t> ev((size_t)GAME_CLASS_SIZE("CEventKnockOffBike", 0x50), 0);  // heap storage: x64 size comes from layout
    CVector m{move.x, move.y, move.z}, i{impact.x, impact.y, impact.z};
    // CEventKnockOffBike(vehicle, move speed, impact velocity, intensity, force, type, side, time, by, driver, forced)
    CallMethod<0x4AFCF0>(ev.data(), v, &m, &i, intensity, force, type, side, 0, (CPed*)nullptr, false, true);
    CallMethod<0x4AB420>((uint8_t*)me->Intelligence() + GAME_FIELD_OFFSET("CPedIntelligence", "m_eventGroup", 0x68), ev.data(), false);  // CEventGroup::Add (takes a copy)
    if (CEntity* held = Field<CEntity*>(ev.data(), GAME_FIELD_OFFSET("CEventKnockOffBike", "m_pVehicle", 0x38))) CallMethod<0x571A00>(held, &Field<CEntity*>(ev.data(), GAME_FIELD_OFFSET("CEventKnockOffBike", "m_pVehicle", 0x38)));  // its reference: CleanUpOldReference
    if (RemotePlayer* rp = Get(from)) rp->exitTaskMs = NowMs();  // no step-off on top of it (ApplyState)
    LOGI("Player %d's game threw our copy off its vehicle %04X (type %d, side %d): our player comes off the same way", from, netId, type, side);
}

RemotePlayer* Players::FindByPed(CPed* ped) {
    if (!ped) return nullptr;
    for (auto& [id, rp] : m_remote)
        if (rp.ped == ped) return &rp;
    return nullptr;
}

RemotePlayer* Players::Get(uint8_t id) {
    auto it = m_remote.find(id);
    return it == m_remote.end() ? nullptr : &it->second;
}

// as SET_PLAYER_MODEL (0x47A820) changes it: a new clump, the walk set kept. A special character (290-299) must be
// in memory already: it is loaded by name (Peds::SpecialModelFor). For the other players' copies only.
bool Players::SetModel(CPlayerPed* ped, int model) {
    if (ped->ModelIndex() == model) return true;
    // a special character's and an own skin's are not asked for: the one has another file in each game, the other none
    bool special = (model >= 290 && model <= 299) || skin::IsOwn(model);
    if (model != 0 && (!IsPedModel(model) || (special ? !IsModelLoaded(model) : !LoadModelNow(model)))) return false;
    int32_t walk = Field<int32_t>(ped, GAME_FIELD_OFFSET("CPed", "m_motionAnimGroup", 0x4D4));  // CPed::m_nAnimGroup
    // The copy's tasks hold animations of the old clump (a car door's, a fight's, the look-at's bones) and touched them
    // freed later: SET_PLAYER_MODEL is for an idle player. Flushed first, out of a car first (the flush takes the drive
    // task, the next state seats it again).
    if (ped->InVehicle()) {
        CVector p = ped->GetPosition();
        Cmd(0x0362).I(GetPedRef(ped)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    }
    CallMethod<0x601640>(ped->Intelligence(), true);  // CPedIntelligence::FlushImmediately
    CallVirtual<8>(ped);                        // CEntity::DeleteRwObject
    Field<uint16_t>(ped, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22)) = 0xFFFF;        // CEntity::m_nModelIndex: SetModelIndex rebuilds only a new one
    CallVirtual<5>(ped, (uint32_t)model);       // CPed::SetModelIndex
    Field<int32_t>(ped, GAME_FIELD_OFFSET("CPlayerPed", "m_motionAnimGroup", 0x4D4)) = walk;  // CPlayerPed::ProcessAnimGroups gives the model's own next frame (UsesModelWalk)
    // Our voice: the game makes a ped's speech once, CJ's in CPlayerPed's constructor, and in a skin we spoke as CJ (11.11,
    // the players' wish). Made anew from the model, as a ped of it has (CAEPedSpeechAudioEntity::Initialise: its voice type
    // and voice, and its sex from its ped type); CJ's again on model 0. A model with no voice keeps the one we had.
    // The others hear it as they hear all our lines: PedSpeech sends the line, not the voice.
    if (ped == FindPlayerPed(0)) {
        auto* speech = &Field<uint8_t>(ped, GAME_FIELD_OFFSET("CPed", "m_PedSpeechAudioEntity", 0x294));  // CPed::m_pedSpeech, 0x100 bytes
        CallMethod<0x4E3FB0>(speech);         // StopCurrentSpeech: its slot freed
        std::vector<uint8_t> kept((size_t)GAME_CLASS_SIZE("CAEPedSpeechAudioEntity", 0x100));  // 0x100 bytes on 32-bit, 0x130 on x86-64
        memcpy(kept.data(), speech, kept.size());
        CallMethod<0x4E68D0>(speech, (void*)ped);  // CAEPedSpeechAudioEntity::Initialise
        bool voiced = Field<uint8_t>(speech, GAME_FIELD_OFFSET("CAEPedSpeechAudioEntity", "b_Initialised", 0x90)) != 0;  // m_IsInitialized
        if (!voiced) memcpy(speech, kept.data(), kept.size());
        LOGI("Our speech: model %d's%s (type %d, voice %d)", model, voiced ? "" : " has none, the one before kept",
             Field<int16_t>(speech, GAME_FIELD_OFFSET("CAEPedSpeechAudioEntity", "m_PedType", 0x92)), Field<int16_t>(speech, GAME_FIELD_OFFSET("CAEPedSpeechAudioEntity", "m_VoiceID", 0x94)));
    }
    return true;
}

void Players::OnSessionStart() { m_lastSend = m_markSentMs = 0; }

void Players::OnSessionEnd() {
    for (auto& [id, rp] : m_remote) DestroyRemote(rp);
    m_remote.clear();
    // The replay is off only while online (Patches' HookTriggerReplay), and its last seconds still held the copies:
    // PLAYER1 peds with no clothes record, whose playback crashed on 29.10 (CReplay::RestoreClothesDesc, 0x45C7D4). The
    // same crash came on 12.11 with no log to say how; F1 after a session is the way the code leaves open (a guess).
    if (core::IsInGame()) Call<0x45EC90>();  // CReplay::EmptyReplayBuffer: not while one plays (it checks)
    g_ourDriveBy.clear();
    if (g_shopCamera && core::IsPlayerReady()) Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT: the shop's driver is gone
    g_shopCamera = false;
    // behind the other player on its bike at that moment (OnPostProcess): "never knocked off" stayed on our player for
    // the rest of its own game
    if (CPlayerPed* me = core::IsPlayerReady() ? FindPlayerPed(0) : nullptr; me && m_knockOffSaved >= 0)
        me->PedFlags3() = (me->PedFlags3() & ~(3u << 27)) | ((uint32_t)m_knockOffSaved << 27);
    m_knockOffSaved = -1;
}

void Players::OnPeerLeave(uint8_t id) {
    auto it = m_remote.find(id);
    g_leftAt[id] = it != m_remote.end() && it->second.hasState ? LeftAt{true, it->second.state.pos, it->second.state.area} : LeftAt{};
    if (it == m_remote.end()) return;
    DestroyRemote(it->second);
    m_remote.erase(it);
}

void Players::OnGameStarted() {
    Cmd(0x0501).I(0).I(1).Run();  // SET_PLAYER_CAN_DO_DRIVE_BY: passengers may shoot from the window
    g_ourDriveBy.clear();
    g_copyGroup = -1;  // the groups were made anew with the world (CPedGroups::Init)
    m_knockOffSaved = -1;  // the new world's player has its own
    m_enterReported = nullptr;
    m_lastCar = -1;  // another world
    m_exitReported = false;
    // world was (re)created: our peds are gone, they will be respawned from the next states
    for (auto& [id, rp] : m_remote) {
        rp.ped = nullptr;
        rp.pedHandle = -1;
        rp.blip = 0;
    }
    // a reload of the host's world after its progress: back where the partner stood, as it was
    if (flow::SavedSpot s; Net().Online() && !Net().IsHost() && flow::TakeSavedSpot(s)) {
        CPlayerPed* me = FindPlayerPed(0);
        int h = GetPedRef(me);
        Cmd(0x04BB).I(s.area).Run();                          // SET_AREA_VISIBLE
        Cmd(0x0860).I(h).I(s.area).Run();                     // SET_CHAR_AREA_VISIBLE
        Cmd(0x03CB).F(s.x).F(s.y).F(s.z).Run();               // LOAD_SCENE: its ground first
        Cmd(0x00A1).I(h).F(s.x).F(s.y).F(s.z - 1.0f).Run();   // SET_CHAR_COORDINATES
        LightArea(s.area, {s.x, s.y, s.z});  // the host's world came with the light of where the host stood
        UseStreetDoor(s.area, {s.x, s.y, s.z}, s.byDoor ? CVector{s.doorX, s.doorY, s.z} : CVector{s.x, s.y, s.z});
        me->CurrentRotation() = me->AimingRotation() = s.heading;
        me->Health() = s.health;
        me->Armour() = s.armour;
        Cmd(0x048F).I(h).Run();  // REMOVE_ALL_CHAR_WEAPONS: the host's ones came with its world
        for (int i = 0; i < 13; ++i)
            if (s.weapons[i] > 0) {
                int model = WeaponModel(s.weapons[i]);
                if (model > 0 && !IsModelLoaded(model)) LoadModelNow(model);
                Cmd(0x01B2).I(h).I(s.weapons[i]).I(std::max(s.ammo[i], 1)).Run();  // GIVE_WEAPON_TO_CHAR
            }
        Cmd(0x01B9).I(h).I(s.activeWeapon).Run();  // SET_CURRENT_CHAR_WEAPON
        if (s.carModel > 0 && IsVehicleModel(s.carModel) && HasRoom(VehiclePool(), kKeepVehicles, "vehicle") &&
            LoadModelNow(s.carModel)) {  // the car left next to it
            int car = -1;
            Cmd(0x00A5).I(s.carModel).F(s.carX).F(s.carY).F(s.carZ).Out(&car).Run();  // CREATE_CAR
            if (CVehicle* v = GetVehicle(car)) {
                Cmd(0x0175).I(car).F(s.carHeading * 57.29578f).Run();  // SET_CAR_HEADING
                memcpy(v->Colors(), s.carColors, 4);
                v->Health() = s.carHealth;
                Cmd(0x01C3).I(car).Run();  // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary car, as before
                m_lastCar = car;
                LOGI("The car left next to the partner (model %d) is back", s.carModel);
            }
        }
        Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in: the reload went into black (Flow)
        LOGI("Back at the spot before the reload of the host's world");
        return;
    }
    // the host's world puts the partner where the host stands: a step aside, where nothing is in the way
    if (Net().Online() && !Net().IsHost()) {
        CPlayerPed* me = FindPlayerPed(0);
        CVector p = me->GetPosition();
        float h = me->CurrentRotation();
        for (float side : {1.2f, -1.2f}) {
            CVector q = p + PartnerSide(h, Net().MyId(), side);
            if (!Call<0x56A490, bool>(&p, &q, true, true, false, true, false, true, false)) continue;  // GetIsLineOfSightClear
            Cmd(0x00A1).I(GetPedRef(me)).F(q.x).F(q.y).F(q.z - 1.0f).Run();  // SET_CHAR_COORDINATES
            break;
        }
    }
}

void Players::OnGameShutdown() {
    // the remote players go before the world is torn down (a world loaded in the game: the prologue's end)
    for (auto& [id, rp] : m_remote) {
        DestroyRemote(rp);
        rp.blip = 0;
    }
    PlayerInfo(kRemoteSlot)->Ped() = nullptr;
}

void Players::SpawnRemote(RemotePlayer& rp) {
    if (rp.ped || !rp.hasState || !core::IsPlayerReady()) return;
    CPlayerInfo* slot = PlayerInfo(kRemoteSlot);
    if (slot->ped || rp.id >= proto::kMaxPlayers) return;  // slot busy (should not happen)
    if (!HasRoom(PedPool(), 2, "ped")) return;  // the other player above everything else, still not into the last slots
    // a CPlayerPed takes a ped group (its constructor, CPedGroups::AddGroup at 0x60D659) and does not check for none: with
    // all 8 taken (gangs at their hangouts, the scripts' groups) it wrote before CPedGroups::ms_groups
    bool groupFree = false;
    const uintptr_t activeGroups = game::ResolveKey(0xC098E0);
    for (int i = 0; i < 8; ++i) groupFree |= !activeGroups || !Ref<uint8_t>(activeGroups + (uintptr_t)i);  // CPedGroups::ms_activeGroups
    if (!groupFree) {
        static uint64_t warnedMs = 0;
        if (NowMs() - warnedMs > 10000) warnedMs = NowMs(), LOGW("No free ped group for the other player's copy: waiting");
        return;
    }
    const CVector p = rp.state.pos;
    int playerIndex = -1, handle = -1;
    // made high above its place: CREATE_PLAYER clears the space around itself of this game's random peds and cars
    // (the taxi the other player sits in), and it goes where it is right after
    float timeScale = Ref<float>(0xB7CB64);  // CTimer::ms_fTimeScale
    memcpy(SlotData(), g_copyData[rp.id], PlayerDataSize());
    Cmd(0x0053).I(kRemoteSlot).F(p.x).F(p.y).F(p.z + 300.0f).Out(&playerIndex).Run();  // CREATE_PLAYER
    // a CPlayerPed's constructor sets the game's speed back to normal (SetInitialState, 0x60CD41): a stunt jump's slow
    // motion here ended in mid-air whenever the copy was made again (5 s without its states, its death)
    Ref<float>(0xB7CB64) = timeScale;
    Cmd(0x01F5).I(kRemoteSlot).Out(&handle).Run();                            // GET_PLAYER_CHAR
    Cmd(0x0501).I(kRemoteSlot).I(1).Run();  // SET_PLAYER_CAN_DO_DRIVE_BY: its drive-bys show here (CPlayerInfo +0x153)
    auto* ped = (CPlayerPed*)GetPed(handle);
    if (!ped) {
        LOGE("Failed to create the remote player ped");
        slot->ped = nullptr;
        return;
    }
    // registered in CWorld::Players[1] only while processed (see HookPlayerProcessControl)
    slot->ped = nullptr;
    memcpy(g_copyData[rp.id], SlotData(), PlayerDataSize());
    ped->PlayerData() = g_copyData[rp.id];
    rp.canDriveBy = 1;
    uint32_t& group = Field<uint32_t>(ped->PlayerData(), GAME_FIELD_OFFSET("CPlayerPedData", "m_PlayerGroup", 0x38));  // CPlayerPedData::m_nPlayerGroup
    if (g_copyGroup < 0) g_copyGroup = (int)group;
    else if ((int)group != g_copyGroup) Call<0x5FB870>((int)group), group = (uint32_t)g_copyGroup;  // CPedGroups::RemoveGroup
    Cmd(0x00A1).I(handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES (feet)
    ped->PedType() = PED_TYPE_PLAYER1;  // enemies hostile to the player attack the partner too
    ped->SetProofs(true, true, true, true, true);  // damage is decided by its owner
    ped->SetStreamingDontDelete(true);
    ped->AreaCode() = rp.state.area;
    rp.ped = ped;
    // CEntity::RegisterReference: the engine nulls it when it deletes the copy itself (with a car a mission deletes:
    // CWorld::Process removes the people of a deleted car), before the network handlers of the next frame use it
    CallMethod<0x571B70>(ped, (CEntity**)&rp.ped);
    rp.pedHandle = handle;
    rp.padNew = rp.padOld = CControllerState{};
    // radar blip, unless the player hid them (partner_blip = 0: a shoot-out not knowing where the other is, issue #44)
    int blip = 0;
    if (Cfg().partnerBlip) Cmd(0x0187).I(handle).Out(&blip).Run();  // ADD_BLIP_FOR_CHAR
    if (blip) {
        Cmd(0x07E0).I(blip).I(1).Run();       // SET_BLIP_AS_FRIENDLY
        Cmd(0x0168).I(blip).I(2).Run();       // CHANGE_BLIP_SCALE
        Cmd(0x018B).I(blip).I(Arrows() ? 0 : 2).Run();  // CHANGE_BLIP_DISPLAY: radar only, no 3D arrow (our arrow: none)
        if (int64_t colour = BlipColour(rp.markColour); colour >= 0) Cmd(0x0165).I(blip).I((int)colour).Run();  // CHANGE_BLIP_COLOUR
        rp.blip = blip;
    }
    LOGI("Remote player %d spawned (ped %p, handle %d)", rp.id, (void*)ped, handle);
}

void Players::DestroyRemote(RemotePlayer& rp) {
    if (rp.blip) {
        Cmd(0x0164).I(rp.blip).Run();  // REMOVE_BLIP
        rp.blip = 0;
    }
    if (rp.ped && IsPedValid(rp.ped)) {
        CPed* ped = rp.ped;
        if (ped->InVehicle()) {  // the car kept it in its seat count (CTheScripts::RemoveThisPed takes it out first too)
            CVector p = ped->GetPosition();
            Cmd(0x0362).I(rp.pedHandle).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        }
        if (PlayerInfo(kRemoteSlot)->Ped() == ped) PlayerInfo(kRemoteSlot)->Ped() = nullptr;
        if (CPlayerPed* me = FindPlayerPed(0); me && Field<CEntity*>(me, GAME_FIELD_OFFSET("CPhysical", "m_pNOCollisionVehicle", 0x128)) == ped) Field<CEntity*>(me, GAME_FIELD_OFFSET("CPhysical", "m_pNOCollisionVehicle", 0x128)) = nullptr;  // KeepApart
        // What it holds goes out of the world with its hold task (CTaskSimpleHoldEntity's destructor sets m_bRemoveFromWorld)
        // though a script of ours made it: POOL2's cue of the bar's opponent in a game for two, and POOL2 crashed on its next
        // look at it (31.10, GET_OBJECT_COORDINATES at 0x47D582). Dropped first, it stays.
        CallMethod<0x5E0360>(ped, false);  // CPed::DropEntityThatThisPedIsHolding, not deleting it
        WorldRemove(ped);
        Call<0x565510>(ped);            // CWorld::RemoveReferencesToDeletedObject: who stood on it or touched it
        CallVirtual<0, void>(ped, 1u);  // scalar deleting destructor (returns the slot to the ped pool)
        LOGI("Remote player %d removed", rp.id);
    }
    rp.ped = nullptr;
    rp.pedHandle = -1;
    // what was shown on that body: the next one made while its player is still dead stood alive until the respawn,
    // and one made on a shared spot stayed in sight
    rp.deadShown = rp.hiddenOnSpot = false;
}

void Players::HandleOnFoot(uint8_t from, Reader& r) {
    if (from == Net().MyId()) return;
    OnFootState st;
    if (!st.Read(r)) return;
    RemotePlayer& rp = Touch(from);
    // unreliable channel: ignore states older than the newest applied one
    if (rp.hasState && (int32_t)(st.time - rp.lastStateTime) < 0) return;
    rp.lastStateTime = st.time;
    // enter/exit are replicated as events; with the target held the button is the fight's second attack (a kick,
    // CTaskSimplePlayerOnFoot: MeleeAttackJustDown 4), which only the pad replay shows
    if (!(st.pad.buttons & PadState::B_RS1)) st.pad.buttons &= ~PadState::B_TRIANGLE;
    rp.state = st;
    rp.hasState = true;
    rp.stateRecvMs = NowMs();
    rp.padFresh = true;
    rp.mode = RemotePlayer::Mode::OnFoot;
}

RemotePlayer& Players::Touch(uint8_t from) {
    RemotePlayer& rp = m_remote[from];
    rp.id = from;
    return rp;
}

void Players::HandleDriver(uint8_t from, Reader& r) {
    if (from == Net().MyId()) return;
    uint16_t netId = r.U16();
    VehicleState vs;
    vs.Read(r);
    OnFootState st;
    ReadCommon(r, st);
    if (!r.Ok()) return;
    // Dead at the wheel: these states have no flags, and its copy sat there alive, "Shared life" did not fail the host's
    // mission, and the host fallen in its mission got up beside the dead one (HealthByte: 0 is the dead alone)
    if (!st.health) st.flags |= OnFootState::F_DEAD;
    RemotePlayer& rp = Touch(from);
    if (rp.hasState && (int32_t)(vs.time - rp.lastStateTime) < 0) return;
    rp.lastStateTime = vs.time;
    st.time = vs.time;
    st.pos = vs.pos;
    st.vel = vs.vel;
    st.pad.buttons &= ~PadState::B_TRIANGLE;
    rp.state = st;
    rp.hasState = true;
    rp.stateRecvMs = NowMs();
    rp.padFresh = true;
    rp.mode = RemotePlayer::Mode::Driver;
    rp.vehNetId = netId;
    rp.seat = -1;
    Vehicles::Instance().ApplyDriverState(from, netId, vs);
}

void Players::HandlePassenger(uint8_t from, Reader& r) {
    if (from == Net().MyId()) return;
    uint16_t netId = r.U16();
    int8_t seat = r.I8();
    uint32_t time = r.U32();
    Vec3 p = r.Vec();
    OnFootState st;
    ReadCommon(r, st);
    if (!r.Ok()) return;
    if (!st.health) st.flags |= OnFootState::F_DEAD;  // dead in its seat (HandleDriver)
    RemotePlayer& rp = Touch(from);
    if (rp.hasState && (int32_t)(time - rp.lastStateTime) < 0) return;
    rp.lastStateTime = time;
    st.time = time;
    st.pos = {p.x, p.y, p.z};
    st.pad.buttons &= ~PadState::B_TRIANGLE;
    rp.state = st;
    rp.hasState = true;
    rp.stateRecvMs = NowMs();
    rp.padFresh = true;
    rp.mode = RemotePlayer::Mode::Passenger;
    rp.vehNetId = netId;
    rp.seat = seat;
}

static void StartEnter(RemotePlayer& rp, NetVehicle& nv, int8_t seat) {
    rp.enterTaskMs = NowMs();
    if (seat < 0)
        Cmd(0x05CB).I(rp.pedHandle).I(nv.handle).I(10000).Run();  // TASK_ENTER_CAR_AS_DRIVER
    else
        Cmd(0x05CA).I(rp.pedHandle).I(nv.handle).I(10000).I(SeatOrAny(nv.veh, seat)).Run();  // TASK_ENTER_CAR_AS_PASSENGER
}

void Players::HandleEnterCar(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    int8_t seat = r.I8();
    if (!r.Ok() || from == Net().MyId()) return;
    RemotePlayer* rp = Get(from);
    if (!rp || !rp->ped) return;
    NetVehicle* nv = Vehicles::Instance().Find(netId);
    // a car deleted in the last frame is still listed (Vehicles drops it in its OnPreProcess, after the messages). One
    // not here yet (its model loads) gets the enter when it comes: the copy stood still, then was warped in (26.10)
    if (!nv || !Vehicles::Alive(*nv)) {
        rp->enterNetId = netId, rp->enterSeat = seat, rp->enterAskedMs = NowMs();
        return;
    }
    rp->enterNetId = 0;
    if (!CarGoneOn(nv->veh, rp->ped, rp->mode == RemotePlayer::Mode::OnFoot ? kOwnerWalksUpSpeed : 3.0f)) StartEnter(*rp, *nv, seat);
    else LOGD("Remote player %d enters vehicle %04X: not here, it went on (%.1f m/s, %.1f m off)", from, netId,
              nv->veh->MoveSpeed().Length() * 50.0f, (nv->veh->GetPosition() - rp->ped->GetPosition()).Length());
}

void Players::HandleExitCar(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    if (!r.Ok() || from == Net().MyId()) return;
    RemotePlayer* rp = Get(from);
    NetVehicle* nv = Vehicles::Instance().Find(netId);
    if (!rp || !rp->ped || !nv || !nv->veh) return;
    if (rp->ped->InVehicle() && rp->ped->Vehicle() == nv->veh) {
        rp->exitTaskMs = NowMs();
        Cmd(0x05CD).I(rp->pedHandle).I(nv->handle).Run();  // TASK_LEAVE_CAR
    }
}

// Our CJ comes over in his vehicle (/tp, /tphere; #187, 06.12). SET_CHAR_COORDINATES carried it there as it was, tilted
// the way it drove, its middle a metre from the other player's: on a wooded slope it stood on its nose in the hill. The
// ground there is loaded first (LOAD_SCENE, as a script's move does), then the vehicle stands level and at rest on a free
// spot by the other player with room for it (its right, left, back, front, then between), facing the way that one faces.
// False: no such spot (up in the air, among walls), and the move goes as before.
static bool ComeOverInVehicle(CVehicle* v, const CVector& at, float heading) {
    void* col = v->IsTrain() ? nullptr : CallMethod<0x535300, void*>(v);  // CEntity::GetColModel; a train keeps to its rails
    if (!col) return false;
    CVector lo = Field<CVector>(col, GAME_FIELD_OFFSET("CBox", "m_vecMin", 0x00)), hi = Field<CVector>(col, GAME_FIELD_OFFSET("CBox", "m_vecMax", 0x0C));  // its bounding box
    float hw = std::max(-lo.x, hi.x), hl = std::max(-lo.y, hi.y);
    Cmd(0x03CB).F(at.x).F(at.y).F(at.z).Run();  // LOAD_SCENE
    bool found = false;
    float ground = Call<0x5696C0, float>(at.x, at.y, at.z + 1.0f, &found, (CEntity**)nullptr);  // CWorld::FindGroundZFor3DCoord
    if (!found || at.z - ground > 3.0f) return false;  // the other one up in the air
    CVector f{-std::sin(heading), std::cos(heading), 0.0f}, side{std::cos(heading), std::sin(heading), 0.0f};
    // CWorld::GetIsLineOfSightClear: buildings, vehicles and objects in the way (a wall, a tree, a car)
    auto clear = [](CVector a, CVector b) { return Call<0x56A490, bool>(&a, &b, true, true, false, true, false, true, false); };
    static const float kSpots[8][2] = {{1, 0}, {-1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (auto [sx, sy] : kSpots) {
        CVector p = at + side * (sx * (hw + 1.4f)) + f * (sy * (hl + 1.4f));
        bool ok = false;
        float z = Call<0x5696C0, float>(p.x, p.y, ground + 3.0f, &ok, (CEntity**)nullptr);
        if (!ok || std::fabs(z - ground) > 2.0f) continue;
        CVector mid{p.x, p.y, z + 1.0f};
        bool room = clear({at.x, at.y, ground + 1.0f}, mid);
        for (int c = 0; room && c < 4; ++c) room = clear(mid, mid + side * ((c & 1) ? hw : -hw) + f * ((c & 2) ? hl : -hl));
        // and no car standing on the spot between those rays (IS_AREA_OCCUPIED, cars only)
        if (!room || Cmd(0x0339).F(p.x - 1.0f).F(p.y - 1.0f).F(z - 0.3f).F(p.x + 1.0f).F(p.y + 1.0f).F(z + 2.0f).I(0).I(1).I(0).I(0).I(0).Run())
            continue;
        int h = GetVehicleRef(v);
        Cmd(0x00AB).I(h).F(p.x).F(p.y).F(z).Run();      // SET_CAR_COORDINATES: its wheels on the ground there
        Cmd(0x0175).I(h).F(heading * 57.29578f).Run();  // SET_CAR_HEADING: level
        v->MoveSpeed() = CVector{}, v->TurnSpeed() = CVector{};
        LOGI("Came over in vehicle %d beside the other player (%+.0f, %+.0f)", v->ModelIndex(), sx, sy);
        return true;
    }
    LOGI("Came over in vehicle %d: no room for it beside the other player", v->ModelIndex());
    return false;
}

// our CJ moved by SET_CHAR_COORDINATES in his vehicle (no room by the other player): the vehicle stands level, at rest
static void LevelOwnVehicle(CPlayerPed* me) {
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    CMatrix* m = v && !v->IsTrain() ? v->Matrix() : nullptr;
    if (!m) return;
    Cmd(0x0175).I(GetVehicleRef(v)).F(std::atan2(-m->forward.x, m->forward.y) * 57.29578f).Run();  // SET_CAR_HEADING
    v->MoveSpeed() = CVector{}, v->TurnSpeed() = CVector{};
}

void Players::HandleTeleport(uint8_t from, Reader& r) {
    uint8_t target = r.U8();
    CVector pos{r.F32(), r.F32(), r.F32()};
    int8_t area = r.I8();
    if (!r.Ok() || target != Net().MyId() || !core::IsPlayerReady() || area < 0) return;
    // only the move we said yes to a moment ago (/tphere, AllowBring): any game moved our player anywhere at any time
    if (m_bringFrom != from || NowMs() > m_bringUntil) return;
    m_bringFrom = 0xFF;
    CPlayerPed* me = FindPlayerPed(0);
    int handle = GetPedRef(me);
    CVector was = me->GetPosition();
    const RemotePlayer* by = Get(from);
    // by a swimmer: at the surface over a diver's place (pos: the feet, 1 m under the middle), and out of any vehicle
    // but a boat, which ComeOverInVehicle set on the sea bed under it
    bool swims = by && (by->state.flags & OnFootState::F_SWIMMING);
    if (CVector mid = pos + CVector{0.0f, 0.0f, 1.0f}; by && UpToSurface(by->state, mid)) pos = mid - CVector{0.0f, 0.0f, 1.0f};
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    Cmd(0x04BB).I(area).Run();                 // SET_AREA_VISIBLE
    Cmd(0x0860).I(handle).I(area).Run();       // SET_CHAR_AREA_VISIBLE
    if (swims && v && v->VehicleSubClass() != VEHICLE_TYPE_BOAT) {
        Cmd(0x0362).I(handle).F(pos.x).F(pos.y).F(pos.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD: the vehicle stays
    } else if (!v || swims || area != 0 || !by || !by->ped || !ComeOverInVehicle(v, by->state.pos, by->ped->CurrentRotation())) {
        Cmd(0x00A1).I(handle).F(pos.x).F(pos.y).F(pos.z).Run();  // SET_CHAR_COORDINATES
        LevelOwnVehicle(me);
    }
    LightArea(area, pos);
    if (const RemotePlayer* rp = by) UseStreetDoor(area, pos, rp->streetPos.x != 0.0f ? rp->streetPos : was);
    ui::TheChat().AddSystem(Format(TR("Игрок %s переместил вас к себе.",
                                      "%s teleported you over."), Net().PeerName(from).c_str()));
}

// The copy in a script person's place (RemotePlayer::avatar): where that one stands and faces, and the animation it
// plays (anim::Main) at its time. False: no such person now, or the copy sits in a vehicle (its own sync goes on).
bool FollowAvatar(RemotePlayer& rp) {
    CPed* av = GetPed(rp.avatar);
    CPlayerPed* ped = rp.ped;
    if (!av || !IsPedValid(av) || ped->InVehicle()) return false;
    ped->CurrentRotation() = ped->AimingRotation() = av->CurrentRotation();
    // frozen (SetAvatar), its matrix kept its old way while the angle turned: it struck across the pool table (28.10)
    SetEntityHeading(ped, av->CurrentRotation());
    SetEntityPosition(ped, av->GetPosition());
    ped->MoveSpeed() = CVector{};
    void* best = anim::Main(av->RwObject());
    void* clump = ped->RwObject();
    if (!best || !clump) return true;
    void* h = anim::Hierarchy(best);
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (!mine) mine = anim::Blend(clump, h, anim::Flags(best), 8.0f);
    if (mine) {
        float speed = Field<float>(best, GAME_FIELD_OFFSET("CAnimBlendAssociation", "m_fSpeed", 0x24)), off = std::fabs(anim::CurrentTime(mine) - anim::CurrentTime(best));
        Field<float>(mine, GAME_FIELD_OFFSET("CAnimBlendAssociation", "m_fSpeed", 0x24)) = speed;  // CAnimBlendAssociation::m_fSpeed
        // held by its script, which sets its time itself (the backswing at the pool table, 0.42 s in all): exactly there
        if (off > (speed < 0.01f ? 0.001f : 0.1f)) anim::SetCurrentTime(mine, anim::CurrentTime(best));
    }
    rp.avatarAnim = h;
    return true;
}

// Both dancing on one club spot (BAR_AMBIENCE starts DANCE at its marker, each game at the same place: a contest brings
// the second player there): the other one dances a step to our right instead of inside us, where it was hidden (27.10).
// Each game sees the other at its right hand.
bool WeDance() {
    static uint64_t checkedMs = 0;
    static bool dancing = false;
    if (NowMs() - checkedMs < 250) return dancing;
    checkedMs = NowMs();
    dancing = false;
    for (void* s = Ref<void*>(0xA8B42C); s && !dancing; s = ScriptNext(s))  // CTheScripts::pActiveScripts
        dancing = !_strnicmp(ScriptLabel(s), "dance", 8);
    return dancing;
}
CVector DanceSide(const OnFootState& st) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || me->InVehicle() || st.area != PlayerArea(me) || !WeDance()) return {};
    CVector d = st.pos - me->GetPosition();
    if (d.x * d.x + d.y * d.y > 1.0f || std::fabs(d.z) > 1.5f) return {};
    float h = me->CurrentRotation();
    return CVector{std::cos(h) * 1.2f, std::sin(h) * 1.2f, 0.0f};
}

std::map<uint8_t, uint64_t> g_rideSince;
int g_rideAnimsTold = 0;
void NoteRideAnims(RemotePlayer& rp) {
    CVehicle* v = rp.ped->InVehicle() ? rp.ped->Vehicle() : nullptr;
    bool bike = v && (v->VehicleSubClass() == VEHICLE_TYPE_BIKE || v->VehicleSubClass() == VEHICLE_TYPE_QUAD);
    auto it = g_rideSince.find(rp.id);
    if (!bike) {
        if (it != g_rideSince.end()) g_rideSince.erase(it);
        return;
    }
    if (it == g_rideSince.end()) it = g_rideSince.emplace(rp.id, NowMs()).first;
    if (!it->second || NowMs() - it->second < 4000 || g_rideAnimsTold >= 20) return;
    it->second = 0;
    ++g_rideAnimsTold;
    std::string list;
    for (void* a = anim::First(rp.ped->RwObject()); a; a = anim::Next(a)) {
        int block = -1, idx = -1;
        anim::Locate(anim::Hierarchy(a), block, idx);
        list += Format(" %s/%d(group %d id %d, blend %.2f, flags %04X)", block >= 0 ? (const char*)anim::Block(block) : "?", idx,
                       (int)anim::Group(a), (int)anim::Id(a), anim::BlendAmount(a), (unsigned)anim::Flags(a));
    }
    LOGI("Player %d's copy on a bike (model %d, %s): animations%s", rp.id, (int)v->ModelIndex(),
         v->Driver() == rp.ped ? "driver" : "passenger", list.c_str());
}

// WF_passenger, alone of the bikes' passenger animations, has no bones of the face (26 against 32): with nothing to play
// them they stood at no rotation, the jaw dropped and the brows askew on whoever rode behind a Wayfarer
// (found 04.11). CAR_sitp has them with the same rest: laid over at 1%, it holds the face and moves nothing else. Secondary:
// CCarEnterExit::RemoveCarSitAnim takes it off with the seat.
void HoldWayfarerFace(CPed* ped, bool& held) {
    CVehicle* v = ped->InVehicle() ? ped->Vehicle() : nullptr;
    bool rides = v && v->ModelIndex() == 586 && v->Driver() != ped;
    if (!rides && !held) return;
    held = rides;
    void* clump = ped->RwObject();
    void* sit = clump ? Call<0x4D42F0, void*>("CAR_sitp", (void*)anim::Block(0)) : nullptr;  // CAnimManager::GetAnimation
    if (!sit) return;
    void* a = nullptr;
    for (void* i = anim::First(clump); i; i = anim::Next(i))
        if (anim::Hierarchy(i) == sit && (anim::Flags(i) & anim::F_SECONDARY)) a = i;
    if (!rides) {
        if (a) anim::FadeOut(a);
        return;
    }
    if (!a) a = anim::Blend(clump, sit, anim::F_LOOPED | anim::F_PARTIAL | anim::F_SECONDARY, 1000.0f);
    if (a) anim::BlendAmount(a) = 0.01f, anim::BlendDelta(a) = 0.0f;
}

// A player aboard with no seat of the game's for him sits on one of the model's (13.11, the user's choices "Сидит, встаёт
// стрелять" and "посади игроков. Не должны они стоять"): boats have no passenger seats in the game
// (CVehicleModelInfo::GetMaximumNumberOfPassengersFromNumberOfDoors gives 0), he rides tied on (features/aboard). The
// seat's pose is laid over all he plays at full weight, as a car seats its passenger: CAR_sitp on a car-like seat, SEAT_idle
// (a park bench's, its root translation brings the pelvis down and back) on a bench; the gunner's standing pose stays under
// it for when he stands up to shoot. A partial association's root translation is taken whole when nothing else partial
// plays (FrameUpdateCallBackSkinnedWithVelocityExtraction: no velocity for one with no movement flag). Not secondary: that
// is HoldWayfarerFace's, and CCarEnterExit::RemoveCarSitAnim is for those in a vehicle. Kept each frame: nothing fades it.
void HoldSeat(CPed* ped, uint8_t pose) {
    // in a vehicle the seat's own animations are the game's (a passenger's CAR_sitp too)
    void* clump = ped && !ped->InVehicle() ? ped->RwObject() : nullptr;
    if (!clump) return;
    for (uint8_t kind = 1; kind <= 2; ++kind) {
        void* h = Call<0x4D42F0, void*>(kind == 1 ? "CAR_sitp" : "SEAT_idle", (void*)anim::Block(0));  // CAnimManager::GetAnimation
        if (!h) continue;
        void* a = nullptr;
        for (void* i = anim::First(clump); i; i = anim::Next(i))
            if (anim::Hierarchy(i) == h && (anim::Flags(i) & (anim::F_PARTIAL | anim::F_SECONDARY)) == anim::F_PARTIAL &&
                anim::BlendDelta(i) >= 0.0f)
                a = i;
        if (kind != pose) {
            if (a) anim::FadeOut(a);
            continue;
        }
        if (!a) a = anim::Blend(clump, h, anim::F_LOOPED | anim::F_PARTIAL, 4.0f);
        if (a && anim::BlendAmount(a) >= 1.0f) anim::BlendAmount(a) = 1.0f, anim::BlendDelta(a) = 0.0f;
    }
}

void Players::ApplyState(RemotePlayer& rp) {
    CPlayerPed* ped = rp.ped;
    const OnFootState& st = rp.state;
    NoteRideAnims(rp);
    HoldWayfarerFace(ped, rp.faceHeld);
    HoldSeat(ped, ped->AttachedTo() ? rp.seatAboard : 0);

    // pad: "old" is always the previous frame, "new" only changes when a packet arrived
    rp.padOld = rp.padNew;
    if (rp.padFresh) {
        st.pad.To(rp.padNew);
        rp.padFresh = false;
    }
    // in its vehicle in its game, not yet in its copy here: its driving buttons made the copy run and jump about until
    // the warp (accelerate as sprint, brake as jump)
    if (rp.mode != RemotePlayer::Mode::OnFoot && !ped->InVehicle()) rp.padNew = CControllerState{};
    if (rp.enterNetId) {  // the enter that waited for its vehicle's copy
        NetVehicle* nv = Vehicles::Instance().Find(rp.enterNetId);
        if (NowMs() - rp.enterAskedMs > 3000) rp.enterNetId = 0;
        else if (nv && Vehicles::Alive(*nv)) {
            // its owner sat down meanwhile and drove off: no walk after the car (ApplyVehicleSeat seats it at once)
            if (!ped->InVehicle() && !EnteringCar(ped) &&
                !CarGoneOn(nv->veh, ped, rp.mode == RemotePlayer::Mode::OnFoot ? kOwnerWalksUpSpeed : 3.0f))
                StartEnter(rp, *nv, rp.enterSeat);
            rp.enterNetId = 0;
        }
    }

    // death is decided by the owner's game (the local ped has all proofs): play it once; after the
    // respawn a fresh ped replaces the dead one, which cannot be revived
    if (st.flags & OnFootState::F_DEAD) {
        if (!rp.deadShown) {
            // its game's fall comes in a message of its own, a moment after the state or before it: waited for briefly
            if (!rp.deadSinceMs) rp.deadSinceMs = NowMs();
            bool known = NowMs() - rp.dieMs < 3000;
            if (!known && NowMs() - rp.deadSinceMs < 300) return;
            rp.deadShown = true;
            // knifed from behind (#125): it plays its owner's KILL_KNIFE_PED_DIE as an activity, and the fall of a death
            // with no anim of its own stood it up to fall again; it stays down in that one
            int knife = -1;
            for (void* a = anim::First(ped->RwObject()); a && knife < 0; a = anim::Next(a))
                if (anim::Id(a) == 350 && anim::BlendAmount(a) > 0.5f) knife = anim::Group(a);  // ANIM_ID_KILL_KNIFE_PED_DIE
            LOGI("Remote player %d died (%s %d)", rp.id, knife >= 0 ? "knifed from behind" : known ? "its own fall" : "the default fall",
                 knife >= 0 ? 350 : known ? rp.dieAnim : 15);
            g_dieGroup = knife >= 0 ? knife : 0;
            g_dieAnim = knife >= 0 ? 350 : known ? rp.dieAnim : -1;
            Cmd(0x05BE).I(rp.pedHandle).Run();  // TASK_DIE
            g_dieAnim = -1, g_dieGroup = 0;
        }
        return;
    }
    rp.deadSinceMs = 0;
    if (rp.deadShown) {
        rp.deadShown = false;
        DestroyRemote(rp);  // SpawnRemote runs next frame
        return;
    }
    if (rp.avatar >= 0 && FollowAvatar(rp)) return;

    ped->Health() = (float)st.health;
    rp.armourFull = std::max(rp.armourFull, st.armour);
    ped->Armour() = (float)st.armour;
    if (st.area == 0) {
        rp.streetPos = st.pos;
    } else if (rp.doorArea != st.area || rp.doorPed != ped) {  // just went in: its blip at its door, not at the raw spot
        rp.doorArea = st.area;
        rp.doorPed = ped;
        void* door = StreetDoorOf(st.area, st.pos, rp.streetPos);
        Field<void*>(ped, GAME_FIELD_OFFSET("CPed", "m_pLastEntryExit", 0x78C)) = door;  // CPed::m_pEnex
        LOGD("Remote player %d is in area %d: its door %.8s", rp.id, st.area, door ? (const char*)door : "-");
    }
    if (st.area == 0 && rp.doorArea != 0) rp.doorArea = 0, Field<void*>(ped, GAME_FIELD_OFFSET("CPed", "m_pLastEntryExit", 0x78C)) = nullptr;
    // Through a shop's door the game's walk-in (CTaskComplexGotoDoorAndOpen) turns its player round after the push on the
    // door and walks it back to the street spot while its screen is dark: the other player saw it come back out. The copy
    // goes out of sight once it turns from the door, until its owner is inside (KeepApart hides it).
    if ((st.flags2 & OnFootState::F2_DOOR) && rp.mode == RemotePlayer::Mode::OnFoot) {
        // out on the other side (on its way out it comes out facing the street): the turn counts from there
        if (!rp.doorMs || st.area != rp.doorFromArea)
            rp.doorMs = NowMs(), rp.doorHeading = st.rotation, rp.doorFromArea = st.area, rp.goneInDoor = false;
        else if (std::fabs(WrapAngle(st.rotation - rp.doorHeading)) > 2.0f) rp.goneInDoor = true;
    } else {
        rp.doorMs = 0, rp.goneInDoor = false;
    }
    if (!Ref<uint8_t>(0xB5F851)) ped->AreaCode() = st.area;  // CCutsceneMgr::ms_running: the scene sets it (Missions)

    // crouching toggles on the crouch button's press, which the copy replays from the owner's pad: a press lost on the
    // way (or a press and its release in one frame) left the copy standing while its owner crouched, and every next
    // press the other way round. A difference that lasts is the owner's state put right.
    bool duck = (st.flags & OnFootState::F_DUCKING) != 0;
    if (duck == ped->IsDucking() || rp.mode != RemotePlayer::Mode::OnFoot) {
        rp.duckOffMs = 0;
    } else if (!rp.duckOffMs) {
        rp.duckOffMs = NowMs();
    } else if (NowMs() - rp.duckOffMs > 400 && ped->Intelligence()) {
        if (duck) CallMethod<0x601230>(ped->Intelligence(), (uint16_t)0);  // CPedIntelligence::SetTaskDuckSecondary
        else CallMethod<0x601390>(ped->Intelligence());                    // CPedIntelligence::ClearTaskDuckSecondary
        rp.duckOffMs = 0;
        LOGD("Remote player %d: crouch %s to match its owner", rp.id, duck ? "on" : "off");
    }

    // a phone call (CTaskComplexUseMobilePhone): the phone is put in the hand as a weapon's model, and the weapon's
    // comes back after it (CPed__removeCellphone); the animations go with Anims
    bool phone = (st.flags & OnFootState::F_PHONE) != 0;
    if (phone != (Field<int32_t>(ped, GAME_FIELD_OFFSET("CPed", "WeaponModelInHand", 0x740)) == kCellphone) && ModelReady(kCellphone)) {
        if (phone) {
            CallMethod<0x5E5ED0>(ped, kCellphone);  // CPed::AddWeaponModel
        } else {
            CallMethod<0x5E3990>(ped, kCellphone);                       // CPed::RemoveWeaponModel
            CallMethod<0x5E6280>(ped, (int)ped->ActiveWeapon().type);  // CPed::SetCurrentWeapon: its gun again
        }
        LOGI("Remote player %d: phone %s", rp.id, phone ? "out" : "away");
    }

    // the jetpack flies by the player's buttons, which this ped gets: it only needs one. Dropping it (the enter key)
    // happens here as there; whatever is left over goes with the flag
    bool jetpack = (st.flags & OnFootState::F_JETPACK) != 0;
    if (jetpack != HasJetpack(ped) && rp.mode == RemotePlayer::Mode::OnFoot && NowMs() - rp.jetpackMs > 1000 &&
        (!jetpack || ModelReady(370))) {  // the jetpack's model
        rp.jetpackMs = NowMs();
        if (jetpack) {
            Cmd(0x07A7).I(rp.pedHandle).Run();   // TASK_JETPACK
        } else {
            Cmd(0x0792).I(rp.pedHandle).Run();   // CLEAR_CHAR_TASKS_IMMEDIATELY
        }
        LOGI("Remote player %d: jetpack %s", rp.id, jetpack ? "on" : "off");
    }

    // weapon in hand
    CWeapon& active = ped->ActiveWeapon();
    // from the network. A mod's weapon past the game's 46 (#143: type 70 of a limit adjuster and ProperAddWeapons) is in the
    // copy's hands when our table has it too (the same mods), else the fists as before
    int weapon = WeaponInTable(st.weapon) ? st.weapon : 0;
    if (int model = weapon != 0 ? WeaponModel(weapon) : 0;
        active.type != weapon && NowMs() - rp.lastWeaponTry > 500 && (model <= 0 || ModelReady(model))) {
        rp.lastWeaponTry = NowMs();
        if (weapon != 0) Cmd(0x01B2).I(rp.pedHandle).I(weapon).I(std::max<int>(st.ammo, 1)).Run();  // GIVE_WEAPON_TO_CHAR
        Cmd(0x01B9).I(rp.pedHandle).I(weapon).Run();  // SET_CURRENT_CHAR_WEAPON
        // For a player's ped that command only picks the slot (m_nChosenWeapon), and CPlayerPed::ProcessWeaponSwitch takes
        // it on foot. In a car the copy kept the gun it got in with (the game's SMG for drive-bys) while its owner went
        // round its guns leaning out of the window (27.10): set at once there, the model only while it leans out.
        // Tied on to a vehicle (aboard a boat, in a pickup's bed) ProcessWeaponSwitch never takes it (it returns at
        // m_pAttachedTo): its owner's new gun on the deck stayed out of the copy's hands (08.12)
        if (ped->AttachedTo() && !ped->InVehicle()) CallMethod<0x5E6280>(ped, weapon);  // CPed::SetCurrentWeapon
        if (ped->InVehicle()) {
            CallMethod<0x5E6280>(ped, weapon);                                         // CPed::SetCurrentWeapon
            // A driver's SMG stays in its owner's hand all the ride (CPed::RemoveWeaponWhenEnteringVehicle equips it for
            // drive-bys): taken off here too, the copy fired out of the window with an empty hand (#107, found 04.11).
            bool drivesWithIt = ped->Vehicle() && ped->Vehicle()->Driver() == ped && (weapon == 28 || weapon == 29 || weapon == 32);
            if (!rp.padNew.RightShoulder1 && model > 0 && !drivesWithIt) CallMethod<0x5E3990>(ped, model);  // CPed::RemoveWeaponModel
        }
    } else if (weapon != 0 && active.type == weapon) {
        active.ammoTotal = std::max<int>(st.ammo, 1);  // never run dry locally: the owner decides
        if (active.ammoInClip <= 0) active.ammoInClip = 1;
    }

    // the copy on a bike that is not ours (it is the other game's) falls only when its game says so: knocked off here
    // by this game's impacts it ran riderless until the next warp. On our bike it stays knockable, else our own
    // driver never fell (DamageKnockOffRider returns when either rider can never be knocked off). A bike with nobody at
    // its handlebars counts as ours too: our player, thrown off first, left the seat empty, the copy behind turned
    // "never knocked off" before its own event of the same crash was handled, and it came off only as our player got
    // on again, four seconds later (29.11, a PC driver and a phone behind it: five crashes, four of them so).
    CVehicle* rv = ped->InVehicle() ? ped->Vehicle() : nullptr;
    uint32_t never = rv && rv->IsBike() && rv->Driver() && rv->Driver() != FindPlayerPed(0) ? 1u << 27 : 0;
    ped->PedFlags3() = (ped->PedFlags3() & ~(3u << 27)) | never;
    if (rp.mode != RemotePlayer::Mode::OnFoot) {
        ApplyVehicleSeat(rp);
        // A car through a door of its own (a mod garage moves it into CARMOD1-3, a stadium's events) changes its driver's
        // and its area in the driver's game only: the copy (culled by area) vanished, and our player riding along saw
        // the empty sky of an interior. The car takes its driver's area here, and so do we when we ride in it.
        if (CVehicle* v = rp.mode == RemotePlayer::Mode::Driver && ped->InVehicle() ? ped->Vehicle() : nullptr;
            v && v->Driver() == ped && v->AreaCode() != rp.state.area && !Ref<uint8_t>(0xB5F851)) {  // not in a cutscene
            v->AreaCode() = ped->AreaCode() = rp.state.area;
            if (CPlayerPed* me = FindPlayerPed(0); me->InVehicle() && me->Vehicle() == v && me->AreaCode() != rp.state.area) {
                int h = GetPedRef(me);
                Cmd(0x04BB).I(rp.state.area).Run();          // SET_AREA_VISIBLE
                Cmd(0x0860).I(h).I(rp.state.area).Run();     // SET_CHAR_AREA_VISIBLE
                LightArea(rp.state.area, me->GetPosition());
            }
            LOGI("Player %d's car went into area %d: here too", rp.id, rp.state.area);
        }
        return;
    }
    if (st.flags & OnFootState::F_IN_TRAIN) {
        RideTrain(rp);
        return;
    }
    // thrown off its bike in its game (on foot without an exit message) while our player rides behind it: ours falls too.
    // Its game tells our fall as it throws our copy there (G_KNOCK_OFF, HandleKnockOff): that word gets 0.4 s to come
    // before our player gets off by itself, as with a game that sends none (one older than 28.11).
    if (CPlayerPed* me = FindPlayerPed(0); rv && rv->IsBike() && rv->Driver() == ped && me->InVehicle() &&
                                           me->Vehicle() == rv && NowMs() - rp.exitTaskMs > 1000) {
        if (!rp.offBikeMs) {
            rp.offBikeMs = NowMs();
        } else if (NowMs() - rp.offBikeMs > 400) {
            Cmd(0x0622).I(GetPedRef(me)).I(GetVehicleRef(rv)).Run();  // TASK_LEAVE_CAR_IMMEDIATELY
            rp.exitTaskMs = NowMs();
            rp.offBikeMs = 0;
            LOGI("Player %d fell off the bike in its game: ours gets off too", rp.id);
        }
    } else {
        rp.offBikeMs = 0;
    }
    // on foot but still sitting in a vehicle here: the exit animation gets a few seconds, then warp out. Not right after
    // its enter task either: the copy sat down before its owner's states said so and was warped out again.
    if (ped->InVehicle()) {
        if (NowMs() - rp.exitTaskMs > kEnterGraceMs && NowMs() - rp.enterTaskMs > kEnterGraceMs) {
            Cmd(0x0362).I(rp.pedHandle).F(st.pos.x).F(st.pos.y).F(st.pos.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
            rp.exitTaskMs = NowMs();
        }
        return;
    }

    if (Ref<uint8_t>(0xB5F851)) return;  // CCutsceneMgr::ms_running: Missions places the ped in the scene

    // position: predict, then correct smoothly (teleport on large errors)
    float age = std::min(0.25f, (float)(NowMs() - rp.stateRecvMs) / 1000.0f);
    CVector side = DanceSide(st);
    CVector target = st.pos + st.vel * age + side;
    CVector cur = ped->GetPosition();
    CVector err = target - cur;
    float dist2d = err.Length2D();
    // Where this game has no ground under it (one of you indoors: the other's map is unloaded; or far away), its
    // physics would drop it through the map, and the pull would hold it there, under the teleport distance.
    CPlayerPed* me = FindPlayerPed(0);
    bool found = false;
    float ground = Call<0x5696C0, float>(target.x, target.y, target.z + 1.0f, &found, (CEntity**)nullptr);  // FindGroundZFor3DCoord
    bool groundless = st.area != PlayerArea(me) || !found || (target - me->GetPosition()).Length2D() > 150.0f;
    bool sunk = found && cur.z < ground + 0.3f && target.z > ground + 0.5f;  // a standing ped is ~1 m above its ground
    // A climb puts the copy on its wall's handholds by itself, a moment before or after its owner: pulled to its owner's
    // last spot meanwhile, it was dragged back over the edge it had just climbed and fell (FALL_glide) onto the top
    void* intel = ped->Intelligence();
    if (intel && CallMethod<0x681740, void*>(game::TaskManagerOf(intel), 254)) rp.climbMs = NowMs();  // TASK_SIMPLE_CLIMB
    bool climbing = NowMs() - rp.climbMs < 500 && dist2d < 2.0f && std::fabs(err.z) < 2.5f;
    if (!ped->AttachedTo()) rp.aboardTask = -2;
    if (CPhysical* on = ped->AttachedTo()) {
        // on a vehicle (a gunner, a rider with no seat): its attachment places it on our copy of that vehicle, which runs a
        // little off the owner's, and a pull or a jump to the owner's spot shook it on a fast plane.
        // 14.11: standing aboard a fast boat or on waves, shooting, the copy was seen under the boat and behind it till its
        // player's next sit or stand. The water is kept off it (HookPedBuoyancy); in case it is something else, what the
        // copy does then goes to the log: its leading task as it changes, and its distance from its place on the vehicle.
        int task = ActivePrimaryTaskType(ped);
        if (task != rp.aboardTask) {
            if (rp.aboardTask != -2) LOGI("Player %d's copy aboard: its task %d -> %d", rp.id, rp.aboardTask, task);
            rp.aboardTask = task;
        }
        if (CMatrix* m = on->Matrix(); m && NowMs() - rp.aboardOffMs > 3000) {
            const CVector& o = Field<CVector>(ped, GAME_FIELD_OFFSET("CPed", "m_vecAttachOffset", 0x76C));  // CPed::m_vecTurretOffset
            CVector place = m->pos + m->right * o.x + m->forward * o.y + m->up * o.z;
            if (float off = (ped->GetPosition() - place).Length(); off > 1.0f) {
                rp.aboardOffMs = NowMs();
                LOGW("Player %d's copy aboard is %.1f m off its place (task %d, in water %d)", rp.id, off, task,
                     (ped->PhysicalFlags() & CPhysical::PF_TOUCHING_WATER) != 0);
            }
        }
    } else if (climbing) {
        // left to its own climb and the half second after it
    } else if (dist2d > kTeleportDist || std::fabs(err.z) > kTeleportDist || sunk) {
        CVector p = st.pos + side;
        Cmd(0x00A1).I(rp.pedHandle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        ped->MoveSpeed() = st.vel * (1.0f / 50.0f);
    } else if (groundless) {
        SetEntityPosition(ped, target);
        ped->MoveSpeed() = CVector{};
    } else if (dist2d > 0.05f || std::fabs(err.z) > 1.0f) {
        float k = std::min(1.0f, TimeStep() * 0.25f);  // ~ 12 per second at 50 steps
        CVector corr{err.x * k, err.y * k, std::fabs(err.z) > 1.0f ? err.z * k : 0.0f};
        SetEntityPosition(ped, cur + corr);
        if (err.z > 1.0f && ped->MoveSpeed().z < 0.0f) ped->MoveSpeed().z = 0.0f;  // below its place: no falling on
    }
    // standing still: keep the facing in sync (movement sets it while active). Aiming, the owner's game turns its player
    // with its camera, and that camera exists only there: here the player kept facing where it began to aim and only
    // its gun went up and down. It faces as its owner, quickly.
    bool moving = std::abs(st.pad.lx) > 10 || std::abs(st.pad.ly) > 10;
    bool aiming = (st.pad.buttons & PadState::B_RS1) != 0;
    if (aiming || !moving) {
        float r = LerpAngle(ped->CurrentRotation(), st.rotation, aiming ? 0.6f : 0.2f);
        ped->CurrentRotation() = ped->AimingRotation() = r;
    }
}

// Trains are not networked (Trains.cpp shows the host's in the other games): the player riding one sits in the cab of
// the train here nearest to its place.
void Players::RideTrain(RemotePlayer& rp) {
    CVehicle* train = Call<0x6F7090, CVehicle*>(rp.state.pos, true);  // CTrain::FindNearestTrain(position, an engine)
    CPlayerPed* ped = rp.ped;
    if (!train || (train->GetPosition() - rp.state.pos).Length() > 25.0f || (ped->InVehicle() && ped->Vehicle() == train) ||
        NowMs() - rp.enterTaskMs < (EnteringCar(ped) ? kEnterGraceMs : 1500))  // its own walk to the cab (Trains' TRAIN_ENTER)
        return;
    rp.enterTaskMs = NowMs();
    CVector p = ped->GetPosition();
    if (ped->InVehicle()) {
        Cmd(0x0362).I(rp.pedHandle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        return;
    }
    if (CPed* d = train->Driver(); d && d->IsPlayer()) return;          // taken here
    else if (d) Cmd(0x009B).I(GetPedRef(d)).Run();                       // DELETE_CHAR: the copy's own driver
    Field<uint8_t>(train, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bHasBeenOwnedByPlayer", 0x02)) |= 2;  // bHasBeenOwnedByPlayer: a player warped in reports a car theft (0x64BBBA) on ours
    Cmd(0x036A).I(rp.pedHandle).I(GetVehicleRef(train)).Run();          // WARP_CHAR_INTO_CAR
}

void Players::ApplyVehicleSeat(RemotePlayer& rp) {
    NetVehicle* nv = Vehicles::Instance().Find(rp.vehNetId);
    if (!nv || !Vehicles::Alive(*nv)) return;  // the vehicle announcement has not arrived yet
    CPlayerPed* ped = rp.ped;
    int seat = PassengerSeatOf(nv->veh, ped);
    bool seated = ped->InVehicle() && ped->Vehicle() == nv->veh && seat == rp.seat;
    if (seated) return;
    // getting out: its owner's states say "in the car" until it stands outside, and the copy, out first, was put back at
    // the wheel, then pulled out again
    if (NowMs() - rp.exitTaskMs < kEnterGraceMs) return;
    // give the enter animation time; otherwise put the player in place directly. Not once its car has gone on: its owner
    // sat down and drove off (a bike in a second), and the copy ran after it for those seconds before the warp
    // (27.10)
    if (NowMs() - rp.enterTaskMs < kEnterGraceMs && EnteringCar(ped)) {
        if (!CarGoneOn(nv->veh, ped)) return;
        Cmd(0x0792).I(rp.pedHandle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: its walk to the door ends here
    }
    if (ped->InVehicle()) {
        CVector p = ped->GetPosition();
        Cmd(0x0362).I(rp.pedHandle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    }
    // a player warped in as the driver of a car no player owned yet reports a car theft against FindPlayerPed, ours here
    // (CTaskSimpleCarSetPedInAsDriver, 0x64BBBA), and makes it a player's car: the local pad drove it until the next frame
    Field<uint8_t>(nv->veh, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bHasBeenOwnedByPlayer", 0x02)) |= 2;  // CVehicle::bHasBeenOwnedByPlayer
    if (rp.seat < 0) {
        CPed* d = nv->veh->Driver();
        if (d && d != ped && d->IsPlayer()) return;  // our player: two drivers, Vehicles' ownership sorts it out
        // an NPC that its game pulled out (the jack went through there), while the copy's own jack here never got that
        // far: it sat at the wheel of a car the other player drives, the copy stood outside for good
        if (d && d != ped) {
            CVector p = d->GetPosition();
            Cmd(0x0362).I(GetPedRef(d)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            LOGI("Player %d drives vehicle %04X in its game: the driver here gets out", rp.id, nv->netId);
        }
        Cmd(0x036A).I(rp.pedHandle).I(nv->handle).Run();  // WARP_CHAR_INTO_CAR
        if (nv->veh->Driver() == ped) nv->veh->SetStatus(3);  // STATUS_PHYSICS: its owner's state moves it
    } else {
        if (SeatOrAny(nv->veh, rp.seat) < 0 || nv->veh->Passengers()[rp.seat]) return;  // no such seat, or taken
        Cmd(0x0430).I(rp.pedHandle).I(nv->handle).I(rp.seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    }
    rp.enterTaskMs = NowMs() - kEnterGraceMs + 1500;  // retry no more often than every 1.5 s
}

// Our group (Denise in "Burning Desire", our recruits) gets into a car with us when we take its wheel: the game tells the
// followers so (CEventLeaderEnteredCarAsDriver), and nobody tells them anything when we sit beside the other player at
// the wheel of his car (27.10). They take its free seats then, and get out when we do. Only those that just follow us,
// a few seconds after we sat down: a mission that seats its people itself (Sweet's Girl) does it first.
void Players::GroupRides(CPlayerPed* me) {
    uint64_t now = NowMs();
    if (now - m_groupRideMs < 500) return;
    m_groupRideMs = now;
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    bool ride = v && v->Driver() && v->Driver() != me && FindByPed(v->Driver());
    int car = ride ? GetVehicleRef(v) : -1;
    if (m_rideCar >= 0 && car != m_rideCar) {  // we got out (or into another car): ours get out too
        if (CVehicle* was = GetVehicle(m_rideCar))
            for (int h : m_riders)
                if (CPed* p = GetPed(h); p && p->InVehicle() && p->Vehicle() == was) Cmd(0x05CD).I(h).I(m_rideCar).Run();  // TASK_LEAVE_CAR
        m_riders.clear();
    }
    if (car != m_rideCar) m_rideSinceMs = now;
    m_rideCar = car;
    void* pd = ride && now - m_rideSinceMs >= 3000 ? me->PlayerData() : nullptr;
    if (!pd || (Field<uint32_t>(pd, GAME_FIELD_OFFSET("CPlayerPedData", "m_GroupNeverFollow", 0x34)) & (1u << 10))) return;  // CPlayerPedData::m_bGroupNeverFollow
    uint32_t id = Field<uint32_t>(pd, GAME_FIELD_OFFSET("CPlayerPedData", "m_PlayerGroup", 0x38));                        // CPlayerPedData::m_nPlayerGroup
    const uintptr_t activeGroups = game::ResolveKey(0xC098E0);
    if (!activeGroups || id >= 8 || !Ref<uint8_t>(activeGroups + id)) return;             // CPedGroups::ms_activeGroups
    uintptr_t group = game::ResolveKey(0xC09920) + id * GAME_CLASS_SIZE("CPedGroup", 0x2D4);  // CPedGroups::ms_groups
    if (!Ref<uint8_t>(group + GAME_FIELD_OFFSET("CPedGroup", "m_followLeader", 0x04))) return;  // modern CPedGroup::m_followLeader
    bool taken[8] = {};
    const uintptr_t members = group + GAME_FIELD_OFFSET("CPedGroup", "m_membership", 0x08) + GAME_FIELD_OFFSET("CPedGroupMembership", "m_pMembers", 0x04);
    for (int i = 0; i < 7; ++i) {  // CPedGroupMembership::m_pMembers: its followers (the 8th is its leader)
        CPed* p = Ref<CPed*>(members + (uintptr_t)i * sizeof(void*));
        if (!p || !IsPedValid(p) || p->IsPlayer() || p->Health() <= 0.0f || p->InVehicle() || EnteringCar(p) ||
            (p->GetPosition() - v->GetPosition()).Length() > 25.0f || !p->Intelligence())
            continue;
        bool follows = false;  // TASK_COMPLEX_FOLLOW_LEADER_IN_FORMATION, _ANY_MEANS, TASK_COMPLEX_GANG_FOLLOWER
        for (int type : {913, 923, 1207})
            follows = follows || CallMethod<0x681740, void*>(game::TaskManagerOf(p->Intelligence()), type);  // FindActiveTaskByType
        if (!follows) continue;
        int seat = -1;
        for (int s = 0; s < v->MaxPassengers() && s < 8 && seat < 0; ++s)
            if (!taken[s] && !v->Passengers()[s] && !Peds::Instance().SeatClaimed(v, s)) seat = s;
        if (seat < 0) return;  // no seat left
        taken[seat] = true;
        int h = GetPedRef(p);
        Cmd(0x05CA).I(h).I(car).I(20000).I(seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
        if (std::find(m_riders.begin(), m_riders.end(), h) == m_riders.end()) m_riders.push_back(h);
        LOGI("Our follower %d gets in with us (seat %d): the other player drives", h, seat);
    }
}

// A passenger changes its gun leaning out of the window (27.10): in a car the game lets nobody change weapons
// (m_bInVehicleDontAllowWeaponChange), and a friend riding with a bat or the wrong rifle got out, changed and got in
// again. The wheel up (or a pad's d-pad up) goes to the previous gun, as on foot, down to the next; round the guns that
// shoot from a window (instant-hit) with rounds. The one chosen stays in hand after getting out.
void Players::PassengerWeaponWheel(CPlayerPed* me) {
    CPad* pad = GetPad(0);
    if (!PassengerAiming() || pad->DisablePlayerControls || pad->bDisablePlayerCycleWeapon) return;
    bool prev = pad->NewState.DPadUp && !pad->OldState.DPadUp, next = pad->NewState.DPadDown && !pad->OldState.DPadDown;
    if (prev == next) return;
    int cur = Field<int8_t>(me, GAME_FIELD_OFFSET("CPed", "m_nCurrentWeapon", 0x718));  // CPed::m_nActiveWeaponSlot
    for (int i = 1; i < 13; ++i) {
        const CWeapon& w = me->Weapons()[((cur + (next ? i : -i)) % 13 + 13) % 13];
        if (!DriveByGun(w.type, true) || w.ammoTotal <= 0) continue;  // rounds left
        CallMethod<0x5E6280>(me, (int)w.type);  // CPed::SetCurrentWeapon: its model in hand, the old one away
        Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "m_eStoredWeapon", 0x70C)) = 55;         // CPed::m_nSavedWeapon: none, the chosen gun stays after getting out
        LOGI("Passenger's gun: %d", (int)w.type);
        return;
    }
}

// The free passenger seat whose door is nearest (-1: none). G and the enter key at the other player's car took the
// first free one, the front right, wherever the player stood: CJ walked round the car past a free rear door (03.11, the
// user). A seat with no door of its own (a bus's, a van's fourth) comes last, as before.
static int NearestFreeSeat(CVehicle* v, const CVector& from) {
    int best = -1;
    float bestDist = 0.0f;
    for (int s = 0; s < v->MaxPassengers() && s < 8; ++s) {
        if (v->Passengers()[s] || Peds::Instance().SeatClaimed(v, s)) continue;
        float d = 1e6f;
        if (int door = Call<0x64F190, int>(v, s); door >= 0) {  // CCarEnterExit::ComputeTargetDoorToEnterAsPassenger
            CVector at;
            Call<0x64E740, CVector*>(&at, v, door);  // CCarEnterExit::GetPositionToOpenCarDoor
            d = (at - from).Length();
        }
        if (best < 0 || d < bestDist) best = s, bestDist = d;
    }
    return best;
}

// A swimmer gets into the Skimmer, the Vortex, the Sea Sparrow or the Leviathan only from right at its door: in water the
// entry's walk to the door is a 1 ms pause that counts only within 0.5 m of it (CTaskComplexGoToCarDoorAndStandStill).
// The game's own enter key first has the swim carry the player there (CPlayerInfo::Process, 0x56F8D0: the swim's target
// point and 5 s for it) and queues the entry behind the swim. G gave the entry alone, from up to 10 m, and in water it
// ended at once, with a pilot or without one (#181). The same as the enter key here, for a front seat: in water the
// entry takes only the front doors (CTaskComplexEnterCar::CreateFirstSubTask).
static bool SwimToSeat(CPlayerPed* me, CVehicle* v, int seat) {
    if (!(me->PhysicalFlags() & 0x100) || (me->PedFlags() & 1)) return false;  // bSubmergedInWater, bIsStanding
    int model = v->ModelIndex();
    if (model != 460 && model != 539 && model != 447 && model != 417) return false;
    int door = Call<0x64F190, int>(v, seat);  // CCarEnterExit::ComputeTargetDoorToEnterAsPassenger
    void* mind = me->Intelligence();
    void* swim = mind ? CallMethod<0x601070, void*>(mind) : nullptr;  // CPedIntelligence::GetTaskSwim
    if (!swim || (door != 8 && door != 10)) return false;              // CAR_DOOR_RF, CAR_DOOR_LF
    void* task = Call<0x61A5A0, void*>(GAME_CLASS_SIZE("CTaskComplexEnterCarAsPassenger", 0x50));  // CTask::operator new
    if (!task) return false;
    CallMethod<0x640340>(task, v, door, false);  // CTaskComplexEnterCarAsPassenger: its door as the seat, as the script's
    CVector at;
    Call<0x64E740, CVector*>(&at, v, door);  // CCarEnterExit::GetPositionToOpenCarDoor
    Field<CVector>(swim, GAME_FIELD_OFFSET("CTaskSimpleSwim", "m_vecTargetPos", 0x14)) = at;          // CTaskSimpleSwim::m_vecPos
    Field<uint32_t>(swim, GAME_FIELD_OFFSET("CTaskSimpleSwim", "m_nSwimTimer", 0x58)) = 5000;       // CTaskSimpleSwim::m_nTimeStep
    CallMethod<0x681AF0>(game::TaskManagerOf(mind), task, 3, false);  // CTaskManager::SetTask, TASK_PRIMARY_PRIMARY
    LOGI("G in water: swimming to door %d of model %d for seat %d", door, model, seat);
    return true;
}

bool Players::TryEnterAsPassenger() {
    if (!core::IsPlayerReady()) return true;
    CPlayerPed* me = FindPlayerPed(0);
    // aiming at someone, G is the gang's key (recruiting a Grove member): CJ went for the parked car beside him instead
    if (me->InVehicle() || EnteringCar(me) || GetPad(0)->NewState.RightShoulder1 || me->TargetedObject()) return true;
    if (onStandingOn && onStandingOn()) return true;
    CPoolHeader* pool = VehiclePool();
    if (!pool) return true;
    CVector mp = me->GetPosition();
    CVehicle* best = nullptr;
    int bestSeat = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        float d = (v->GetPosition() - mp).Length();
        if (d > 10.0f || v->Status() == 5 /* wrecked */ || v->IsTrain()) continue;  // a train's copy is locked (Trains)
        int freeSeat = NearestFreeSeat(v, mp);
        if (freeSeat < 0) continue;
        bool partnerDrives = v->Driver() && FindByPed(v->Driver());
        float score = d - (partnerDrives ? 100.0f : 0.0f);
        if (score < bestScore) {
            bestScore = score;
            best = v;
            bestSeat = freeSeat;
        }
    }
    if (!best) return onNoSeat && onNoSeat(nullptr);
    if (SwimToSeat(me, best, bestSeat)) return true;
    Cmd(0x05CA).I(GetPedRef(me)).I(GetVehicleRef(best)).I(10000).I(bestSeat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
    return true;
}

// A gamepad has no G key: the enter button held half a second takes a passenger seat (a press alone still goes for the
// wheel, as in the game, and that walk to the driver's door gives way).
void Players::HoldForPassengerSeat() {
    CPlayerPed* me = FindPlayerPed(0);
    const CPad* pad = GetPad(0);
    if (!pad->NewState.ButtonTriangle || me->InVehicle() || pad->DisablePlayerControls) {
        m_enterHeldSince = 0, m_enterHeldUsed = false;
        return;
    }
    uint64_t now = NowMs();
    if (!m_enterHeldSince) m_enterHeldSince = now;
    if (m_enterHeldUsed || now - m_enterHeldSince < 500) return;
    m_enterHeldUsed = true;
    if (ActivePrimaryTaskType(me) == TASK_ENTER_CAR_AS_DRIVER) Cmd(0x0792).I(GetPedRef(me)).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
    TryEnterAsPassenger();
}

void Players::DetectCarTasks() {
    CPlayerPed* me = FindPlayerPed(0);
    // the enter or leave task anywhere in what it does: a script's sequence holds it under the sequence (the walk to the
    // van and in at the start of "Home Invasion"), and the other game's copy got in without the door's animation
    void* intel = me->Intelligence();
    auto find = [intel](int t) { return intel ? CallMethod<0x681740, void*>(game::TaskManagerOf(intel), t) : nullptr; };  // FindActiveTaskByType
    void* task = nullptr;
    int type = -1;
    for (int t : {TASK_ENTER_CAR_AS_DRIVER, TASK_ENTER_CAR_AS_PASSENGER, TASK_ENTER_CAR_AS_PASSENGER_TIMED})
        if (!task && (task = find(t))) type = t;
    if (!task && find(TASK_LEAVE_CAR)) type = TASK_LEAVE_CAR;
    bool passenger = type == TASK_ENTER_CAR_AS_PASSENGER || type == TASK_ENTER_CAR_AS_PASSENGER_TIMED;
    if ((type == TASK_ENTER_CAR_AS_DRIVER || passenger) && task) {
        auto* target = Field<CVehicle*>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_pTargetVehicle", 0x0C));  // CTaskComplexEnterCar::m_Car, ...AsPassengerTimed::m_TargetCar
        // The other player drives it: the enter key goes for a passenger seat at once, as G does. The driver's way
        // (held half a second for a seat) had been told to the other game already, and its copy dragged it out (#29).
        if (type == TASK_ENTER_CAR_AS_DRIVER && target && IsVehicleValid(target) && target->Driver() &&
            FindByPed(target->Driver()) && !Net().FriendlyFire()) {
            Cmd(0x0792).I(GetPedRef(me)).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
            if (int s = NearestFreeSeat(target, me->GetPosition()); s >= 0) {
                Cmd(0x05CA).I(GetPedRef(me)).I(GetVehicleRef(target)).I(10000).I(s).Run();  // TASK_ENTER_CAR_AS_PASSENGER
                LOGI("The other player drives this car: a passenger seat (%d) instead", s);
            }
            return;
        }
        // With friendly fire the enter key drags the other player out, but a gamepad's enter button held half a second
        // takes a passenger seat (HoldForPassengerSeat): the press was told at once, so the hold threw the driver out in
        // his own game and seated ours beside the empty wheel (12.12). Told once the button is up.
        if (type == TASK_ENTER_CAR_AS_DRIVER && target && IsVehicleValid(target) && target->Driver() &&
            FindByPed(target->Driver()) && GetPad(0)->NewState.ButtonTriangle && !GetPad(0)->DisablePlayerControls)
            return;
        if (target && target != m_enterReported && IsVehicleValid(target)) {
            m_enterReported = target;
            // what decides the SMG in hand once in (CPed::RemoveWeaponWhenEnteringVehicle, 0x5E6370): the saved weapon
            // empty (55), drive-bys allowed, rounds in the SMG slot (#42: sometimes it is not given)
            LOGD("Entering a car: saved weapon %d, drive-by %d, SMG slot %d with %d, in hand %d", Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "m_eStoredWeapon", 0x70C)),
                 Field<uint8_t>(PlayerInfo(0), GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153)), me->Weapons()[4].type, me->Weapons()[4].ammoTotal, me->ActiveWeapon().type);
            if (NetVehicle* nv = Vehicles::Instance().EnsureNetworked(target)) {
                int seat = -1;
                if (type == TASK_ENTER_CAR_AS_PASSENGER_TIMED)  // the door the command chose for its seat (0: any)
                    seat = SeatOfTargetDoor(Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetDoor", 0x14)));
                else if (passenger)  // m_TargetDoor once at the door, else m_TargetSeat (a door too)
                    seat = SeatOfTargetDoor(Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetDoor", 0x14)) ? Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetDoor", 0x14)) : Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetSeat", 0x1C)));
                Writer w(proto::G_PLAYER_ENTER_CAR);
                w.U16(nv->netId);
                w.I8((int8_t)seat);
                Net().Send(proto::CH_RELIABLE, w);
            }
        }
    } else if (!me->InVehicle()) {
        m_enterReported = nullptr;
    }
    if (type == TASK_LEAVE_CAR && me->InVehicle()) {
        if (!m_exitReported) {
            m_exitReported = true;
            if (NetVehicle* nv = Vehicles::Instance().Find(me->Vehicle())) {
                Writer w(proto::G_PLAYER_EXIT_CAR);
                w.U16(nv->netId);
                Net().Send(proto::CH_RELIABLE, w);
            }
        }
    } else if (!me->InVehicle()) {
        m_exitReported = false;
    }
}

void Players::SendVehicleState(CVehicle* v) {
    CPlayerPed* me = FindPlayerPed(0);
    NetVehicle* nv = Vehicles::Instance().EnsureNetworked(v);
    if (!nv) return;
    OnFootState common;
    FillCommon(common, me);
    uint64_t now = NowMs();
    // a button goes at once; a stick that moves (a gamepad's never rests) sent every frame: 33 ms at most, as SA-MP's rates
    bool padChanged = common.pad.buttons != m_lastSentPad.buttons || (!(common.pad == m_lastSentPad) && now - m_lastSend >= 33);
    bool driver = v->Driver() == me;
    // ours from the first frame at its wheel: past the limit below, the copy's next update put its owner's parked state
    // back on it (the engine off), and the car did not go till got into again (issue #43)
    if (driver) Vehicles::Instance().TakeOwnership(*nv);
    // A car that brakes by itself (27.10: "let go of the gas and it brakes"): what holds it, for the next report.
    // The game brakes a player's car for its script brakes or its controls taken (0x6ADDCC), pulls its handbrake when its
    // driver gets out or is dragged out, and brakes a car rolling backwards while the gas is held (0x6ADBF6): that one
    // filled the 28.10 logs with false alarms, as a helicopter did (it always brakes, 0x6C4D84). The pad is read through
    // the game's own calls (GInput's IV controls brake on LT); cars only.
    if (CPad* pad = GetPad(0); driver && v->VehicleSubClass() <= VEHICLE_TYPE_QUAD && v->Matrix() &&
                               now - m_selfBrakeLogMs > 10000 && v->MoveSpeed().Length() * 50.0f > 5.0f &&
                               ((v->BrakePedal() > 0.5f && !CallMethod<0x540080, int16_t>(pad) &&  // CPad::GetBrake
                                 !(CallMethod<0x5403F0, int16_t>(pad) &&                          // CPad::GetAccelerate
                                   v->MoveSpeed().Dot(v->Matrix()->forward) < 0.0f)) ||
                                ((v->VehicleFlagsLo() & 0x20u) && !CallMethod<0x540040, int16_t>(pad)))) {  // CPad::GetHandBrake
        m_selfBrakeLogMs = now;
        LOGI("Our car brakes with no brake pressed: brake %.2f, handbrake %d, gas %.2f, controls off %04X, script brakes %d, "
             "status %d, %.0f m/s",
             v->BrakePedal(), (v->VehicleFlagsLo() & 0x20u) != 0, v->GasPedal(), pad->DisablePlayerControls, pad->bApplyBrakes,
             v->Status(), v->MoveSpeed().Length() * 50.0f);
    }
    uint64_t interval = driver ? 33 : 100;
    if (!padChanged && now - m_lastSend < interval) return;
    m_lastSend = now;
    m_lastSentPad = common.pad;
    if (driver) {
        VehicleState vs = VehicleState::Capture(v);
        vs.time = (uint32_t)now;
        Writer w(proto::G_PLAYER_DRIVER);
        w.U16(nv->netId);
        vs.Write(w);
        WriteCommon(w, common);
        Net().Send(proto::CH_STATE, w);
    } else {
        int seat = PassengerSeatOf(v, me);
        Writer w(proto::G_PLAYER_PASSENGER);
        w.U16(nv->netId);
        w.I8((int8_t)std::max(seat, 0));
        w.U32((uint32_t)now);
        CVector p = v->GetPosition();
        w.Vec({p.x, p.y, p.z});
        WriteCommon(w, common);
        Net().Send(proto::CH_STATE, w);
    }
}

void Players::OnPreProcess() {
    if (!Net().Online() || !core::IsPlayerReady()) return;
    for (auto& [id, rp] : m_remote) {
        if ((rp.ped && !IsPedValid(rp.ped)) || (!rp.ped && rp.pedHandle >= 0)) {  // the engine deleted it
            LOGW("Remote player %d ped vanished, respawning", id);
            rp.ped = nullptr;
            rp.pedHandle = -1;
            rp.blip = 0;
        }
        // states older than 5 s mean the player is loading / in the menu; a cutscene here keeps its ped in the scene
        // (its game loads the same cutscene and can be silent that long)
        bool active = rp.hasState && (NowMs() - rp.stateRecvMs < 5000 || (rp.ped && Ref<uint8_t>(0xB5F851)));
        if (!active) {
            if (rp.ped) DestroyRemote(rp);
            continue;
        }
        if (!rp.ped) SpawnRemote(rp);
        if (rp.ped) ApplyState(rp);
        if (rp.ped) KeepApart(rp);
        if (rp.ped) KeepWalkSet(rp);
    }
}

// The copy walks with its owner's body (CPlayerPed::GetDefaultPlayerMotionGroup on its stats, applied while it is
// processed), but CClothes::RequestMotionGroupAnims keeps only this game's player's walk set in memory: a fat or a
// muscular partner walked like a plain CJ on the other screen. Its set is asked for too, once a second.
void Players::KeepWalkSet(RemotePlayer& rp) {
    if (rp.stats.size() != kStatsBlockSize || NowMs() - rp.walkSetMs < 1000) return;
    rp.walkSetMs = NowMs();
    constexpr size_t kFloats = 0xB79380 - kStatsBlock;  // CStats::StatTypesFloat
    float fat = *(const float*)&rp.stats[kFloats + 21 * 4], muscle = *(const float*)&rp.stats[kFloats + 23 * 4];  // STAT_FAT, STAT_MUSCLE
    const char* block = fat > 500.0f && fat > muscle ? "fat" : muscle > 500.0f ? "muscular" : nullptr;
    if (int i = block ? Call<0x4D3990, int>(block) : -1; i >= 0) RequestModel(IfpBase() + i, 2);  // CAnimManager::GetAnimationBlockIndex
}

// A script that puts this game's player on a spot (a changing room, a mission's) puts it inside the other player's
// ped when that one stands there: the two peds got stuck in each other and the player's next scripted task never
// started (the shop waits for it with the controls taken). Two players inside each other ignore each other's collision
// until they part (CPhysical::m_pEntityIgnoredCollision, the game clears it once they stop touching).
void Players::KeepApart(RemotePlayer& rp) {
    CPed* other = rp.ped;
    CPlayerPed* me = FindPlayerPed(0);
    CVector d = me ? other->GetPosition() - me->GetPosition() : CVector{};
    bool inside = me && !me->InVehicle() && !other->InVehicle() && d.x * d.x + d.y * d.y < 0.4f * 0.4f && std::fabs(d.z) < 1.5f;
    // Both on one scripted spot (the range's booth, a barber's chair, the bench press, a changing room, a casino seat):
    // each game puts its own player there, and the two bodies stood in each other. The other one is hidden after a
    // second of it, until they part (a cutscene shows the partner its own way, ScenePartner).
    rp.overlapMs = inside ? (rp.overlapMs ? rp.overlapMs : NowMs()) : 0;
    // or at the wheel of a car that is not here for our player's school or mod shop (Vehicles::SetApart)
    bool lesson = other->InVehicle() && Vehicles::Instance().Apart(other->Vehicle());
    bool hide = ((inside && NowMs() - rp.overlapMs > 1000) || rp.goneInDoor || lesson) && !Ref<uint8_t>(0xB5F851);  // CCutsceneMgr::ms_running
    if (hide != rp.hiddenOnSpot) {
        rp.hiddenOnSpot = hide;
        if (hide) other->Flags() &= ~0x80u;  // CEntity::m_bIsVisible
        else other->Flags() |= 0x80u;
        LOGI("Remote player %d %s", rp.id, !hide ? "shown again" : rp.goneInDoor ? "gone in through the door" : lesson ? "at its own lesson or mod shop" : "hidden on a shared spot");
    }
    // In a shop or a minigame (CTheScripts::bMiniGameInProgress) the script walks our player onto its spot: the other one
    // standing near it (on the marker at the same time) kept ours from it, and the shop waited, both stuck, until the
    // first one left its menu. They pass through each other there.
    float apart = Ref<uint8_t>(0xA444A8) ? 1.5f : 0.4f;
    bool touching = me && !me->InVehicle() && !other->InVehicle() && d.x * d.x + d.y * d.y < apart * apart && std::fabs(d.z) < 1.5f;
    if (!touching) return;
    Field<CEntity*>(me, GAME_FIELD_OFFSET("CPhysical", "m_pNOCollisionVehicle", 0x128)) = other;
    Field<CEntity*>(other, GAME_FIELD_OFFSET("CPhysical", "m_pNOCollisionVehicle", 0x128)) = me;
}

// A call's phone goes away only as phone_out passes 1.57 s of its 2 (CTaskComplexUseMobilePhone): cut before that (a
// fight, a button), the phone stayed in the hand with no call, the gun not given back, in this game and on the copy
// (28.10). Put away as the task does; only that task puts model 330 in a hand.
void Players::PutAwayStuckPhone(CPlayerPed* me) {
    if (Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "WeaponModelInHand", 0x740)) != kCellphone || Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "m_eStoredWeapon", 0x70C)) == 55 || !me->Intelligence() ||  // m_nSavedWeapon
        CallMethod<0x681740, void*>(game::TaskManagerOf(me->Intelligence()), 1600))  // FindActiveTaskByType: the phone task
        return;
#ifdef _WIN64
    {  // sa_modern's RemovePhoneModel has no this uses; pass it the ped as the method does
        using RemovePhoneFn = void(__fastcall*)(void*, CPed*);
        static const RemovePhoneFn removePhone = reinterpret_cast<RemovePhoneFn>(
            game::binding::Symbol("?RemovePhoneModel@CTaskComplexUseMobilePhone@@QEAAXPEAVCPed@@@Z"));
        if (removePhone) removePhone(nullptr, (CPed*)me);
    }
#else
    CallStd<0x6348F0>((CPed*)me);  // CPed__removeCellphone: the model off, the saved gun back
#endif
    LOGI("The phone stayed in hand after a call: put away");
}

// a person of this game on its way into that seat of v (a mission's TASK_ENTER_CAR_AS_PASSENGER with its seat)
bool OwnPersonWants(CVehicle* v, int seat, CPed* me) {
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        if (p == me || p->IsPlayer() || !p->Intelligence()) continue;
        void* t = CallMethod<0x681740, void*>(game::TaskManagerOf(p->Intelligence()), TASK_ENTER_CAR_AS_PASSENGER);  // FindActiveTaskByType
        if (!t || Field<CVehicle*>(t, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_pTargetVehicle", 0x0C)) != v) continue;  // CTaskComplexEnterCar::m_Car
        int door = Field<int32_t>(t, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetDoor", 0x14)) ? Field<int32_t>(t, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetDoor", 0x14)) : Field<int32_t>(t, GAME_FIELD_OFFSET("CTaskComplexEnterCar", "m_iTargetSeat", 0x1C));  // m_TargetDoor, m_TargetSeat
        if (door && SeatOfTargetDoor(door) == seat) return true;
    }
    return false;
}

// A mission seats its people in the car of its CJ, and a player riding there beside the other one sat in one of those
// seats: "Sweet's Girl" puts the girl in seat 0 and Sweet in seat 1, "Drive-Thru" its three in 0, 1 and 2. The person
// could not get in, the mission waited (28.10: "нпс не садились, а выходили"). We move to a seat nobody claims, a person
// of the other game's mission (its copy) or of our own, or get out.
// Two players who took one seat at once, each in its own game, saw each other stand outside the car (the host's mission
// seats all its partners in the same moment, 10.11 audit): the one who goes later in PartnerRank's order moves over.
void Players::YieldClaimedSeat(CPlayerPed* me) {
    uint64_t now = NowMs();
    if (now - m_yieldMs < 500) return;
    m_yieldMs = now;
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    int mine = v && v->Driver() != me ? PassengerSeatOf(v, me) : -2;
    if (mine < 0) return;
    bool withPlayer = v->Driver() && FindByPed(v->Driver());  // the people's claims count while another player drives
    auto person = [&](int s) { return withPlayer && (Peds::Instance().SeatClaimed(v, s) || OwnPersonWants(v, s, me)); };
    bool player = PlayerInSeat(v, mine, true);
    if (!player && !person(mine)) return;
    int seat = -1;
    for (int s = std::min<int>(v->MaxPassengers(), 8) - 1; s >= 0 && seat < 0; --s)
        if (!v->Passengers()[s] && !person(s) && !PlayerInSeat(v, s)) seat = s;
    CVector p = me->GetPosition();
    Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (seat >= 0) Cmd(0x0430).I(GetPedRef(me)).I(GetVehicleRef(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Our seat %d is %s: %s", mine, player ? "another player's as well" : "the seat of the other game's person",
         seat >= 0 ? "moved over" : "out of the car");
}

// Our mission drives our player's car by script (TASK_CAR_DRIVE_TO_COORD, task 710) while he rides beside another player.
// The task sets the car's autopilot, but here the car is the driver's game's and goes by its states, so the task never
// ends: in "555 We Tip" (SCRASH3) the car stood at the garage and the mission waited with the controls off (14.11). Nine
// more missions drive CJ so (MUSIC1, GARAG1, STEAL1, STEAL2, STEAL5, CASINO1, CASINO5, DOC2, INTRO1). Our player takes
// the wheel, as the mission has it: the driver's game moves its player over (G_TAKE_WHEEL), then ours sits at the wheel
// with the script's task going on. The seat is set as the game's own warp sets it (CTaskSimpleCarSetPedInAsDriver), with
// no flush: its sitting task goes to the default slot, the script's task stays in the primary one.
constexpr int TASK_CAR_DRIVE_TO_POINT = 710;
void Players::TakeWheelForScript(CPlayerPed* me) {
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    void* task = v && v->Driver() != me && me->Intelligence()
                     ? CallMethod<0x681740, void*>(game::TaskManagerOf(me->Intelligence()), TASK_CAR_DRIVE_TO_POINT)  // FindActiveTaskByType
                     : nullptr;
    NetVehicle* nv = task && Field<CVehicle*>(task, GAME_FIELD_OFFSET("CTaskComplexCarDrive", "m_pVehicle", 0x0C)) == v ? Vehicles::Instance().Find(v) : nullptr;  // CTaskComplexCarDrive::m_Veh
    if (!nv) {
        m_wheelAskMs = 0;
        return;
    }
    if (CPed* driver = v->Driver()) {
        const RemotePlayer* rp = FindByPed(driver);
        if (!rp || NowMs() - m_wheelAskMs < 1000) return;  // a person of a mission drives: not ours to take
        if (!m_wheelAskMs) LOGI("Our mission drives our player, player %d at the wheel of %04X: asked for it", rp->id, nv->netId);
        m_wheelAskMs = NowMs();
        Writer w(proto::G_TAKE_WHEEL);
        w.U16(nv->netId);
        w.U8(rp->id);
        Net().Send(proto::CH_RELIABLE, w);
        return;
    }
    // the seat empty here, and no player's states say it sits there (its copy may not be at the wheel here yet)
    for (const auto& [id, rp] : m_remote)
        if (rp.hasState && NowMs() - rp.stateRecvMs < 1500 && rp.mode == RemotePlayer::Mode::Driver && rp.vehNetId == nv->netId)
            return;
    Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bHasBeenOwnedByPlayer", 0x02)) |= 2;  // CVehicle::bHasBeenOwnedByPlayer: else the seat reports a car theft on us (0x64BBBA)
    CallMethod<0x6D1610>(v, (CPed*)me);  // CVehicle::RemovePassenger
    alignas(8) uint8_t set[128];  // CTaskSimpleCarSetPedInAsDriver: 0x1C bytes on 32-bit, 0x38 on x86-64
    const int setSize = GAME_CLASS_SIZE("CTaskSimpleCarSetPedInAsDriver", 0x1C);
    memset(set, 0, setSize);
    CallMethod<0x6470E0>((void*)set, v, (void*)nullptr);  // CTaskSimpleCarSetPedInAsDriver
    Field<uint8_t>(set, GAME_FIELD_OFFSET("CTaskSimpleCarSetPedInAsDriver", "m_bWarpingInToCar", 0x18)) = 1;  // m_bWarpingInToCar
    CallMethod<0x64B950, bool>((void*)set, (CPed*)me);   // ProcessPed
    CallVirtual<0, void>((void*)set, 0u);                // its destructor, not freed (its reference to the car goes)
    m_wheelAskMs = 0;
    LOGI("Our mission drives our player: at the wheel of %04X now", nv->netId);
}

// The other player's mission drives its player in the car we drive (TakeWheelForScript): ours moves over to a free seat,
// or out at the driver's door when there is none.
void Players::HandleTakeWheel(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    uint8_t to = r.U8();
    if (!r.Ok() || to != Net().MyId() || from == Net().MyId()) return;
    CPlayerPed* me = FindPlayerPed(0);
    NetVehicle* nv = Vehicles::Instance().Find(netId);
    const RemotePlayer* rp = Get(from);
    if (!me || !nv || !Vehicles::Alive(*nv) || nv->veh->Driver() != me || !rp || !rp->hasState ||
        rp->mode != RemotePlayer::Mode::Passenger || rp->vehNetId != netId)
        return;
    CVehicle* v = nv->veh;
    int seat = -1;
    for (int s = 0; s < std::min<int>(v->MaxPassengers(), 8) && seat < 0; ++s)
        if (!v->Passengers()[s] && !PlayerInSeat(v, s)) seat = s;
    CVector p = me->GetPosition();
    if (seat < 0 && v->Matrix()) p = p - v->Matrix()->right * 2.0f;
    Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + (seat >= 0 ? 1.0f : 0.0f)).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (seat >= 0) Cmd(0x0430).I(GetPedRef(me)).I(nv->handle).I(seat).Run();             // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Player %d's mission drives it in our car %04X: %s", from, netId, seat >= 0 ? "moved over" : "out, no free seat");
}

void Players::SendLocalState() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    OnFootState st;
    st.time = (uint32_t)NowMs();
    st.pos = me->GetPosition();
    st.vel = me->MoveSpeed() * 50.0f;
    st.rotation = me->CurrentRotation();
    st.aimRotation = me->AimingRotation();
    st.health = HealthByte(me);
    st.armour = ClampByte(me->Armour());
    CWeapon& w = me->ActiveWeapon();
    st.weapon = w.type >= 0 && w.type <= 255 ? (uint8_t)w.type : 0;  // a limit adjuster's type past a byte: the fists
    st.ammo = (uint16_t)std::clamp(w.ammoTotal, 0, 65535);
    st.flags = (me->IsDucking() ? OnFootState::F_DUCKING : 0) | (me->IsInTheAir() ? OnFootState::F_IN_AIR : 0) |
               (HasJetpack(me) ? OnFootState::F_JETPACK : 0) |
               (me->Health() <= 0.0f ? OnFootState::F_DEAD : 0) |
               (me->InVehicle() && me->Vehicle() && me->Vehicle()->IsTrain() ? OnFootState::F_IN_TRAIN : 0) |
               (Field<int32_t>(me, GAME_FIELD_OFFSET("CPed", "WeaponModelInHand", 0x740)) == kCellphone ? OnFootState::F_PHONE : 0) |  // CPed::m_nWeaponModelId
               (TaskWalks(me) ? OnFootState::F_TASK_WALK : 0) |
               // CPedIntelligence::GetTaskSwim: the others put theirs by us at the surface (UpToSurface)
               (me->Intelligence() && CallMethod<0x601070, void*>(me->Intelligence()) ? OnFootState::F_SWIMMING : 0);
    st.flags2 = Ref<int32_t>(0x96A7CC) != 0 ? OnFootState::F2_DOOR : 0;  // CEntryExitManager::ms_exitEnterState
    st.area = PlayerArea(me);
    st.moveState = (uint8_t)me->MoveState();
    st.wanted = WantedLevel(me);
    CPad* pad = GetPad(0);
    if (pad->DisablePlayerControls == 0 && !game::MenuActive()) st.pad = OwnPad(me);
    CameraState& c = st.cam;
    c.mode = cam::Mode();
    c.weaponMode = cam::WeaponMode();
    c.fov = cam::Fov();
    c.front = cam::Front();
    c.sourceOffset = cam::Source() - st.pos;
    c.up = cam::Up();
    c.orientation = cam::Orientation();
    c.alpha = cam::Alpha();
    c.beta = cam::Beta();
    c.lookPitch = me->PlayerData() ? me->LookPitch() : 0.0f;
    c.useMouse3rd = cam::UseMouse3rdPerson() != 0;
    const auto* look = (const uint8_t*)(cam::Active() + GAME_FIELD_OFFSET("CCam", "LookingLeft", 0x08));  // CCam::m_bLookingLeft, m_bLookingRight
    c.lookLeft = look[0] != 0, c.lookRight = look[1] != 0;
    c.driveByOff = !Field<uint8_t>(PlayerInfo(0), GAME_FIELD_OFFSET("CPlayerInfo", "bCanDoDriveBy", 0x153));  // CPlayerInfo::m_bCanDoDriveBy
    c.chairX = cam::CrosshairMultX();
    c.chairY = cam::CrosshairMultY();

    uint64_t now = NowMs();
    bool padChanged = st.pad.buttons != m_lastSentPad.buttons;  // a stick alone waits for the 30 Hz below (see SendVehicleState)
    if (!padChanged && now - m_lastSend < 33) return;  // ~30 Hz, immediately on a button
    m_lastSend = now;
    m_lastSentPad = st.pad;
    Writer wr(proto::G_PLAYER_ONFOOT);
    st.Write(wr);
    Net().Send(proto::CH_STATE, wr);
}

void Players::OnPostProcess() {
    if (!Net().Online() || !core::IsPlayerReady()) return;
    if (NowMs() - m_markSentMs > 15000) {  // again now and then: a player who came later or loaded a world has it too
        m_markSentMs = NowMs();
        Writer w(proto::G_MARK_COLOUR);
        w.Str(Cfg().markColour, 8);
        Net().Send(proto::CH_RELIABLE, w);
    }
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    // CBike::VehicleDamage calls CBike::DamageKnockOffRider (0x6B5A10) before its collision-proof test (0x6B8FAC): the
    // copy of the other player's bike, pushed by his states into kerbs and cars, threw our player off while he rode on.
    // A rider that is never knocked off (CPed+0x474 bits 27-28, SET_CHAR_CAN_BE_KNOCKED_OFF_BIKE) stops it for both:
    // his game decides his crash (ApplyState). What a script had set on our player comes back once we are off.
    static bool faceHeld = false;
    HoldWayfarerFace(me, faceHeld);
    CVehicle* bike = me->InVehicle() ? me->Vehicle() : nullptr;
    NetVehicle* bnv = bike && bike->IsBike() && bike->Driver() != me ? Vehicles::Instance().Find(bike) : nullptr;
    bool keepOn = bnv && Vehicles::Instance().IsMirror(*bnv);
    uint32_t& knock = me->PedFlags3();
    if (keepOn && m_knockOffSaved < 0) {
        m_knockOffSaved = (int8_t)((knock >> 27) & 3);
        knock = (knock & ~(3u << 27)) | (1u << 27);
    } else if (!keepOn && m_knockOffSaved >= 0) {
        knock = (knock & ~(3u << 27)) | ((uint32_t)m_knockOffSaved << 27);
        m_knockOffSaved = -1;
    }
    // our player's fall (CTaskComplexDie's animation, +0x10 group, +0x14 id) for its copies: the default group's only
    if (me->Health() > 0.0f) {
        m_deathSent = false;
    } else if (!m_deathSent && me->Intelligence()) {
        void* die = CallMethod<0x681740, void*>(game::TaskManagerOf(me->Intelligence()), 217);  // FindActiveTaskByType: COMPLEX_DIE
        if (die && Field<int32_t>(die, GAME_FIELD_OFFSET("CTaskComplexDie", "m_animGroup", 0x10)) == 0) {
            Writer w(proto::G_PLAYER_DEATH);
            w.I16((int16_t)Field<int32_t>(die, GAME_FIELD_OFFSET("CTaskComplexDie", "m_animID", 0x14)));
            Net().Send(proto::CH_RELIABLE, w);
            LOGI("Died with animation %d", Field<int32_t>(die, GAME_FIELD_OFFSET("CTaskComplexDie", "m_animID", 0x14)));
        }
        m_deathSent = die != nullptr;
    }
    DetectCarTasks();
    HoldForPassengerSeat();
    FollowHost();
    GroupRides(me);
    YieldClaimedSeat(me);
    TakeWheelForScript(me);
    PutAwayStuckPhone(me);
    PassengerWeaponWheel(me);
    PassengerShopCamera(me);
    if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me) m_lastCar = GetVehicleRef(me->Vehicle());
    if (me->InVehicle() && me->Vehicle() && !me->Vehicle()->IsTrain()) SendVehicleState(me->Vehicle());
    else SendLocalState();  // a train is not networked: the other game seats this player in its copy (RideTrain)
}

// Where the story moves the host by script, the partner keeps up: joining after a new game's prologue (in a new game of
// its own) it comes to the host, and when the host gets on a bike in a mission or just after one, the partner gets a
// bike too (the prologue's ride home, the bikes of "Big Smoke").
void Players::FollowHost() {
    RemotePlayer* host = Get(Net().HostId());
    CPlayerPed* me = FindPlayerPed(0);
    if (Net().IsHost() || Ref<uint8_t>(0xB5F851) || !host || !host->ped || !host->hasState || me->InVehicle() ||
        NowMs() - m_followAt < 1000 || SceneWatched())  // CCutsceneMgr::ms_running: the scene holds the partner meanwhile
        return;
    CPed* hp = host->ped;
    CVector hpos = hp->GetPosition(), mpos = me->GetPosition();
    if (flow::IsFollower() && (hpos - mpos).Length() > 25.0f) {
        float h = hp->CurrentRotation();
        CVector p = hpos + PartnerSide(h, Net().MyId(), 1.5f);
        int handle = GetPedRef(me);
        Cmd(0x04BB).I(hp->AreaCode()).Run();                      // SET_AREA_VISIBLE
        Cmd(0x0860).I(handle).I(hp->AreaCode()).Run();            // SET_CHAR_AREA_VISIBLE
        Cmd(0x00A1).I(handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        Cmd(0x0173).I(handle).F(h * 57.29578f).Run();             // SET_CHAR_HEADING
        LightArea(hp->AreaCode(), p);
        m_followAt = NowMs();
        LOGI("Joined after the prologue: next to the host");
        return;
    }
    // A story mission flies (0.3.3, the players' idea; Zero's and the desert's first, every mission since 04.11: the Hydra of
    // "Vertical Bird"): the host in a plane or a helicopter with no seat for us, or with a jetpack on, and the partner had
    // nothing to follow it with. It gets a jetpack of its own too, once for each one the host puts on (the aircraft: below,
    // as a land vehicle).
    std::string mission = HostMissionName();
    bool flying = !mission.empty();
    bool hostJetpack = (host->state.flags & OnFootState::F_JETPACK) != 0;
    if (!hostJetpack) m_jetpackGiven = false;
    if (flying && hostJetpack && !m_jetpackGiven && !HasJetpack(me) && (hpos - mpos).Length() < 150.0f &&
        PlayerArea(me) == hp->AreaCode()) {
        m_followAt = NowMs();
        if (!ModelReady(370)) return;  // the jetpack's model, in a frame or two
        m_jetpackGiven = true;
        Cmd(0x07A7).I(GetPedRef(me)).Run();  // TASK_JETPACK
        ui::TheChat().AddSystem(TR("Вам тоже выдан реактивный ранец. Летите за хостом.",
                                   "You have a jetpack too. Follow the host."));
        LOGI("The host flies with a jetpack (%s): one for the partner too", mission.c_str());
        return;
    }
    // No seat left for us in the host's vehicle: a bike, a forklift, Ryder's Picador with Ryder in it, Sweet's Greenwood
    // full of the gang, Smoke's bike with the host behind him. The partner gets one of its own to follow. A seat that a
    // copy of the host's people walks to is taken too: ours took Ryder's.
    CVehicle* hv = hp->InVehicle() ? hp->Vehicle() : nullptr;
    int model = hv ? hv->ModelIndex() : 0, type = hv ? hv->VehicleSubClass() : -1;
    bool land = type == VEHICLE_TYPE_AUTOMOBILE || type == VEHICLE_TYPE_MTRUCK || type == VEHICLE_TYPE_QUAD || (hv && hv->IsBike());
    // the remote-controlled toys of Zero's missions are not for flying in
    bool rc = model == 441 || model == 464 || model == 465 || model == 501 || model == 564 || model == 594;
    bool air = flying && !rc && (type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_HELI) && hv->Driver() == hp;
    bool full = hv && hv->Driver();
    for (int i = 0; hv && i < hv->MaxPassengers() && i < 8; ++i) full = full && (hv->Passengers()[i] || Peds::Instance().SeatClaimed(hv, i));
    if (!hv || GetVehicleRef(hv) == m_bikeFor || !(land || air) || !full) return;
    // within reach of the host: a partner the mission left farther comes by its moves (CS_FOLLOW) or /tp first
    if ((!flow::IsFollower() && !HostMissionRecent(20000)) || (hpos - mpos).Length() > 150.0f || me->AreaCode() != 0) return;
    // It goes straight in, so not out of what
    // holds it now: a script or a scene, its turret, a jetpack, the car it is walking to. It waits for the next try.
    void* intel = me->Intelligence();
    auto doing = [intel](int t) { return intel && CallMethod<0x681740, void*>(game::TaskManagerOf(intel), t); };  // FindActiveTaskByType
    if (me->Health() <= 0.0f || me->AttachedTo() || HasJetpack(me) || GetPad(0)->DisablePlayerControls || cam::WideScreenOn() ||
        Ref<uint8_t>(0xA444A8) /* CTheScripts::bMiniGameInProgress */ || doing(TASK_ENTER_CAR_AS_DRIVER) ||
        doing(TASK_ENTER_CAR_AS_PASSENGER) || doing(TASK_ENTER_CAR_AS_PASSENGER_TIMED))
        return;
    m_followAt = NowMs();  // a try every second until the model is in and there is room
    // Three or four players: the second and the third partner ride in the first one's vehicle while it has a seat (the
    // user's word, 16.11: two Greenwoods for Sweet's full one, not four). The first one gets its own in a moment: we wait
    // for it 8 s, then take one of our own.
    if (int rank = PartnerRank(Net().MyId()); rank >= 1) {
        if (m_firstWaitFor != GetVehicleRef(hv)) m_firstWaitFor = GetVehicleRef(hv), m_firstWaitMs = NowMs();
        if (SeatWithFirst(model, rank)) {
            m_bikeFor = GetVehicleRef(hv);
            return;
        }
        if (NowMs() - m_firstWaitMs < 8000) return;
    }
    int car = VehicleBeside(model);
    static int noRoomFor = -1;
    if (car == -2 && noRoomFor != GetVehicleRef(hv))
        noRoomFor = GetVehicleRef(hv), LOGI("No room next to us for a vehicle like the host's (model %d) yet", model);
    if (car < 0) return;
    m_bikeFor = GetVehicleRef(hv);  // once it stands: a failed try (no room, the model loading) tries again
    Cmd(0x036A).I(GetPedRef(me)).I(car).Run();  // WARP_CHAR_INTO_CAR
    Cmd(0x01C3).I(car).Run();                   // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
    ui::TheChat().AddSystem(type == VEHICLE_TYPE_PLANE ? TR("Рядом с хостом нет места. Вот ваш самолёт.",
                                                            "There is no room with the host. Here is your plane.")
                            : type == VEHICLE_TYPE_HELI ? TR("Рядом с хостом нет места. Вот ваш вертолёт.",
                                                            "There is no room with the host. Here is your helicopter.")
                            : type == VEHICLE_TYPE_BMX ? TR("Рядом с хостом нет места. Вот ваш велосипед.",
                                                            "There is no room with the host. Here is your bicycle.")
                            : hv->IsBike()           ? TR("Рядом с хостом нет места. Вот ваш мотоцикл.",
                                                          "There is no room with the host. Here is your motorbike.")
                                                     : TR("Рядом с хостом нет места. Вот ваша машина.",
                                                          "There is no room with the host. Here is your vehicle."));
    LOGI("The host is in a vehicle with no seat for us (model %d): one for the partner too, we sit in it", model);
}

// a seat in the first partner's vehicle like the host's: the first free ones are for the partners before us who have
// not sat yet (the second takes the first, the third the next). With fewer seats than that, none: on a bike both took
// its one seat in the same second. One of our own then comes after the wait (FollowHost).
bool Players::SeatWithFirst(int model, int rank) {
    const RemotePlayer* first = nullptr;
    for (auto& [id, rp] : m_remote)
        if (id != Net().HostId() && PartnerRank(id) == 0) first = &rp;
    NetVehicle* nv = first && first->mode == RemotePlayer::Mode::Driver ? Vehicles::Instance().Find(first->vehNetId) : nullptr;
    CVehicle* v = nv && Vehicles::Alive(*nv) ? nv->veh : nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    if (!v || v->ModelIndex() != model || !first->ped || !first->ped->InVehicle() || first->ped->Vehicle() != v ||
        (v->GetPosition() - me->GetPosition()).Length() > 150.0f)
        return false;
    std::vector<int> open;
    for (int i = 0; i < v->MaxPassengers() && i < 8; ++i)
        if (!v->Passengers()[i] && !Peds::Instance().SeatClaimed(v, i) && !PlayerInSeat(v, i)) open.push_back(i);
    size_t ahead = 0;
    for (auto& [id, rp] : m_remote) {
        int r = PartnerRank(id);
        bool seated = rp.ped && rp.ped->InVehicle() && rp.ped->Vehicle() == v;
        if (id != Net().HostId() && r >= 1 && r < rank && !seated) ++ahead;
    }
    if (ahead >= open.size()) return false;
    int seat = open[ahead];
    Cmd(0x0430).I(GetPedRef(me)).I(nv->handle).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    ui::TheChat().AddSystem(Format(TR("Рядом с хостом нет места. Вы едете с игроком %s.",
                                      "There is no room with the host. You are riding with %s."),
                                   Net().PeerName(first->id).c_str()));
    LOGI("The host is in a vehicle with no seat for us (model %d): we ride in the first partner's (seat %d)", model, seat);
    return true;
}

// the point over rp's head the name tag hangs from (back buffer coordinates) and its fade with distance
bool Players::TagAnchor(RemotePlayer& rp, float& sx, float& sy, float& alpha) {
    CPlayerPed* me = FindPlayerPed(0);
    // over its remote-controlled toy while it flies one: which of the toys is the other player's, and from far off, as a
    // toy is small (31.10)
    CVehicle* toy = RemoteToy(rp);
    // and none in a scene with the bars up (a cutscene's or a mission's on the engine), as the game shows no HUD there
    if (!rp.ped || !me || (toy ? toy->AreaCode() : rp.ped->AreaCode()) != PlayerArea(me) || (!toy && rp.hiddenOnSpot) ||
        cam::WideScreenOn())
        return false;
    CVector head = toy ? toy->GetPosition() + CVector{0, 0, 0.7f} : rp.ped->GetPosition() + CVector{0, 0, 0.95f};
    float dist = (head - cam::Source()).Length(), range = toy ? 250.0f : 70.0f;
    if (dist > range) return false;
    float depth;
    if (!WorldToScreen(head, sx, sy, depth)) return false;
    auto& g = ui::Gfx();
    // game screen space -> back buffer
    sx *= g.Width() / (float)std::max(1, ScreenWidth());
    sy *= g.Height() / (float)std::max(1, ScreenHeight());
    alpha = dist > range - 20.0f ? 1.0f - (dist - (range - 20.0f)) / 20.0f : 1.0f;
    return true;
}

void Players::DrawWeaponIcons() {
    auto& g = ui::Gfx();
    float kx = ScreenWidth() / std::max(1.0f, g.Width()), ky = ScreenHeight() / std::max(1.0f, g.Height());
    for (auto& [id, rp] : m_remote) {
        float sx, sy, alpha;
        if (!rp.hasState || !TagAnchor(rp, sx, sy, alpha)) continue;
        // right of the health bar (64 x 6 at sy - 6, see DrawNameTag), as tall as the bars
        float s = g.Scale(), h = 26 * s, w = h * 47.0f / 58.0f;
        float x = sx + 32 * s + 4 * s, y = sy - 3 * s - h / 2;
        DrawWeaponIcon(rp.state.weapon, x * kx, y * ky, w * kx, h * ky, (uint8_t)(alpha * 255));
        DrawWantedStars(rp.state.wanted, (sx - 32 * s - 4 * s) * kx, (sy - 3 * s) * ky, (uint8_t)(alpha * 255));
    }
}

// A player's full health grows from 100 to 176 with its stat 24 (CStats::GetFatAndMuscleModifier, 0x559E07): the bar
// over its head stood full until it fell below 100 (issue #219).
static float FullHealth(const RemotePlayer& rp) {
    float stat = 0.0f;
    if (rp.stats.size() == kStatsBlockSize) memcpy(&stat, &rp.stats[0xB79380 - kStatsBlock + 24 * 4], sizeof stat);
    return std::min(255.0f, std::max(100.0f, stat * 0.001f * Ref<float>(0x8CDE78)));  // in this order a NaN gives 100
}

void Players::DrawNameTag(RemotePlayer& rp) {
    float sx, sy, alpha;
    if (!TagAnchor(rp, sx, sy, alpha)) return;
    auto& g = ui::Gfx();
    float s = g.Scale();
    std::string name = Net().PeerName(rp.id);
    if (NowMs() - rp.heardMs < 300) name = ui::TalkingMark() + name;  // talking right now
    uint32_t nameColor = NameColour(rp.id);
    float lh = g.LineHeight(ui::FONT_SMALL);
    if (Cfg().nameTags != Cfg().TAGS_HEALTH)
        g.Text(ui::FONT_SMALL, sx, sy - lh - 8 * s, name, ui::WithAlpha(nameColor, alpha), ui::TEXT_CENTER | ui::TEXT_OUTLINE);
    float bw = 64 * s, bh = 6 * s;
    float bx = sx - bw / 2, by = sy - 6 * s;
    float hp = std::clamp(rp.ped->Health() / FullHealth(rp), 0.0f, 1.0f);
    g.Rect(bx - 1, by - 1, bw + 2, bh + 2, ui::WithAlpha(0xFF000000, alpha));
    g.Rect(bx, by, bw, bh, ui::WithAlpha(0xFF501414, alpha));
    g.Rect(bx, by, bw * hp, bh, ui::WithAlpha(0xFFDC3232, alpha));
    if (rp.ped->Armour() > 0) {
        float ar = std::clamp(rp.ped->Armour() / rp.armourFull, 0.0f, 1.0f);
        by -= bh + 3 * s;
        g.Rect(bx - 1, by - 1, bw + 2, bh + 2, ui::WithAlpha(0xFF000000, alpha));
        g.Rect(bx, by, bw, bh, ui::WithAlpha(0xFF3C3C3C, alpha));
        g.Rect(bx, by, bw * ar, bh, ui::WithAlpha(0xFFE6E6E6, alpha));
    }
}

void Players::OnRender() {
    if (!Net().Online() || !Cfg().nameTags) return;
    for (auto& [id, rp] : m_remote) DrawNameTag(rp);
}

void Players::DrawRadarArrows() { DrawArrows(); }
void Players::SetRadarArrowsHooked(bool hooked) { g_arrowHook = hooked; }

void Players::SetMarkColour(const std::string& colour) {
    Cfg().markColour = colour;
    Ini ini;
    ini.Load(Cfg().iniPath);
    ini.Set("game", "mark_colour", colour);
    ini.Save(Cfg().iniPath);
    m_markSentMs = 0;  // goes out on the next frame
}

bool Players::OnCommand(const std::string& cmd, const std::vector<std::string>& args) {
    // our own mark on the other player's radar in a colour of our choice (the allies' blue was taken for a gang member's)
    if (cmd == "blip") {
        std::string colour = args.empty() ? "" : ToLower(args[0]);
        if (colour == "default" || colour == "off") colour.clear();
        if (!colour.empty() && BlipColour(colour) < 0) {
            ui::TheChat().AddError(TR("Цвет метки: white, red, green, blue, yellow, RRGGBB или default.",
                                      "Marker colour: white, red, green, blue, yellow, RRGGBB or default."));
            return true;
        }
        SetMarkColour(colour);
        ui::TheChat().AddSystem(colour.empty() ? TR("Напарник снова видит вашу метку обычным цветом.",
                                                    "Your partner sees your marker in its usual colour again.")
                                               : Format(TR("Напарник теперь видит вашу метку таким цветом: %s.",
                                                           "Your partner now sees your marker in this colour: %s."), colour.c_str()));
        return true;
    }
    return false;  // /tp and /tphere: requests (Teleport.cpp), carried out here once the other player says yes
}

bool Players::TeleportAllowed(const RemotePlayer& other, bool bring) {
    CPlayerPed* me = FindPlayerPed(0);
    // into a building only through its door: one teleported in skipped the game's entry (the interior's people, its
    // light, the door), and the two games saw that interior differently. The host's story mission is the exception: it
    // takes the host to places with no door at all (a plane's hold in "Stowaway"), and the partner belongs there.
    if (!bring && other.state.area != 0) {
        if (other.id != Net().HostId() || !HostMissionRecent(0)) {
            ui::TheChat().AddError(TR("Нельзя переместиться к напарнику, пока он в здании.",
                                      "You cannot teleport to your partner while they are inside a building."));
            return false;
        }
        if (me->InVehicle()) {
            ui::TheChat().AddError(TR("Чтобы переместиться к напарнику в здание, сначала выйдите из машины.",
                                      "Get out of the vehicle first to teleport to your partner inside a building."));
            return false;
        }
    }
    if (bring && PlayerArea(me) != 0) {
        ui::TheChat().AddError(TR("Нельзя переместить напарника к себе, пока вы в здании.",
                                  "You cannot teleport your partner to you while you are inside a building."));
        return false;
    }
    if (bring && OwnCarFrozen()) {
        ui::TheChat().AddError(TR("Сейчас нельзя переместить напарника к себе: миссия держит вас на месте.",
                                  "You cannot teleport your partner to you now: the mission is holding you in place."));
        return false;
    }
    return true;
}

bool OwnCarFrozen() {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me && me->InVehicle() ? me->Vehicle() : nullptr;
    return v && (Field<uint32_t>(v, GAME_FIELD_OFFSET("CPhysical", "m_nPhysicalFlags", 0x40)) & 0x2000);  // CPhysical: bDontApplySpeed, set by FREEZE_CAR_POSITION only
}

void Players::GoToPlayer(const RemotePlayer& other) {
    GoTo(other, other.state.pos + CVector{1.0f, Net().Peers().size() > 1 ? (float)Net().MyId() : 0.0f, 0});  // two going at once
    ui::TheChat().AddSystem(Format(TR("Вы переместились к игроку %s.",
                                      "You teleported to %s."), Net().PeerName(other.id).c_str()));
}

void Players::Bring(uint8_t id) {
    CPlayerPed* me = FindPlayerPed(0);
    CVector p = me->GetPosition() + CVector{1.0f, Net().Peers().size() > 1 ? (float)id : 0.0f, 0};
    Writer w(proto::G_TELEPORT);
    w.U8(id);
    w.F32(p.x);
    w.F32(p.y);
    w.F32(p.z - 1.0f);
    w.I8(PlayerArea(me));
    Net().Send(proto::CH_RELIABLE, w);
    ui::TheChat().AddSystem(Format(TR("Игрок %s перемещён к вам.", "%s was teleported to you."), Net().PeerName(id).c_str()));
}

void UseStreetDoor(int area, const CVector& inside, const CVector& from) {
    if (area == 0) return;
    CPlayerPed* me = FindPlayerPed(0);
    void* door = StreetDoorOf(area, inside, from);
    if (!me || !door) return;
    CVector at = DoorSpot(door);
    Cmd(0x08AD).I(GetPedRef(me)).F(at.x).F(at.y).F(3.0f).Run();  // SET_CHAR_HAS_USED_ENTRY_EXIT
    // it is in there all the same, whatever area the command took from the door
    int set = me->AreaCode(), visible = Ref<int32_t>(0xB72914);  // CGame::currArea
    if (set != area) me->AreaCode() = (int8_t)area;
    if (visible != area) Cmd(0x04BB).I(area).Run();  // SET_AREA_VISIBLE
    LOGI("Into area %d as through the door at %.1f,%.1f (%.8s; the door set area %d, visible %d)", area, at.x, at.y,
         (const char*)door, set, visible);
}

void Players::GoTo(const RemotePlayer& by, const CVector& place, bool onFoot) {
    CPlayerPed* me = FindPlayerPed(0);
    int handle = GetPedRef(me);
    CVector was = me->GetPosition(), spot = place;
    // by a swimmer: at the surface over a diver's place, out of any vehicle but a boat (ComeOverInVehicle set a car on
    // the sea bed under it)
    bool swims = (by.state.flags & OnFootState::F_SWIMMING) != 0;
    UpToSurface(by.state, spot);
    if (swims && me->InVehicle() && me->Vehicle() && me->Vehicle()->VehicleSubClass() != VEHICLE_TYPE_BOAT) onFoot = true;
    if (onFoot && me->InVehicle()) Cmd(0x0362).I(handle).F(spot.x).F(spot.y).F(spot.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    Cmd(0x04BB).I(by.state.area).Run();                                // SET_AREA_VISIBLE
    Cmd(0x0860).I(handle).I(by.state.area).Run();                      // SET_CHAR_AREA_VISIBLE
    // /tp in a vehicle (#187): it comes level on a spot with room by the other player, else as before
    if (onFoot || swims || !me->InVehicle() || by.state.area != 0 || !by.ped ||
        !ComeOverInVehicle(me->Vehicle(), by.state.pos, by.ped->CurrentRotation())) {
        Cmd(0x00A1).I(handle).F(spot.x).F(spot.y).F(spot.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        if (!onFoot) LevelOwnVehicle(me);
    }
    LightArea(by.state.area, spot);
    UseStreetDoor(by.state.area, spot, by.streetPos.x != 0.0f ? by.streetPos : was);
}

// A spot with room and ground: right of us, left, behind, ahead, then the four between. At the right hand alone it came
// inside a wall or another car.
int Players::VehicleBeside(int model) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!IsModelLoaded(model)) return RequestModel(model), -1;  // in the background: a blocking load stalled the game
    if (!HasRoom(VehiclePool(), kKeepVehicles, "vehicle")) return -1;
    CVector mpos = me->GetPosition();
    float h = me->CurrentRotation();
    CVector p;
    bool found = false;
    for (float turn : {-1.5708f, 1.5708f, 3.1416f, 0.0f, -0.7854f, 0.7854f, -2.3562f, 2.3562f}) {
        p = mpos + CVector{std::cos(h + turn) * 3.5f, std::sin(h + turn) * 3.5f, 0.0f};
        bool ground = false;
        float z = Call<0x5696C0, float>(p.x, p.y, mpos.z + 2.0f, &ground, (CEntity**)nullptr);  // CWorld::FindGroundZFor3DCoord
        if (!ground || std::fabs(z - (mpos.z - 1.0f)) > 2.0f) continue;
        p.z = z + 0.5f;
        // nothing between us and the spot (a wall, a post: CWorld::GetIsLineOfSightClear), and no car or person on it
        // (IS_AREA_OCCUPIED, 1 m around; the ground is a building, so buildings not). It counts whatever its bounding
        // sphere reaches into the box: ours (1.25 m) reached the 2.5 m one from 3.5 m away at every spot, and no bike came.
        CVector chest = mpos, at = p + CVector{0, 0, 0.7f};
        if (!Call<0x56A490, bool>(&chest, &at, true, true, false, true, false, true, false) ||
            Cmd(0x0339).F(p.x - 1.0f).F(p.y - 1.0f).F(p.z - 0.3f).F(p.x + 1.0f).F(p.y + 1.0f).F(p.z + 2.0f).I(0).I(1).I(1).I(0).I(0).Run())
            continue;
        found = true;
        break;
    }
    if (!found) return -2;
    int car = -1;
    Cmd(0x00A5).I(model).F(p.x).F(p.y).F(p.z).Out(&car).Run();  // CREATE_CAR
    if (car < 0) return -1;
    Cmd(0x0175).I(car).F(h * 57.29578f).Run();  // SET_CAR_HEADING
    if (int area = me->AreaCode()) Cmd(0x0840).I(car).I(area).Run();  // SET_VEHICLE_AREA_VISIBLE: a stadium's arena
    MarkModelNotNeeded(model);                  // the car holds it now (the request kept it in memory for good)
    return car;
}

void Players::SetAvatar(uint8_t id, int pedHandle) {
    RemotePlayer* rp = Get(id);
    if (!rp || rp->avatar == pedHandle) return;
    if (rp->avatar >= 0 && rp->ped && rp->ped->RwObject()) {
        void* clump = rp->ped->RwObject();
        for (void* a = anim::First(clump); a; a = anim::Next(a))
            if (anim::Hierarchy(a) == rp->avatarAnim && anim::BlendDelta(a) >= 0.0f) anim::FadeOut(a);
        // its stance under it: a ped left with no animation crashes the game (see Peds.cpp)
        Call<0x4D4610, void*>(clump, Field<int32_t>(rp->ped, GAME_FIELD_OFFSET("CPed", "m_motionAnimGroup", 0x4D4)), 3 /* ANIM_ID_IDLE */, 4.0f);  // CAnimManager::BlendAnimation
    }
    // FREEZE_CHAR_POSITION: placed where the person stands (with no collision, that one stands in the table's edge)
    if (rp->ped) Cmd(0x04D7).I(rp->pedHandle).I(pedHandle >= 0 ? 1 : 0).Run();
    rp->avatar = pedHandle, rp->avatarAnim = nullptr;
    LOGI("Remote player %d %s", id, pedHandle >= 0 ? "takes a script person's place" : "is itself again");
}

Players::Ride Players::RideWith(const RemotePlayer& leader, bool asSeat) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* lv = leader.ped && leader.ped->InVehicle() ? leader.ped->Vehicle() : nullptr;
    if (!lv) return leader.mode == RemotePlayer::Mode::OnFoot ? Ride::None : Ride::Later;  // its copy not seated here yet
    if (me->InVehicle() && me->Vehicle() == lv) return Ride::Seat;
    int handle = GetPedRef(me);
    auto out = [&] {
        CVector p = me->GetPosition();
        if (me->InVehicle()) Cmd(0x0362).I(handle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    };
    // a seat its game's people do not walk to (Peds' claims), nobody holds and no other player sat in at its end
    for (int i = 0; asSeat && i < lv->MaxPassengers() && i < 8; ++i)
        if (!lv->Passengers()[i] && !Peds::Instance().SeatClaimed(lv, i) && !PlayerInSeat(lv, i)) {
            out();
            Cmd(0x0430).I(handle).I(GetVehicleRef(lv)).I(i).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
            LOGI("Seated in player %d's vehicle (model %d, seat %d)", leader.id, lv->ModelIndex(), i);
            return Ride::Seat;
        }
    int type = lv->VehicleSubClass();
    if (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK && type != VEHICLE_TYPE_QUAD && !lv->IsBike()) return Ride::None;
    CVehicle* mine = me->InVehicle() ? me->Vehicle() : nullptr;
    if (mine && mine->Driver() == me && mine->ModelIndex() == lv->ModelIndex()) return Ride::OwnVehicle;  // one like it already
    int car = VehicleBeside(lv->ModelIndex());
    if (car < 0) return Ride::Later;
    out();
    Cmd(0x036A).I(handle).I(car).Run();  // WARP_CHAR_INTO_CAR
    Cmd(0x01C3).I(car).Run();            // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
    LOGI("A vehicle like player %d's for us (model %d)", leader.id, lv->ModelIndex());
    return Ride::OwnVehicle;
}

}  // namespace coop

extern "C" __attribute__((used)) bool __cdecl CoopDriverDriveBy(game::CPed* ped) { return coop::DriverDriveBy(ped); }
extern "C" __attribute__((used)) bool __cdecl CoopDriveByWeaponOk(void* info, game::CPed* ped) {
    return coop::DriveByWeaponOk(info, ped);
}
extern "C" __attribute__((used)) bool __cdecl CoopUsesModelWalk(game::CPed* ped) { return coop::UsesModelWalk(ped); }

// at 0x609A1F in CPlayerPed::ProcessAnimGroups for "cmp [esi+0x598], 1; jne" (esi: the player): "test al, al; jz" after it
#ifdef _WIN64
extern "C" __attribute__((used)) bool CoopModelWalkStub(game::CPed* ped) { return coop::UsesModelWalk(ped); }
#else
extern "C" __attribute__((naked)) void CoopModelWalkStub() {
    __asm__ volatile(
        "pushl %ecx\n\t"
        "pushl %edx\n\t"
        "pushl %esi\n\t"
        "calll _CoopUsesModelWalk\n\t"
        "addl $4, %esp\n\t"
        "popl %edx\n\t"
        "popl %ecx\n\t"
        "ret\n\t");
}
#endif /* _WIN64 */

// at 0x6446B6 for "mov al, [cheat]", with the driver (esi); the code after it tests al
#ifdef _WIN64
extern "C" __attribute__((used)) bool CoopDriverDriveByStub(game::CPed* ped) { return coop::DriverDriveBy(ped); }
#else
extern "C" __attribute__((naked)) void CoopDriverDriveByStub() {
    __asm__ volatile(
        "pushl %ecx\n\t"
        "pushl %edx\n\t"
        "pushl %esi\n\t"
        "calll _CoopDriverDriveBy\n\t"
        "addl $4, %esp\n\t"
        "popl %edx\n\t"
        "popl %ecx\n\t"
        "ret\n\t");
}
#endif /* _WIN64 */

// at 0x62D3DB for the gun test (eax: the gun's info, ebp: the ped): ZF set goes on, the jne after it ends the lean-out
#ifdef _WIN64
extern "C" __attribute__((used)) bool CoopDriveByWeaponStub(void* info, game::CPed* ped) {
    return coop::DriveByWeaponOk(info, ped);
}
#else
extern "C" __attribute__((naked)) void CoopDriveByWeaponStub() {
    __asm__ volatile(
        "pushl %eax\n\t"
        "pushl %ecx\n\t"
        "pushl %edx\n\t"
        "pushl %ebp\n\t"
        "pushl %eax\n\t"
        "calll _CoopDriveByWeaponOk\n\t"
        "addl $8, %esp\n\t"
        "cmpb $1, %al\n\t"
        "popl %edx\n\t"
        "popl %ecx\n\t"
        "popl %eax\n\t"
        "ret\n\t");
}
#endif /* _WIN64 */

// at 0x58E1C7 (eax: the gun in hand, cx: the camera's mode): 37 as before, and 35 or 36 aiming from a car (mode 0x37), go
// on drawing the circle (0x58E1CC); the rest as before (0x58E1E1)
#ifdef _WIN64
extern "C" __attribute__((used)) bool CoopRocketCrossHairStub(uint32_t gun, uint16_t mode) {
    return gun == 0x25 || (mode == 0x37 && (gun == 0x23 || gun == 0x24));
}
#else
extern "C" __attribute__((naked)) void CoopRocketCrossHairStub() {
    __asm__ volatile(
        "cmpl $0x25, %eax\n\t"
        "je 1f\n\t"
        "cmpw $0x37, %cx\n\t"
        "jne 2f\n\t"
        "cmpl $0x23, %eax\n\t"
        "je 1f\n\t"
        "cmpl $0x24, %eax\n\t"
        "je 1f\n\t"
        "2:\n\t"
        "pushl $0x58E1E1\n\t"
        "ret\n\t"
        "1:\n\t"
        "pushl $0x58E1CC\n\t"
        "ret\n\t");
}
#endif /* _WIN64 */
