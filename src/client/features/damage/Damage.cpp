// Damage between the two games. Who decides a hit:
//  * NPCs and vehicles are damaged only by their owner's game: a hit of the local player on a mirror is
//    sent to the owner, which applies it with the game's own damage functions (the NPC then reacts to
//    the remote player as the attacker: flees, fights back, dies);
//  * shots of the remote player are only replayed here (pad emulation): their damage is dropped, the
//    shooter's game reports its hits itself. Vehicle collisions are the exception: they are simulated
//    by the victim's owner anyway, so they are never forwarded;
//  * everything else (NPC shots, explosions, fire) hurts whatever this game owns, the local player too;
//  * the other player's blasts go off here as well (Fire.cpp) and hurt the peds this game owns: its copies of them are
//    proof against blasts in the shooter's game. Cars take a blast there and the hit is forwarded, as a bullet's;
//  * an NPC's punch or blade on the remote player is sent to that player's game: the remote ped here has every proof,
//    and the NPC's mirror there only plays the animation (its gunfire needs nothing: the mirror there shoots for real).
//    A mirror's own blow on a player counts nowhere: its owner tells the blows. A blow goes with the hitter's move in its
//    game, and the victim's game reacts to that move (FightAs), from the side its player really turns to the hitter;
//  * a ped killed by the other player drops its money and weapon in the killer's game, where the killer is;
//  * a crime is charged by the game of whoever committed it: the owner keeps its own player's wanted level when it
//    applies the other player's hit, and the hitter's game reports the crime itself;
//  * a kill counts (stats, respect, rampages, gang war provocation) in the killer's game: the owner of the ped tells it.
//    The gang wars run in the host's game only, so the partner's kills of the enemy gangs near the host provoke them there;
//  * the players hurt each other only with friendly fire (the host's choice). The shooter's game reports its bullets
//    and blows on the other player (it sees them hit), the victim's game lets the other player's explosions, fire and
//    car hurt its player (the copy here is proof against them, so they never reach the shooter's game);
//  * during a scripted scene (the camera's wide screen) the other player's side hurts nothing here: its player keeps
//    playing while this one watches, and a mission failed when its people got hurt in the scene.
#include <algorithm>
#include <cmath>
#include <set>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int WEAPON_LAST_MELEE = 15, WEAPON_PISTOL = 22, WEAPON_SNIPERRIFLE = 34, WEAPON_MINIGUN = 38,
              WEAPON_SPRAYCAN = 41, WEAPON_EXTINGUISHER = 42, WEAPON_RAMMEDBYCAR = 49, WEAPON_RUNOVERBYCAR = 50,
              WEAPON_EXPLOSION = 51, WEAPON_UZI_DRIVEBY = 52;
bool IsCollision(int weapon) { return weapon == WEAPON_RAMMEDBYCAR || weapon == WEAPON_RUNOVERBYCAR; }
// TARGET_PLAYER: an NPC hit the player (netId is the NPC), TARGET_PLAYER_BY_PLAYER: the sender hit the player itself,
// KILLED_BY_YOU: the receiver's hit killed the sender's ped (piece is the headshot), GANG_KILL: the partner killed an
// enemy gang member (weapon is its ped type) for the host's gang wars, TARGET_PED_BY_PED: the sender's ped hit the
// receiver's (a u16 of the attacker follows), TARGET_PED_BY_CAR: a car of the sender's game ran it down (a u16 of the car)
enum : uint8_t {
    TARGET_PED = 1, TARGET_VEHICLE = 2, TARGET_PLAYER = 3, TARGET_PLAYER_BY_PLAYER = 4, KILLED_BY_YOU = 5, GANG_KILL = 6,
    TARGET_PED_BY_PED = 7, TARGET_PED_BY_CAR = 8
};
constexpr int CRIME_DAMAGED_PED = 2, CRIME_DAMAGED_COP = 3, CRIME_DAMAGE_CAR = 4, CRIME_DAMAGE_COP_CAR = 5,
              CRIME_KILL_PED_WITH_CAR = 10, CRIME_KILL_COP_PED_WITH_CAR = 11;

// Our player's hit on a copy is our crime (its owner applies the hit charging nobody), charged as the game charges its
// player's own hits (CEventDamage::ReportCriminalEvent, gunshots as damage to a car included): queued, and the police
// who see it give the stars through the mission's wanted multiplier. CCrime::ReportCrime gave a star at once with a cop
// near, past a multiplier of 0: the partner got stars in missions that give the host none.
void ChargeCrime(CPed* victim, int pedType, int weapon) {
    bool cop = pedType == PED_TYPE_COP;
    int crime;
    if (weapon <= 9) crime = cop ? CRIME_DAMAGED_COP : CRIME_DAMAGED_PED;  // up to the chainsaw
    else if (weapon <= 40 || weapon == WEAPON_SPRAYCAN) crime = cop ? CRIME_DAMAGE_COP_CAR : CRIME_DAMAGE_CAR;
    else if (IsCollision(weapon)) crime = cop ? CRIME_KILL_COP_PED_WITH_CAR : CRIME_KILL_PED_WITH_CAR;
    else return;
    CPlayerPed* me = FindPlayerPed(0);
    void* wanted = Call<0x56E230, void*>(-1);  // FindPlayerWanted
    if (!me || !wanted) return;
    bool dontCare = Call<0x608A40, bool>(pedType);  // CPedType::PoliceDontCareAboutCrimesAgainstPedType
    CVector at = me->GetPosition();
    CallMethod<0x562410>(wanted, crime, &at, (uint32_t)(uintptr_t)victim, dontCare);  // CWanted::RegisterCrime
}

// The engine charges a crime to the player in focus (CEventGroup::Add -> ReportCriminalEvent -> FindPlayerWanted):
// the other player's hits, applied here, raised this player's wanted level. It is put back as it was (CWanted up to
// its police scanner, an audio entity left alone).
struct KeepWanted {
    uint8_t* wanted = nullptr;
    std::vector<uint8_t> saved;
    KeepWanted() {
        CPlayerPed* me = FindPlayerPed(0);
        if (me && me->PlayerData()) wanted = (uint8_t*)me->Wanted();
        // CWanted up to the embedded police scanner audio entity (0x21C in the 32-bit build, 0x308 on x86-64).
        if (wanted) {
            saved.resize((size_t)GAME_FIELD_OFFSET("CWanted", "m_PoliceScannerAudioEntity", 0x21C));
            memcpy(saved.data(), wanted, saved.size());
        }
    }
    ~KeepWanted() {
        if (wanted && !saved.empty()) memcpy(wanted, saved.data(), saved.size());
    }
};

// SET_CHAR_ONLY_DAMAGED_BY_PLAYER and SET_CAR_ONLY_DAMAGED_BY_PLAYER (a mission's target, a vigilante's criminals)
// let through only FindPlayerPed's hits (CEventDamage::AffectsPed, CVehicle::CanVehicleBeDamaged): the other
// player is a player too, so the flag is off while its hit is applied
struct AsPlayersHit {
    uint32_t& flags;
    bool had;
    explicit AsPlayersHit(CPhysical* e) : flags(e->PhysicalFlags()), had(flags & CPhysical::PF_INVULNERABLE) {
        flags &= ~CPhysical::PF_INVULNERABLE;
    }
    ~AsPlayersHit() {
        if (had) flags |= CPhysical::PF_INVULNERABLE;
    }
};

// a bullet or a blow: the shooter's game sees where it hits
bool IsDirect(int weapon) {
    return weapon <= WEAPON_LAST_MELEE || (weapon >= WEAPON_PISTOL && weapon <= WEAPON_SNIPERRIFLE) || weapon == WEAPON_MINIGUN ||
           weapon == WEAPON_UZI_DRIVEBY;
}
// a spray never reaches a mirror (mirrors are fire-proof and CShotInfo skips them): the owner applies the remote
// player's own spray on its peds
bool IsSpray(int weapon) { return weapon == WEAPON_SPRAYCAN || weapon == WEAPON_EXTINGUISHER; }

