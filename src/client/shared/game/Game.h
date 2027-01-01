#pragma once
// Minimal SDK for gta_sa.exe 1.0 US (HOODLUM, 14 383 616 bytes).
//
// Addresses are cross-checked against three independent sources:
//  * gta_sa.pdb symbols shipped with the game (re/gta_sa_symbols.txt),
//  * gta-reversed (github.com/gta-reversed/gta-reversed),
//  * plugin-sdk VALIDATE_OFFSET tables (re/plugin_sdk_offsets.txt).
// Classes below are *views* over game memory: they are never constructed by us,
// only accessed through pointers obtained from the game. Field accessors use explicit offsets.
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "common/lib/save/SaveCheck.h"
#include "shared/game/Binding.h"
#include "shared/game/Types.h"

namespace game {

// Translates an original 1.0 US address key to the running game's address. The 32-bit build runs the original
// game, where the key is the address; the x86-64 build runs sa_modern, where game::binding::Resolve looks the key
// up in the catalog (see Binding.h).
inline uintptr_t ResolveKey(uintptr_t legacyKey) {
#ifdef _WIN64
    return binding::Resolve(legacyKey);
#else
    return legacyKey;
#endif
}

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(ResolveKey(addr));
}
template <typename T>
inline T& Field(const void* base, int off) {
    return *reinterpret_cast<T*>((uint8_t*)base + off);
}

// ---- calling helpers ----
template <uintptr_t A, typename R = void, typename... Args>
inline R Call(Args... args) {
    return reinterpret_cast<R(__cdecl*)(Args...)>(ResolveKey(A))(args...);
}
template <uintptr_t A, typename R = void, typename C, typename... Args>
inline R CallMethod(C* self, Args... args) {
    return reinterpret_cast<R(__thiscall*)(C*, Args...)>(ResolveKey(A))(self, args...);
}
template <uintptr_t A, typename R = void, typename... Args>
inline R CallStd(Args... args) {
    return reinterpret_cast<R(__stdcall*)(Args...)>(ResolveKey(A))(args...);
}
template <int Index, typename R = void, typename C, typename... Args>
inline R CallVirtual(C* self, Args... args) {
    void** vt = *reinterpret_cast<void***>(self);
    return reinterpret_cast<R(__thiscall*)(C*, Args...)>(vt[Index])(self, args...);
}

// Offset of a game object's field. On the 32-bit target the original 1.0 US layout is the constant beside the
// call; on x86-64 the offset comes from the running build's layout file by class and member name, looked up once
// per accessor (the static local in the lambda) and fatal when the layout does not describe it.
#ifdef _WIN64
#define GAME_FIELD_OFFSET(cls, member, legacyOffset)                                                                 \
    ([]() -> int {                                                                                                   \
        static const int offset = ::game::binding::RequiredFieldOffset(cls, member);                                 \
        return offset;                                                                                               \
    }())
#else
#define GAME_FIELD_OFFSET(cls, member, legacyOffset) (legacyOffset)
#endif

// sizeof a game class, from the layout file on x86-64 (for arrays of structures built over game memory).
#ifdef _WIN64
#define GAME_CLASS_SIZE(cls, legacySize)                                                                             \
    ([]() -> int {                                                                                                   \
        static const int size = ::game::binding::RequiredSize(cls);                                                  \
        return size;                                                                                                 \
    }())
#else
#define GAME_CLASS_SIZE(cls, legacySize) (legacySize)
#endif

// CVector component byte offsets (three floats on both targets).
constexpr int kVecX = 0, kVecY = (int)sizeof(float), kVecZ = 2 * (int)sizeof(float);

// =====================================================================================
//  Enumerations
// =====================================================================================
enum eEntityType : uint8_t {
    ENTITY_TYPE_NOTHING = 0,
    ENTITY_TYPE_BUILDING = 1,
    ENTITY_TYPE_VEHICLE = 2,
    ENTITY_TYPE_PED = 3,
    ENTITY_TYPE_OBJECT = 4,
    ENTITY_TYPE_DUMMY = 5,
};

enum ePedType : int32_t {
    PED_TYPE_PLAYER1 = 0,
    PED_TYPE_PLAYER2 = 1,
    PED_TYPE_PLAYER_NETWORK = 2,
    PED_TYPE_PLAYER_UNUSED = 3,
    PED_TYPE_CIVMALE = 4,
    PED_TYPE_CIVFEMALE = 5,
    PED_TYPE_COP = 6,
    PED_TYPE_GANG1 = 7,  // Ballas
    PED_TYPE_GANG2 = 8,  // Grove
    PED_TYPE_GANG3 = 9,  // Vagos
    PED_TYPE_GANG4 = 10,
    PED_TYPE_GANG5 = 11,
    PED_TYPE_GANG6 = 12,
    PED_TYPE_GANG7 = 13,
    PED_TYPE_GANG8 = 14,
    PED_TYPE_GANG9 = 15,
    PED_TYPE_GANG10 = 16,
    PED_TYPE_DEALER = 17,
    PED_TYPE_MEDIC = 18,
    PED_TYPE_FIREMAN = 19,
    PED_TYPE_CRIMINAL = 20,
    PED_TYPE_BUM = 21,
    PED_TYPE_PROSTITUTE = 22,
    PED_TYPE_SPECIAL = 23,
    PED_TYPE_MISSION1 = 24,
};

enum ePedCreatedBy : uint8_t {
    PED_UNKNOWN = 0,
    PED_GAME = 1,
    PED_MISSION = 2,
    PED_GAME_MISSION = 3,
};

enum eMoveState : int32_t {
    PEDMOVE_NONE = 0,
    PEDMOVE_STILL = 1,
    PEDMOVE_TURN_L = 2,
    PEDMOVE_TURN_R = 3,
    PEDMOVE_WALK = 4,
    PEDMOVE_JOG = 5,
    PEDMOVE_RUN = 6,
    PEDMOVE_SPRINT = 7,
};

enum eGameState : int32_t {
    GAME_STATE_INITIAL = 0,
    GAME_STATE_LOGO = 1,
    GAME_STATE_PLAYING_LOGO = 2,
    GAME_STATE_TITLE = 3,
    GAME_STATE_PLAYING_INTRO = 4,
    GAME_STATE_FRONTEND_LOADING = 5,
    GAME_STATE_FRONTEND_LOADED = 6,
    GAME_STATE_FRONTEND_IDLE = 7,
    GAME_STATE_LOADING_STARTED = 8,
    GAME_STATE_IDLE = 9,  // in game
};

