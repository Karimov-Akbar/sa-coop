#include "entities/vehicle/Vehicles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Script.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

using namespace game;
using game::script::Cmd;

Vehicles& Vehicles::Instance() {
    static Vehicles v;
    return v;
}

namespace {
struct Reg {
    Reg() { core::RegisterModule(&Vehicles::Instance()); }
} g_reg;

constexpr uint8_t STATUS_PHYSICS = 3, STATUS_WRECKED = 5;
constexpr uint8_t VEHICLE_CREATED_RANDOM = 1, VEHICLE_CREATED_MISSION = 2, VEHICLE_CREATED_PARKED = 3;
constexpr float kTrafficIn = 170.0f;   // owned vehicles closer than this to the partner are announced (> car spawn range)
constexpr float kTrafficOut = 220.0f;  // and dropped from the network beyond this
// an aircraft is seen from much farther: a police helicopter over the other player, 60-100 m up, came and went for a
// partner a little way off (26.10)
constexpr float kAirIn = 350.0f, kAirOut = 420.0f;
bool Aircraft(CVehicle* v) {
    int type = v->VehicleSubClass();
    return type == VEHICLE_TYPE_HELI || type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_FHELI || type == VEHICLE_TYPE_FPLANE;
}

#ifdef _WIN64
// CAutomobile::StopNitroEffect is inlined in sa_modern; kill both nitro effect systems and clear their pointers.
void StopNitroCompat(CVehicle* v) {
    using KillFn = void(__fastcall*)(void*);
    static const KillFn kill = reinterpret_cast<KillFn>(game::binding::Symbol("?Kill@FxSystem_c@@QEAAXXZ"));
    if (!v) return;
    void*& a = Field<void*>(v, GAME_FIELD_OFFSET("CAutomobile", "m_pFxSysNitro1", 2952));
    void*& b = Field<void*>(v, GAME_FIELD_OFFSET("CAutomobile", "m_pFxSysNitro2", 2960));
    if (a) { if (kill) kill(a); a = nullptr; }
    if (b) { if (kill) kill(b); b = nullptr; }
}

// free function IsValidModForVehicle is inlined in sa_modern; mirror its checks through the PDB layouts.
bool IsValidModForVehicleCompat(uint32_t modelId, CVehicle* v) {
    using NumWheelsFn = int(__cdecl*)(int);
    using WheelFn = int(__cdecl*)(int, int);
    static const uintptr_t infos = game::binding::Symbol("?ms_modelInfoPtrs@CModelInfo@@0PAPEAVCBaseModelInfo@@A");
    static const NumWheelsFn numWheels = reinterpret_cast<NumWheelsFn>(
        game::binding::Symbol("?GetNumWheelUpgrades@CVehicleModelInfo@@SAHH@Z"));
    static const WheelFn wheel = reinterpret_cast<WheelFn>(
        game::binding::Symbol("?GetWheelUpgrade@CVehicleModelInfo@@SAHHH@Z"));
    if (!infos || !v) return false;
    int vmiIndex = Field<uint16_t>(v, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22));
    void* vehicleInfo = Ref<void*>(infos + (uintptr_t)vmiIndex * sizeof(void*));
    void* modelInfo = Ref<void*>(infos + (uintptr_t)modelId * sizeof(void*));
    if (!vehicleInfo || !modelInfo) return false;
    uint16_t flags = Field<uint16_t>(modelInfo, GAME_FIELD_OFFSET("CBaseModelInfo", "m_flags", 0x12));
    bool replacement = (flags & 0x100) != 0;
    int upgradeId = (flags & 0x7C00) >> 10;
    if (replacement && upgradeId == 2) {  // CAR_WHEEL_RF
        if (!numWheels || !wheel) return false;
        int cls = Field<uint8_t>(vehicleInfo, GAME_FIELD_OFFSET("CVehicleModelInfo", "m_wheelUpgradeClass", 0x67));
        for (int i = 0, n = numWheels(cls); i < n; ++i)
            if ((uint32_t)wheel(cls, i) == modelId) return true;
    } else if (!replacement && upgradeId == 17) {  // VEH_UPGRADE_STEREO
        int audio = GAME_FIELD_OFFSET("CVehicle", "m_VehicleAudioEntity", 400) +
                    GAME_FIELD_OFFSET("CAEVehicleAudioEntity", "m_VehicleAudioSetting", 148);
        int radioType = Field<uint8_t>(v, audio + GAME_FIELD_OFFSET("tVehicleAudioSettings", "RadioType", 27));
        int bass = Field<uint8_t>(v, audio + GAME_FIELD_OFFSET("tVehicleAudioSettings", "BassSetting", 6));
        bool upgraded = Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) +
                                             GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bUpgradedStereo", 6)) & 0x10;
        return radioType == 0 && (bass != 1 || upgraded);
    } else {
        for (int i = 0; i < 18; ++i)  // VEH_UPGRADE_MAX
            if ((uint32_t)Field<int16_t>(vehicleInfo, GAME_FIELD_OFFSET("CVehicleModelInfo", "m_upgradeModels", 0x546) + i * 2) == modelId)
                return true;
    }
    return false;
}
#endif

void SetVehicleCreatedBy(CVehicle* v, uint8_t by) { CallMethod<0x6D5D70>(v, (int)by); }  // keeps CCarCtrl counters right

// A script of this game holds the car: its mission's list (CTheScripts::MissionCleanUp, mission cleanup list, 1 a car)
// or the car STORE_CAR_CHAR_IS_IN stored (CTheScripts::StoreVehicleIndex). Such a car stays a mission car here.
bool ScriptHolds(CVehicle* v) {
    int h = GetVehicleRef(v);
    if (h == Ref<int32_t>(0xA447EC)) return true;
    for (int i = 0, n = game::MissionCleanupSlots(); i < n; ++i)
        if (Ref<uint8_t>(game::ResolveKey(0xA90850) + (uintptr_t)i * GAME_CLASS_SIZE("cleanup_entity_struct", 8) + GAME_FIELD_OFFSET("cleanup_entity_struct", "Type", 0)) == 1 && Ref<int32_t>(game::ResolveKey(0xA90850) + (uintptr_t)i * GAME_CLASS_SIZE("cleanup_entity_struct", 8) + GAME_FIELD_OFFSET("cleanup_entity_struct", "Id", 4)) == h) return true;
    return false;
}

bool HasPlayerInside(CVehicle* v) {
    if (!v || !IsVehicleValid(v)) return false;
    CPed* driver = v->Driver();
    if (driver && IsPedValid(driver) && driver->IsPlayer()) return true;
    for (int i = 0; i < 8; ++i) {
        CPed* passenger = v->Passengers()[i];
        if (passenger && IsPedValid(passenger) && passenger->IsPlayer()) return true;
    }
    return false;
}

void SetVehicleMatrix(CVehicle* v, const CVector& pos, const Quat& q) {
    CMatrix* m = v->Matrix();
    if (!m) return;
    q.ToMatrix(*m);
    m->pos = pos;
    CallMethod<0x446F90>(v);  // CEntity::UpdateRW
    CallMethod<0x532B00>(v);  // CEntity::UpdateRwFrame
}
// CAutomobile::Damage, CBike::m_nWheelStatus: the 32-bit layout's offsets, the running build's on x86-64 (0x5A0 is
// CVehicle::pPassengers there: writing the owner's damage over it put the owner's pointer bytes into the copy's seats)
int DamageManagerOffset() { return GAME_FIELD_OFFSET("CAutomobile", "Damage", 0x5A0); }
int DamageEngineOffset() { return DamageManagerOffset() + GAME_FIELD_OFFSET("CDamageManager", "m_Engine", 4); }
int DamageDoorOffset() { return DamageManagerOffset() + GAME_FIELD_OFFSET("CDamageManager", "m_Door", 9); }
int DamagePanelsOffset() { return DamageManagerOffset() + GAME_FIELD_OFFSET("CDamageManager", "m_Panels", 20); }
int BikeTyresOffset() { return GAME_FIELD_OFFSET("CBike", "m_nWheelStatus", 0x65C); }

bool HasDamageManager(CVehicle* v) {  // CAutomobile and its subclasses
    switch (v->VehicleSubClass()) {
    case VEHICLE_TYPE_AUTOMOBILE: case VEHICLE_TYPE_MTRUCK: case VEHICLE_TYPE_QUAD: case VEHICLE_TYPE_HELI:
    case VEHICLE_TYPE_PLANE: case VEHICLE_TYPE_TRAILER: return true;
    }
    return false;
}

void SetupDamageAfterLoad(CVehicle* v) {  // of the exact class
    switch (v->VehicleSubClass()) {
    case VEHICLE_TYPE_HELI: CallMethod<0x6C4550>(v); break;
    case VEHICLE_TYPE_PLANE: CallMethod<0x6CAC10>(v); break;
    case VEHICLE_TYPE_QUAD: CallMethod<0x6CE340>(v); break;
    default: CallMethod<0x6B3E90>(v); break;
    }
}

// shows the damage of the owner's vehicle: parts are reset, then rebuilt from the damage state the way a loaded save
// does it. That rebuild throws every part that is gone off the car (SpawnFlyingComponent), and each new dent of the
// owner's car threw the copy's lost bonnet and bumpers off once more, a heap of them by one car (02.11). A part
// lost since the last rebuild falls once; the ones lost before are only hidden: the spawn gives up with 150 temporary
// objects about (CObject::nNoTempObjects).
void ApplyDamage(CVehicle* v, const uint8_t (&damage)[20]) {
    const int base = DamageEngineOffset();
    uint8_t* dm = (uint8_t*)v + base;
    const int doorOff = DamageDoorOffset() - base, panelsOff = DamagePanelsOffset() - base;
    if (!memcmp(dm, damage, sizeof(damage))) return;
    uint8_t fresh[20];  // the new state with what the copy had lost already left on
    memcpy(fresh, damage, sizeof(fresh));
    for (int d = 0; d < 6; ++d)  // bonnet, boot, the four doors
        if (doorOff >= 0 && doorOff + d < 20 && dm[doorOff + d] == 4) fresh[doorOff + d] = 0;  // DAMSTATE_NOTPRESENT
    uint32_t had, panels;
    if (panelsOff >= 0 && panelsOff + 4 <= 20) {
        memcpy(&had, dm + panelsOff, 4);
        memcpy(&panels, fresh + panelsOff, 4);
        for (int p : {0, 1, 5, 6})  // the wings, the bumpers
            if (((had >> 4 * p) & 0xF) == 3) panels &= ~(0xFu << 4 * p);  // DAMSTATE_OPENED_DAMAGED
        memcpy(fresh + panelsOff, &panels, 4);
    }
    CallMethod<0x6A3440>(v);  // CAutomobile::Fix
    memcpy(dm, fresh, sizeof(fresh));
    SetupDamageAfterLoad(v);
    memcpy(dm, damage, sizeof(damage));
    uint16_t& temp = Ref<uint16_t>(0xBB4A70);  // CObject::nNoTempObjects
    uint16_t kept = temp;
    temp = 150;
    SetupDamageAfterLoad(v);
    temp = kept;
}

VehicleLook CaptureLook(CVehicle* v) {
    VehicleLook l;
    if (HasDamageManager(v)) memcpy(l.damage, (uint8_t*)v + DamageEngineOffset(), sizeof(l.damage));
    if (v->VehicleSubClass() == VEHICLE_TYPE_BIKE) memcpy(l.bikeTyres, (uint8_t*)v + BikeTyresOffset(), 2);
    memcpy(l.colors, v->Colors(), 4);
    memcpy(l.upgrades, v->Upgrades(), sizeof(l.upgrades));
    l.lock = (uint8_t)v->DoorLock();
    int pj = -1;
    Cmd(0x0988).I(GetVehicleRef(v)).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
    l.paintjob = (int8_t)pj;
    return l;
}
}  // namespace

bool VehicleLook::operator==(const VehicleLook& o) const {
    return !memcmp(colors, o.colors, 4) && !memcmp(upgrades, o.upgrades, sizeof(upgrades)) && paintjob == o.paintjob &&
           !memcmp(damage, o.damage, sizeof(damage)) && !memcmp(bikeTyres, o.bikeTyres, 2) && lock == o.lock;
}

bool IsSyncableVehicle(CVehicle* v) { return !v->IsTrain(); }