CPed* DriverOf(CEntity* e) { return e && e->IsVehicle() ? ((CVehicle*)e)->Driver() : nullptr; }

bool IsLocalPlayerEntity(CEntity* e) {
    CPlayerPed* me = FindPlayerPed(0);
    return e && me && (e == me || DriverOf(e) == me || e == (CEntity*)PlayerInfos()[0].RemoteVehicle());  // its toy too
}

bool IsRemotePlayerEntity(CEntity* e) {
    if (!e) return false;
    CPed* ped = e->IsPed() ? (CPed*)e : DriverOf(e);
    return ped && Players::Instance().FindByPed(ped);
}

// Two gunners on one vehicle (ATTACH_CHAR_TO_CAR) stand shoulder to shoulder, and with friendly fire their bullets went
// into each other and into the car under them ("Reuniting the Families" for four, 14.11). They spare each other and it
// with friendly fire too (the user's choice, 16.11).
bool SameRide(CEntity* a, CEntity* b) {
    CPed* pa = a && a->IsPed() ? (CPed*)a : DriverOf(a);
    CPed* pb = b && b->IsPed() ? (CPed*)b : DriverOf(b);
    return pa && pb && pa->AttachedTo() && pa->AttachedTo() == pb->AttachedTo();
}

// the other player, its car, or a car or ped its game owns (a copy here)
bool FromOtherSide(CEntity* e) {
    if (!e) return false;
    if (IsRemotePlayerEntity(e)) return true;
    if (e->IsVehicle()) {
        NetVehicle* nv = Vehicles::Instance().Find((CVehicle*)e);
        return nv && Vehicles::Instance().IsMirror(*nv);
    }
    NetPed* np = e->IsPed() ? Peds::Instance().Find((CPed*)e) : nullptr;
    return np && np->owner != Net().MyId();
}

void SendDamage(uint8_t kind, uint8_t owner, uint16_t netId, int weapon, float damage, int piece, int dir, const CVector& pos,
                uint16_t attacker = 0, CEntity* hitter = nullptr) {
    Writer w(proto::G_DAMAGE);
    w.U8(kind);
    w.U8(owner);
    w.U16(netId);
    w.U8((uint8_t)weapon);
    w.F32(damage);
    w.U8((uint8_t)piece);
    w.U8((uint8_t)dir);
    w.Vec({pos.x, pos.y, pos.z});
    if (kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR) w.U16(attacker);
    if (weapon <= WEAPON_LAST_MELEE) {  // the blow's move here (FightAs there): two bytes an older build leaves unread
        void* intel = hitter && hitter->IsPed() ? ((CPed*)hitter)->Intelligence() : nullptr;
        void* fight = intel ? CallMethod<0x600F30, void*>(intel) : nullptr;  // CPedIntelligence::GetTaskFighting
        w.U8(fight ? Field<uint8_t>(fight, GAME_FIELD_OFFSET("CTaskSimpleFight", "m_nComboSet", 0x24)) : 0xFF);  // CTaskSimpleFight::m_nComboSet
        w.U8(fight ? Field<uint8_t>(fight, GAME_FIELD_OFFSET("CTaskSimpleFight", "m_nCurrentMove", 0x25)) : 0xFF);  // m_nCurrentMove
    }
    Net().Send(proto::CH_RELIABLE, w);
}

// The reaction to a blow (CEventDamage::ComputeDamageAnim: the style's HitA_1..3, a combo's knock-down) and a katana's
// kill (ComputeWillForceDeath) come from the hitter's fight (GetTaskFighting: its secondary attack task). A mirror has
// none, so the victim flinched the same way whatever hit it, and a copy's replayed fight may be a move off (29.10: the
// partner's reactions did not fit the blows). For the damage call the slot shows a fight in the move the hitter's game
// had; only those two bytes of it are read, and the slot gets its own task back right after.
struct FightAs {
    void** slot = nullptr;
    void* saved = nullptr;
    std::vector<uint8_t> task;  // CTaskSimpleFight (0x28 bytes on 32-bit, 0x40 on x86-64)
    FightAs(CEntity* hitter, uint8_t set, uint8_t move) {
        if (!hitter || !hitter->IsPed() || set < 4 || set > 16 || move > 4) return;  // m_aComboData's 13 sets, HIT_1..FIGHTIDLE
        auto* intel = (uint8_t*)((CPed*)hitter)->Intelligence();
        if (!intel) return;
        slot = (void**)(intel + GAME_FIELD_OFFSET("CPedIntelligence", "m_taskManager", 0x04) + GAME_FIELD_OFFSET("CTaskManager", "m_tasksSecondary", 0x14));  // CTaskManager::m_aSecondaryTasks[TASK_SECONDARY_ATTACK]
        saved = *slot;
        task.assign((size_t)GAME_CLASS_SIZE("CTaskSimpleFight", 0x28), 0);
        uint8_t* t = task.data();
#ifdef _WIN64
        *(uintptr_t*)t = game::binding::Symbol("??_7CTaskSimpleFight@@6B@");  // CTaskSimpleFight's vtable
#else
        *(uintptr_t*)t = 0x86D684;  // CTaskSimpleFight's vtable (its GetTaskType says 1016)
#endif
        Field<uint8_t>(t, GAME_FIELD_OFFSET("CTaskSimpleFight", "m_nComboSet", 0x24)) = set;
        Field<uint8_t>(t, GAME_FIELD_OFFSET("CTaskSimpleFight", "m_nCurrentMove", 0x25)) = move;
        *slot = t;
    }
    ~FightAs() {
        if (slot) *slot = saved;
    }
    FightAs(const FightAs&) = delete;
    FightAs& operator=(const FightAs&) = delete;
};

// A blow on our player is judged from where the hitter stands to our player as it turns here (ComputePedShotSide, as
// FightHitPed does): the other game judged it against its copy of our player, whose heading lags a little behind
int SideHere(CEntity* hitter, int weapon, int dir) {
    CPlayerPed* me = FindPlayerPed(0);
    if (weapon > WEAPON_LAST_MELEE || !hitter || !me) return dir;
    CVector at = hitter->GetPosition();
    return (at - me->GetPosition()).Length() > 3.0f ? dir : Call<0x5F13F0, int>((CPed*)me, &at);  // CPedGeometryAnalyser::ComputePedShotSide
}

using GenerateDamageFn = bool(__cdecl*)(CPed*, CEntity*, int, int, int, int);
GenerateDamageFn g_origGenerateDamage = nullptr;