enum eVehicleAppearance : int32_t {
    VEHICLE_APPEARANCE_AUTOMOBILE = 1,
    VEHICLE_APPEARANCE_BIKE = 2,
    VEHICLE_APPEARANCE_HELI = 3,
    VEHICLE_APPEARANCE_BOAT = 4,
    VEHICLE_APPEARANCE_PLANE = 5,
};

// CVehicle::m_nVehicleSubClass (0x594)
enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE = 0,
    VEHICLE_TYPE_MTRUCK = 1,
    VEHICLE_TYPE_QUAD = 2,
    VEHICLE_TYPE_HELI = 3,
    VEHICLE_TYPE_PLANE = 4,
    VEHICLE_TYPE_BOAT = 5,
    VEHICLE_TYPE_TRAIN = 6,
    VEHICLE_TYPE_FHELI = 7,
    VEHICLE_TYPE_FPLANE = 8,
    VEHICLE_TYPE_BIKE = 9,
    VEHICLE_TYPE_BMX = 10,
    VEHICLE_TYPE_TRAILER = 11,
};

constexpr int MODEL_PLAYER = 0;
constexpr int NUM_WEAPON_SLOTS = 13;

// =====================================================================================
//  Engine structures (views)
// =====================================================================================
struct CControllerState {
    int16_t LeftStickX;      // 0x00 move left/right
    int16_t LeftStickY;      // 0x02 move forward/back
    int16_t RightStickX;     // 0x04
    int16_t RightStickY;     // 0x06
    int16_t LeftShoulder1;   // 0x08 (look behind / action)
    int16_t LeftShoulder2;   // 0x0A (prev weapon / look left)
    int16_t RightShoulder1;  // 0x0C aim / handbrake
    int16_t RightShoulder2;  // 0x0E (next weapon / look right)
    int16_t DPadUp;          // 0x10
    int16_t DPadDown;        // 0x12
    int16_t DPadLeft;        // 0x14
    int16_t DPadRight;       // 0x16
    int16_t Start;           // 0x18
    int16_t Select;          // 0x1A
    int16_t ButtonSquare;    // 0x1C jump / brake
    int16_t ButtonTriangle;  // 0x1E enter/exit vehicle
    int16_t ButtonCross;     // 0x20 sprint / accelerate
    int16_t ButtonCircle;    // 0x22 fire
    int16_t ShockButtonL;    // 0x24 crouch / horn
    int16_t ShockButtonR;    // 0x26 look behind
    int16_t m_bChatIndicated;      // 0x28
    int16_t m_bPedWalk;            // 0x2A
    int16_t m_bVehicleMouseLook;   // 0x2C
    int16_t m_bRadioTrackSkip;     // 0x2E
};
static_assert(sizeof(CControllerState) == 0x30);
#ifdef _WIN64
static_assert(offsetof(CControllerState, Start) == 24);
static_assert(offsetof(CControllerState, ButtonTriangle) == 30);
static_assert(offsetof(CControllerState, m_bRadioTrackSkip) == 46);
#endif

struct CPad {
    CControllerState NewState;  // 0x00
    CControllerState OldState;  // 0x30
    uint8_t _pad60[0x10E - 0x60];
    uint16_t DisablePlayerControls;  // 0x10E
    uint8_t _pad110[0x118 - 0x110];
    uint8_t bApplyBrakes;               // 0x118
    uint8_t bDisablePlayerEnterCar;     // 0x119
    uint8_t bDisablePlayerDuck;         // 0x11A
    uint8_t bDisablePlayerFireWeapon;   // 0x11B
    uint8_t bDisablePlayerFireWeaponWithL1;  // 0x11C
    uint8_t bDisablePlayerCycleWeapon;  // 0x11D
    uint8_t bDisablePlayerJump;         // 0x11E
    uint8_t bDisablePlayerDisplayVitalStats;  // 0x11F
    uint8_t _pad120[0x134 - 0x120];
};
static_assert(sizeof(CPad) == 0x134);
#ifdef _WIN64
static_assert(offsetof(CPad, DisablePlayerControls) == 270);
static_assert(offsetof(CPad, bApplyBrakes) == 280);
static_assert(offsetof(CPad, bDisablePlayerDisplayVitalStats) == 287);
#endif

struct CWeapon {
    int32_t type;          // 0x00 eWeaponType
    int32_t state;         // 0x04
    int32_t ammoInClip;    // 0x08
    int32_t ammoTotal;     // 0x0C
    uint32_t timeForNextShot;  // 0x10
    uint8_t f14, f15, f16, f17;
    void* fxSystem;        // 0x18
};
#ifndef _WIN64  // the x64 target gets this structure's fields from the build's layouts
static_assert(sizeof(CWeapon) == 0x1C);
#else
static_assert(sizeof(CWeapon) == 32);
static_assert(offsetof(CWeapon, type) == 0);
static_assert(offsetof(CWeapon, state) == 4);
static_assert(offsetof(CWeapon, timeForNextShot) == 16);
static_assert(offsetof(CWeapon, fxSystem) == 24);
#endif

struct CPedClothesDesc {
    uint32_t modelKeys[10];    // 0x00
    uint32_t textureKeys[18];  // 0x28
    float fatStat;             // 0x70
    float muscleStat;          // 0x74
};
static_assert(sizeof(CPedClothesDesc) == 0x78);
#ifdef _WIN64
static_assert(offsetof(CPedClothesDesc, textureKeys) == 40);
static_assert(offsetof(CPedClothesDesc, fatStat) == 112);
static_assert(offsetof(CPedClothesDesc, muscleStat) == 116);
#endif

// The clothes builder takes the fat from a description but the muscle from this game's stats (0x5A42B0): while
// another player's body is built, the stat holds that player's muscle (CStats::StatTypesFloat[STAT_MUSCLE])
inline float* StatsFloat();
struct MuscleFrom {
    float saved;
    explicit MuscleFrom(const CPedClothesDesc* d) : saved(StatsFloat()[23]) {
        if (d) StatsFloat()[23] = d->muscleStat;
    }
    ~MuscleFrom() { StatsFloat()[23] = saved; }
};