// A mirror has the AI-driven status (STATUS_PHYSICS), so every physics step ran its AI steering
// (CCarCtrl::SteerAICarWithPhysics): with no mission it brakes and pulls the handbrake, and the next frame's
// network speed pushed it on, so a mirror lurched like a car that keeps braking. Mirrors are driven by the network.
using SteerFn = void(__cdecl*)(CVehicle*);
SteerFn g_origSteerAI = nullptr;
void __cdecl HookSteerAICarWithPhysics(CVehicle* v) {
    if (Net().Online() && v)
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) return;
    g_origSteerAI(v);
}

// CHeli::HeliSearchLights (0xC1C990) has 4 places and CHeli::AddHeliSearchLight does not check: with the other game's
// helicopters copied here a night chase can light more, and a 5th wrote over what follows the array
#ifdef _WIN64
// AddHeliSearchLight is inlined into CHeli::PreRender in sa_modern; wrap PreRender to cap the four search lights and
// narrow a script's light once it is stored.
using HeliPreRenderFn = void(__fastcall*)(void*);
HeliPreRenderFn g_origHeliPreRender = nullptr;
void __fastcall HookHeliPreRender(void* heli) {
    uint32_t* count = (uint32_t*)game::binding::Symbol("?NumberOfSearchLights@CHeli@@2IA");
    uint8_t* lights = (uint8_t*)game::binding::Symbol("?HeliSearchLights@CHeli@@2PAUHeliSearchLight@@A");
    uint8_t* lightOn = heli ? &Field<uint8_t>(heli, GAME_FIELD_OFFSET("CHeli", "m_bSearchLightOn", 0xA11)) : nullptr;
    uint32_t before = count ? *count : 0;
    bool disabled = false;
    if (count && lightOn && *count >= 4 && *lightOn) *lightOn = 0, disabled = true;
    g_origHeliPreRender(heli);
    if (disabled && lightOn) *lightOn = 1;
    if (count && lights) {
        for (uint32_t i = before; i < *count && i < 8; ++i) {
            uint8_t* l = lights + (size_t)i * GAME_CLASS_SIZE("HeliSearchLight", 0x4C);
            if (std::fabs(Field<float>(l, GAME_FIELD_OFFSET("HeliSearchLight", "brightness", 0x1C)) - VehicleState::kScriptLight) < 0.001f)
                Field<float>(l, GAME_FIELD_OFFSET("HeliSearchLight", "radius", 0x18)) = std::min(Field<float>(l, GAME_FIELD_OFFSET("HeliSearchLight", "radius", 0x18)), 5.0f);
        }
        if (*count > 4) *count = 4;
    }
}
#else
using AddSearchLightFn = void(__cdecl*)(const CVector&, const CVector&, float, float, uint32_t, uint8_t, uint8_t);
AddSearchLightFn g_origAddSearchLight = nullptr;
void __cdecl HookAddSearchLight(const CVector& from, const CVector& to, float radius, float power, uint32_t corona,
                                uint8_t clip, uint8_t shadow) {
    // a script's light the owner's game shows (VehicleState): "Reuniting the Families" makes it 3 to 5 m wide, a police one is 20
    if (std::fabs(power - VehicleState::kScriptLight) < 0.001f) radius = std::min(radius, 5.0f);
    if (Ref<uint32_t>(0xC1C96C) < 4) g_origAddSearchLight(from, to, radius, power, corona, clip, shadow);  // NumberOfSearchLights
}
#endif

// The horn sounds for as long as the counter is up only in the player's own car (STATUS_PLAYER); in any other car the
// audio plays a random honking pattern. A mirror honks while its owner's horn does, as the owner hears it.
#ifdef _WIN64
// GetHornState is inlined into UpdateParameters in sa_modern; override the horn state passed to the named PlayHornOrSiren.
using PlayHornFn = void(__fastcall*)(void*, uint8_t, uint8_t, uint8_t, void*);
PlayHornFn g_origPlayHorn = nullptr;
void __fastcall HookPlayHorn(void* audio, uint8_t horn, uint8_t siren, uint8_t fast, void* params) {
    if (!horn && Net().Online() && params) {
        auto* v = Field<CVehicle*>(params, GAME_FIELD_OFFSET("cVehicleParams", "pVehicle", 0x10));
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv) && nv->hasState &&
            (nv->state.flags & VehicleState::F_HORN)) horn = 1;
    }
    g_origPlayHorn(audio, horn, siren, fast, params);
}
#else
using HornStateFn = void(__fastcall*)(void*, void*, bool*, void*);
HornStateFn g_origHornState = nullptr;
void __fastcall HookGetHornState(void* audio, void* edx, bool* on, void* params) {
    g_origHornState(audio, edx, on, params);
    if (*on || !Net().Online()) return;
    auto* v = Field<CVehicle*>(params, GAME_FIELD_OFFSET("cVehicleParams", "pVehicle", 0x10));  // tVehicleParams::Vehicle
    if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv) && nv->hasState)
        *on = (nv->state.flags & VehicleState::F_HORN) != 0;
}
#endif

// A mirror's status is the AI's (STATUS_PHYSICS), and for it CAutomobile::NitrousControl (0x6A3EA0) burns the nitro
// by itself as soon as it is ready, with no pad asked: the copy of a car with a bottle burned it on its own, used its
// charges up and dropped the bottle, while its owner's burn was not shown (08.12, "nitrous is not synced"). A mirror
// burns it while its owner's does (X_NITRO), its own charges and timer untouched. Installing and removing (boost
// not 0, SetVehicleUpgradeFlags) go on as ever.
using NitrousFn = void(__fastcall*)(CVehicle*, void*, int8_t);
static NitrousFn g_origNitrous = nullptr;
static void __fastcall HookNitrousControl(CVehicle* v, void* edx, int8_t boost) {
    if (boost == 0 && Net().Online())
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) {
            if (nv->hasState && (nv->state.extras & VehicleState::X_NITRO)) {
                float gas = v->GasPedal();  // its owner's (ApplyMirror): the flames as NitrousControl sizes them
                CallMethod<0x6A3BD0>(v, gas <= 0.0f ? 0.5f : std::fabs(gas) / 2.0f + 0.5f);  // CAutomobile::DoNitroEffect
            } else {
#ifdef _WIN64
                StopNitroCompat(v);
#else
                CallMethod<0x6A3E60>(v);  // CAutomobile::StopNitroEffect
#endif
            }
            return;
        }
    g_origNitrous(v, edx, boost);
}

static bool HasNitroBottle(CVehicle* v) {
    for (int slot = 0; slot < 15; ++slot)
        if (uint16_t m = v->Upgrades()[slot]; m >= 1008 && m <= 1010) return true;  // nto_b_l, nto_b_s, nto_b_tw
    return false;
}

void Vehicles::OnInstallHooks() {
    mem::HookFnShift<&HookNitrousControl>(0x6A3EA0, &g_origNitrous, "CAutomobile::NitrousControl");
    mem::HookFn(0x437C20, &HookSteerAICarWithPhysics, &g_origSteerAI, "CCarCtrl::SteerAICarWithPhysics");
#ifdef _WIN64
    {
        uintptr_t horn = game::binding::Symbol("?PlayHornOrSiren@CAEVehicleAudioEntity@@AEAAXEEEAEAVcVehicleParams@@@Z");
        if (horn) mem::Hook(horn, (void*)&HookPlayHorn, (void**)&g_origPlayHorn, "CAEVehicleAudioEntity::PlayHornOrSiren");
        else LOGW("CAEVehicleAudioEntity::PlayHornOrSiren is missing from this build");
        uintptr_t heli = game::binding::Symbol("?PreRender@CHeli@@UEAAXXZ");
        if (heli) mem::Hook(heli, (void*)&HookHeliPreRender, (void**)&g_origHeliPreRender, "CHeli::PreRender");
        else LOGW("CHeli::PreRender is missing from this build");
    }
#else
    mem::HookFnShift<&HookGetHornState>(0x4F61E0, &g_origHornState, "CAEVehicleAudioEntity::GetHornState");
    mem::HookFn(0x6C45B0, &HookAddSearchLight, &g_origAddSearchLight, "CHeli::AddHeliSearchLight");
#endif
    Net().SetHandler(proto::G_VEH_CREATE, [](uint8_t from, Reader& r) { Instance().HandleCreate(from, r); });
    Net().SetHandler(proto::G_VEH_REMOVE, [](uint8_t from, Reader& r) { Instance().HandleRemove(from, r); });
    Net().SetHandler(proto::G_VEH_SYNC, [](uint8_t from, Reader& r) { Instance().HandleSync(from, r); });
    Net().SetHandler(proto::G_VEH_OWNER, [](uint8_t from, Reader& r) { Instance().HandleOwner(from, r); });
    Net().SetHandler(proto::G_VEH_STATUS, [](uint8_t from, Reader& r) { Instance().HandleStatus(from, r); });
    Net().SetHandler(proto::G_VEH_HANDOVER, [](uint8_t from, Reader& r) { Instance().HandleHandover(from, r); });
    Net().SetHandler(proto::G_VEH_SCRIPT_FREE, [](uint8_t from, Reader& r) { Instance().HandleScriptFree(from, r); });
    Net().SetHandler(proto::G_VEH_CLEAR, [](uint8_t from, Reader& r) { Instance().HandleClear(from, r); });
}

NetVehicle* Vehicles::Find(uint16_t netId) {
    auto it = m_byId.find(netId);
    return it == m_byId.end() ? nullptr : &it->second;
}

NetVehicle* Vehicles::Find(CVehicle* v) {
    auto it = m_byPtr.find(v);
    NetVehicle* nv = it == m_byPtr.end() ? nullptr : Find(it->second);
    // a car deleted and another made in its pool slot before the sweep: not the one this record knows
    return nv && nv->handle == GetVehicleRef(v) ? nv : nullptr;
}

bool Vehicles::IsMirror(const NetVehicle& nv) const { return nv.owner != Net().MyId(); }

NetVehicle* Vehicles::EnsureNetworked(CVehicle* v) {
    // a train is the Trains module's (CREATE_CAR made a train off its rails in the other game): a player getting into its
    // cab announced it as a car
    if (!v || !IsVehicleValid(v) || !IsSyncableVehicle(v)) return nullptr;
    if (NetVehicle* nv = Find(v)) return nv;
    if (!Net().Online()) return nullptr;
    uint16_t id;
    do {
        id = (uint16_t)(((Net().MyId() + 1) << 12) | (m_nextId++ & 0x0FFF));
    } while (m_byId.count(id));
    NetVehicle& nv = m_byId[id];
    nv.netId = id;
    nv.veh = v;
    nv.handle = GetVehicleRef(v);
    nv.owner = Net().MyId();
    nv.model = v->ModelIndex();
    nv.lastChangeMs = NowMs();
    m_byPtr[v] = id;
    Announce(nv);
    LOGI("Vehicle %04X (model %d) is now networked", id, nv.model);
    return &nv;
}

VehicleSpawn Vehicles::SpawnOf(const NetVehicle& nv) const {
    CVehicle* v = nv.veh;
    VehicleSpawn sp;
    sp.netId = nv.netId;
    sp.model = nv.model;
    sp.owner = nv.owner;
    sp.pos = v->GetPosition();
    if (CMatrix* m = v->Matrix()) sp.rot = Quat::FromMatrix(*m);
    memcpy(sp.colors, v->Colors(), 4);
    sp.health = v->Health();
    sp.area = TrueArea(v);
    sp.lockState = (uint8_t)v->DoorLock();
    sp.script = nv.createdByUs ? nv.script : v->CreatedBy() == VEHICLE_CREATED_MISSION;
    sp.owned = (Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bHasBeenOwnedByPlayer", 0x02)) & 2) != 0;  // CVehicle::bHasBeenOwnedByPlayer
    sp.extras[0] = Field<int8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_comp1", 0x438)), sp.extras[1] = Field<int8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_comp2", 0x439));  // CVehicle::m_anExtras
    return sp;
}

void Vehicles::Announce(const NetVehicle& nv) {
    Writer w(proto::G_VEH_CREATE);
    SpawnOf(nv).Write(w);
    Net().Send(proto::CH_RELIABLE, w);
}

void Vehicles::Reannounce() {
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && IsVehicleValid(nv.veh)) {
            Announce(nv);
            SendLook(nv);
        }
}