// CWeapon::GenerateDamageEvent(victim, creator, weapon, damage, bodyPart, direction): every ped damage
// (bullets, melee, explosions, fire, vehicle hits) goes through it. It tells whether the hit counts (blood, a fight
// hit): one decided in the other game still does here.
bool __cdecl HookGenerateDamageEvent(CPed* victim, CEntity* creator, int weapon, int damage, int piece, int dir) {
    if (Net().Online() && victim && core::IsPlayerReady()) {
        // a copy dies of the hit that killed it in its owner's game: the game picks its fall (Peds::ApplyMirror)
        if (NetPed* dn = Peds::Instance().Find(victim); dn && dn->dying)
            return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
        if (cam::WideScreenOn() && FromOtherSide(creator)) return true;  // see the top of the file
        bool fromRemote = IsRemotePlayerEntity(creator);
        if (fromRemote && victim == FindPlayerPed(0))  // see the top of the file
            return Net().FriendlyFire() && !IsDirect(weapon) && !SameRide(victim, creator)
                       ? g_origGenerateDamage(victim, creator, weapon, damage, piece, dir)
                       : true;
        // A mirrored ped's blow is its owner's to tell (TARGET_PLAYER from there). A mirror fighting here too (29.10: 29FE,
        // 1C47, 1F13) hit our player a second time out of step, and its blows on the copy went there as this game's
        if (weapon <= WEAPON_LAST_MELEE && !fromRemote && creator && creator->IsPed() &&
            (victim == FindPlayerPed(0) || Players::Instance().FindByPed(victim)))
            if (NetPed* np = Peds::Instance().Find((CPed*)creator); np && np->owner != Net().MyId()) return true;
        if (fromRemote && weapon == WEAPON_EXPLOSION) {  // see the top of the file
            NetPed* np = Peds::Instance().Find(victim);
            if ((np && np->owner != Net().MyId()) || Players::Instance().FindByPed(victim)) return true;
            KeepWanted keep;
            return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
        }
        if (!IsCollision(weapon) && fromRemote && !IsSpray(weapon)) return true;
        if (RemotePlayer* rp = Players::Instance().FindByPed(victim)) {
            if (weapon <= WEAPON_LAST_MELEE && creator && creator->IsPed() && !IsLocalPlayerEntity(creator)) {
                NetPed* attacker = Peds::Instance().Find((CPed*)creator);
                SendDamage(TARGET_PLAYER, rp->id, attacker ? attacker->netId : 0, weapon, (float)damage, piece, dir,
                           victim->GetPosition(), 0, creator);
                LOGD("NPC %04X hit player %d: weapon %d, damage %d", attacker ? attacker->netId : 0, rp->id, weapon, damage);
                return true;
            }
            if (Net().FriendlyFire() && IsDirect(weapon) && IsLocalPlayerEntity(creator)) {
                if (SameRide(victim, creator)) return true;
                SendDamage(TARGET_PLAYER_BY_PLAYER, rp->id, 0, weapon, (float)damage, piece, dir, victim->GetPosition(), 0, creator);
                LOGI("Hit player %d: weapon %d, damage %d", rp->id, weapon, damage);
                return true;
            }
        }
        if (NetPed* np = Peds::Instance().Find(victim); np && np->owner != Net().MyId()) {
            if (!IsCollision(weapon) && IsLocalPlayerEntity(creator) && !np->deadApplied) {
                SendDamage(TARGET_PED, np->owner, np->netId, weapon, (float)damage, piece, dir, victim->GetPosition(), 0, creator);
                np->lastHitMs = NowMs();
                np->hitWeapon = (uint8_t)weapon, np->hitPiece = (uint8_t)piece, np->hitDir = (uint8_t)dir;
                ChargeCrime(victim, np->pedType, weapon);
                LOGI("Hit ped %04X of player %d: weapon %d, damage %d", np->netId, np->owner, weapon, damage);
            } else if (!IsCollision(weapon) && creator && creator->IsPed() && !((CPed*)creator)->IsPlayer() && !np->deadApplied) {
                // one of our people hit it (a gang fight between the two games' people): its owner applies it, from its copy
                // of ours (copies have every proof, and our gangs' fists and bullets hurt nobody over there)
                NetPed* by = Peds::Instance().Find((CPed*)creator);
                if (!by || by->owner == Net().MyId()) {
                    SendDamage(TARGET_PED_BY_PED, np->owner, np->netId, weapon, (float)damage, piece, dir, victim->GetPosition(),
                               by ? by->netId : 0, creator);
                    LOGD("Our ped %04X hit ped %04X of player %d: weapon %d, damage %d", by ? by->netId : 0, np->netId, np->owner,
                         weapon, damage);
                }
            }
            return true;
        }
    }
    return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
}

// CFireManager::StartFire(target, creator, size, unused, lifetime, generations): a fire lit on a ped, a car or an
// object: a flamethrower's (CShotInfo::Update), a molotov's blast (CWorld::SetPedsOnFire) and a fire on the ground
// taking whoever stands in it (CFire::ProcessFire, with the first fire's creator). A burning player loses health in its
// own task (CTaskSimplePlayerOnFire: ComputeFireDamage), never through GenerateDamageEvent, so the other player's
// molotov or flamethrower, replayed here, burned our player to death with friendly fire off. Their fire lights nothing
// on our player without it (nor on a gunner of the same vehicle), and nothing of ours in a scripted scene, as their
// hits. The fire the owner's game tells of (Fire.cpp) has no creator and goes through.
//
// A fire on the ground spreads by itself (CFire::ProcessFire: CCreepingFire::TryToStartFireAtCoors), and what it starts
// has no creator; a flamethrower's fire on the ground has none from the start (CWeapon::FireAreaEffect, 3.5-6 m ahead
// of who fires). Our player standing in the other player's molotov still burned to death that way with the players'
// damage off (the bots' check of 18.11: the first fire was refused, its spread two seconds later was not). So a fire is
// "theirs" when another player's copy started it, when a fire of theirs spread into it, or when it began with no
// creator within a copy's flamethrower reach. The fire manager's 60 slots are reused: every fire started sets its mark.
constexpr int WEAPON_FLAMETHROWER = 37;
std::set<uintptr_t> g_theirFires;
uintptr_t g_fireNow = 0;  // the fire whose CFire::ProcessFire runs
bool TheirFire(uintptr_t f) { return f && (g_theirFires.count(f) || IsRemotePlayerEntity(Ref<CEntity*>(f + GAME_FIELD_OFFSET("CFire", "m_pEntityStartedFire", 0x14)))); }  // m_pEntityCreator
void MarkFire(uintptr_t f, bool theirs) {
    if (theirs) g_theirFires.insert(f);
    else g_theirFires.erase(f);
}

using ProcessFireFn = void(__fastcall*)(void*, void*);
ProcessFireFn g_origProcessFire = nullptr;
void __fastcall HookProcessFire(void* fire, void* edx) {
    g_fireNow = (uintptr_t)fire;
    g_origProcessFire(fire, edx);
    g_fireNow = 0;
}

// CFireManager::StartFire(CVector, size, unused, creator, lifetime, generations, unused): a fire on the ground
#ifdef _WIN64
// MS x64 ABI passes the 12-byte CVector by hidden pointer in RDX; declare it by value so clang matches the game's ABI.
using StartFireAtFn = uintptr_t(__fastcall*)(void*, CVector, float, uint8_t, CEntity*, uint32_t, int8_t, uint8_t);
StartFireAtFn g_origStartFireAt = nullptr;
uintptr_t __fastcall HookStartFireAt(void* mgr, CVector location, float size, uint8_t unused, CEntity* creator,
                                     uint32_t lifetime, int8_t generations, uint8_t unused2) {
    uintptr_t fire = g_origStartFireAt(mgr, location, size, unused, creator, lifetime, generations, unused2);
    if (!fire) return 0;
    bool theirs = Net().Online() && (IsRemotePlayerEntity(creator) || TheirFire(g_fireNow));
    if (Net().Online() && !theirs && !creator && !g_fireNow)
        for (auto& [id, rp] : Players::Instance().All())
            theirs = theirs || (rp.ped && IsPedValid(rp.ped) && rp.ped->ActiveWeapon().type == WEAPON_FLAMETHROWER &&
                                (rp.ped->GetPosition() - location).Length() < 8.0f);
    MarkFire(fire, theirs);
    return fire;
}
#else
using StartFireAtFn = uintptr_t(__fastcall*)(void*, void*, float, float, float, float, uint8_t, CEntity*, uint32_t, int8_t, uint8_t);
StartFireAtFn g_origStartFireAt = nullptr;
uintptr_t __fastcall HookStartFireAt(void* mgr, void* edx, float x, float y, float z, float size, uint8_t unused, CEntity* creator,
                                     uint32_t lifetime, int8_t generations, uint8_t unused2) {
    uintptr_t fire = g_origStartFireAt(mgr, edx, x, y, z, size, unused, creator, lifetime, generations, unused2);
    if (!fire) return 0;
    bool theirs = Net().Online() && (IsRemotePlayerEntity(creator) || TheirFire(g_fireNow));
    if (Net().Online() && !theirs && !creator && !g_fireNow)
        for (auto& [id, rp] : Players::Instance().All())
            theirs = theirs || (rp.ped && IsPedValid(rp.ped) && rp.ped->ActiveWeapon().type == WEAPON_FLAMETHROWER &&
                                (rp.ped->GetPosition() - CVector{x, y, z}).Length() < 8.0f);
    MarkFire(fire, theirs);
    return fire;
}
#endif