// A piece of clothing is a .dff (model key) or .txd (texture key) of models\player.img. The builder trusts the keys it
// is given: CClothesBuilder::RequestTxd and RequestGeometry look the name up in player.img and, with none there, stream
// whatever their stack held for an offset and a size, and the streamer reads it for ever (a partner's game hung as it
// built the host's copy, #163, 29.11). Another game's look (a player's clothes mod, another version) is checked first.
bool ClothesPieceKnown(uint32_t key, bool model);  // 0: none worn, always known
// The pieces this game lacks taken off (an accessory both its model and its texture, models 5-9 with textures 13-17, a
// tattoo its texture, textures 4-12). How many were; -1 when the body itself is one (models 0-4, textures 0-3): such a
// look is not put on at all, the description is left as it came.
int TakeOffUnknownClothes(CPedClothesDesc& d);

struct CEntity {
    // CPlaceable
    void* vtable;                       // 0x00
    CSimpleTransform& Placement() { return Field<CSimpleTransform>(this, GAME_FIELD_OFFSET("CEntity", "m_transform", 0x04)); }
    CMatrix*& Matrix() { return Field<CMatrix*>(this, GAME_FIELD_OFFSET("CEntity", "m_pMat", 0x14)); }
    // CEntity
    void*& RwObject() { return Field<void*>(this, GAME_FIELD_OFFSET("CEntity", "m_pRwObject", 0x18)); }
    uint32_t& Flags() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CEntity", "m_nFlags", 0x1C)); }
    uint16_t& ModelIndex() { return Field<uint16_t>(this, GAME_FIELD_OFFSET("CEntity", "m_nModelIndex", 0x22)); }
    int8_t& AreaCode() { return Field<int8_t>(this, GAME_FIELD_OFFSET("CEntity", "m_areaCode", 0x2F)); }  // interior id
    uint8_t Type() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CEntity", "m_info", 0x36)) & 7; }
    uint8_t Status() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CEntity", "m_info", 0x36)) >> 3; }
    void SetStatus(uint8_t s) {
        int off = GAME_FIELD_OFFSET("CEntity", "m_info", 0x36);
        Field<uint8_t>(this, off) = (uint8_t)((Field<uint8_t>(this, off) & 7) | (s << 3));
    }

    bool IsVisible() { return (Flags() >> 7) & 1; }
    void SetStreamingDontDelete(bool v) {
        if (v) Flags() |= (1u << 10);
        else Flags() &= ~(1u << 10);
    }

    CVector GetPosition() {
        CMatrix* m = Matrix();
        return m ? m->pos : Placement().pos;
    }
    float GetHeading() {
        CMatrix* m = Matrix();
        if (m) return std::atan2(-m->forward.x, m->forward.y);
        return Placement().heading;
    }
    void SetPositionRaw(const CVector& p) {
        if (CMatrix* m = Matrix()) m->pos = p;
        else Placement().pos = p;
    }
    bool IsPed() { return Type() == ENTITY_TYPE_PED; }
    bool IsVehicle() { return Type() == ENTITY_TYPE_VEHICLE; }
    bool IsObject() { return Type() == ENTITY_TYPE_OBJECT; }
};

// CPlaceable::SetHeading in sa_modern is inline: a matrix takes the Z rotation, otherwise the simple transform's
// heading. The legacy address 0x43E0C0 has no exported symbol in sa_modern, so do the same operations here.
inline void SetEntityHeading(CEntity* e, float heading) {
    if (!e) return;
#ifdef _WIN64
    if (CMatrix* m = e->Matrix()) {
        using Fn = void(__thiscall*)(CMatrix*, float);
        static const Fn fn = reinterpret_cast<Fn>(binding::Symbol("?SetRotateZOnly@CMatrix@@QEAAXM@Z"));
        if (fn) fn(m, heading);
        return;
    }
    Field<float>(&e->Placement(), GAME_FIELD_OFFSET("CSimpleTransform", "m_heading", 0x0C)) = heading;
#else
    CallMethod<0x43E0C0>(e, heading);
#endif
}

// GlobalSceneTag Scene: sa_modern exposes it as a symbol with named fields instead of the legacy addresses.
inline void* SceneWorld() {
#ifdef _WIN64
    static const uintptr_t scene = binding::Symbol("?Scene@@3UGlobalSceneTag@@A");
    return scene ? Ref<void*>(scene + GAME_FIELD_OFFSET("GlobalSceneTag", "world", 0x00)) : nullptr;
#else
    return Ref<void*>(0xC17038);
#endif
}
inline void* SceneCamera() {
#ifdef _WIN64
    static const uintptr_t scene = binding::Symbol("?Scene@@3UGlobalSceneTag@@A");
    return scene ? Ref<void*>(scene + GAME_FIELD_OFFSET("GlobalSceneTag", "camera", 0x08)) : nullptr;
#else
    return Ref<void*>(0xC1703C);
#endif
}
struct CPhysical : CEntity {
    uint32_t& PhysicalFlags() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CPhysical", "m_nPhysicalFlags", 0x40)); }
    CVector& MoveSpeed() { return Field<CVector>(this, GAME_FIELD_OFFSET("CPhysical", "m_vecMoveSpeed", 0x44)); }
    CVector& TurnSpeed() { return Field<CVector>(this, GAME_FIELD_OFFSET("CPhysical", "m_vecTurnSpeed", 0x50)); }
    float& Mass() { return Field<float>(this, GAME_FIELD_OFFSET("CPhysical", "m_fMass", 0x8C)); }
    CPhysical*& AttachedTo() { return Field<CPhysical*>(this, GAME_FIELD_OFFSET("CPhysical", "m_pAttachToEntity", 0xFC)); }

    // physical flag bits
    enum : uint32_t {
        PF_SUBMERGED_IN_WATER = 1u << 8,
        PF_TOUCHING_WATER = 1u << 27,
        PF_BULLET_PROOF = 1u << 18,
        PF_FIRE_PROOF = 1u << 19,
        PF_COLLISION_PROOF = 1u << 20,
        PF_MELEE_PROOF = 1u << 21,
        PF_INVULNERABLE = 1u << 22,
        PF_EXPLOSION_PROOF = 1u << 23,
        PF_CARRIED_BY_ROPE = 1u << 31,  // a rope's hook holds it (CRope::Update's pick up)
    };
    void SetProofs(bool bullet, bool fire, bool explosion, bool collision, bool melee) {
        uint32_t& f = PhysicalFlags();
        auto set = [&](uint32_t bit, bool on) { f = on ? (f | bit) : (f & ~bit); };
        set(PF_BULLET_PROOF, bullet);
        set(PF_FIRE_PROOF, fire);
        set(PF_EXPLOSION_PROOF, explosion);
        set(PF_COLLISION_PROOF, collision);
        set(PF_MELEE_PROOF, melee);
    }
};