void Vehicles::SendLook(NetVehicle& nv) {
    nv.look = CaptureLook(nv.veh);
    nv.hasLook = true;
    Writer w(proto::G_VEH_STATUS);
    w.U16(nv.netId);
    w.Raw(nv.look.colors, 4);
    for (int16_t u : nv.look.upgrades) w.I16(u);
    w.I8(nv.look.paintjob);
    w.Raw(nv.look.damage, sizeof(nv.look.damage));
    w.Raw(nv.look.bikeTyres, 2);
    w.U8(nv.look.lock);
    Net().Send(proto::CH_RELIABLE, w);
}

void Vehicles::HandleStatus(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    VehicleLook l;
    r.Raw(l.colors, 4);
    for (int16_t& u : l.upgrades) u = r.I16();
    l.paintjob = r.I8();
    r.Raw(l.damage, sizeof(l.damage));
    r.Raw(l.bikeTyres, 2);
    l.lock = r.U8();
    NetVehicle* nv = Find(id);
    if (!r.Ok() || !nv || nv->owner != from) return;
    nv->look = l;
    nv->hasLook = true;
}

// mod shop work done in the owner's game: same parts (models streamed in first), paintjob, colours
void Vehicles::ApplyLook(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    memcpy(v->Colors(), nv.look.colors, 4);
    int h = nv.handle;
    // The parts as a set, in whatever order they come. CVehicle::m_anUpgrades is a list in the order they went on
    // (AddVehicleUpgrade 0x6E3290: where the part it replaces was, else the first free place), and a phone sends them by
    // their place on the car (GET_CURRENT_CAR_MOD): compared place by place, every half second the copy of a phone's
    // tuned car had its parts taken off and others put on, and showed none (08.12)
    auto in = [](const int16_t* list, int16_t m) { return std::find(list, list + 15, m) != list + 15; };
    int16_t had[15];
    memcpy(had, v->Upgrades(), sizeof(had));
    for (int16_t have : had) {
        if (have < 0 || in(nv.look.upgrades, have)) continue;
        Cmd(0x06E8).I(h).I(have).Run();  // REMOVE_VEHICLE_MOD
        // nitro, hydraulics and the stereo stay on the list there (RemoveVehicleUpgrade 0x6DF930 returns early for them)
        for (int slot = 0; slot < 15; ++slot)
            if (v->Upgrades()[slot] == (uint16_t)have) v->Upgrades()[slot] = 0xFFFF;
    }
    for (int16_t want : nv.look.upgrades) {
        if (want < 0 || in((const int16_t*)v->Upgrades(), want)) continue;
        // a part of a mod this game lacks crashes the streamer; IsValidModForVehicle: what a mod shop here offers it
#ifdef _WIN64
        if (!IsValidModel(want) || !IsValidModForVehicleCompat(want, v)) continue;
#else
        if (!IsValidModel(want) || !Call<0x49B010, bool>(want, v)) continue;
#endif
        Cmd(0x06E9).I(want).Run();                          // REQUEST_VEHICLE_MOD
        if (!Cmd(0x06EA).I(want).Run()) continue;           // HAS_VEHICLE_MOD_LOADED: try again next time
        int dummy = 0;
        Cmd(0x06E7).I(h).I(want).Out(&dummy).Run();         // ADD_VEHICLE_MOD
    }
    int pj = -1;
    Cmd(0x0988).I(h).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
    // CVehicle::SetRemap reads the model's four paintjobs at that index, unchecked
    if (nv.look.paintjob >= 0 && nv.look.paintjob < 4 && pj != nv.look.paintjob)
        Cmd(0x06ED).I(h).I(nv.look.paintjob).Run();  // GIVE_VEHICLE_PAINTJOB
    // against the owner's damage last shown, not the live state: the rebuild itself rewrites some of it (a door that
    // cannot be damaged, CAutomobile::SetDoorDamage), and the copy was rebuilt twice a second with parts falling each time
    if (HasDamageManager(v) && (nv.damageOn != v || memcmp(nv.damageShown, nv.look.damage, sizeof(nv.damageShown)))) {
        ApplyDamage(v, nv.look.damage);
        memcpy(nv.damageShown, nv.look.damage, sizeof(nv.damageShown));
        nv.damageOn = v;
    } else if (v->VehicleSubClass() == VEHICLE_TYPE_BIKE) memcpy((uint8_t*)v + BikeTyresOffset(), nv.look.bikeTyres, 2);
    // the lock it had when it became known stayed: a mission car locked then held the partner who got in, after the
    // mission it was opened only in the owner's game (the Savanna of "Cesar Vialpando"); same rule as at the spawn
    v->DoorLock() = nv.look.lock == 2 && !nv.script ? 1 : nv.look.lock;
}

void Vehicles::TakeOwnership(NetVehicle& nv) {
    if (nv.owner == Net().MyId()) return;
    nv.owner = Net().MyId();
    nv.handedUntil = 0, nv.handedTo = 0xFF;  // ours now: the wait for its hand-over would delete it with our player in it
    nv.hasState = false;
    nv.lastChangeMs = NowMs();
    nv.damageOn = nullptr;  // a mirror again later: its owner's damage is rebuilt anew
    Release(nv);
    Writer w(proto::G_VEH_OWNER);
    w.U16(nv.netId);
    w.U8(nv.owner);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Took ownership of vehicle %04X", nv.netId);
}

CVehicle* Vehicles::FindAdoptable(uint16_t model, const CVector& pos) {
    CPoolHeader* pool = VehiclePool();
    if (!pool) return nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* best = nullptr;
    float bestD = 3.0f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (v->ModelIndex() != model || m_byPtr.count(v)) continue;
        if (me && me->InVehicle() && me->Vehicle() == v) continue;
        // only a car generator's (CCarGenerator::DoInternalProcessing makes them PARKED): both games have it at the same
        // spot. A script's car stays its own (released as an ordinary car later, its script lost it and crashed), and the
        // traffic's or a trainer's (RANDOM) is only a look-alike of the other game's car: it was taken over (#16)
        if (v->CreatedBy() != VEHICLE_CREATED_PARKED) continue;
        // a parked car both games have (a car generator's): one with people in it or on the move is this game's traffic,
        // its driver kept driving it against the copy's states
        if (v->Driver() || v->NumPassengers() || v->MoveSpeed().Length() > 0.01f) continue;
        float d = (v->GetPosition() - pos).Length();
        if (d < bestD) {
            bestD = d;
            best = v;
        }
    }
    return best;
}

// The vehicle pool's band between the game's own reserve (CCarCtrl::RemoveCarsIfThePoolGetsFull, 8) and ours held a
// copy back for good (a mission's cars among the last announced). It takes the place of our own empty random car the
// other game has no copy of, out of view, the farthest.
static bool FreeRandomCar() {
    CPoolHeader* pool = VehiclePool();
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* far = nullptr;
    float farD = 0.0f;
    for (int i = 0; pool && me && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (v->CreatedBy() != VEHICLE_CREATED_RANDOM || v->Driver() || v->NumPassengers() || Vehicles::Instance().Find(v) ||
            v->IsTrain() || CallMethod<0x534540, bool>(v))  // CEntity::GetIsOnScreen
            continue;
        if (float d = (v->GetPosition() - me->GetPosition()).Length(); d > farD) farD = d, far = v;
    }
    if (!far) return false;
    LOGD("Vehicle pool full: our empty car %.0f m away makes room for a copy", farD);
    Cmd(0x00A6).I(GetVehicleRef(far)).Run();  // DELETE_CAR
    return true;
}

CVehicle* Vehicles::SpawnMirror(const VehicleSpawn& sp) {
    if (!IsModelLoaded(sp.model)) {
        // streamed in the background, CreateMirror is retried every frame. A request with no flag lasts one streaming
        // update (CStreaming::PurgeRequestList at its end): a mission's car of a model this game had nowhere lost that race
        // for long, and the people in it waited for it ("Running Dog": the Vagos' car, "Mike Toreno": the van and the
        // bikers, 28.10). A script's car goes first.
        RequestCopyModel(sp.model, sp.script);
        return nullptr;
    }
    if (!HasRoom(VehiclePool(), kKeepVehicles, "vehicle") && !FreeRandomCar()) return nullptr;
    // its owner's components (a Picador's surfboard, a convertible's roof up or down): picked as its clump is made
    // (CVehicleModelInfo::ChooseComponent), at random unless asked for (ms_compsToUse, -2: at random). They differed
    // between the two games (27.10).
    auto* comps = (int8_t*)game::ResolveKey(0x8A6458);  // CVehicleModelInfo::ms_compsToUse
    for (int i = 0; i < 2; ++i) comps[i] = sp.extras[i] >= -1 && sp.extras[i] <= 5 ? sp.extras[i] : -2;
    // CREATE_CAR clears the copy's spot of this game's own cars (ClearSpaceForMissionEntity). One of ours it clears gave
    // way to the copy and none keeps it (HandleRemove): two games had their own cars on the same spots of a car park,
    // announced at once, and each one's copy cleared the other's. Every game around kept the cleared ones and announced
    // them again, those copies cleared each other in turn, a hundred cars in 15 s with four players (08.11).
    std::vector<uint16_t> ours;
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && Alive(nv)) ours.push_back(id);
    int handle = -1;
    Cmd(0x00A5).I(sp.model).F(sp.pos.x).F(sp.pos.y).F(sp.pos.z).Out(&handle).Run();  // CREATE_CAR
    comps[0] = comps[1] = -2;  // a model with no components takes none: not left for the next car
    for (uint16_t id : ours)
        if (NetVehicle* nv = Find(id); nv && !Alive(*nv)) nv->gaveWay = true;
    CVehicle* v = GetVehicle(handle);
    if (!v) return nullptr;
    // CREATE_CAR marks the car as held by a script (CVehicle::bIsLocked), and a tow truck or a tractor never hooks such
    // a car (CAutomobile::TowTruckControl, 0x6A4366); a mission's car stays so, as in its owner's game
    if (!sp.script) v->VehicleFlagsLo() &= ~8u;
    // CCarCtrl::CreateCarForScript marks it as a player's own (bHasBeenOwnedByPlayer, 0x4321E7): stealing the other game's
    // traffic was never reported here (#92). As its owner's game has it: a car a player had is no theft.
    if (!sp.script && !sp.owned) Field<uint8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + GAME_FIELD_OFFSET("CVehicle::CVehicleFlags", "bHasBeenOwnedByPlayer", 0x02)) &= ~2u;
    SetVehicleMatrix(v, sp.pos, sp.rot);
    memcpy(v->Colors(), sp.colors, 4);
    v->Health() = sp.health;
    v->AreaCode() = sp.area;
    // a random car locked there does not lock the other player out; a mission's locked car stays shut for him too
    v->DoorLock() = sp.lockState == 2 && !sp.script ? 1 : sp.lockState;
    // the copy of a car the other game made in our view close by: what made it, for the next report of cars out of
    // nowhere (27.10)
    static uint64_t toldMs = 0;
    if (CPlayerPed* me = FindPlayerPed(0); me && NowMs() - toldMs > 10000 && CallMethod<0x534540, bool>(v)) {  // GetIsOnScreen
        if (float d = (sp.pos - me->GetPosition()).Length(); d < 25.0f) {
            toldMs = NowMs();
            LOGI("A copy of the other game's car (model %d) appeared %.0f m away in view", sp.model, d);
        }
    }
    return v;
}

void Vehicles::HandleCreate(uint8_t from, Reader& r) {
    VehicleSpawn sp;
    // a car is announced by its own game alone (Announce): one naming another owner handed that player a car of the
    // sender's making, or ours a copy that was "our own" from its first frame
    if (!sp.Read(r) || from == Net().MyId() || sp.owner != from) return;
    if (!core::IsPlayerReady()) return;
    if (NetVehicle* existing = Find(sp.netId)) {
        // announced again: its owner may have changed. Not a car of ours or another model: the id came twice (a game
        // that started over counts its ids from the start), and it handed our car to the other player.
        if (IsMirror(*existing) && existing->model == sp.model && existing->owner != sp.owner) {
            existing->owner = sp.owner;
            existing->hasState = false;  // its new owner's clock is another one (HandleOwner)
            existing->handedUntil = 0, existing->handedTo = 0xFF;
        }
        return;
    }
    if (!IsVehicleModel(sp.model)) {
        LOGW("Vehicle %04X has an unknown model %d", sp.netId, sp.model);
        return;
    }
    if (CreateMirror(sp)) m_pending.erase(sp.netId);
    else m_pending[sp.netId] = sp;
}