using StartFireOnFn = void*(__fastcall*)(void*, void*, CEntity*, CEntity*, float, uint8_t, uint32_t, int8_t);
StartFireOnFn g_origStartFireOn = nullptr;
void* __fastcall HookStartFireOn(void* mgr, void* edx, CEntity* target, CEntity* creator, float size, uint8_t unused,
                                 uint32_t lifetime, int8_t generations) {
    // theirs: lit by another player's copy, or by a fire of theirs that takes whoever stands in it
    bool theirs = Net().Online() && (creator ? IsRemotePlayerEntity(creator) : TheirFire(g_fireNow));
    if (Net().Online() && core::IsPlayerReady() && target) {
        if (creator && cam::WideScreenOn() && FromOtherSide(creator)) return nullptr;  // see the top of the file
        if (target == (CEntity*)FindPlayerPed(0) && theirs && (!Net().FriendlyFire() || (creator && SameRide(target, creator)))) {
            static uint64_t toldMs = 0;  // a flamethrower asks many times a second
            if (NowMs() - toldMs > 2000) toldMs = NowMs(), LOGD("Another player's fire does not light our player (the players' damage is off)");
            return nullptr;
        }
    }
    void* fire = g_origStartFireOn(mgr, edx, target, creator, size, unused, lifetime, generations);
    if (fire) MarkFire((uintptr_t)fire, theirs);
    return fire;
}

// CPed::KillPedWithCar(car, impulse, ...): a car knocks a ped down. The driver's game decides it: a mirror that the
// local player's car hits is sent to its owner (a mirror is collision-proof and would stand like a stone), and the
// remote player's car here hits nobody by itself, but this game's player with friendly fire.
using KillWithCarFn = void(__fastcall*)(CPed*, void*, CVehicle*, float, int);
KillWithCarFn g_origKillWithCar = nullptr;
void __fastcall HookKillPedWithCar(CPed* ped, void* edx, CVehicle* car, float impulse, int flag) {
    if (Net().Online() && car && core::IsPlayerReady()) {
        if (cam::WideScreenOn() && FromOtherSide(car)) return;
        CPed* driver = car->Driver();
        if (driver && Players::Instance().FindByPed(driver)) {
            // With friendly fire the other player's car hits ours, but not one that lies where it was pulled out, or gets
            // up: the jacker's copy drove off at once (its owner's gas held) over our player and killed it.
            auto busy = [&](int type) { return CallMethod<0x681740, void*>(game::TaskManagerOf(ped->Intelligence()), type) != nullptr; };
            bool down = ped->Intelligence() && (busy(823) || busy(824) || busy(825) || busy(818) || busy(821) ||  // be dragged out
                                                busy(205) || busy(208));                                          // get up
            if (Net().FriendlyFire() && ped == FindPlayerPed(0) && !down) g_origKillWithCar(ped, edx, car, impulse, flag);
            return;
        }
        if (NetPed* np = Peds::Instance().Find(ped); np && np->owner != Net().MyId()) {
            // a car this game drives (its traffic, one rolling empty, one our player rides in) runs down the other game's
            // people too: there they stood like stones in its way, here they went on walking
            NetVehicle* nv = Vehicles::Instance().Find(car);
            bool byUs = driver == FindPlayerPed(0);
            bool ourCar = !byUs && nv && !Vehicles::Instance().IsMirror(*nv) && !(driver && driver->IsPlayer());
            if ((byUs || ourCar) && !np->deadApplied && NowMs() - np->lastRamMs > 500) {
                np->lastRamMs = NowMs();
                float hit = std::clamp(impulse, 1.0f, 5000.0f);
                if (byUs) {
                    np->lastHitMs = NowMs();
                    np->hitWeapon = WEAPON_RAMMEDBYCAR;
                    SendDamage(TARGET_PED, np->owner, np->netId, WEAPON_RAMMEDBYCAR, hit, 0, 0, ped->GetPosition());
                    ChargeCrime(ped, np->pedType, WEAPON_RAMMEDBYCAR);
                } else {
                    SendDamage(TARGET_PED_BY_CAR, np->owner, np->netId, WEAPON_RAMMEDBYCAR, hit, 0, 0, ped->GetPosition(), nv->netId);
                }
                LOGI("Rammed ped %04X of player %d (impulse %.0f, %s)", np->netId, np->owner, impulse, byUs ? "our player" : "our car");
                // ...and it falls here at once, as its owner's does there: it stood like a stone in the car's way, the car
                // stopped against it, and it fell only when its owner's state came (27.10). The hit is the
                // game's own (its collision proof off for it), its harm stays the owner's: health high for the hit,
                // then back, no crime of it here (KeepWanted)
                int h = GetPedRef(ped);
                float health = ped->Health();
                Cmd(0x02AB).I(h).I(1).I(1).I(1).I(0).I(1).Run();  // SET_CHAR_PROOFS: collision off
                ped->Health() = 1000.0f;
                {
                    KeepWanted keep;
                    g_origKillWithCar(ped, edx, car, impulse, flag);
                }
                ped->Health() = health;
                Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CHAR_PROOFS: all again
            }
            return;
        }
        // Our own ped under the copy of a car no player drives: its game tells of the hit as well (TARGET_PED_BY_CAR),
        // and the ped took both, a mission's one could die of a single knock (18.11 audit). One knock of the two in a
        // second; the push under impulse 12 (the game's weak branch, 0x5F04C7) hurts nobody and goes on every frame.
        if (NetPed* own = impulse > 12.0f ? Peds::Instance().Find(ped) : nullptr)
            if (NetVehicle* nv = Vehicles::Instance().Find(car); nv && Vehicles::Instance().IsMirror(*nv)) {
                if (NowMs() - own->lastRamMs < 1000) return;
                own->lastRamMs = NowMs();
            }
    }
    g_origKillWithCar(ped, edx, car, impulse, flag);
}

// A knife's stealth kill hurts its victim itself (ProcessPlayerWeapon: CEventDamage and ComputeDamageResponse, then the
// victim's own CTaskSimpleStealthKill), never through GenerateDamageEvent: the other player's copy, run here under its
// owner's pad, killed this player with friendly fire off (issue #58). Between the players it is an ordinary stab then.
// With friendly fire on each game decided the kill for itself, from where its copy of the other one stood, and they did
// not agree: the knife went in in the victim's game alone, the attacker saw no kill (#125). The attacker's game decides
// now (the user's choice, 12.11): another player's copy never begins one here, and our player's tells the victim's game
// (G_STEALTH), whose player gets the victim's part of it as the game's event handler gives it (0x4C0338): KILL_KNIFE_PED_
// DAMAGE, then KILL_KNIFE_PED_DIE and the knife's damage. Each side's animation goes to the copies as an activity (Anims).
// A person of another game is knifed the same way (29.11, "Madd Dogg's Rhymes": the partner's knife from behind killed
// none of the host's guards): here only its copy got the victim's part, proof against everything, and the owner's game
// heard nothing. Its game gives the person the victim's part now (kStealthPed form of G_STEALTH).
constexpr int TASK_SIMPLE_STEALTH_KILL = 1027;
constexpr uint8_t kStealthPed = 0xFE;  // G_STEALTH's victim: a person, u8 its owner and u16 its net id follow (no player's id)
using StealthTestFn = bool(__fastcall*)(void*, void*, CPed*, bool);
StealthTestFn g_origStealthTest = nullptr;
uint8_t g_stealthVictim = 0xFF;  // our player began a kill of that player's copy: sent once its task is there
uint8_t g_stealthOwner = 0xFF;   // or of the copy of that game's person g_stealthPed
uint16_t g_stealthPed = 0;
uint64_t g_stealthSinceMs = 0;
bool __fastcall HookTestForStealthKill(void* intel, void* edx, CPed* target, bool full) {
    CPed* self = intel ? Field<CPed*>(intel, GAME_FIELD_OFFSET("CPedIntelligence", "m_pPed", 0x00)) : nullptr;  // CPedIntelligence::m_pPed
    if (Net().Online() && target) {
        if (self && Players::Instance().FindByPed(self)) return false;  // another player's copy: its own game decides
        if (!Net().FriendlyFire() && target->IsPlayer()) return false;
    }
    bool ok = g_origStealthTest(intel, edx, target, full);
    // the full test comes with the attack just pressed and the target in place: the caller begins the kill at once
    if (ok && full && Net().Online() && self == FindPlayerPed(0)) {
        if (const RemotePlayer* rp = Players::Instance().FindByPed(target)) g_stealthVictim = rp->id, g_stealthSinceMs = NowMs();
        else if (NetPed* np = Peds::Instance().Find(target); np && np->owner != Net().MyId())
            g_stealthOwner = np->owner, g_stealthPed = np->netId, g_stealthSinceMs = NowMs();
    }
    return ok;
}