struct CVehicle;

struct CPed : CPhysical {
    uint32_t& PedFlags() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C) + 0x0); }
    uint32_t& PedFlags2() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C) + 0x4); }
    uint32_t& PedFlags3() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C) + 0x8); }
    uint32_t& PedFlags4() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedFlags", 0x46C) + 0xC); }
    void*& Intelligence() { return Field<void*>(this, GAME_FIELD_OFFSET("CPed", "m_pPedIntelligence", 0x47C)); }
    void*& PlayerData() { return Field<void*>(this, GAME_FIELD_OFFSET("CPed", "m_pPlayerData", 0x480)); }  // CPlayerPedData*, only for CPlayerPed
    uint8_t& CreatedBy() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPed", "CharCreatedBy", 0x484)); }
    int32_t& PedState() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedState", 0x530)); }
    int32_t& MoveState() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CPed", "m_eMoveState", 0x534)); }
    float& Health() { return Field<float>(this, GAME_FIELD_OFFSET("CPed", "m_nHealth", 0x540)); }
    float& MaxHealth() { return Field<float>(this, GAME_FIELD_OFFSET("CPed", "m_nMaxHealth", 0x544)); }
    int16_t& Money() { return Field<int16_t>(this, GAME_FIELD_OFFSET("CPed", "m_MoneyCarried", 0x756)); }
    float& Armour() { return Field<float>(this, GAME_FIELD_OFFSET("CPed", "m_nArmour", 0x548)); }
    float& CurrentRotation() { return Field<float>(this, GAME_FIELD_OFFSET("CPed", "m_fCurrentHeading", 0x558)); }
    float& AimingRotation() { return Field<float>(this, GAME_FIELD_OFFSET("CPed", "m_fDesiredHeading", 0x55C)); }
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, GAME_FIELD_OFFSET("CPed", "m_pMyVehicle", 0x58C)); }
    int32_t& PedType() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CPed", "m_nPedType", 0x598)); }
    CWeapon* Weapons() { return &Field<CWeapon>(this, GAME_FIELD_OFFSET("CPed", "m_WeaponSlots", 0x5A0)); }
    uint8_t& ActiveWeaponSlot() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPed", "m_nCurrentWeapon", 0x718)); }
    uint8_t& WeaponAccuracy() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPed", "m_nShootingAccuracy", 0x71A)); }
    CEntity*& TargetedObject() { return Field<CEntity*>(this, GAME_FIELD_OFFSET("CPed", "m_pEntLockOnTarget", 0x71C)); }
    uint8_t& WeaponSkill() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPed", "m_nWeaponSkill", 0x72C)); }
    uint8_t& FightingStyle() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPed", "m_nExtraMeleeCombo", 0x72D)); }

    bool InVehicle() { return (PedFlags() >> 8) & 1; }
    bool IsDucking() { return (PedFlags() >> 26) & 1; }
    bool IsInTheAir() { return (PedFlags() >> 9) & 1; }
    CVehicle* VehicleIfIn() { return InVehicle() ? Vehicle() : nullptr; }
    CWeapon& ActiveWeapon() { return Weapons()[ActiveWeaponSlot()]; }
    bool IsPlayer() { return PedType() == PED_TYPE_PLAYER1 || PedType() == PED_TYPE_PLAYER2; }
};

struct CPlayerPed : CPed {
    CPedClothesDesc* ClothesDesc() {
        void* pd = PlayerData();
        return pd ? Field<CPedClothesDesc*>(pd, GAME_FIELD_OFFSET("CPlayerPedData", "m_pClothes", 0x04)) : nullptr;
    }
    float& LookPitch() { return Field<float>(PlayerData(), GAME_FIELD_OFFSET("CPlayerPedData", "m_fLookPitch", 0x54)); }
    float& MoveBlendRatio() { return Field<float>(PlayerData(), GAME_FIELD_OFFSET("CPlayerPedData", "m_moveBlendRatio", 0x14)); }
    void*& Wanted() { return Field<void*>(PlayerData(), GAME_FIELD_OFFSET("CPlayerPedData", "m_Wanted", 0x00)); }
};