// a player rides in it, or it is a script's (a mission's blips and gunners go by its copy): shown wherever it is
static bool ShownAnywhere(uint16_t netId, bool script) {
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.mode != RemotePlayer::Mode::OnFoot && rp.vehNetId == netId) return true;
    return script;
}

bool Vehicles::CreateMirror(const VehicleSpawn& sp) {
    if (Find(sp.netId)) return true;  // announced again meanwhile and made already
    // The car another game handed to this one's owner a moment ago (HandleHandover): ours of it stays as it stands, under
    // its new number. Deleted at the hand-over and made again by this announcement, it vanished and came back in front of
    // our player (three or four players, 10.11 audit).
    NetVehicle* handed = nullptr;
    float handedD = 12.0f;
    for (auto& [id, old] : m_byId) {
        if (!old.handedUntil || old.handedTo != sp.owner || old.model != sp.model || !Alive(old)) continue;
        if (float d = (old.veh->GetPosition() - sp.pos).Length(); d < handedD) handedD = d, handed = &old;
    }
    if (handed) {
        NetVehicle nv = *handed;
        uint16_t was = nv.netId;
        m_byId.erase(was);
        nv.netId = sp.netId;
        nv.owner = sp.owner;
        nv.script = sp.script;
        nv.hasState = false;  // its new owner's clock is another one
        nv.handedUntil = 0, nv.handedTo = 0xFF;
        m_byPtr[nv.veh] = sp.netId;
        m_byId[sp.netId] = nv;
        LOGI("Vehicle %04X (model %d) is the one player %d was handed (%04X here): ours stays", sp.netId, sp.model, sp.owner, was);
        return true;
    }
    if (!ShownAnywhere(sp.netId, sp.script) && FarFromUs(sp.pos, sp.area, kTrafficIn)) return false;  // waits in m_pending
    bool adopted = false;
    CVehicle* v = FindAdoptable(sp.model, sp.pos);
    if (v) {
        adopted = true;
        SetVehicleMatrix(v, sp.pos, sp.rot);
        memcpy(v->Colors(), sp.colors, 4);  // the same parked car can have other random colours here
        v->Health() = sp.health;
    } else {
        v = SpawnMirror(sp);
    }
    if (!v) return false;
    NetVehicle& nv = m_byId[sp.netId];
    nv.netId = sp.netId;
    nv.veh = v;
    nv.handle = GetVehicleRef(v);
    nv.owner = sp.owner;
    nv.model = sp.model;
    nv.createdByUs = !adopted;
    nv.script = sp.script;
    if (adopted) Protect(nv);
    SetApart(nv, nv.script && OwnSchool());  // now: a frame of it inside our lesson's car is enough
    m_byPtr[v] = sp.netId;
    LOGI("Vehicle %04X (model %d) %s for player %d", sp.netId, sp.model, adopted ? "adopted" : "created", sp.owner);
    return true;
}

void Vehicles::Forget(uint16_t netId, bool deleteVehicle) {
    auto it = m_byId.find(netId);
    if (it == m_byId.end()) return;
    NetVehicle& nv = it->second;
    if (deleteVehicle && Alive(nv) && IsVehicleValid(nv.veh)) {  // by its handle: another car may stand in its pool slot
        // a deleted car takes its occupants along: the other player's character gets out first
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.ped && IsPedValid(rp.ped) && rp.ped->InVehicle() && rp.ped->Vehicle() == nv.veh) {
                CVector p = rp.ped->GetPosition();
                Cmd(0x0362).I(rp.pedHandle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            }
        StopEntering(nv.veh);
        Cmd(0x00A6).I(GetVehicleRef(nv.veh)).Run();  // DELETE_CAR
    }
    Unlink(nv.veh, netId);
    m_byId.erase(it);
}

// A mirror is the other game's car: this game's population and scripts leave it alone (a car of the population taken
// over by the other player was deleted here as soon as this player got far, with the other player's character in it).
void Vehicles::Protect(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    if (!IsVehicleValid(v) || v->CreatedBy() == VEHICLE_CREATED_MISSION) return;
    if (!nv.createdByUs && !nv.origBy) nv.origBy = v->CreatedBy();
    SetVehicleCreatedBy(v, VEHICLE_CREATED_MISSION);
}

// Ours again: what it was in this game before, and a mirror spawned here an ordinary car (a script's car of the other
// game stays a mission car: dropping it here would make the owner drop it in the middle of its mission)
void Vehicles::Release(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    if (IsVehicleValid(v)) {
        SetApart(nv, false);
        if (nv.noCollision) v->Flags() |= 1u;  // CEntity::m_bUsesCollision
    }
    nv.noCollision = false;
    // ours now: with the nitro flag and no bottle its own NitrousControl would show flames that never go out
    if (nv.nosForced && IsVehicleValid(v) && !HasNitroBottle(v)) {
        Field<uint32_t>(v, GAME_FIELD_OFFSET("CVehicle", "hFlagsLocal", 0x38C)) &= ~0x80000u;
#ifdef _WIN64
        StopNitroCompat(v);
#else
        CallMethod<0x6A3E60>(v);  // CAutomobile::StopNitroEffect
#endif
    }
    nv.nosForced = false;
    if (nv.crashProofHere && IsVehicleValid(v)) v->PhysicalFlags() &= ~CPhysical::PF_COLLISION_PROOF;
    nv.crashProofHere = false;
    uint8_t by = nv.createdByUs ? (nv.script ? VEHICLE_CREATED_MISSION : VEHICLE_CREATED_RANDOM) : nv.origBy;
    if (IsVehicleValid(v) && by && v->CreatedBy() != by && !ScriptHolds(v)) SetVehicleCreatedBy(v, by);
    nv.origBy = 0;
}

// Both players at one school: each game's script puts its lesson's car on one spot, and the copy of the other game's
// stood inside it. The two threw each other about, burnt or blew up, or the lesson failed. While our player
// is at a school a car the other game's script holds is not here: not drawn and touched by nothing, so its cones stay up
// for the lesson here too. With no collision it has no gravity either (CPhysical::ApplyGravity): the states carry it.
void Vehicles::SetApart(NetVehicle& nv, bool on) {
    if (on == nv.apart) return;
    nv.apart = on;
    if (on) nv.veh->Flags() &= ~0x81u;  // CEntity: m_bUsesCollision, m_bIsVisible
    else nv.veh->Flags() |= nv.noCollision ? 0x80u : 0x81u;
    LOGI("Vehicle %04X (model %d) of the other game: %s", nv.netId, nv.model, on ? "not here (our school or mod shop)" : "back");
}

// Two players who drove into a mod shop together: each game moves its own car to the one spot of the shop's room
// (CARMOD1-3, an interior's area), and the copy of the other one's car stood inside ours there: the two flew up or turned
// over (10.11). While our player drives at the shop's menu (its fixed camera, our car in that room), a car of the other
// game in the same room is not here, as at a school. A stadium's race in an interior keeps them both: no fixed camera.
static bool InShopWithUs(CVehicle* v) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* ours = me && me->InVehicle() ? me->Vehicle() : nullptr;
    if (!ours || ours == v || ours->Driver() != me || ours->AreaCode() == 0 || cam::Mode() != 15) return false;  // MODE_FIXED
    return v->AreaCode() == ours->AreaCode() && (v->GetPosition() - ours->GetPosition()).Length() < 12.0f;
}

// A car of the other game this player took, left by the door that player went in at: that game keeps its own instance for
// its player's way out (KeepCarWhileInside). Let go here it was two cars: that game announced its instance on top of ours as
// soon as we stood by it (found 04.11).
static bool ByTheirDoor(CVehicle* v) {
    CVector p = v->GetPosition();
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.state.area != 0 && rp.streetPos.x != 0.0f && TrueArea(v) == 0 && (rp.streetPos - p).Length() < kTrafficOut)
            return true;
    return false;
}

// The owner let the vehicle go: a mirror spawned here goes too (unless this player sits in it), an instance this game had
// before (adopted, or ours until the other player took it) is this game's again, a script's car its script's.
void Vehicles::Drop(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    if (!nv) return;
    CPlayerPed* me = FindPlayerPed(0);
    bool inside = me && me->InVehicle() && me->Vehicle() == nv->veh;
    bool gone = nv->createdByUs && !inside;
    if (!gone) Release(*nv);
    Forget(netId, gone);
}

std::vector<uint16_t> Vehicles::ClearMirrors(const CVector& at, float radius) {
    std::vector<uint16_t> ids;
    // only where the mission puts its own: a clear of 500 or 1000 m took cars the other players had parked across the
    // town, and out of their safe house garages too (issue #69: "the cars vanish")
    radius = std::min(radius, 60.0f);
    for (auto& [id, nv] : m_byId) {
        CVehicle* v = nv.veh;
        // one the mission took for itself stays (CESAR1 stores the lowrider the partner drives, $8788: deleted here, the
        // mission saw it wrecked and never faded the screen back in)
        if (!IsMirror(nv) || nv.script || !IsVehicleValid(v) || v->Driver() || ScriptHolds(v)) continue;
        bool empty = true;
        for (int i = 0; i < 8; ++i) empty = empty && !v->Passengers()[i];
        CVector p = v->GetPosition(), d = p - at;
        if (empty && d.x * d.x + d.y * d.y < radius * radius && !Call<0x448900, bool>(&p))  // CGarages::IsPointWithinHideOutGarage
            ids.push_back(id);
    }
    for (uint16_t id : ids) Forget(id, true);
    return ids;
}

// the owner's side of ClearMirrors: what the host's copy no longer has goes here too, as the area's ordinary cars went
void Vehicles::HandleClear(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    for (uint8_t i = 0; i < n && r.Ok() && from == Net().HostId(); ++i) {
        uint16_t id = r.U16();
        NetVehicle* nv = r.Ok() ? Find(id) : nullptr;
        if (!nv || IsMirror(*nv) || !IsVehicleValid(nv->veh)) continue;
        if (nv->veh->Driver() || HasPlayerInside(nv->veh)) {  // got in meanwhile: the host gets its copy back
            Announce(*nv);
            continue;
        }
        LOGI("Vehicle %04X (model %d) cleared away by the host's mission", id, nv->model);
        StopEntering(nv->veh);
        Cmd(0x00A6).I(nv->handle).Run();  // DELETE_CAR: its removal goes out with the other vanished ones (Update)
    }
}

void Vehicles::ForgetOwnedBy(uint8_t owner) {
    std::vector<uint16_t> ids;
    for (auto& [vid, nv] : m_byId)
        if (nv.owner == owner) ids.push_back(vid);
    for (auto it = m_pending.begin(); it != m_pending.end();) it = it->second.owner == owner ? m_pending.erase(it) : std::next(it);
    for (uint16_t vid : ids) Drop(vid);
}

// Its owner deleted an ordinary car by this game's player: after the host's death its game clears the streets, and a
// police car could not go to this game (its crew changes games only to chase): it vanished in front of the player. It
// stays as this game's car, with whoever sits in it (Peds keeps them), as on a hand-over. A mission's or a wreck still goes,
// and so does an aircraft: a police helicopter kept here hung in the air with no police AI to fly it.
bool Vehicles::KeepsWhenDeleted(const NetVehicle& nv) const {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = nv.veh;
    if (!me || !IsMirror(nv) || !IsVehicleValid(v) || nv.script || v->Status() == STATUS_WRECKED || ScriptHolds(v)) return false;
    // the host's mission clears the ground of its scene (CLEAR_AREA of the lowrider contest): a car kept here came
    // back there as ours, into the middle of it
    if (!Net().IsHost() && HostMissionRecent(0)) return false;
    int type = v->VehicleSubClass();
    bool aircraft = type == VEHICLE_TYPE_HELI || type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_FHELI || type == VEHICLE_TYPE_FPLANE;
    constexpr float kNear = 80.0f;
    if (aircraft || type == VEHICLE_TYPE_TRAIN || v->AreaCode() != me->AreaCode() || (v->GetPosition() - me->GetPosition()).Length() >= kNear)
        return false;
    // One game keeps it: the host's if its player is by it, between the others the lowest id's (as HandleOwner), the rest
    // get its announcement. Each of three games by a car kept it and announced it as its own, their copies on one spot (08.11).
    for (auto& [id, rp] : Players::Instance().All())
        if (id != nv.owner && !Net().IsHost() && (id == Net().HostId() || id < Net().MyId()) && rp.hasState &&
            NowMs() - rp.stateRecvMs < 1500 && rp.state.area == v->AreaCode() && (rp.state.pos - v->GetPosition()).Length() < kNear)
            return false;
    return true;
}