void* StealthTask(CPed* ped) {  // CTaskManager::FindActiveTaskByType
    return ped && ped->Intelligence() ? CallMethod<0x681740, void*>(game::TaskManagerOf(ped->Intelligence()), TASK_SIMPLE_STEALTH_KILL) : nullptr;
}

void SendStealth() {
    if (g_stealthVictim == 0xFF && g_stealthOwner == 0xFF) return;
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* rp = g_stealthVictim != 0xFF ? Players::Instance().Get(g_stealthVictim) : nullptr;
    void* task = StealthTask(me);
    CPed* target = task ? Field<CPed*>(task, GAME_FIELD_OFFSET("CTaskSimpleStealthKill", "m_pOtherPed", 0x0C)) : nullptr;  // m_target: the kill of that copy began
    NetPed* np = g_stealthOwner != 0xFF && target ? Peds::Instance().Find(target) : nullptr;
    if (target && rp && rp->ped == target) {
        Writer w(proto::G_STEALTH);
        w.U8(g_stealthVictim);
        w.U8((uint8_t)Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskSimpleStealthKill", "m_nAnimGroup", 0x10)));  // m_animGrpId: the knife's
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our player knifed player %d from behind: its game plays its part", g_stealthVictim);
    } else if (np && np->owner == g_stealthOwner && np->netId == g_stealthPed) {
        Writer w(proto::G_STEALTH);
        w.U8(kStealthPed);
        w.U8((uint8_t)Field<int32_t>(task, GAME_FIELD_OFFSET("CTaskSimpleStealthKill", "m_nAnimGroup", 0x10)));
        w.U8(np->owner);
        w.U16(np->netId);
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our player knifed ped %04X of player %d from behind: its game plays the ped's part", np->netId, np->owner);
    } else if (NowMs() - g_stealthSinceMs < 500) {
        return;  // the task comes in this frame's processing
    }
    g_stealthVictim = g_stealthOwner = 0xFF;
}

// The victim's part (CTaskSimpleStealthKill: KILL_KNIFE_PED_DAMAGE, then KILL_KNIFE_PED_DIE and the attacker's knife in
// the damage it adds itself) in the physical response slot, as the game's event handler gives it
void GiveVictimsPart(CPed* victim, CPed* attacker, int group) {
    if (void* task = Call<0x61A5A0, void*>(GAME_CLASS_SIZE("CTaskSimpleStealthKill", 0x20))) {  // CTask::operator new
        CallMethod<0x6225F0>(task, false, attacker, group);   // CTaskSimpleStealthKill
        CallMethod<0x681AF0>(game::TaskManagerOf(victim->Intelligence()), task, 0, false);  // CTaskManager::SetTask
    }
}

void HandlePedKnifed(uint8_t from, int group, Reader& r) {
    uint8_t owner = r.U8();
    uint16_t netId = r.U16();
    if (!r.Ok() || owner != Net().MyId() || !core::IsPlayerReady()) return;
    const RemotePlayer* rp = Players::Instance().Get(from);
    CPed* attacker = rp ? rp->ped : nullptr;
    CPed* ped = Peds::Instance().FindOwned(netId);
    // as the game's own test (TestForStealthKill): on foot, alive; near the attacker, not in a cutscene, not twice
    if (!attacker || !ped || !ped->Intelligence() || ped->InVehicle() || ped->Health() < 1.0f || Ref<uint8_t>(0xB5F851) ||
        StealthTask(ped) || (attacker->GetPosition() - ped->GetPosition()).Length() > 4.0f)
        return LOGI("Player %d knifed our ped %04X from behind in its game: not here (gone, dead, in a car or far)", from, netId);
    GiveVictimsPart(ped, attacker, group);
    LOGI("Player %d knifed our ped %04X from behind: its part of the kill", from, netId);
}

void HandleStealth(uint8_t from, Reader& r) {
    uint8_t victim = r.U8();
    int group = r.U8();
    // the task's animations are looked up by this group in the game's table: none past it (data from the network)
    if (!r.Ok() || group >= (int)Ref<uint32_t>(0xB4EA28)) return;  // CAnimManager::ms_numAnimAssocDefinitions
    if (victim == kStealthPed) return HandlePedKnifed(from, group, r);
    if (victim != Net().MyId() || !Net().FriendlyFire() || !core::IsPlayerReady()) return;
    const RemotePlayer* rp = Players::Instance().Get(from);
    CPlayerPed* me = FindPlayerPed(0);
    CPed* attacker = rp ? rp->ped : nullptr;
    // as the game's own test: on foot, alive, near; not in a cutscene, and not twice
    if (!attacker || !me || me->InVehicle() || me->Health() < 1.0f || Ref<uint8_t>(0xB5F851) || StealthTask(me) ||
        (attacker->GetPosition() - me->GetPosition()).Length() > 4.0f || !me->Intelligence())
        return LOGI("Player %d knifed us from behind in its game: not here (gone, dead, in a car or far)", from);
    GiveVictimsPart(me, attacker, group);
    LOGI("Player %d knifed us from behind: our part of the kill", from);
}

using InflictDamageFn = void(__fastcall*)(CVehicle*, void*, CEntity*, int, float, CVector);
InflictDamageFn g_origInflictDamage = nullptr;

bool CarriesOtherPlayer(CVehicle* v) {
    if (v->Driver() && Players::Instance().FindByPed(v->Driver())) return true;
    for (int i = 0; i < v->MaxPassengers() && i < 8; ++i)
        if (CPed* p = v->Passengers()[i]; p && Players::Instance().FindByPed(p)) return true;
    // or the other player rides on it, a gunner or with no seat (ATTACH_CHAR_TO_CAR): Sweet drives his car in "Reuniting
    // the Families", and the partners' shots that hit it from its back went to the host's game as hits (14.11)
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.ped && rp.ped->AttachedTo() == (CPhysical*)v) return true;
    if (NetVehicle* nv = Vehicles::Instance().Find(v))  // or it is the toy the other player drives (RcToys)
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.toyNetId && rp.toyNetId == nv->netId) return true;
    return false;
}

// Without friendly fire a vehicle a player other than the shooter is in or on takes no hit from the shooter: our player,
// another player's copy, our RC toy. A PC shooter spares it itself (CarriesOtherPlayer), a phone of 13.12 sent such hits.
bool CarriesPlayerBut(CVehicle* v, uint8_t shooter) {
    CPlayerPed* me = FindPlayerPed(0);
    auto other = [&](CPed* p) {
        if (!p) return false;
        if (p == (CPed*)me) return true;
        RemotePlayer* rp = Players::Instance().FindByPed(p);
        return rp && rp->id != shooter;
    };
    if (other(v->Driver())) return true;
    for (int i = 0; i < v->MaxPassengers() && i < 8; ++i)
        if (other(v->Passengers()[i])) return true;
    if (me && me->AttachedTo() == (CPhysical*)v) return true;
    for (auto& [id, rp] : Players::Instance().All())
        if (id != shooter && rp.ped && rp.ped->AttachedTo() == (CPhysical*)v) return true;
    return PlayerInfos()[0].RemoteVehicle() == v;
}