struct CVehicle : CPhysical {
    uint32_t& VehicleFlagsLo() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + 0x0); }
    uint32_t& VehicleFlagsHi() { return Field<uint32_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_nVehicleFlags", 0x428) + 0x4); }
    uint8_t* Colors() { return &Field<uint8_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_colour1", 0x434)); }  // primary, secondary, tertiary, quaternary
    uint16_t* Upgrades() { return &Field<uint16_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_upgrades", 0x43A)); }  // 15 slots
    CPed*& Driver() { return Field<CPed*>(this, GAME_FIELD_OFFSET("CVehicle", "pDriver", 0x460)); }
    CPed** Passengers() { return &Field<CPed*>(this, GAME_FIELD_OFFSET("CVehicle", "pPassengers", 0x464)); }  // 8
    uint8_t& NumPassengers() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_nNumPassengers", 0x484)); }
    uint8_t& MaxPassengers() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_nMaxPassengers", 0x488)); }
    float& SteerAngle() { return Field<float>(this, GAME_FIELD_OFFSET("CVehicle", "m_fSteerAngle", 0x494)); }
    float& GasPedal() { return Field<float>(this, GAME_FIELD_OFFSET("CVehicle", "m_fGasPedal", 0x49C)); }
    float& BrakePedal() { return Field<float>(this, GAME_FIELD_OFFSET("CVehicle", "m_fBrakePedal", 0x4A0)); }
    uint8_t& CreatedBy() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CVehicle", "VehicleCreatedBy", 0x4A4)); }
    float& Health() { return Field<float>(this, GAME_FIELD_OFFSET("CVehicle", "m_nHealth", 0x4C0)); }
    CVehicle*& Trailer() { return Field<CVehicle*>(this, GAME_FIELD_OFFSET("CVehicle", "m_pVehicleBeingTowed", 0x4C8)); }
    int32_t& DoorLock() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_eDoorLockState", 0x4F8)); }
    int32_t& VehicleClass() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_baseVehicleType", 0x590)); }  // the base eVehicleType (0x594 is the exact one)
    int32_t& VehicleSubClass() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_vehicleType", 0x594)); }  // eVehicleType
    int16_t& RemapTxd() { return Field<int16_t>(this, GAME_FIELD_OFFSET("CVehicle", "m_newRemapTxdIndex", 0x59A)); }

    bool EngineOn() { return (VehicleFlagsLo() >> 4) & 1; }
    void SetEngineOn(bool v) { v ? VehicleFlagsLo() |= (1u << 4) : VehicleFlagsLo() &= ~(1u << 4); }
    bool LightsOn() { return (VehicleFlagsLo() >> 6) & 1; }
    bool SirenOn() { return (VehicleFlagsHi() >> 15) & 1; }  // bit 47 overall
    void SetSiren(bool v) { v ? VehicleFlagsHi() |= (1u << 15) : VehicleFlagsHi() &= ~(1u << 15); }
    bool IsBike() { return VehicleSubClass() == VEHICLE_TYPE_BIKE || VehicleSubClass() == VEHICLE_TYPE_BMX; }
    bool IsTrain() { return VehicleSubClass() == VEHICLE_TYPE_TRAIN; }
};

struct CObject : CPhysical {};

struct CPlayerInfo {
    CPlayerPed* ped;  // 0x00
    uint8_t _pad04[0xB0 - 0x04];
    CVehicle* remoteVehicle;  // 0xB0: the remote-controlled toy the player drives (CRemote), or null
    uint8_t _padB4[0xB8 - 0xB4];
    int32_t money;         // 0xB8
    int32_t displayMoney;  // 0xBC
    uint8_t _padC0[0xDC - 0xC0];
    uint8_t playerState;   // 0xDC
    uint8_t _padDD[0x14F - 0xDD];
    uint8_t maxHealth;     // 0x14F
    uint8_t maxArmour;     // 0x150
    uint8_t _pad151[0x190 - 0x151];
    CPlayerPed*& Ped() { return Field<CPlayerPed*>(this, GAME_FIELD_OFFSET("CPlayerInfo", "pPed", 0x00)); }
    CVehicle*& RemoteVehicle() { return Field<CVehicle*>(this, GAME_FIELD_OFFSET("CPlayerInfo", "pRemoteVehicle", 0xB0)); }
    int32_t& Money() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CPlayerInfo", "Score", 0xB8)); }
    int32_t& DisplayMoney() { return Field<int32_t>(this, GAME_FIELD_OFFSET("CPlayerInfo", "DisplayScore", 0xBC)); }
    uint8_t& PlayerState() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPlayerInfo", "PlayerState", 0xDC)); }
    uint8_t& MaxHealth() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPlayerInfo", "MaxHealth", 0x14F)); }
    uint8_t& MaxArmour() { return Field<uint8_t>(this, GAME_FIELD_OFFSET("CPlayerInfo", "MaxArmour", 0x150)); }
};
#ifndef _WIN64  // the x64 target gets this structure's fields from the build's layouts
static_assert(sizeof(CPlayerInfo) == 0x190);
#endif

// CPool<T> header (0x14 bytes)
struct CPoolHeader {
    uint8_t* objects;
    int8_t* byteMap;  // bit 7 set = slot free; low 7 bits = reference counter
    int32_t size;
    int32_t firstFree;
    bool ownsAllocations;
    bool locked;
};
#ifdef _WIN64
static_assert(offsetof(CPoolHeader, objects) == 0);
static_assert(offsetof(CPoolHeader, byteMap) == 8);
static_assert(offsetof(CPoolHeader, size) == 16);
static_assert(offsetof(CPoolHeader, firstFree) == 20);
static_assert(offsetof(CPoolHeader, ownsAllocations) == 24);
static_assert(offsetof(CPoolHeader, locked) == 25);
#endif

// CRunningScript fields that run through the script sync code: the active script lists walk pNext, script names
// are eight bytes, and this build's layout names the byte the sync code calls the mission flag (legacy 0xDC,
// "ThisMustBeTheOnlyMissionRunning" in the layout) and the streamed-script byte (legacy 0xC7).
inline void* ScriptNext(const void* script) {
    return Field<void*>(const_cast<void*>(script), GAME_FIELD_OFFSET("CRunningScript", "pNext", 0x00));
}
inline const char* ScriptLabel(const void* script) {
    return Field<const char[8]>(const_cast<void*>(script), GAME_FIELD_OFFSET("CRunningScript", "ScriptName", 0x08));
}
inline uint8_t ScriptMissionFlag(const void* script) {
    return Field<const uint8_t>(const_cast<void*>(script), GAME_FIELD_OFFSET("CRunningScript", "ThisMustBeTheOnlyMissionRunning", 0xDC));
}
inline int32_t* ScriptLocals(const void* script) {
    return &Field<int32_t>(const_cast<void*>(script), GAME_FIELD_OFFSET("CRunningScript", "Locals", 0x3C));
}

// =====================================================================================
//  Globals
// =====================================================================================
namespace addr {
#ifdef _WIN64
// Filled once by BindLegacyGlobals() below after game::binding::Install has resolved the symbols; the keys are the
// original 1.0 US addresses the source was written against. Zero until then.
inline uintptr_t Players = 0;
inline uintptr_t PlayerInFocus = 0;
inline uintptr_t TimeInMs = 0;
inline uintptr_t TimeStep = 0;
inline uintptr_t FrameCounter = 0;
inline uintptr_t UserPause = 0;
inline uintptr_t CodePause = 0;
inline uintptr_t TheCamera = 0;
inline uintptr_t GameState = 0;
inline uintptr_t MenuManager = 0;
inline uintptr_t RsGlobal = 0;
inline uintptr_t D3DDevice = 0;
inline uintptr_t Pads = 0;
inline uintptr_t NewKeyState = 0;
inline uintptr_t OldKeyState = 0;
inline uintptr_t PedPool = 0;
inline uintptr_t VehiclePool = 0;
inline uintptr_t ObjectPool = 0;
inline uintptr_t ModelInfoPtrs = 0;
inline uintptr_t StreamingInfo = 0;
inline uintptr_t ForegroundApp = 0;
inline uintptr_t ScriptSpace = 0;
#else
constexpr uintptr_t Players = 0xB7CD98;          // CWorld::Players[2]
constexpr uintptr_t PlayerInFocus = 0xB7CD74;    // CWorld::PlayerInFocus (int8)
constexpr uintptr_t TimeInMs = 0xB7CB84;         // CTimer::m_snTimeInMilliseconds
constexpr uintptr_t TimeStep = 0xB7CB5C;         // CTimer::ms_fTimeStep
constexpr uintptr_t FrameCounter = 0xB7CB4C;     // CTimer::m_FrameCounter
constexpr uintptr_t UserPause = 0xB7CB49;        // CTimer::m_UserPause
constexpr uintptr_t CodePause = 0xB7CB48;        // CTimer::m_CodePause
constexpr uintptr_t TheCamera = 0xB6F028;
constexpr uintptr_t GameState = 0xC8D4C0;        // gGameState
constexpr uintptr_t MenuManager = 0xBA6748;      // FrontEndMenuManager
constexpr uintptr_t RsGlobal = 0xC17040;
constexpr uintptr_t D3DDevice = 0xC97C28;        // _RwD3DDevice (IDirect3DDevice9*)
constexpr uintptr_t Pads = 0xB73458;             // CPad::Pads[2]
constexpr uintptr_t NewKeyState = 0xB73190;      // CPad::NewKeyState
constexpr uintptr_t OldKeyState = 0xB72F20;
constexpr uintptr_t PedPool = 0xB74490;
constexpr uintptr_t VehiclePool = 0xB74494;
constexpr uintptr_t ObjectPool = 0xB7449C;
constexpr uintptr_t ModelInfoPtrs = 0xA9B0C8;    // CModelInfo::ms_modelInfoPtrs
constexpr uintptr_t StreamingInfo = 0x8E4CC0;    // CStreaming::ms_aInfoForModel (0x14 bytes each)
constexpr uintptr_t ForegroundApp = 0x8D621C;
constexpr uintptr_t ScriptSpace = 0xA49960;      // CTheScripts::ScriptSpace
#endif
}  // namespace addr

#ifdef _WIN64
// Maps the original 1.0 US globals named in namespace addr to the modern build's addresses. Call after
// game::binding::Install().
inline void BindLegacyGlobals() {
    addr::Players = binding::Resolve(0xB7CD98);
    addr::PlayerInFocus = binding::Resolve(0xB7CD74);
    addr::TimeInMs = binding::Resolve(0xB7CB84);
    addr::TimeStep = binding::Resolve(0xB7CB5C);
    addr::FrameCounter = binding::Resolve(0xB7CB4C);
    addr::UserPause = binding::Resolve(0xB7CB49);
    addr::CodePause = binding::Resolve(0xB7CB48);
    addr::TheCamera = binding::Resolve(0xB6F028);
    addr::GameState = binding::Resolve(0xC8D4C0);
    addr::MenuManager = binding::Resolve(0xBA6748);
    addr::RsGlobal = binding::Resolve(0xC17040);
    addr::D3DDevice = binding::Resolve(0xC97C28);
    addr::Pads = binding::Resolve(0xB73458);
    addr::NewKeyState = binding::Resolve(0xB73190);
    addr::OldKeyState = binding::Resolve(0xB72F20);
    addr::PedPool = binding::Resolve(0xB74490);
    addr::VehiclePool = binding::Resolve(0xB74494);
    addr::ObjectPool = binding::Resolve(0xB7449C);
    addr::ModelInfoPtrs = binding::Resolve(0xA9B0C8);
    addr::StreamingInfo = binding::Resolve(0x8E4CC0);
    addr::ForegroundApp = binding::Resolve(0x8D621C);
    addr::ScriptSpace = binding::Resolve(0xA49960);
}
#endif

inline CPlayerInfo* PlayerInfos() { return reinterpret_cast<CPlayerInfo*>(addr::Players); }
inline int8_t& PlayerInFocus() { return Ref<int8_t>(addr::PlayerInFocus); }
inline uint32_t TimeMs() { return Ref<uint32_t>(addr::TimeInMs); }
inline float TimeStep() { return Ref<float>(addr::TimeStep); }
inline int32_t GameState() { return Ref<int32_t>(addr::GameState); }
inline bool MenuActive() { return Ref<uint8_t>(addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "m_bMenuActive", 0x5C)) != 0; }
// FrontEndMenuManager.m_ControlMethod, a byte (CMenuManager::LoadSettings reads it at 0x57CAA8): 1 when the game is set
// to be played on a pad (its camera then takes the right stick, not the mouse)
inline bool PadControls() { return Ref<uint8_t>(addr::MenuManager + GAME_FIELD_OFFSET("CMenuManager", "m_ControlMethod", 0xD0)) == 1; }
inline void* D3DDevice() { return Ref<void*>(addr::D3DDevice); }
inline CPad* GetPad(int i) { return reinterpret_cast<CPad*>(addr::Pads) + i; }
inline bool IsForeground() { return Ref<uint8_t>(addr::ForegroundApp) != 0; }

// RsGlobal.ps->window (HWND). RsGlobal: appName(0) maximumWidth(4) maximumHeight(8) frameLimit(C)
// quit(10) ps(14). PsGlobalType: window(0).
inline void*& RsGlobalPs() { return Ref<void*>(addr::RsGlobal + GAME_FIELD_OFFSET("RsGlobalType", "ps", 0x14)); }
inline int32_t& ScreenWidthRef() { return Ref<int32_t>(addr::RsGlobal + GAME_FIELD_OFFSET("RsGlobalType", "screenWidth", 0x04)); }
inline int32_t& ScreenHeightRef() { return Ref<int32_t>(addr::RsGlobal + GAME_FIELD_OFFSET("RsGlobalType", "screenHeight", 0x08)); }
inline uint8_t& RsGlobalQuit() { return Ref<uint8_t>(addr::RsGlobal + GAME_FIELD_OFFSET("RsGlobalType", "quit", 0x10)); }
inline void* GameWindow() {
    void* ps = RsGlobalPs();
    return ps ? Ref<void*>((uintptr_t)ps) : nullptr;
}
inline int ScreenWidth() { return ScreenWidthRef(); }   // RsGlobal.maximumWidth
inline int ScreenHeight() { return ScreenHeightRef(); }  // RsGlobal.maximumHeight

// TheCamera (CCamera @0xB6F028) and its active CCam (0x238 bytes each, array at +0x174)
namespace cam {
inline uint8_t& ActiveCamIndex() { return Ref<uint8_t>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "ActiveCam", 0x59)); }
inline uintptr_t Active() {
    return addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "Cams", 0x174) +
           (uintptr_t)ActiveCamIndex() * GAME_CLASS_SIZE("CCam", 0x238);
}
inline uint16_t& Mode() { return Ref<uint16_t>(Active() + GAME_FIELD_OFFSET("CCam", "Mode", 0x0C)); }
inline float& Fov() { return Ref<float>(Active() + GAME_FIELD_OFFSET("CCam", "FOV", 0xB4)); }
inline float& Alpha() { return Ref<float>(Active() + GAME_FIELD_OFFSET("CCam", "Alpha", 0xAC)); }
inline float& Beta() { return Ref<float>(Active() + GAME_FIELD_OFFSET("CCam", "Beta", 0xBC)); }
inline CVector& Front() { return Ref<CVector>(Active() + GAME_FIELD_OFFSET("CCam", "Front", 0x190)); }
inline CVector& Source() { return Ref<CVector>(Active() + GAME_FIELD_OFFSET("CCam", "Source", 0x19C)); }
inline CVector& Up() { return Ref<CVector>(Active() + GAME_FIELD_OFFSET("CCam", "Up", 0x1B4)); }
inline float& Orientation() { return Ref<float>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "Orientation", 0x150)); }
inline uint16_t& WeaponMode() {
    return Ref<uint16_t>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "PlayerWeaponMode", 0x830) +
                         GAME_FIELD_OFFSET("CQueuedMode", "Mode", 0x00));
}
inline uint8_t& UseMouse3rdPerson() { return Ref<uint8_t>(0xB6EC2E); }
#ifdef _WIN64
// The legacy crosshair multiplier globals have no symbol in sa_modern; keep the values in client storage.
inline float g_crosshairMultX = 1.0f, g_crosshairMultY = 1.0f;
inline float& CrosshairMultX() { return g_crosshairMultX; }
inline float& CrosshairMultY() { return g_crosshairMultY; }
#else
inline float& CrosshairMultX() { return Ref<float>(0xB6EC14); }
inline float& CrosshairMultY() { return Ref<float>(0xB6EC10); }
#endif
inline bool WideScreenOn() { return Ref<uint8_t>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_WideScreenOn", 0x3D)) != 0; }
}  // namespace cam