void Vehicles::HandleRemove(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    bool gaveWay = r.U8() != 0;  // the copy of another game's car took its spot there (SpawnMirror): that car stands here
    if (!r.Ok()) return;
    m_pending.erase(id);
    NetVehicle* nv = Find(id);
    if (!nv || nv->owner != from) return;
    CPlayerPed* me = FindPlayerPed(0);
    // gone from its owner's game inside a safe house's garage: the host's store holds it now (a door shut on it, or the
    // host kept the partner's car). Kept here as this game's own, it stood there twice, filled the garage and came back
    // out of it again and again (CJ's garage, 28.10).
    if (CVehicle* v = nv->veh; IsVehicleValid(v) && !(me && me->InVehicle() && me->Vehicle() == v) && !ScriptHolds(v)) {
        CVector p = v->GetPosition();
        if (Call<0x448900, bool>(&p)) {  // CGarages::IsPointWithinHideOutGarage
            LOGI("Vehicle %04X (model %d): its owner put it away in a garage: gone here too", id, nv->model);
            return Forget(id, true);
        }
    }
    if (gaveWay) LOGI("Vehicle %04X (model %d): it gave way to the copy of another player's car there: gone", id, nv->model);
    else if (KeepsWhenDeleted(*nv)) {
        LOGI("Vehicle %04X (model %d): its owner deleted it by us: kept", id, nv->model);
        return TakeOver(*nv, from);
    }
    // Its owner deleted it with our player riding inside ("Home Invasion" deletes the van at the lockup): ours stayed in
    // it as its own car, jammed in a garage door that is shut here, and fell through the floor. Out next to its owner's
    // player, the mission put that one where the scene goes on; still in the van in its last state, it is about to be
    // put there (the van out of reach of the end's scene left the partner in the lockup, not watching it).
    if (me && IsVehicleValid(nv->veh) && me->InVehicle() && me->Vehicle() == nv->veh && nv->veh->Driver() != me) {
        CVector p = nv->veh->GetPosition();
        if (const RemotePlayer* rp = Players::Instance().Get(from); rp && rp->hasState && (rp->state.pos - p).Length() < 100.0f)
            p = rp->state.pos + CVector{1.0f, 0.0f, 0.0f};
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
        LOGI("Vehicle %04X: its owner deleted it with us inside: out by its player", id);
    }
    Drop(id);
}

// An ordinary car of this game (traffic, a parked one) the other player is at while this game's player is far: this
// game would drop it soon (CCarCtrl removes cars beyond its player's reach) and it vanished in front of the other player.
// The other game takes it over with whoever sits in it, as its own, and this game's one goes.
static bool CanGiveAway(CVehicle* v) {
    uint8_t by = v->CreatedBy();
    if ((by != VEHICLE_CREATED_RANDOM && by != VEHICLE_CREATED_PARKED) || v->Status() == STATUS_WRECKED ||
        Field<CVehicle*>(v, GAME_FIELD_OFFSET("CVehicle", "m_pTowingVehicle", 0x4C4)) || Field<CVehicle*>(v, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)) ||  // towing or towed: the pair stays together
        !CallMethod<0x6D1180, bool>(v) ||                             // CVehicle::CanBeDeleted: the engine's own test
        CallMethod<0x534540, bool>(v) || ScriptHolds(v))               // CEntity::GetIsOnScreen: it does not vanish in view
        return false;
    CPed* seats[9] = {v->Driver()};
    for (int i = 0; i < 8; ++i) seats[i + 1] = v->Passengers()[i];
    for (CPed* p : seats) {  // its occupants go along: only this game's own passers-by the other game knows
        NetPed* np = p ? Peds::Instance().Find(p) : nullptr;
        if (p && (p->IsPlayer() || Players::Instance().FindByPed(p) || !np || np->owner != Net().MyId() ||
                  p->CreatedBy() != 1 /* PED_GAME */ || !Peds::Instance().CanGiveAwayType(*np)))
            return false;
    }
    return true;
}

void Vehicles::GiveAway(NetVehicle& nv, uint8_t to) {
    CVehicle* v = nv.veh;
    CPed* seats[9] = {v->Driver()};
    for (int i = 0; i < 8; ++i) seats[i + 1] = v->Passengers()[i];
    for (CPed* p : seats)  // the peds first: the car's message drives them on
        if (NetPed* np = p ? Peds::Instance().Find(p) : nullptr) Peds::Instance().GiveAway(np->netId, to);
    Writer w(proto::G_VEH_HANDOVER);
    w.U16(nv.netId);
    w.U8(to);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Vehicle %04X (model %d) handed over to player %d", nv.netId, nv.model, to);
    Forget(nv.netId, true);
}

bool Vehicles::QueueGiveAway(CVehicle* v, uint8_t to) {
    NetVehicle* nv = Find(v);
    if (!nv || IsMirror(*nv) || !CanGiveAway(v)) return false;
    m_giveAway[v] = to;
    return true;
}

void Vehicles::HandleHandover(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t to = r.U8();
    if (!r.Ok()) return;
    m_pending.erase(id);
    NetVehicle* nv = Find(id);
    if (!nv) return;
    if (nv->owner != from) {  // this game took it just before: the giver deleted its own, it gets this one back
        if (nv->owner == Net().MyId() && IsVehicleValid(nv->veh)) Announce(*nv);
        return;
    }
    if (to != Net().MyId() || !IsVehicleValid(nv->veh)) {
        // to a third player: that game announces it as its own in a moment, and ours waits for it (CreateMirror)
        if (to != Net().MyId() && IsVehicleValid(nv->veh) && Net().Peers().count(to)) {
            nv->handedUntil = NowMs() + 1500, nv->handedTo = to;
            return;
        }
        return LeftByAll(id);
    }
    TakeOver(*nv, from);
}

// Its owner gave it away and no game has it: gone, as it went there. With our player sitting in it it is this game's
// car from now on: deleted, it took the player along (three or four players, 18.11 audit).
void Vehicles::LeftByAll(uint16_t id) {
    NetVehicle* nv = Find(id);
    CPlayerPed* me = FindPlayerPed(0);
    if (nv && me && me->InVehicle() && me->Vehicle() == nv->veh) return Drop(id);
    Forget(id, true);
}

void Vehicles::TakeOver(NetVehicle& nv, uint8_t from) {
    CVehicle* v = nv.veh;
    int h = nv.handle;
    uint16_t id = nv.netId;
    Release(nv);  // a mirror's collision proof stayed on the car, and this game's own traffic never took crash damage
    if (!ScriptHolds(v)) SetVehicleCreatedBy(v, VEHICLE_CREATED_RANDOM);  // this game's traffic now
    if (CPed* driver = v->Driver(); driver && !driver->IsPlayer() && !Players::Instance().FindByPed(driver)) {
        Cmd(0x00A8).I(h).Run();           // CAR_WANDER_RANDOMLY
        Cmd(0x00AD).I(h).F(12.0f).Run();  // SET_CAR_CRUISE_SPEED
        Cmd(0x00AE).I(h).I(0).Run();      // SET_CAR_DRIVING_STYLE: stops for cars and lights
    }
    Forget(id, false);
    LOGI("Vehicle %04X (model %d) taken over from player %d", id, (int)v->ModelIndex(), from);
}

void Vehicles::HandleSync(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    VehicleState st;
    if (!st.Read(r)) return;
    ApplyDriverState(from, id, st);
}

void Vehicles::ApplyDriverState(uint8_t from, uint16_t netId, const VehicleState& st) {
    NetVehicle* nv = Find(netId);
    if (auto it = nv ? m_pending.end() : m_pending.find(netId); it != m_pending.end() && it->second.owner == from)
        it->second.pos = st.pos, it->second.rot = st.rot;  // held back by FarFromUs: it comes where it is then
    if (!nv || nv->owner != from) return;
    if (nv->hasState && (int32_t)(st.time - nv->lastTime) < 0) return;
    if ((st.flags ^ (nv->hasState ? nv->state.flags : 0)) & VehicleState::F_HORN)
        LOGD("Vehicle %04X: horn %s", netId, (st.flags & VehicleState::F_HORN) ? "on" : "off");
    if ((st.extras ^ (nv->hasState ? nv->state.extras : 0)) & VehicleState::X_LIGHT)
        LOGD("Vehicle %04X: searchlight %s", netId, (st.extras & VehicleState::X_LIGHT) ? "on" : "off");
    nv->lastTime = st.time;
    nv->state = st;
    nv->hasState = true;
    nv->recvMs = NowMs();
    stateage::Arrived(nv->clock, st.time, nv->recvMs);
}

void Vehicles::HandleOwner(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t owner = r.U8();
    if (!r.Ok()) return;
    NetVehicle* nv = Find(id);
    auto pending = nv ? m_pending.end() : m_pending.find(id);
    // Its owner gives it to whoever it names, any other game only takes it for itself: a game naming a third one made a
    // car "ours" here while its real owner still drove it
    if (uint8_t was = nv ? nv->owner : pending != m_pending.end() ? pending->second.owner : from; owner != from && was != from) return;
    if (pending != m_pending.end()) pending->second.owner = owner;
    if (!nv) return;
    CPlayerPed* me = FindPlayerPed(0);
    bool iDrive = me && nv->veh && me->InVehicle() && me->Vehicle() == nv->veh && nv->veh->Driver() == me;
    if (iDrive && owner != Net().MyId()) {
        // the host keeps it (the server makes any player the host, player 1 too), between others the lower id
        bool theyKeep = from == owner && !Net().IsHost() && (owner == Net().HostId() || owner < Net().MyId());
        if (!theyKeep) {
            // we are driving it right now: keep ownership, tell the others again
            Writer w(proto::G_VEH_OWNER);
            w.U16(id);
            w.U8(Net().MyId());
            Net().Send(proto::CH_RELIABLE, w);
            return;
        }
        // It drives it too, in its game (both took the seat at once, or it pulled us out and our game never saw it).
        // Each kept answering the other's claim while both drove, each showed the other standing frozen beside the car.
        // Our player gives way and sits beside it if there is room.
        int h = GetPedRef(me);
        CVector p = me->GetPosition();
        Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        if (SeatOrAny(nv->veh, 0) == 0 && !nv->veh->Passengers()[0])
            Cmd(0x0430).I(h).I(nv->handle).I(0).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        LOGI("Vehicle %04X: player %d drives it as well, ours gives way", id, owner);
    }
    bool wasMine = nv->owner == Net().MyId();
    nv->owner = owner;
    nv->handedUntil = 0, nv->handedTo = 0xFF;  // another game has it under this number: nothing to wait for
    nv->hasState = false;
    if (owner == Net().MyId()) {
        Release(*nv);
    } else if (wasMine) {
        nv->heldHere = IsVehicleValid(nv->veh) && ScriptHolds(nv->veh);
        Protect(*nv);
    }
}

// The script that held this car here let go (its mission ended): the owner's copy, kept a mission car for it, is an
// ordinary car again (else it never went away and stood twice when announced again)
void Vehicles::HandleScriptFree(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    NetVehicle* nv = r.Ok() ? Find(id) : nullptr;
    if (!nv || IsMirror(*nv) || !IsVehicleValid(nv->veh)) return;
    nv->script = false;
    if (nv->createdByUs && nv->veh->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(nv->veh))
        SetVehicleCreatedBy(nv->veh, VEHICLE_CREATED_RANDOM);
}