// The petrol cap: a player's bullet within 0.25 m of the model's dummy 8 blows the car up (CVehicle::InflictDamage
// 0x6D7C90, as long as bPetrolTankIsWeakPoint). The hit went to the car's owner as a world point, and there the car stood
// as far off as its lag (14.12: a shot into the cap of a car another player drove never blew it up). The shooter's copy
// tells whether the bullet hit the cap (the hit's piece, unused for a vehicle: older builds read none), and the owner's
// game puts the hit on its own cap; its rules (the weak point, the proofs) decide there.
constexpr int kPetrolCapHit = 1;
bool PetrolCapAt(CVehicle* v, CVector& at) {
    void* info = ModelInfoOf(v->ModelIndex());
    auto* parts = info ? Field<const uint8_t*>(info, GAME_FIELD_OFFSET("CVehicleModelInfo", "m_pStructure", 0x5C)) : nullptr;  // CVehicleModelInfo::m_pVehicleStruct
    CMatrix* m = v->Matrix();
    if (!parts || !m) return false;
    const CVector& cap = *(const CVector*)(parts + 8 * 12);  // DUMMY_GAS_CAP
    if (cap.x == 0.0f && cap.y == 0.0f && cap.z == 0.0f) return false;
    at = m->pos + m->right * cap.x + m->forward * cap.y + m->up * cap.z;
    return true;
}

// CVehicle::InflictDamage(damager, weapon, damage, position): bullets, explosions and fire on vehicles
void __fastcall HookInflictDamage(CVehicle* v, void* edx, CEntity* damager, int weapon, float damage, CVector pos) {
    if (Net().Online() && v && core::IsPlayerReady()) {
        if (!IsCollision(weapon) && IsRemotePlayerEntity(damager)) return;
        if (cam::WideScreenOn() && FromOtherSide(damager)) return;
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) {
            // Without friendly fire our shots spare a vehicle the other player sits in: in "Just Business" the partner's
            // misses at the Russians hit Smoke's bike with the host on it, and its bar ran out about twice as fast (30.10)
            // A toy's gun (the RC Baron's, the RC Goblin's: CWeapon::FireOneInstantHitRound) hits with no damager and the
            // micro SMG's id: with our toy out, that is ours (RcToys, Zero's missions for two)
            bool toyRound = !damager && weapon == 28 && PlayerInfos()[0].RemoteVehicle();
            CPlayerPed* me = FindPlayerPed(0);
            bool weRideIt = me && me->AttachedTo() == (CPhysical*)v;  // a gunner on it: spared with friendly fire too (SameRide)
            if (!IsCollision(weapon) && !weRideIt && (IsLocalPlayerEntity(damager) || toyRound) &&
                (Net().FriendlyFire() || !CarriesOtherPlayer(v))) {
                CVector cap;
                bool onCap = IsLocalPlayerEntity(damager) && PetrolCapAt(v, cap) && (pos - cap).Length() < 0.25f;
                SendDamage(TARGET_VEHICLE, nv->owner, nv->netId, weapon, damage, onCap ? kPetrolCapHit : 0, 0, pos);
            }
            return;
        }
    }
    g_origInflictDamage(v, edx, damager, weapon, damage, pos);
}

using RegisterKillFn = void(__cdecl*)(CPed*, CEntity*, int, bool);
RegisterKillFn g_origRegisterKill = nullptr;

// CEventHandler::RegisterKill(ped, killer, weapon, headshot): a ped died of a hit. This game's ped killed by the other
// player is credited to that player's game and counts here as killed by somebody else (see the top of the file).
void __cdecl HookRegisterKill(CPed* ped, CEntity* killer, int weapon, bool headshot) {
    CPlayerPed* me = FindPlayerPed(0);
    if (Net().Online() && ped && killer && killer->IsPed() && core::IsPlayerReady()) {
        if (RemotePlayer* rp = Players::Instance().FindByPed((CPed*)killer)) {
            if (NetPed* np = Peds::Instance().Find(ped); np && np->owner == Net().MyId())
                SendDamage(KILLED_BY_YOU, rp->id, np->netId, weapon, 1.0f, headshot, 0, ped->GetPosition());
            killer = nullptr;
        } else if (killer == me && !Net().IsHost() && !me->InVehicle() &&
                   (ped->PedType() == PED_TYPE_GANG1 || ped->PedType() == PED_TYPE_GANG3)) {
            SendDamage(GANG_KILL, Net().HostId(), 0, ped->PedType(), 1.0f, 0, 0, ped->GetPosition());
        }
    }
    g_origRegisterKill(ped, killer, weapon, headshot);
}