// =====================================================================================
//  Functions
// =====================================================================================
inline CPlayerPed* FindPlayerPed(int id = -1) { return Call<0x56E210, CPlayerPed*>(id); }
inline CVehicle* FindPlayerVehicle(int id = -1, bool includeRemote = false) {
    return Call<0x56E0D0, CVehicle*>(id, includeRemote);
}

CPoolHeader* PedPool();
CPoolHeader* VehiclePool();
CPoolHeader* ObjectPool();
#ifdef _WIN64
// Storage stride of CPool<CPed,CCopPed>, CPool<CVehicle,char[3136]> and CPool<CObject,CCutsceneObject> in sa_modern.
constexpr int kPedPoolElemSize = 2504;
constexpr int kVehiclePoolElemSize = 3136;
constexpr int kObjectPoolElemSize = 536;
#else
constexpr int kPedPoolElemSize = 0x7C4;
constexpr int kVehiclePoolElemSize = 0xA18;
constexpr int kObjectPoolElemSize = 0x19C;
#endif

// Number of entries in CTheScripts::MissionCleanUp::cleanup_entities (v0.5.0: 256, PC: 75).
inline int MissionCleanupSlots() {
    static const int n = GAME_FIELD_OFFSET("CMissionCleanup", "Count", 600) / GAME_CLASS_SIZE("cleanup_entity_struct", 8);
    return n;
}