// The parts a driver moves: nozzles, hoists and forks (m_wMiscComponentAngle), the landing gear, a turret. Nothing ticks
// them on a vehicle without a player's status, so the owner's values stand here.
void ApplyParts(CVehicle* v, const VehicleState& st) {
    // only what this vehicle has as well (VehicleState::Capture's rules): a net id that meant another vehicle here wrote
    // a plane's gear (CPlane::SetGearUp) or a tank's turret into a bike or a boat
    int type = v->VehicleSubClass(), model = v->ModelIndex();
    if ((st.extras & VehicleState::X_BIKE) && (type == VEHICLE_TYPE_BIKE || type == VEHICLE_TYPE_BMX)) {
        Field<float>(v, GAME_FIELD_OFFSET("CBike", "RideAnimData", 0x640) + GAME_FIELD_OFFSET("CRideAnimData", "m_fLeanAngle", 0x08)) = Field<float>(v, GAME_FIELD_OFFSET("CBike", "RideAnimData", 0x640) + GAME_FIELD_OFFSET("CRideAnimData", "m_fDesiredLeanAngle", 0x0C)) = st.lean;  // LeanAngle, DesiredLeanAngle: as its owner shows it
        Field<float>(v, GAME_FIELD_OFFSET("CBike", "RideAnimData", 0x640) + GAME_FIELD_OFFSET("CRideAnimData", "m_fLeanFwd", 0x10)) = st.leanFwd;                          // LeanFwd
        // its rider stands up on the pedals as the owner's does: the copy's status counts no taps, it only sat (#9).
        // A motorbike (CBike) has no such field: the object ends before it
        if (type == VEHICLE_TYPE_BMX) Field<float>(v, GAME_FIELD_OFFSET("CBmx", "m_fControlPedaling", 0x818)) = (st.flags & VehicleState::F_SPRINT) ? 10.0f : 0.0f;
    }
    if ((st.extras & VehicleState::X_MISC) && (type <= VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_TRAILER))
        Field<uint16_t>(v, GAME_FIELD_OFFSET("CAutomobile", "m_nSuspensionHydraulics", 0x86C)) = st.misc;
    if ((st.extras & VehicleState::X_GEAR) && type == VEHICLE_TYPE_PLANE) {
        float& gear = Field<float>(v, GAME_FIELD_OFFSET("CPlane", "m_fLGearAngle", 0x9CC));
        if (st.gear >= 1.0f && gear < 1.0f) CallMethod<0x6CAC20>(v);         // CPlane::SetGearUp: no wheels
        else if (st.gear == 0.0f && gear != 0.0f) CallMethod<0x6CAC70>(v);  // CPlane::SetGearDown
        gear = st.gear;
        Field<float>(v, GAME_FIELD_OFFSET("CPlane", "m_fThrottleControl", 0x994)) = std::clamp(st.gas - st.brake, -1.0f, 1.0f);  // m_fAccelerationBreakStatus: jet flames
    }
    if ((st.extras & VehicleState::X_TURRET) && (model == 432 || model == 601 || model == 407)) {
        Field<float>(v, GAME_FIELD_OFFSET("CAutomobile", "GunOrientation", 0x94C)) = st.turretYaw;
        Field<float>(v, GAME_FIELD_OFFSET("CAutomobile", "GunElevation", 0x950)) = st.turretPitch;
    }
}

// Hydraulics of a car a remote player drives. Its game keeps the wheel heights only while computing them from the
// right stick, so they are computed here from his stick the same way; a mirror has the mission-car status for which
// CAutomobile::HydraulicControl takes them from CVehicle::m_aSpecialHydraulicData (4 slots for the whole game).
void ApplyHydraulics(CVehicle* v, const VehicleState& st) {
    if (v->VehicleSubClass() != VEHICLE_TYPE_AUTOMOBILE || !(Field<uint32_t>(v, GAME_FIELD_OFFSET("CVehicle", "hFlagsLocal", 0x38C)) & 0x20000)) return;  // bHydraulicInst
    RemotePlayer* rp = v->Driver() ? Players::Instance().FindByPed(v->Driver()) : nullptr;
    if (!rp) return;
    const PadState& pad = rp->state.pad;
    float wheel[4] = {1, 1, 1, 1};  // front left, rear left, front right, rear right; all up while the jump is held
    if (!(pad.buttons & PadState::B_SHOCKR)) {
        float lr = pad.rx, ud = pad.ry;
        float jump = std::sqrt(ud * ud + lr * lr) * 1.5f / 128.0f, a = std::atan2(lr, ud) - 0.7853982f;
        float rr = std::cos(a) * jump, fr = std::sin(a) * jump;
        wheel[0] = std::max(0.0f, -rr);
        wheel[1] = std::max(0.0f, -fr);
        wheel[2] = std::max(0.0f, fr);
        wheel[3] = std::max(0.0f, rr);
    }
    bool active = st.misc != 0 || wheel[0] + wheel[1] + wheel[2] + wheel[3] > 0.0f;
    int8_t slot = Field<int8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nSpecialColModel", 0x48B));  // CVehicle::m_vehicleSpecialColIndex
    if (active && slot < 0 && CallMethod<0x6DF3D0, bool>(v)) slot = Field<int8_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_nSpecialColModel", 0x48B));  // GetSpecialColModel
    if (slot >= 0 && slot < 4) memcpy((void*)(game::ResolveKey(0xC1CB60) + (uintptr_t)slot * GAME_CLASS_SIZE("tHydraulicData", 0x28) + GAME_FIELD_OFFSET("tHydraulicData", "aScriptControl", 0x18)), wheel, sizeof(wheel));
}

void Vehicles::ApplyMirror(NetVehicle& nv, float dt) {
    if (!nv.hasState) return;
    CVehicle* v = nv.veh;
    const VehicleState& st = nv.state;
    CPlayerPed* me = FindPlayerPed(0);

    if (nv.heldHere && !ScriptHolds(v)) {  // the script here let go of it (its mission ended): the owner may drop it
        nv.heldHere = false;
        Writer w(proto::G_VEH_SCRIPT_FREE);
        w.U16(nv.netId);
        Net().Send(proto::CH_RELIABLE, w);
    }
    if (v->CreatedBy() != VEHICLE_CREATED_MISSION) Protect(nv);  // a script let it go meanwhile (its mission ended)
    // A crash dents and burns a car in its owner's game. Here one heavy hit (a Rhino's ram counts 15 times) blew the copy
    // up at once (CAutomobile::VehicleDamage), its people died here with it, and the wreck stayed while the car drove on.
    if (!(v->PhysicalFlags() & CPhysical::PF_COLLISION_PROOF)) {
        v->PhysicalFlags() |= CPhysical::PF_COLLISION_PROOF;
        nv.crashProofHere = true;
    }
    // burnt out: only where it lies is followed. Each game's blast throws the wreck its own way, and the copy stayed
    // where its own blast threw it (cars on their roofs here, on their wheels there)
    bool wreck = v->Status() == STATUS_WRECKED;
    if (!wreck && (st.flags & VehicleState::F_WRECKED)) {
        Cmd(0x020B).I(nv.handle).Run();  // EXPLODE_CAR: it blew up in the owner's game
        return;
    }
    // "Robbing Uncle Sam" loads its van through a hollow object in the van's place, the van's collision off and the van
    // frozen (FAKE_MULE_COL). The object's copy stood solid inside a copy that still collided and pushed it away, the boxes
    // on it left in the air where the van really was (04.11).
    if (bool off = (st.flags & VehicleState::F_NO_COLLISION) != 0; off != nv.noCollision) {
        nv.noCollision = off;
        if (off) v->Flags() &= ~1u;  // CEntity::m_bUsesCollision
        else if (!nv.apart) v->Flags() |= 1u;
    }
    // towed in its owner's game: hooked here to the copy of its tower too. A tow truck or a tractor hooks a car only by
    // its driver's pad (CAutomobile::TowTruckControl); linked, the two stop colliding and the hoist holds it up
    CVehicle* tower = nullptr;
    if (!wreck && (st.extras & VehicleState::X_TOW))
        if (NetVehicle* tn = Find(st.tower); tn && tn->veh != v && IsVehicleValid(tn->veh)) tower = tn->veh;
    if (tower && !Field<CVehicle*>(v, GAME_FIELD_OFFSET("CVehicle", "m_pTowingVehicle", 0x4C4)) && !Field<CVehicle*>(tower, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)))  // m_pTowingVehicle, m_pVehicleBeingTowed
        if (CallVirtual<61, bool>(v, tower, false))                                 // CVehicle::SetTowLink (vtable +0xF4)
            LOGD("Vehicle %04X hooked to %04X here", nv.netId, st.tower);
    // a remote player (or nobody) drives it: no local pad input must reach this vehicle. A trailer keeps its own
    // status: an abandoned one looks for a cab to hitch (CTrailer::ScanForTowLink), whoever's game that cab is in.
    // A towed one keeps STATUS_IS_TOWED: with any other its ProcessControl breaks the link (0x6B32A7)
    if (!wreck && v->Driver() != me && v->VehicleSubClass() != VEHICLE_TYPE_TRAILER && !tower) v->SetStatus(STATUS_PHYSICS);

    // Struck by our player's car: driven to its owner's place each frame, the copy stood like a wall in the car's way and
    // stopped it (27.10), its owner's game learning of the hit only from its copy of our car. For a moment
    // after a touch it goes by the hit here as a car of this game would, then eases back to where its owner has it.
    if (CVehicle* mine = me && me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me ? me->Vehicle() : nullptr;
        mine && mine != v && !HasPlayerInside(v) && !Aircraft(v) &&
        (CallMethod<0x543540, bool>(v, mine) || CallMethod<0x543540, bool>(mine, v)))  // CPhysical::GetHasCollidedWith
        nv.bumpMs = NowMs();
    uint64_t sinceBump = NowMs() - nv.bumpMs;

    // Our player rides in it: its camera is on this copy, and the age counted from each state's arrival shook the copy
    // with every state that came late (#84: a passenger's camera in another player's car). The age by the state's own
    // clock there (StateAge.h); every other copy as before.
    bool ridden = me && me->InVehicle() && me->Vehicle() == v;
    float age = ridden ? stateage::Age(nv.clock, st.time, NowMs(), 0.3f) : std::min(0.3f, (float)(NowMs() - nv.recvMs) / 1000.0f);
    CVector target = st.pos + st.vel * age;
    // the turn as far on as the position: pulled back each frame to where the state left it, a car spun on the spot
    // (W+S, a donut) turned slower here and jerked back with every state (issue #22)
    Quat targetRot = Quat::Turned(st.rot, st.turn, age);
    CVector cur = v->GetPosition();
    CVector err = target - cur;
    float dist = err.Length();
    bool resting = st.vel.Length() < 0.05f && dist < 0.15f;
    // no ground under it in this game (its collision is not loaded here): physics would drop it through the map,
    // so it stands exactly where its owner has it
    if (NowMs() - nv.groundCheckMs > 250) {
        nv.groundCheckMs = NowMs();
        bool found = false;
        Call<0x5696C0, float>(target.x, target.y, target.z + 2.0f, &found, (CEntity**)nullptr);  // FindGroundZFor3DCoord
        nv.groundless = !found;
    }
    if (v->PhysicalFlags() & CPhysical::PF_CARRIED_BY_ROPE) {
        // on the magnet of our player's helicopter (#202): its hook carries the copy as it flies, and its own game hangs
        // the car on that game's rope of our helicopter
    } else if (nv.groundless) {
        SetVehicleMatrix(v, target, targetRot);
        v->MoveSpeed() = CVector{};
        v->TurnSpeed() = CVector{};
    } else if (dist > 10.0f) {
        SetVehicleMatrix(v, target, targetRot);
        v->MoveSpeed() = st.vel * (1.0f / 50.0f);
        v->TurnSpeed() = st.turn * (1.0f / 50.0f);
    } else if (sinceBump < 600) {
        // the hit's own motion, this game's physics
    } else if (!resting) {
        bool easing = sinceBump < 2000;  // back from a hit: slowly
        CVector cmd = st.vel + err * (easing ? 1.5f : 4.0f);  // converge in ~1/4 s
        v->MoveSpeed() = cmd * (1.0f / 50.0f);
        v->TurnSpeed() = st.turn * (1.0f / 50.0f);
        if (CMatrix* m = v->Matrix()) {
            Quat q = Quat::Slerp(Quat::FromMatrix(*m), targetRot, std::min(1.0f, dt * (easing ? 3.0f : 12.0f)));
            q.ToMatrix(*m);
            CallMethod<0x446F90>(v);
        }
    }
    if (wreck) return;
    // Under 250 health a car burns and blows up 5 s later by its own timer: the copy went up apart from its owner's car
    // (often still driving) and stayed a wreck. It burns and smokes here as there, and blows up with it (F_WRECKED).
    int type = v->VehicleSubClass();
    if (type == VEHICLE_TYPE_BIKE || type == VEHICLE_TYPE_BMX)
        Field<float>(v, GAME_FIELD_OFFSET("CBike", "m_BlowUpTimer", 0x7BC)) = std::min(Field<float>(v, GAME_FIELD_OFFSET("CBike", "m_BlowUpTimer", 0x7BC)), 4000.0f);  // CBike::m_BlowUpTimer
    else if (type != VEHICLE_TYPE_BOAT && type != VEHICLE_TYPE_TRAIN)
        Field<float>(v, GAME_FIELD_OFFSET("CAutomobile", "m_BlowUpTimer", 0x8E4)) = std::min(Field<float>(v, GAME_FIELD_OFFSET("CAutomobile", "m_BlowUpTimer", 0x8E4)), 4000.0f);  // CAutomobile::m_fBurnTimer
    if (nv.hasLook && NowMs() - nv.lookCheckMs >= 500) {
        nv.lookCheckMs = NowMs();
        ApplyLook(nv);
    }
    // its nitro burns in its owner's game: NitrousControl (HookNitrousControl shows the flames) runs only for a car with
    // nitro in it (bNosInst), and a copy may have no bottle (a phone's look sends none, 08.12): it has the flag meanwhile
    if (type <= VEHICLE_TYPE_QUAD) {
        uint32_t& handling = Field<uint32_t>(v, GAME_FIELD_OFFSET("CVehicle", "hFlagsLocal", 0x38C));  // CVehicle::m_nHandlingFlagsIntValue
        bool burns = (st.extras & VehicleState::X_NITRO) != 0;
        if (burns && !(handling & 0x80000)) {
            handling |= 0x80000;
            nv.nosForced = true;
        } else if (!burns && nv.nosForced) {
            nv.nosForced = false;
            if (!HasNitroBottle(v)) handling &= ~0x80000u;  // CAutomobile::ProcessControl puts its flames out then
        }
    }
    v->SteerAngle() = st.steer;
    v->GasPedal() = st.gas;
    v->BrakePedal() = st.brake;
    // CVehicle::bIsHandbrakeOn as its owner's: left on here (parked, or a car this game's player got out of), it held the
    // copy's rear wheels for good, and the car went on with its brake lights lit and its tyres smoking as if it braked.
    // A traffic driver pulls it for a moment as it stops: coming late, it locked a copy's wheels on the move ("now and then
    // the cars drive on the handbrake", #23). On the move it is taken from a player at the wheel only.
    bool playerDrives = v->Driver() && Players::Instance().FindByPed(v->Driver());
    bool still = st.vel.x * st.vel.x + st.vel.y * st.vel.y + st.vel.z * st.vel.z < 1.0f;  // under 1 m/s
    if ((st.flags & VehicleState::F_HANDBRAKE) && (playerDrives || still)) v->VehicleFlagsLo() |= 0x20u;
    else v->VehicleFlagsLo() &= ~0x20u;
    v->Health() = st.health;
    v->SetEngineOn((st.flags & VehicleState::F_ENGINE) != 0);
    v->SetSiren((st.flags & VehicleState::F_SIREN) != 0);
    int16_t alarm = Field<int16_t>(v, GAME_FIELD_OFFSET("CVehicle", "CarAlarmState", 0x45C));  // CVehicle::m_nAlarmState: a car alarm keeps its time in the horn counter
    if (alarm == 0 || alarm == -1) Field<uint32_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_cHorn", 0x514)) = (st.flags & VehicleState::F_HORN) ? 1 : 0;  // the siren's yelp asks it
    ApplyParts(v, st);
    ApplyHydraulics(v, st);
}