void HandleDamage(uint8_t from, Reader& r) {
    uint8_t kind = r.U8(), owner = r.U8();
    uint16_t netId = r.U16();
    int weapon = r.U8();
    float damage = r.F32();
    int piece = r.U8(), dir = r.U8();
    Vec3 p = r.Vec();
    uint16_t by = kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR ? r.U16() : 0;
    uint8_t fightSet = 0xFF, fightMove = 0xFF;  // the blow's move in the hitter's game (none from an older build)
    if (weapon <= WEAPON_LAST_MELEE && r.Remaining() >= 2) fightSet = r.U8(), fightMove = r.U8();
    if (!r.Ok() || owner != Net().MyId() || !core::IsPlayerReady() || damage <= 0.0f || damage > 10000.0f) return;
    // the weapon info (80 entries), the ped pieces (to the head, 9) and the four hit directions are read at these unchecked
    // unchecked: a mod's weapon past them only when our table knows it as well (#143)
    if ((weapon > 58 /* WEAPON_FLARE */ && !WeaponInTable(weapon)) || piece > 9 || dir > 3) return;
    if (cam::WideScreenOn()) return;  // a scripted scene: the other game's hits are dropped (see the top of the file)
    const RemotePlayer* rp = Players::Instance().Get(from);
    CEntity* attacker = rp ? rp->ped : nullptr;
    if (kind == TARGET_PED) {
        if (CPed* ped = Peds::Instance().FindOwned(netId)) {
            {
                KeepWanted keep;
                AsPlayersHit player(ped);
                CVehicle* car = rp && rp->ped && rp->ped->InVehicle() ? rp->ped->Vehicle() : nullptr;
                // A member of our player's group (Sweet, Ryder, the Grove members called in) takes the other player's
                // stray bullet as from its leader: from the copy, no player to the game's rules for a player's own
                // group, Sweet fired back and chased the partner ("Sweet's Girl", #11). Enemies answer it as before.
                CEntity* by = attacker;
                if (CPlayerPed* me = FindPlayerPed(0); me && attacker) {
                    void* group = Call<0x5F7E80, void*>(ped);  // CPedGroups::GetPedsGroup
                    if (group && group == Call<0x5F7E80, void*>(me)) by = me;
                }
                FightAs fight(by, fightSet, fightMove);
                if (weapon == WEAPON_RAMMEDBYCAR && car) g_origKillWithCar(ped, nullptr, car, damage, 0);
                else if (weapon != WEAPON_RAMMEDBYCAR) g_origGenerateDamage(ped, by, weapon, (int)damage, piece, dir);
            }
            LOGI("Player %d hit our ped %04X: weapon %d, damage %.0f, health now %.0f", from, netId, weapon, damage, ped->Health());
            if (ped->Health() <= 0.0f) {  // the loot falls in the killer's game
                Cmd(0x087E).I(GetPedRef(ped)).I(0).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD false
                ped->Money() = 0;
            }
        }
    } else if (kind == TARGET_PED_BY_CAR) {
        NetVehicle* nv = Vehicles::Instance().Find(by);
        if (CPed* ped = Peds::Instance().FindOwned(netId); ped && nv && Vehicles::Alive(*nv)) {
            NetPed* np = damage > 12.0f ? Peds::Instance().Find(ped) : nullptr;
            if (np && NowMs() - np->lastRamMs < 1000) return;  // the car's copy here knocked it already (HookKillPedWithCar)
            if (np) np->lastRamMs = NowMs();
            KeepWanted keep;
            g_origKillWithCar(ped, nullptr, nv->veh, damage, 0);
            LOGI("A car of player %d hit our ped %04X (impulse %.0f)", from, netId, damage);
        }
    } else if (kind == TARGET_PED_BY_PED) {
        if (CPed* ped = Peds::Instance().FindOwned(netId)) {
            int h = by ? Peds::Instance().HandleOf(by) : -1;  // our copy of its ped: the attacker it fights back
            CPed* hitter = h >= 0 ? GetPed(h) : nullptr;
            KeepWanted keep;
            FightAs fight(hitter, fightSet, fightMove);
            g_origGenerateDamage(ped, hitter, weapon, (int)damage, piece, dir);
            LOGD("Ped %04X of player %d hit our ped %04X: weapon %d, damage %.0f", by, from, netId, weapon, damage);
        }
    } else if (kind == TARGET_PLAYER_BY_PLAYER) {
        if (!Net().FriendlyFire()) return;
        {
            KeepWanted keep;
            FightAs fight(attacker, fightSet, fightMove);
            g_origGenerateDamage(FindPlayerPed(0), attacker, weapon, (int)damage, piece, SideHere(attacker, weapon, dir));
        }
        LOGI("Player %d hit us: weapon %d, damage %.0f, health now %.0f", from, weapon, damage, FindPlayerPed(0)->Health());
    } else if (kind == TARGET_PLAYER) {
        // An NPC's blow, told by the game the NPC is in: a melee one (HookGenerateDamage sends no other) of its own
        // person, or of one this game knows nothing of. Any weapon from anyone's person killed our player with the
        // players' damage off.
        if (weapon > WEAPON_LAST_MELEE) return;
        if (uint8_t owner = Peds::Instance().OwnerOf(netId); owner != 0xFF && owner != from) return;
        int h = Peds::Instance().HandleOf(netId);
        CPed* npc = h >= 0 ? GetPed(h) : nullptr;
        {
            FightAs fight(npc, fightSet, fightMove);
            g_origGenerateDamage(FindPlayerPed(0), npc, weapon, (int)damage, piece, SideHere(npc, weapon, dir));
        }
        LOGI("An NPC %04X of player %d hit us: weapon %d, damage %.0f (fight set %d, move %d)", netId, from, weapon, damage,
             fightSet == 0xFF ? -1 : fightSet, fightMove == 0xFF ? -1 : fightMove);
    } else if (kind == TARGET_VEHICLE) {
        NetVehicle* nv = Vehicles::Instance().Find(netId);
        if (nv && !Vehicles::Instance().IsMirror(*nv) && IsVehicleValid(nv->veh)) {
            if (!Net().FriendlyFire() && CarriesPlayerBut(nv->veh, from)) return;
            CVector at{p.x, p.y, p.z};
            bool onCap = piece == kPetrolCapHit && PetrolCapAt(nv->veh, at);
            LOGD("Our vehicle %04X hit by player %d (weapon %d, %.0f damage%s, health %.0f)", nv->netId, from, weapon, damage,
                 onCap ? ", on its petrol cap" : "", nv->veh->Health());
            KeepWanted keep;
            AsPlayersHit player(nv->veh);
            g_origInflictDamage(nv->veh, nullptr, attacker, weapon, damage, at);
        }
    } else if (kind == KILLED_BY_YOU) {
        int h = Peds::Instance().HandleOf(netId);  // its copy here: a civilian, it counts as what its owner has
        if (CPed* ped = h >= 0 ? GetPed(h) : nullptr) {
            NetPed* np = Peds::Instance().Find(ped);
            // the kill of its own ped alone: any game's word credited us kills of anyone's (the count, respect, a gang war)
            if (!np || np->owner != from) return;
            int32_t type = ped->PedType();
            if (np) ped->PedType() = np->pedType;
            HookRegisterKill(ped, FindPlayerPed(0), weapon, piece != 0);
            ped->PedType() = type;
        }
        LOGI("We killed ped %04X of player %d: weapon %d", netId, from, weapon);
    } else if (kind == GANG_KILL && Net().IsHost()) {
        const CVector& me = FindPlayerPed(0)->GetPosition();
        if ((weapon == PED_TYPE_GANG1 || weapon == PED_TYPE_GANG3) && std::hypot(me.x - p.x, me.y - p.y) < 100.0f)
            Call<0x443950>(weapon);  // CGangWars::AddKillToProvocation
    }
}

// The engine charges a crime to the player in focus (FindPlayerWanted). In this game the other player's car is driven
// by its copy, a PLAYER1 ped: what that car ran over at walking pace (CTaskSimpleKillPedWithCar raises a hit-and-run),
// the cops it made dive out of its way, its blasts and its fires raised this player's wanted level ("I get the stars
// when my partner runs people over"). Its own game charges it; here those reports go nowhere.
bool ByCopy(CEntity* e) { return Net().Online() && IsRemotePlayerEntity(e); }

bool OtherPlayerIn(CVehicle* v) {
    if (v->Driver() && Players::Instance().FindByPed(v->Driver())) return true;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i] && Players::Instance().FindByPed(v->Passengers()[i])) return true;
    return false;
}

using ReportCrimeFn = void(__cdecl*)(int, CEntity*, CPed*);
ReportCrimeFn g_origReportCrime = nullptr;
void __cdecl HookReportCrime(int type, CEntity* victim, CPed* by) {  // CCrime::ReportCrime
    if (ByCopy(by)) return;
    // A car's theft is reported on FindPlayerPed(-1) whoever got in (CTaskSimpleCarSetPedInAsDriver and AsPassenger, 0x64BBBA,
    // 0x64B697, m_pVehicle set before it): the partner's copy taking a car under a cop's nose gave the host the star, its
    // own game charges it (#92). And getting in with the other player is no theft.
    if (type == 6 /* CRIME_CAR_STEAL */ && Net().Online() && victim) {
        CPlayerPed* me = FindPlayerPed(0);
        if (!me || me->Vehicle() != victim || OtherPlayerIn((CVehicle*)victim)) return;
    }
    // Our own crime before the other game's police: their copies here are civilians (no police tasks run on them), and
    // CWanted::WorkOutPolicePresence saw no police: a car stolen under a cop's nose gave our player no star (#92, 30.10).
    // For the report they are cops.
    std::vector<std::pair<CPed*, int32_t>> cops;  // and the type each copy had
    if (CPoolHeader* pool = Net().Online() && by && by == FindPlayerPed(0) ? PedPool() : nullptr)
        for (int i = 0; i < pool->size; ++i) {
            auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
            if (pool->byteMap[i] < 0 || p->PedType() == PED_TYPE_COP) continue;
            if (NetPed* np = Peds::Instance().Find(p); np && np->owner != Net().MyId() && np->pedType == PED_TYPE_COP)
                cops.push_back({p, p->PedType()}), p->PedType() = PED_TYPE_COP;
        }
    g_origReportCrime(type, victim, by);
    for (auto& [p, was] : cops) p->PedType() = was;
}

// Ramming a police car or bike gives a star in CBike and CAutomobile::VehicleDamage (0x6B9011, 0x6A79C7), past their test
// for collision proof: the other game's police are copies here, they have it, and the biker our car knocked off cost nothing
// (found 04.11). The same test, for a copy with its police driver. A mission that gives no stars gives none here.
void RammedPoliceCopy(CVehicle* v) {
    if (Field<float>(v, GAME_FIELD_OFFSET("CPhysical", "m_fDamageImpulseMagnitude", 0xD8)) <= 25.0f) return;  // m_fDamageIntensity
    NetVehicle* nv = Vehicles::Instance().Find(v);
    CPlayerPed* me = FindPlayerPed(0);
    if (!nv || !Vehicles::Instance().IsMirror(*nv) || !me || !me->InVehicle() || v->Status() == 5 /* STATUS_WRECKED */) return;
    CVehicle* mine = me->Vehicle();
    NetPed* driver = v->Driver() ? Peds::Instance().Find(v->Driver()) : nullptr;
    if (!mine || mine->Driver() != me || !driver || driver->pedType != PED_TYPE_COP || Field<CEntity*>(v, GAME_FIELD_OFFSET("CPhysical", "m_pDamageEntity", 0xDC)) != mine) return;  // m_pDamageEntity
    float speed = mine->MoveSpeed().Length();
    void* wanted = Call<0x56E230, void*>(-1);  // FindPlayerWanted
    if (speed < v->MoveSpeed().Length() || speed <= 0.1f || !wanted || Field<float>(wanted, GAME_FIELD_OFFSET("CWanted", "m_fMultiplier", 0x14)) <= 0.0f) return;  // m_Multiplier
    if (!CallMethod<0x6D2370, bool>(v)) return;  // CVehicle::IsLawEnforcementVehicle: a copy has no bIsLawEnforcer of its own
    CallMethod<0x609F30>(me, 1);  // CPlayerPed::SetWantedLevelNoDrop
    LOGI("Rammed the other game's police vehicle (model %d): a star", (int)v->ModelIndex());
}