int GetPedRef(CPed* ped);
CPed* GetPed(int handle);
int GetVehicleRef(CVehicle* v);
CVehicle* GetVehicle(int handle);
int GetObjectRef(CObject* o);
CObject* GetObject(int handle);
// Checks that a pointer still refers to a live entity in the corresponding pool.
bool IsPedValid(CPed* ped);
bool IsVehicleValid(CVehicle* v);
bool IsObjectValid(CObject* o);
// The slots the copies leave to the game. A pool's new gives null when it is full and the script commands that create
// people, cars and objects crash on it (CREATE_CHAR at 0x467654), a mission's too; the game itself frees its own random
// people and cars below 8 free slots, never the copies (they are script entities).
constexpr int kKeepPeds = 12, kKeepVehicles = 10, kKeepObjects = 20;
bool HasRoom(CPoolHeader* pool, int keep, const char* what);  // more than keep slots free, or a warning now and then

void RequestModel(int model, int flags = 2 /* STREAMING_GAME_REQUIRED: MarkModelNotNeeded clears it */);
void RequestCopyModel(int model, bool mission);  // for a copy of the other game's person or car
void LoadAllRequestedModels(bool onlyPriority = false);
bool IsModelLoaded(int model);
int ModelLoadState(int model);  // 0 not asked for, 1 in memory, 2 asked for, 3 being read, 4 finishing; -1 no such model
// its CStreamingInfo (0x14: +6 flags, +0xC size on the disc, +0x10 load state), wherever a limit adjuster put the table
uint8_t* StreamingInfoOf(int model);
// The model tables where the game's code reads them (#88): a limit adjuster's ID limit patch (fastman92's) moves them and
// gives them more ids, and corrects the game's code in place. CStreaming::RemoveModel (0x4089A0) holds them all; the
// game's own values when its code there is not as expected (replaced, not corrected).
uintptr_t ModelInfoTable();  // CModelInfo::ms_modelInfoPtrs
int ModelCount();            // model ids, the first txd's resource id (20000 in the game)
int IfpBase();               // the first IFP's resource id (25575 in the game)
int ResourceCount();         // all streamed resources (v0.5.0: 51685; legacy: 26316)
int UsedObjectCount();       // CTheScripts::NumberOfUsedObjects (v0.5.0 up to 4096; legacy: 395)
bool ModelTablesKnown();     // the code they are read from is the game's or corrected in place
void* ModelInfoOf(int model);  // CModelInfo::GetModelInfo, null for none
uintptr_t AnimBlocksTable();   // CAnimManager::ms_aAnimBlocks (0x20 bytes each)
uintptr_t AnimationsTable();   // CAnimManager::ms_aAnimations (0x18 bytes each)
bool LoadModelNow(int model);  // request + blocking load
int8_t TrueArea(CEntity* e);   // its area, with a door's fade seen through
// our player's area as the other games are told it and as theirs is compared with it: CJ's own, or outside a cutscene the
// interior a script shows while CJ's own stays 0 (HEIST2's dam hall)
int8_t PlayerArea(CEntity* me);
void MarkModelNotNeeded(int model);
bool IsValidModel(int model);
bool IsVehicleModel(int model);
bool IsPedModel(int model);
bool IsObjectModel(int model);  // known here and neither a ped nor a vehicle: what CREATE_OBJECT and pickups can use
// A weapon type this game has: its own (up to the parachute, 46), or past them one of a limit adjuster's weapon table.
bool WeaponInTable(int type);
// The model of a weapon type in the game's weapon table, -1 if none.
int WeaponModelId(int type);
// What this game's save loader can hold: its pools and the loops of its block loaders where its code has them (a limit
// adjuster corrects them in place), for save::Check of a world from another game
coop::save::Room SaveRoom();
std::vector<std::string> GarageNames();  // CGarages::aGarages, in the game's order
// Bytes of the loaded main.scm's global variables (its first GOTO's target), 0 before one is loaded. Past them is its
// code: an offset from the network or a world goes no further.
inline uint8_t* TaskManagerOf(void* intelligence) {
    return intelligence ? reinterpret_cast<uint8_t*>(intelligence) + GAME_FIELD_OFFSET("CPedIntelligence", "m_taskManager", 0x04) : nullptr;
}
inline int32_t* ScriptParams() { return reinterpret_cast<int32_t*>(ResolveKey(0xA43C78)); }  // CTheScripts::ScriptParams
inline int32_t* StatsInt() { return reinterpret_cast<int32_t*>(ResolveKey(0xB79000)); }    // CStats::StatTypesInt
inline float* StatsFloat() { return reinterpret_cast<float*>(ResolveKey(0xB79380)); }      // CStats::StatTypesFloat
// The legacy stats block laid StatTypesInt (223 ints), StatTypesFloat (82 floats at 0x380) and the counters after them
// (0x4C8..0x538) contiguously. sa_modern keeps the two arrays apart; these helpers keep the legacy block layout for
// profiles and the wire, while reading/writing the real arrays.
inline void ReadStatsBlock(void* out, size_t n) {
#ifdef _WIN64
    memset(out, 0, n);
    const size_t ints = n < 0x37C ? n : 0x37C;
    if (ints) memcpy(out, StatsInt(), ints);
    if (n > 0x380) {
        size_t floats = n - 0x380;
        if (floats > 0x148) floats = 0x148;
        memcpy(reinterpret_cast<uint8_t*>(out) + 0x380, StatsFloat(), floats);
    }
#else
    memcpy(out, reinterpret_cast<void*>(0xB79000), n);
#endif
}
inline void WriteStatsBlock(const void* in, size_t n) {
#ifdef _WIN64
    const size_t ints = n < 0x37C ? n : 0x37C;
    if (ints) memcpy(StatsInt(), in, ints);
    if (n > 0x380) {
        size_t floats = n - 0x380;
        if (floats > 0x148) floats = 0x148;
        memcpy(StatsFloat(), reinterpret_cast<const uint8_t*>(in) + 0x380, floats);
    }
#else
    memcpy(reinterpret_cast<void*>(0xB79000), in, n);
#endif
}
uint32_t ScriptVariables();
// A person's skinned clump rigged as CJ's models are: bones 301 and 302 at the upper arms, the helpers
// CPed::ShoulderBoneRotation turns (the game does it to CJ's models alone). Others have them on the chest.
bool ShoulderHelpers(void* clump);
// A walk set of ped.ifp, always in memory (man, woman, gang1 and the rest of animgrp.dat's): not the skaters', whose file
// comes and goes with their model
bool PedWalkGroup(int group);
int WalkGroupByName(const char* name);  // animgrp.dat's set of that name, -1 for none