// A vehicle can keep a stale occupant pointer (a copy or a ped removed while the game still held it): the engine's
// PreRender/CanBeDeleted read it. Clear any occupant that is not a live ped in this game's ped pool.
void RepairOccupants() {
    CPoolHeader* pool = VehiclePool();
    if (!pool || !pool->objects || !pool->byteMap) return;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (!IsVehicleValid(v)) continue;
        bool bad = false;
        if (CPed* d = v->Driver(); d && !IsPedValid(d)) {
            LOGW("Vehicle %d (model %d): clearing stale driver pointer %p", GetVehicleRef(v), (int)v->ModelIndex(), (void*)d);
            v->Driver() = nullptr;
            bad = true;
        }
        int count = 0;
        for (int k = 0; k < 8; ++k) {
            CPed* q = v->Passengers()[k];
            if (!q) continue;
            if (!IsPedValid(q)) {
                LOGW("Vehicle %d (model %d): clearing stale passenger[%d] pointer %p", GetVehicleRef(v), (int)v->ModelIndex(), k, (void*)q);
                v->Passengers()[k] = nullptr;
                bad = true;
                continue;
            }
            ++count;
        }
        if (bad) v->NumPassengers() = (uint8_t)count;
    }
}

void Vehicles::OnPreProcess() {
    RepairOccupants();
    if (!Net().Online() || !core::IsPlayerReady()) return;
    // handed to another player whose announcement never came (it had no copy of it): gone, as it went at the hand-over
    std::vector<uint16_t> late;
    for (auto& [id, nv] : m_byId)
        if (nv.handedUntil && NowMs() > nv.handedUntil) late.push_back(id);
    for (uint16_t id : late) LeftByAll(id);
    for (auto it = m_pending.begin(); it != m_pending.end();)
        it = CreateMirror(it->second) ? m_pending.erase(it) : std::next(it);
    float dt = TimeStep() / 50.0f;
    bool school = OwnSchool();
    CPlayerPed* me = FindPlayerPed(0);
    std::vector<uint16_t> dead, far;
    for (auto& [id, nv] : m_byId) {
        // A car deleted and another of its model made in its slot within one frame: the pointer still looks fine, the
        // handle finds nothing, and ApplyLook's GET_CURRENT_VEHICLE_PAINTJOB gave the game no car (#93, "Small Town
        // Bank": CVehicle::GetRemapIndex on null at 0x6D0B73)
        if (!nv.veh || !IsVehicleValid(nv.veh) || nv.veh->ModelIndex() != nv.model || GetVehicle(nv.handle) != nv.veh) {
            dead.push_back(id);
            continue;
        }
        if (IsMirror(nv)) {
            SetApart(nv, !(me->InVehicle() && me->Vehicle() == nv.veh) && ((school && nv.script) || InShopWithUs(nv.veh)));
            ApplyMirror(nv, dt);
            if (nv.createdByUs && !nv.handedUntil && !HasPlayerInside(nv.veh) && !ShownAnywhere(id, nv.script) &&
                FarFromUs(nv.veh->GetPosition(), TrueArea(nv.veh), kTrafficOut))
                far.push_back(id);
        }
    }
    for (uint16_t id : far) {  // near a third player, no more near ours: it comes back from the states with the first one near
        VehicleSpawn sp = SpawnOf(*Find(id));
        Forget(id, true);
        m_pending[id] = sp;
    }
    for (uint16_t id : dead) {
        NetVehicle* nv = Find(id);
        if (nv && !IsMirror(*nv)) {
            Writer w(proto::G_VEH_REMOVE);
            w.U16(id);
            w.U8(nv->gaveWay);
            Net().Send(proto::CH_RELIABLE, w);
        }
        if (nv) Unlink(nv->veh, id);
        m_byId.erase(id);
    }
}

void Vehicles::SendState(NetVehicle& nv) {
    VehicleState st = VehicleState::Capture(nv.veh);
    st.time = (uint32_t)NowMs();
    if (CVehicle* t = Field<CVehicle*>(nv.veh, GAME_FIELD_OFFSET("CVehicle", "m_pTowingVehicle", 0x4C4)))  // CVehicle::m_pTowingVehicle: the other game hooks its copies too
        if (NetVehicle* tn = Find(t)) {
            st.extras |= VehicleState::X_TOW;
            st.tower = tn->netId;
        }
    nv.sentHealth = st.health;
    Writer w(proto::G_VEH_SYNC);
    w.U16(nv.netId);
    st.Write(w);
    Net().Send(proto::CH_STATE, w);
}

void Vehicles::ScanTraffic() {
    CPoolHeader* pool = VehiclePool();
    if (!pool) return;
    std::vector<uint16_t> gone;
    // our remote-controlled toy goes out wherever it flies: the other game learns from it where we look (RcToys)
    CVehicle* toy = PlayerInfos()[0].RemoteVehicle();
    // and the one our player is a gunner on: the partner goes onto its copy from anywhere, and that copy went from under it
    // as the mission flew the helicopter 840 m off in one frame ("The Da Nang Thang", 04.11)
    CEntity* onVehicle = FindPlayerPed(0)->AttachedTo();
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && IsVehicleValid(nv.veh) && !HasPlayerInside(nv.veh) && nv.veh != toy && (CEntity*)nv.veh != onVehicle &&
            RemoteViewDistance(nv.veh->GetPosition(), TrueArea(nv.veh)) > (Aircraft(nv.veh) ? kAirOut : kTrafficOut) &&
            !(nv.createdByUs && ByTheirDoor(nv.veh)))
            gone.push_back(id);
    for (uint16_t id : gone) {
        Writer w(proto::G_VEH_REMOVE);
        w.U16(id);
        w.U8(0);
        Net().Send(proto::CH_RELIABLE, w);
        // a copy of the other game's car this player took: off the network an ordinary car (a mission one stayed forever)
        if (NetVehicle* nv = Find(id); nv && nv->createdByUs && IsVehicleValid(nv->veh) &&
                                       nv->veh->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(nv->veh) &&
                                       GetVehicleRef(nv->veh) != m_kept)
            SetVehicleCreatedBy(nv->veh, VEHICLE_CREATED_RANDOM);
        Forget(id, false);
    }
    for (auto it = m_local.begin(); it != m_local.end();) it = GetVehicle(*it) ? std::next(it) : m_local.erase(it);
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        // a local car goes out once a player drives it (a mod's garbage truck with its own driver stays local)
        if (m_byPtr.count(v) || !IsSyncableVehicle(v) || (m_local.count(GetVehicleRef(v)) && !HasPlayerInside(v))) continue;
        // A car generator's car far from its player: the game took it away out of the camera at once and made it again,
        // 37 burglary vans in 10 minutes 144 m from the host at the driving school (03.11), and each one went out and was
        // made and deleted in the other game. A parked car goes out once it has stood 5 s (CVehicle::m_nCreationTime).
        if (v->CreatedBy() == VEHICLE_CREATED_PARKED && !HasPlayerInside(v) && Ref<uint32_t>(0xB7CB84) - Field<uint32_t>(v, GAME_FIELD_OFFSET("CVehicle", "m_TimeOfCreation", 0x430)) < 5000)
            continue;
        if (v == toy || RemoteViewDistance(v->GetPosition(), TrueArea(v)) < (Aircraft(v) ? kAirIn : kTrafficIn)) EnsureNetworked(v);
    }
}

void Vehicles::KeepLocal(CVehicle* v) {
    if (!v || !m_local.insert(GetVehicleRef(v)).second) return;
    LOGD("Vehicle %d (model %d) of the police impound or another mod's script stays this game's", GetVehicleRef(v), (int)v->ModelIndex());
}

// The car the player came in waits outside while the player is in an interior. An interior lies kilometres from its
// door (CCarCtrl::PossiblyRemoveVehicle measures on the map), so the game dropped the car, or handed it to the other
// player's game as an ordinary car that went as soon as that player got far too: both found nothing outside.
void Vehicles::KeepCarWhileInside(CPlayerPed* me) {
    if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me) m_lastDriven = GetVehicleRef(me->Vehicle());
    int8_t area = me->AreaCode();
    if (area != 0 && m_lastArea == 0 && m_kept < 0) {
        CVehicle* v = GetVehicle(m_lastDriven);
        uint8_t by = v ? v->CreatedBy() : 0;
        if (v && v->AreaCode() == 0 && (by == VEHICLE_CREATED_RANDOM || by == VEHICLE_CREATED_PARKED)) {
            m_kept = m_lastDriven;
            m_keptBy = by;
            SetVehicleCreatedBy(v, VEHICLE_CREATED_MISSION);
            LOGI("The player's car (model %d) is kept outside while the player is in interior %d", v->ModelIndex(), area);
        }
    } else if (area == 0 && m_lastArea != 0) {
        ReleaseKeptCar();
    }
    m_lastArea = area;
}

void Vehicles::ReleaseKeptCar() {
    CVehicle* v = m_kept >= 0 ? GetVehicle(m_kept) : nullptr;
    if (v && v->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(v)) SetVehicleCreatedBy(v, m_keptBy);
    m_kept = -1;
}