using VehicleDamageFn = void(__fastcall*)(CVehicle*, void*, float, int, CEntity*, CVector*, CVector*, int);
VehicleDamageFn g_origBikeDamage = nullptr, g_origCarDamage = nullptr;
void __fastcall HookBikeDamage(CVehicle* v, void* edx, float force, int part, CEntity* by, CVector* at, CVector* dir, int weapon) {
    if (force == 0.0f && Net().Online()) RammedPoliceCopy(v);  // 0: the collision's own values
    g_origBikeDamage(v, edx, force, part, by, at, dir, weapon);
}
void __fastcall HookCarDamage(CVehicle* v, void* edx, float force, int part, CEntity* by, CVector* at, CVector* dir, int weapon) {
    if (force == 0.0f && Net().Online()) RammedPoliceCopy(v);
    g_origCarDamage(v, edx, force, part, by, at, dir, weapon);
}

using ReportEventFn = void(__fastcall*)(void*, void*, CPed*);
ReportEventFn g_origHitAndRunReport = nullptr, g_origDamageReport = nullptr, g_origVehDamageReport = nullptr,
              g_origKnockOffReport = nullptr;
void __fastcall HookHitAndRunReport(void* ev, void* edx, CPed* p) {  // CEventVehicleHitAndRun: m_vehicle
    if (!ByCopy(Field<CEntity*>(ev, GAME_FIELD_OFFSET("CEventVehicleHitAndRun", "m_pInflictor", 0x10)))) g_origHitAndRunReport(ev, edx, p);
}
void __fastcall HookDamageReport(void* ev, void* edx, CPed* p) {  // CEventDamage: m_pSourceEntity
    if (!ByCopy(Field<CEntity*>(ev, GAME_FIELD_OFFSET("CEventDamage", "m_pInflictor", 0x14)))) g_origDamageReport(ev, edx, p);
}
void __fastcall HookVehDamageReport(void* ev, void* edx, CPed* p) {  // CEventVehicleDamage: m_attacker
    if (!ByCopy(Field<CEntity*>(ev, GAME_FIELD_OFFSET("CEventVehicleDamage", "m_pInflictor", 0x18)))) g_origVehDamageReport(ev, edx, p);
}
void __fastcall HookKnockOffReport(void* ev, void* edx, CPed* p) {  // CEventKnockOffBike: m_ped
    if (!ByCopy(Field<CEntity*>(ev, GAME_FIELD_OFFSET("CEventKnockOffBike", "m_pDraggingPed", 0x30)))) g_origKnockOffReport(ev, edx, p);
}

#ifdef _WIN64
// StartAnim is inlined into ProcessPed in sa_modern; wrap ProcessPed for the same wanted suppression.
using DiveProcFn = bool(__fastcall*)(void*, CPed*);
DiveProcFn g_origDiveProc = nullptr;
bool __fastcall HookEvasiveDiveProc(void* task, CPed* ped) {
    if (!ByCopy(Field<CEntity*>(task, GAME_FIELD_OFFSET("CTaskSimpleEvasiveDive", "m_pTargetVehicle", 0x08))))
        return g_origDiveProc(task, ped);
    KeepWanted keep;
    return g_origDiveProc(task, ped);
}
#else
using DiveFn = void(__fastcall*)(void*, void*, CPed*);
DiveFn g_origDive = nullptr;
void __fastcall HookEvasiveDive(void* task, void* edx, CPed* ped) {  // the car it dives from (+0x08)
    if (!ByCopy(Field<CEntity*>(task, GAME_FIELD_OFFSET("CTaskSimpleEvasiveDive", "m_pTargetVehicle", 0x08)))) return g_origDive(task, edx, ped);
    KeepWanted keep;  // RegisterCrime_Immediately: no event to drop
    g_origDive(task, edx, ped);
}
#endif

class Damage : public Module {
public:
    const char* Name() const override { return "Damage"; }
    void OnInstallHooks() override {
        mem::HookFn(0x73A530, &HookGenerateDamageEvent, &g_origGenerateDamage, "CWeapon::GenerateDamageEvent");
        mem::HookFnShift<&HookStartFireOn>(0x53A050, &g_origStartFireOn, "CFireManager::StartFire (entity)");
#ifdef _WIN64
        mem::HookFn(0x539F00, &HookStartFireAt, &g_origStartFireAt, "CFireManager::StartFire (place)");
#else
        mem::HookFnShift<&HookStartFireAt>(0x539F00, &g_origStartFireAt, "CFireManager::StartFire (place)");
#endif
        mem::HookFnShift<&HookProcessFire>(0x53A570, &g_origProcessFire, "CFire::ProcessFire");
        mem::HookFnShift<&HookInflictDamage>(0x6D7C90, &g_origInflictDamage, "CVehicle::InflictDamage");
        mem::HookFnShift<&HookKillPedWithCar>(0x5F0360, &g_origKillWithCar, "CPed::KillPedWithCar");
        mem::HookFnShift<&HookTestForStealthKill>(0x601E00, &g_origStealthTest, "CPedIntelligence::TestForStealthKill");
        mem::HookFn(0x4B9340, &HookRegisterKill, &g_origRegisterKill, "CEventHandler::RegisterKill");
        mem::HookFn(0x532010, &HookReportCrime, &g_origReportCrime, "CCrime::ReportCrime");
        mem::HookFnShift<&HookBikeDamage>(0x6B8EC0, &g_origBikeDamage, "CBike::VehicleDamage");
        mem::HookFnShift<&HookCarDamage>(0x6A7650, &g_origCarDamage, "CAutomobile::VehicleDamage");
        mem::HookFnShift<&HookHitAndRunReport>(0x4B27D0, &g_origHitAndRunReport, "CEventVehicleHitAndRun::ReportCriminalEvent");
        mem::HookFnShift<&HookDamageReport>(0x4B3440, &g_origDamageReport, "CEventDamage::ReportCriminalEvent");
        mem::HookFnShift<&HookVehDamageReport>(0x4B50B0, &g_origVehDamageReport, "CEventVehicleDamage::ReportCriminalEvent");
        mem::HookFnShift<&HookKnockOffReport>(0x4B4E80, &g_origKnockOffReport, "CEventKnockOffBike::ReportCriminalEvent");
#ifdef _WIN64
        {
            uintptr_t fn = game::binding::Symbol("?ProcessPed@CTaskSimpleEvasiveDive@@UEAA_NPEAVCPed@@@Z");
            if (fn) mem::Hook(fn, (void*)&HookEvasiveDiveProc, (void**)&g_origDiveProc, "CTaskSimpleEvasiveDive::ProcessPed");
            else LOGW("CTaskSimpleEvasiveDive::ProcessPed is missing from this build");
        }
#else
        mem::HookFnShift<&HookEvasiveDive>(0x655F20, &g_origDive, "CTaskSimpleEvasiveDive::StartAnim");
#endif
        Net().SetHandler(proto::G_DAMAGE, &HandleDamage);
        Net().SetHandler(proto::G_STEALTH, &HandleStealth);
    }
    void OnPostProcess() override {
        if (Net().Online()) SendStealth();
    }
    void OnSessionEnd() override { g_theirFires.clear(); }
    void OnGameStarted() override { g_theirFires.clear(); }  // the new world's fires are other ones in the same slots
};

Damage g_damage;
struct Reg {
    Reg() { core::RegisterModule(&g_damage); }
} g_reg;
}  // namespace

}  // namespace coop