// CGarage::IsPointInsideGarage is inlined in sa_modern; implement its body from the layout fields.
bool GarageIsPointInside(const void* garage, const CVector& p);
// CEntryExit::IsInArea is inlined in sa_modern; implement its body from the layout fields.
bool EntryExitIsInArea(const void* enex, const CVector& p);
void WorldAdd(CEntity* e);
void WorldRemove(CEntity* e);

// Moves an entity without physics (matrix + RenderWare frame).
void SetEntityPosition(CEntity* e, const CVector& pos);
// The light of an interior, as going through its door sets it (CEntryExit::TransitionFinished: the timecycle's extra
// colour of the interior's own entrance nearest to pos), or none outside. For players moved there by our code.
void LightArea(int area, const CVector& pos);
// The street door into interior `area` whose inside door is in the same building as `inside` (one area holds many: all
// the Bincos), the one nearest `hint` (where the player came from): a CEntryExit, or null. Going through it sets it on
// the ped (CPed::m_pEnex: the radar centres on it, a death inside comes back by the hospital nearest it, the interior
// manager starts the shop's scripts).
void* StreetDoorOf(int area, const CVector& inside, const CVector& hint);
CVector DoorSpot(void* enex);  // the middle of its entrance
// World -> screen (game screen space = back buffer pixels). Returns false when behind the camera.
bool WorldToScreen(const CVector& world, float& sx, float& sy, float& depth);
// CPlayerInfo of a player ped (handles our remote player outside CWorld::Players).
inline CPlayerInfo* PlayerInfo(int slot) {
#ifdef _WIN64
    // CPlayerInfo is 464 bytes in sa_modern vs 400 in 1.0 US; PlayerInfos()[slot] would step by the legacy size.
    return reinterpret_cast<CPlayerInfo*>(reinterpret_cast<uint8_t*>(PlayerInfos()) + (uintptr_t)slot * GAME_CLASS_SIZE("CPlayerInfo", 0x190));
#else
    return PlayerInfos() + slot;
#endif
}

}  // namespace game