// An empty car of ours where this game has no ground: its player went far or into an interior while the other player
// stays by the car. Parked, it stood; touched (the other player's copy opening its door here, a bump) it woke and fell
// through the map, and the other game's copy went down with it, the other player getting in too (03.11, 0.3.2:
// the partner in Binco, the host at the partner's Savanna; "на расстоянии у напарника часто такое"). It is held still
// here (FREEZE_CAR_POSITION's flag) till the ground is back, our player sits in it or it is not ours any more: whoever
// takes the wheel drives it in its own game, which has the ground. The other player's copy getting in as a passenger
// keeps it held (it would wake it). A car with somebody else of ours in it (traffic) is the game's own business (its
// ghost mode). The game holds its own mission entities so (m_bIsStaticWaitingForCollision).
void Vehicles::HoldCarsWithoutGround() {
    auto frozen = [](CVehicle* v) { return (Field<uint32_t>(v, GAME_FIELD_OFFSET("CPhysical", "m_nPhysicalFlags", 0x40)) & 0x2000) != 0; };  // CPhysical::bDontApplySpeed
    CPlayerPed* me = FindPlayerPed(0);
    auto oursInside = [me](CVehicle* v) { return me && me->InVehicle() && me->Vehicle() == v; };
    auto peopleInside = [](CVehicle* v) {  // anyone but the players (their copies included)
        if (v->Driver() && !v->Driver()->IsPlayer()) return true;
        for (int i = 0; i < 8; ++i)
            if (v->Passengers()[i] && !v->Passengers()[i]->IsPlayer()) return true;
        return false;
    };
    auto ground = [](CVehicle* v) {
        CVector p = v->GetPosition();
        return Call<0x410CE0, bool>(&p, (int)TrueArea(v));  // CColStore::HasCollisionLoaded
    };
    // let go at once (our player just got in), held every half second
    for (auto it = m_heldNoGround.begin(); it != m_heldNoGround.end();) {
        CVehicle* v = GetVehicle(*it);
        NetVehicle* nv = v ? Find(v) : nullptr;
        if (nv && !IsMirror(*nv) && !oursInside(v) && !peopleInside(v) && !ground(v)) {
            ++it;
            continue;
        }
        if (v && frozen(v)) Cmd(0x0519).I(*it).I(0).Run();  // FREEZE_CAR_POSITION off
        LOGI("Vehicle %d: the ground is here again or the car is not ours: it moves again", *it);
        it = m_heldNoGround.erase(it);
    }
    if (NowMs() - m_groundCheckMs < 500) return;
    m_groundCheckMs = NowMs();
    for (auto& [id, nv] : m_byId) {
        CVehicle* v = nv.veh;
        if (IsMirror(nv) || !IsVehicleValid(v) || oursInside(v) || peopleInside(v) || ScriptHolds(v) || frozen(v) ||
            v->Status() == STATUS_WRECKED || Field<CVehicle*>(v, GAME_FIELD_OFFSET("CVehicle", "m_pTowingVehicle", 0x4C4)) || Field<CVehicle*>(v, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)) || ground(v))  // towing, towed
            continue;
        int h = GetVehicleRef(v);
        Cmd(0x0519).I(h).I(1).Run();  // FREEZE_CAR_POSITION
        m_heldNoGround.insert(h);
        LOGI("Vehicle %04X (model %d): no ground under it in this game, held still", id, nv.model);
    }
}

void Vehicles::OnPostProcess() {
    RepairOccupants();
    if (!Net().Online() || !core::IsPlayerReady()) return;
    CPlayerPed* me = FindPlayerPed(0);
    uint64_t now = NowMs();
    KeepCarWhileInside(me);
    HoldCarsWithoutGround();
    for (auto& [v, to] : m_giveAway)  // still ours and still free to go
        if (NetVehicle* nv = IsVehicleValid(v) ? Find(v) : nullptr; nv && !IsMirror(*nv) && CanGiveAway(v)) GiveAway(*nv, to);
    m_giveAway.clear();
    // a trailer or a car this player's vehicle tows is simulated here from now on
    if (CVehicle* mine = me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me ? me->Vehicle() : nullptr) {
        int n = 0;  // a baggage train: each trailer tows the next
        for (auto* towed = Field<CVehicle*>(mine, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)); towed && n < 4; towed = Field<CVehicle*>(towed, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)), ++n)
            if (NetVehicle* tn = Find(towed); tn && IsMirror(*tn)) TakeOwnership(*tn);  // CVehicle::m_pVehicleBeingTowed
    }
    if (now - m_lastScan >= 250) {
        m_lastScan = now;
        ScanTraffic();
    }
    for (auto& [id, nv] : m_byId) {
        if (IsMirror(nv)) {
            // keep the visual controls after the physics step (wheels, brake lights)
            if (nv.hasState) {
                nv.veh->SteerAngle() = nv.state.steer;
                nv.veh->BrakePedal() = nv.state.brake;
                ApplyParts(nv.veh, nv.state);  // the step just leaned a bike again by its speed change
                // CHeli::ProcessControl just switched its searchlight off (no police AI, no player here) and
                // CHeli::PreRender (0x6C5420) adds the light to this frame at night: as the owner's
                if (nv.veh->VehicleSubClass() == VEHICLE_TYPE_HELI) {
                    Field<uint8_t>(nv.veh, GAME_FIELD_OFFSET("CHeli", "m_bSearchLightOn", 0xA11)) = (nv.state.extras & VehicleState::X_LIGHT) != 0;  // m_bSearchLightEnabled
                    Field<CVector>(nv.veh, GAME_FIELD_OFFSET("CHeli", "m_SearchLightX", 0x9F4)) = nv.state.lightTarget;                          // m_vecSearchLightTarget
                    Field<float>(nv.veh, GAME_FIELD_OFFSET("CHeli", "m_LightBrightness", 0xA00)) = nv.state.lightPower;                             // m_fSearchLightIntensity
                }
            }
            continue;
        }
        // owned: mod shop changes; repeated every 10 s for mirrors that were still streaming their model
        if (now - nv.lookCheckMs >= 1000) {
            nv.lookCheckMs = now;
            if (!nv.hasLook || !(CaptureLook(nv.veh) == nv.look) || now - nv.lookSentMs > 10000) {
                SendLook(nv);
                nv.lookSentMs = now;
            }
        }
        // owned: the local driver's state goes in G_PLAYER_DRIVER (Players); here only unoccupied vehicles
        if (me && nv.veh->Driver() == me) {
            nv.lastChangeMs = now;
            continue;
        }
        // A car of the host's mission (its id has the host's prefix) the partner drove was the partner's game's from then
        // on, and the host's mission moving, freezing, mending or deleting it only touched its copy there, which the
        // owner's states undid. Left standing empty for 2 s, it goes back to the host.
        if (nv.script && !Net().IsHost() && (nv.netId >> 12) == Net().HostId() + 1 && !nv.veh->Driver() &&
            !HasPlayerInside(nv.veh) && now - nv.lastChangeMs > 2000) {
            nv.owner = Net().HostId();
            nv.hasState = false;
            Protect(nv);
            Writer w(proto::G_VEH_OWNER);
            w.U16(nv.netId);
            w.U8(nv.owner);
            Net().Send(proto::CH_RELIABLE, w);
            LOGI("Vehicle %04X of the host's mission goes back to the host", nv.netId);
            continue;
        }
        float speed = nv.veh->MoveSpeed().Length() * 50.0f;
        // an overturned or burning car loses ~200 hp/s standing still: its copy's smoke (white to black by health)
        // and fire lagged 2 s behind
        if (speed > 0.1f || std::fabs(nv.veh->Health() - nv.sentHealth) >= 1.0f) nv.lastChangeMs = now;
        bool active = now - nv.lastChangeMs < 3000;
        bool towed = Field<CVehicle*>(nv.veh, GAME_FIELD_OFFSET("CVehicle", "m_pTowingVehicle", 0x4C4)) != nullptr;  // CVehicle::m_pTowingVehicle
        uint64_t interval = towed ? 50 : active ? 100 : 2000;
        if (now - nv.lastSendMs >= interval) {
            nv.lastSendMs = now;
            SendState(nv);
        }
    }
}

void Vehicles::OnSessionEnd() {
    ReleaseKeptCar();
    // the cars held still for want of ground (HoldCarsWithoutGround lets them go only in a session): one left frozen
    // stood so in the game played on alone, and would not drive
    for (int h : m_heldNoGround)
        if (CVehicle* v = GetVehicle(h); v && (Field<uint32_t>(v, GAME_FIELD_OFFSET("CPhysical", "m_nPhysicalFlags", 0x40)) & 0x2000)) Cmd(0x0519).I(h).I(0).Run();  // FREEZE_CAR_POSITION off
    m_heldNoGround.clear();
    // mirrors stay in the world as this game's cars (the other game's scripts hold nothing here any more)
    for (auto& [id, nv] : m_byId)
        if (IsMirror(nv)) {
            nv.script = false;
            Release(nv);
        }
    m_byId.clear();
    m_byPtr.clear();
    m_pending.clear();
}

void Vehicles::OnPeerLeave(uint8_t id) {
    for (auto it = m_pending.begin(); it != m_pending.end();)
        it = it->second.owner == id ? m_pending.erase(it) : std::next(it);
    // The vehicles of the leaving player stay in the world and become ours (its scripts are gone with it). They are
    // networked again under our own ids: its ids, kept, came again from its game when it rejoined (it counts from 1).
    // With other games left only one keeps them (WeInherit), and it announces them.
    m_keptOfLeaver.clear();
    m_keptLeaver = id, m_keptMs = NowMs();
    std::vector<uint16_t> ids, gone;
    for (auto& [vid, nv] : m_byId)
        if (nv.owner == id) {
            if (!KeptOnLeave(nv, id)) {
                gone.push_back(vid);
                continue;
            }
            m_keptOfLeaver.insert(nv.veh);
            nv.owner = Net().MyId();
            nv.script = false;
            Release(nv);
            ids.push_back(vid);
        }
    for (uint16_t vid : ids) Forget(vid, false);
    for (uint16_t vid : gone) Forget(vid, true);
}

// The one our player sits in is ours. Of the rest the heir's game (WeInherit) keeps all but those another player who stays
// sits in: that player's game keeps them, as ours keeps ours. The heir kept those too, and two games announced one car as
// their own (three or four players, 10.11 audit). That player by its own word (its state) or its copy in the seat here:
// the copy sits down a moment after its player and gets out a moment before, and by the copy alone the two games took
// those moments differently.
// shortcut: two players who stay both in it still keep it both, as before; one keeper would need the old id kept
bool Vehicles::KeptOnLeave(const NetVehicle& nv, uint8_t leaver) const {
    CPlayerPed* me = FindPlayerPed(0);
    if (me && me->InVehicle() && me->Vehicle() == nv.veh) return true;
    if (!WeInherit(leaver)) return false;
    if (!IsVehicleValid(nv.veh)) return true;
    for (auto& [pid, rp] : Players::Instance().All()) {
        if (pid == leaver) continue;
        if (rp.hasState && NowMs() - rp.stateRecvMs < 3000 && rp.mode != RemotePlayer::Mode::OnFoot && rp.vehNetId == nv.netId) return false;
        if (rp.ped && IsPedValid(rp.ped) && rp.ped->InVehicle() && rp.ped->Vehicle() == nv.veh) return false;
    }
    return true;
}

// A staying player rode as a passenger in a car of the leaving player's that one of its people drove: that player's game
// kept the car and, not the heir, deleted its driver (10.11 audit). Who sits in a vehicle of the leaving player's goes
// with the vehicle: asked before our own OnPeerLeave by its record, after it by what that kept.
bool Vehicles::OccupantKept(CVehicle* v, uint8_t leaver, bool heir) {
    if (NetVehicle* nv = Find(v); nv && nv->owner == leaver) return KeptOnLeave(*nv, leaver);
    if (m_keptLeaver == leaver && NowMs() - m_keptMs < 200 && m_keptOfLeaver.count(v)) return true;
    return heir;
}

void Vehicles::OnSessionStart() {
    m_nextId = (uint16_t)NowMs();  // another start than the last process's: the other game may still know its ids
}

void Vehicles::OnGameStarted() {
    m_lastDriven = m_kept = -1;  // a new world: the old handles mean other cars
    m_lastArea = 0;
    m_heldNoGround.clear();
    m_byId.clear();
    m_byPtr.clear();
    m_pending.clear();
    m_giveAway.clear();
    m_local.clear();
}

void Vehicles::OnGameShutdown() { OnGameStarted(); }

}  // namespace coop
