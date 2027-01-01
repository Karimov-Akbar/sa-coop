// Objects of the host's mission (the bottles of "Nines and AKs", boxes, barriers) for the partner. The host's game
// knows what its mission script created (CTheScripts::MissionCleanUp lists them, objects as type 3): it announces
// those, sends their moves and their end, and applies the hits the partner's player lands on the copies. The copies
// are frozen, and nothing in the partner's game damages them: a hit by its player goes to the host as
// CObject::ObjectDamage, and a copy breaks when the host's object did.
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/VehicleState.h"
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

constexpr uintptr_t kMissionCleanUp = 0xA90850;  // CTheScripts::MissionCleanUp: mission cleanup list
enum : uint8_t { REMOVE_GONE = 0, REMOVE_BROKE = 1 };

struct NetObject {
    uint16_t netId = 0;
    CObject* obj = nullptr;
    int handle = -1;
    uint16_t model = 0;
    CVector pos;
    Quat rot;
    int8_t area = 0;
    bool broken = false;
    bool adopted = false;  // partner: its world had this object already (the host's world brought it)
    // attached to a vehicle in the host's game (a box in a van, a tarp on a train): there it never touches its vehicle,
    // here a solid copy sat inside the vehicle's copy and lifted it ("Robbing Uncle Sam": the van floated)
    bool attached = false;
    float scale = 1.0f;  // CObject::m_fScale (SET_OBJECT_SCALE)
    uint64_t sentMs = 0;
    uint8_t flags = 0;       // OBJ_LIFTABLE, OBJ_HELD_HOST
    uint8_t heldBy = 0xFF;   // host: the player whose copy carries it
    uint64_t enterMs = 0;    // host: that player pressed its enter button holding it
    uint64_t heldMs = 0;     // host: since then
    bool copyHeld = false;   // host: its copy took it up; partner: the host's copy was given it
    uint8_t magnetBy = 0xFF;  // host: the player whose toy's magnet carries it ("New Model Army")
    CVehicle* rides = nullptr;  // partner: the vehicle here the copy is attached to, as the host's rides its own (Ride)
    // partner, OBJ_LOOSE (PushLoose, Slide); pos and rot are the host's last word then
    bool unfrozen = false;   // our own car is near: the game's physics may knock it away
    bool pushed = false;     // and did: ours to move until it lies still
    uint64_t pushedMs = 0;   // when that ended here; host: the last pose a partner sent
    uint64_t slideMs = 0;    // between two of the host's states, since then
    CVector slideFrom;
    Quat slideRot;
};

// A crate the mission lets its player carry (SET_OBJECT_AS_STEALABLE: CObject::m_nObjectFlags +0x140, bIsLiftable): the
// partner takes the copy of it with the game's own enter button (CPlayerInfo::Process, FindObjectToSteal), and its
// mission counts the partner's crate as its player's (Missions: IS_CHAR_HOLDING_OBJECT and the rest of "Home Invasion").
// The other game's copy of whoever carries it takes the crate up as a player does (TakeUp), so both games show the lift,
// the carry and the put down at the van.
// The host's object with its collision off (SET_OBJECT_COLLISION) is passed through by the copy too, and one its player's
// gun locks onto (MAKE_OBJECT_TARGETTABLE) lets the partner's lock on: "Small Town Bank" switches the collision of its ATMs
// off for its bullets to reach the target in front of them, whose damage breaks them, and the partner's bullets stopped
// in the ATM's copy (31.10). OBJ_SCM: one of main.scm's own objects (AnnounceScmObject). OBJ_LOOSE: a car knocks it away
// in the host's game (Loose), and that game takes the partner's PUSH.
enum : uint8_t { OBJ_LIFTABLE = 1, OBJ_HELD_HOST = 2, OBJ_NO_COLLISION = 4, OBJ_TARGET = 8, OBJ_SCM = 16, OBJ_LOOSE = 32 };
// HOLD_PUT: its player's put down began (CTaskSimplePutDownEntity): the host's copy of it puts the crate down with it.
// The copy of a PC's player does so by its owner's replayed enter button; a phone's player has no such button.
// PUSH: the partner's car knocked its copy away: where that is, until it lies still.
enum : uint8_t { HOLD = 1, RELEASE = 2, HOLD_ENTER = 3, HOLD_DENY = 4, MAGNET = 5, HOLD_PUT = 6, PUSH = 7 };
constexpr uint32_t kLiftable = 0x2000, kTargetable = 0x200;  // CObject::bIsLiftable, bIsTargetable
uint32_t& ObjectFlags(CObject* o) { return Field<uint32_t>(o, GAME_FIELD_OFFSET("CObject", "m_nObjectFlags", 0x140)); }

// what a ped carries (CTaskSimpleHoldEntity, or its pick up or put down: their m_pEntityToHold)
CEntity* Held(CPed* ped) {
    void* intel = ped ? ped->Intelligence() : nullptr;
    if (!intel) return nullptr;
    for (int type : {307, 308, 309})  // TASK_SIMPLE_HOLD_ENTITY, _PICKUP_ENTITY, _PUTDOWN_ENTITY
        if (void* t = CallMethod<0x681740, void*>(game::TaskManagerOf(intel), type)) return Field<CEntity*>(t, GAME_FIELD_OFFSET("CTaskSimpleHoldEntity", "m_pHoldEntity", 0x08));
    return nullptr;
}

// The game's own pick up of a crate (CPlayerInfo::Process: CTaskComplexGoPickUpEntity with the carry animations, given as
// a script command event). A player ped holding in a CARRY group puts it down when its pad's enter button goes down
// (CTaskSimpleHoldEntity::ProcessPed, CPad::ExitVehicleJustDown), and a copy is processed under its owner's pad: it puts
// the crate down with its owner. A phone's player puts it down by a touch button no replayed pad carries: its put down
// comes as HOLD_PUT and the copy gets the put down the hold task gives (CTaskSimplePutDownEntity, 0x40, the same event).
void GiveTask(CPed* ped, void* task) {
    alignas(8) uint8_t ev[128];  // CEventScriptCommand: 0x18 bytes on 32-bit, 0x28 on x86-64
    const int evSize = GAME_CLASS_SIZE("CEventScriptCommand", 0x18);
    memset(ev, 0, evSize);
    CallMethod<0x4B0A00>(ev, 3, task, false);                          // CEventScriptCommand(TASK_PRIMARY_PRIMARY, task, false)
    CallMethod<0x4AB420>((uint8_t*)ped->Intelligence() + GAME_FIELD_OFFSET("CPedIntelligence", "m_eventGroup", 0x68), ev, false);  // CEventGroup::Add (takes a copy)
    CallMethod<0x4B0A50>(ev);                                          // ~CEventScriptCommand
}
void TakeUp(CPed* ped, CObject* o) {
    void* intel = ped ? ped->Intelligence() : nullptr;
    void* task = intel ? Call<0x61A5A0, void*>(GAME_CLASS_SIZE("CTaskComplexGoPickUpEntity", 0x34)) : nullptr;  // CTask::operator new
    if (!task) return;
    CallMethod<0x6919C0>(task, (CEntity*)o, 81);  // CTaskComplexGoPickUpEntity(entity, ANIM_GROUP_CARRY)
    GiveTask(ped, task);
}
void PutDown(CPed* ped) {
    void* intel = ped ? ped->Intelligence() : nullptr;
    void* task = intel ? Call<0x61A5A0, void*>(GAME_CLASS_SIZE("CTaskSimplePutDownEntity", 0x40)) : nullptr;  // CTask::operator new
    if (!task) return;
#ifdef _WIN64
    {   // The default ctor was inlined; construct the base, then mark it as the PutDown task (vtable, default time).
        using BaseCtor = void(__fastcall*)(void*, void*, const void*, uint8_t, uint8_t, int, int, bool);
        static const BaseCtor base = reinterpret_cast<BaseCtor>(game::binding::Symbol(
            "??0CTaskSimpleHoldEntity@@QEAA@PEAVCEntity@@PEBVCVector@@EEW4AnimationId@@W4AssocGroupId@@_N@Z"));
        static void* const vtbl = (void*)game::binding::Symbol("??_7CTaskSimplePutDownEntity@@6B@");
        if (base) base(task, nullptr, nullptr, 6, 1, 191, 0, false);  // PED_HANDR, 1, ANIM_STD_NUM, ANIM_STD_PED, false
        if (vtbl) Field<void*>(task, 0) = vtbl;
        Field<float>(task, GAME_FIELD_OFFSET("CTaskSimplePutDownEntity", "m_fTimeToDrop", 88)) = 0.6f;
    }
#else
    CallMethod<0x691990>(task);  // CTaskSimplePutDownEntity()
#endif
    GiveTask(ped, task);
}
bool PuttingDown(CPed* ped) {  // TASK_SIMPLE_PUTDOWN_ENTITY
    void* intel = ped ? ped->Intelligence() : nullptr;
    return intel && CallMethod<0x681740, void*>(game::TaskManagerOf(intel), 309);
}

// a copy lets go of the crate where it is (DROP_OBJECT: CTaskSimpleHoldEntity::DropEntity without the put down's move)
void LetGo(CPed* ped, CObject* o) {
    if (ped && Held(ped) == (CEntity*)o) Cmd(0x070B).I(GetPedRef(ped)).I(0).Run();
}

std::map<uint16_t, NetObject> g_owned;    // host: announced
std::map<uint16_t, NetObject> g_mirrors;  // partner: the copies
std::map<uint16_t, NetObject> g_pending;  // partner: waiting for the model
uint16_t g_nextId = 1;
uint64_t g_scanMs = 0;
bool g_applying = false;  // a damage this module applies itself
bool g_crateHintShown = false;  // partner: its own help by a crate it can take, once while the copies last

bool Alive(const NetObject& no) { return no.obj && IsObjectValid(no.obj) && GetObjectRef(no.obj) == no.handle; }
bool Broken(CObject* o) { return !o->IsVisible() && !(o->Flags() & 1); }  // smashed: no rendering, no collision
Quat RotationOf(CObject* o) { return o->Matrix() ? Quat::FromMatrix(*o->Matrix()) : Quat{}; }

// the copy as the host's object: no collision while that rides attached or has none, its size, its lock-on
void ApplyRide(NetObject& no) {
    if (!Alive(no) || Broken(no.obj)) return;
    Cmd(0x0382).I(no.handle).I(no.attached || (no.flags & OBJ_NO_COLLISION) ? 0 : 1).Run();  // SET_OBJECT_COLLISION
    Field<float>(no.obj, GAME_FIELD_OFFSET("CObject", "m_fScale", 0x15C)) = no.scale;  // CObject::m_fScale (CObject::PreRender scales it)
    ObjectFlags(no.obj) = no.flags & OBJ_TARGET ? ObjectFlags(no.obj) | kTargetable : ObjectFlags(no.obj) & ~kTargetable;
}

void Place(CObject* o, const CVector& pos, const Quat& rot) {
    CMatrix* m = o->Matrix();
    if (!m) return;
    WorldRemove(o);
    rot.ToMatrix(*m);
    m->pos = pos;
    CallMethod<0x446F90>(o);  // CEntity::UpdateRW
    CallMethod<0x532B00>(o);  // CEntity::UpdateRwFrame
    Call<0x563220>(o);        // CWorld::Add
}

bool Moving(CObject* o) { return !(o->Flags() & 4); }  // CEntity::m_bIsStatic off

// to a pose, lying still or on the move there (CWorld::Remove and Add take it off the moving list and put it on)
void PlaceAs(CObject* o, const CVector& pos, const Quat& rot, bool moving, const CVector& speed = {}, const CVector& turn = {}) {
    if (Moving(o) != moving) CallVirtual<4>(o, !moving);  // CObject::SetIsStatic
    Place(o, pos, rot);
    ((CPhysical*)o)->MoveSpeed() = speed;
    ((CPhysical*)o)->TurnSpeed() = turn;
    if (!moving) Field<float>(o, GAME_FIELD_OFFSET("CPhysical", "m_fDamageImpulseMagnitude", 0xD8)) = 0.0f;  // m_fDamageIntensity: a still one keeps its last, and a weaker hit is not recorded
}

// What only a car moves: heavy (the panes of glass have a mass of 9999), not smashed by a hit, not frozen by the script,
// its uproot limit one a car gets over. Of the missions' objects these are the wrecks on the streets of "End of the Line"
// (la_fuckcar1, la_fuckcar2) and nothing else.
bool Loose(CObject* o) {
    void* info = Field<void*>(o, GAME_FIELD_OFFSET("CObject", "m_pObjectInfo", 0x160));  // m_pObjectInfo: +0x00 mass, +0x14 uproot limit, +0x1C collision damage effect
    if (!info || (((CPhysical*)o)->PhysicalFlags() & 4)) return false;  // bDisableCollisionForce (FREEZE_OBJECT_POSITION)
    float mass = Field<float>(info, GAME_FIELD_OFFSET("CObjectInfo", "m_fMass", 0x00)), uproot = Field<float>(info, GAME_FIELD_OFFSET("CObjectInfo", "m_fUprootLimit", 0x14));
    return mass >= 1000.0f && mass < 9000.0f && uproot > 0.0f && uproot <= 200.0f && !Field<uint8_t>(info, GAME_FIELD_OFFSET("CObjectInfo", "m_nCollisionDamageEffect", 0x1C));
}

// The host's object attached to a vehicle (the crates on the train's flat cars in "Catalyst", on the forklift in "Robbing
// Uncle Sam"): the vehicle's model and place, and the attachment as the game keeps it (CPhysical +0x100 the offset, +0x10C
// the angles, +0x118 the quaternion, which goes first when it is set). The copy was put where the host's object was at
// each state, ten a second, while the copy of the vehicle moved on in between: crates and train went back and forth
// (29.11). Attached here to the copy of that vehicle, the copy rides it as the host's object rides its own. G_OBJ_SYNC
// carries it after its fields, so a build without it reads the rest as before.
struct Ride {
    uint16_t model = 0;  // none
    CVector at, offset, angles;
    float quat[4] = {};
};

void WriteRide(Writer& w, CObject* o) {
    CPhysical* to = o->AttachedTo();
    if (!to || !to->IsVehicle()) return;
    CVector at = to->GetPosition(), off = Field<CVector>(o, GAME_FIELD_OFFSET("CPhysical", "m_vecAttachPosnOffset", 0x100)), ang = Field<CVector>(o, GAME_FIELD_OFFSET("CPhysical", "m_vecAttachTiltOffset", 0x10C));
    w.U16((uint16_t)((CVehicle*)to)->ModelIndex());
    w.Vec({at.x, at.y, at.z});
    w.Vec({off.x, off.y, off.z});
    w.Vec({ang.x, ang.y, ang.z});
    for (int i = 0; i < 4; ++i) w.F32(Field<float>(o, GAME_FIELD_OFFSET("CPhysical", "m_AttachQuat", 0x118) + 4 * i));
}

bool ReadRide(Reader& r, Ride& ride) {
    if (r.Remaining() < 2 + 3 * 12 + 16) return false;
    uint16_t model = r.U16();
    Vec3 at = r.Vec(), off = r.Vec(), ang = r.Vec();
    float q[4];
    for (float& f : q) f = r.F32();
    auto ok = [](float f, float most) { return std::isfinite(f) && std::fabs(f) <= most; };
    // from the network, into the game's matrices: the offset within a vehicle's length, angles and quaternion as they come
    if (!r.Ok() || !IsVehicleModel(model) || !ok(at.x, 1e5f) || !ok(at.y, 1e5f) || !ok(at.z, 1e5f) || !ok(off.x, 50.0f) ||
        !ok(off.y, 50.0f) || !ok(off.z, 50.0f) || !ok(ang.x, 10.0f) || !ok(ang.y, 10.0f) || !ok(ang.z, 10.0f) ||
        !ok(q[0], 1.01f) || !ok(q[1], 1.01f) || !ok(q[2], 1.01f) || !ok(q[3], 1.01f))
        return false;
    ride.model = model;
    ride.at = {at.x, at.y, at.z}, ride.offset = {off.x, off.y, off.z}, ride.angles = {ang.x, ang.y, ang.z};
    for (int i = 0; i < 4; ++i) ride.quat[i] = q[i];
    return true;
}

// the copy of that vehicle: of its model, the nearest to where the host has it (a copy is a moment behind its owner, a
// train's carriages are some 18 m apart)
CVehicle* RideVehicle(const Ride& ride) {
    CPoolHeader* pool = VehiclePool();
    if (!pool) return nullptr;
    CVehicle* best = nullptr;
    float bestDist = 12.0f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (v->ModelIndex() != ride.model) continue;
        if (float d = (v->GetPosition() - ride.at).Length(); d < bestDist) best = v, bestDist = d;
    }
    return best;
}

bool RideAlong(NetObject& no, const Ride& ride) {
    CVehicle* v = RideVehicle(ride);
    if (!v) return false;
    float differs = (Field<CVector>(no.obj, GAME_FIELD_OFFSET("CPhysical", "m_vecAttachPosnOffset", 0x100)) - ride.offset).Length() + (Field<CVector>(no.obj, GAME_FIELD_OFFSET("CPhysical", "m_vecAttachTiltOffset", 0x10C)) - ride.angles).Length();
    for (int i = 0; i < 4; ++i) differs += std::fabs(Field<float>(no.obj, GAME_FIELD_OFFSET("CPhysical", "m_AttachQuat", 0x118) + 4 * i) - ride.quat[i]);
    if (no.rides == v && no.obj->AttachedTo() == (CPhysical*)v && differs < 0.01f) return true;
    Cmd(0x0550).I(no.handle).I(0).Run();     // FREEZE_OBJECT_POSITION off: it rides the vehicle (as on a toy's magnet)
    Field<CVector>(no.obj, GAME_FIELD_OFFSET("CPhysical", "m_vecAttachTiltOffset", 0x10C)) = ride.angles;  // taken when the quaternion is not set
    CVector off = ride.offset;
    float quat[4] = {ride.quat[0], ride.quat[1], ride.quat[2], ride.quat[3]};
    CallMethod<0x54D690>(no.obj, (CPhysical*)v, &off, (void*)quat);  // CPhysical::AttachEntityToEntity(to, offset, rotation)
    if (no.rides != v) LOGI("Mission object %04X rides vehicle %d (model %d) here as the host's", no.netId, GetVehicleRef(v), (int)ride.model);
    no.rides = v;
    return true;
}

void StopRiding(NetObject& no) {
    if (!no.rides) return;
    if (no.obj->AttachedTo() == (CPhysical*)no.rides) {
        Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
        Cmd(0x0550).I(no.handle).I(1).Run();                          // FREEZE_OBJECT_POSITION: moved by the host's states
    }
    no.rides = nullptr;
}

uint8_t FlagsOf(CObject* o) {
    uint8_t f = (ObjectFlags(o) & kLiftable) ? OBJ_LIFTABLE : 0;
    if (Held(FindPlayerPed(0)) == (CEntity*)o) f |= OBJ_HELD_HOST;
    if (!(o->Flags() & 1)) f |= OBJ_NO_COLLISION;  // CEntity::bUsesCollision
    if (ObjectFlags(o) & kTargetable) f |= OBJ_TARGET;
    if (Loose(o)) f |= OBJ_LOOSE;
    return f;
}

void SendCreate(const NetObject& no) {
    Writer w(proto::G_OBJ_CREATE);
    w.U16(no.netId);
    w.U16(no.model);
    w.Vec({no.pos.x, no.pos.y, no.pos.z});
    no.rot.Write(w);
    w.I8(no.area);
    w.U8(no.broken);
    w.U8(no.attached);
    w.F32(no.scale);
    w.U8(no.flags);
    Net().Send(proto::CH_RELIABLE, w);
}

void SendRemove(uint16_t netId, uint8_t kind, uint8_t weapon) {
    Writer w(proto::G_OBJ_REMOVE);
    w.U16(netId);
    w.U8(kind);
    w.U8(weapon);
    Net().Send(proto::CH_RELIABLE, w);
}

NetObject* FindByObject(std::map<uint16_t, NetObject>& m, CObject* o) {
    for (auto& [id, no] : m)
        if (no.obj == o && Alive(no)) return &no;
    return nullptr;
}

void Announce(int h, CObject* o, bool scm = false) {
    NetObject no;
    no.netId = g_nextId++;
    no.obj = o;
    no.handle = h;
    no.model = o->ModelIndex();
    no.pos = o->GetPosition();
    no.rot = RotationOf(o);
    no.area = o->AreaCode();
    no.broken = Broken(o);
    no.attached = o->AttachedTo() != nullptr;
    no.scale = Field<float>(o, GAME_FIELD_OFFSET("CObject", "m_fScale", 0x15C));
    no.flags = FlagsOf(o) | (scm ? OBJ_SCM : 0);
    no.sentMs = NowMs();
    g_owned[no.netId] = no;
    SendCreate(no);
    LOGI("Mission object %04X (model %d) announced", no.netId, no.model);
}

// host: announce new mission objects, report moves, breaks and ends
void HostScan() {
    std::vector<int> handles;
    if (HostReplicating())
        for (int i = 0, n = game::MissionCleanupSlots(); i < n; ++i)
            if (uintptr_t e = game::ResolveKey(kMissionCleanUp) + (uintptr_t)i * GAME_CLASS_SIZE("cleanup_entity_struct", 8); Ref<uint8_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Type", 0)) == 3)  // MISSION_CLEANUP_ENTITY_TYPE_OBJECT
                handles.push_back(Ref<int32_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Id", 4)));
    // the cash bags Big Smoke's courier dropped (Courier.cpp): no mission's, the courier runs outside missions
    int bags[8];
    for (int i = 0, n = CourierObjects(bags, 8); i < n; ++i) handles.push_back(bags[i]);
    {
        for (int h : handles) {
            CObject* o = GetObject(h);
            if (!o || FindByObject(g_owned, o)) continue;
            Announce(h, o);
        }
    }
    for (auto it = g_owned.begin(); it != g_owned.end();) {
        NetObject& no = it->second;
        if (!Alive(no) || no.obj->ModelIndex() != no.model) {
            SendRemove(no.netId, REMOVE_GONE, 0);
            it = g_owned.erase(it);
            continue;
        }
        if (Broken(no.obj)) {
            if (!no.broken) {
                no.broken = true;
                SendRemove(no.netId, REMOVE_BROKE, Field<uint8_t>(no.obj, GAME_FIELD_OFFSET("CObject", "LastDamagedWeaponType", 0x148)));  // CObject::m_nLastWeaponDamage
                LOGI("Mission object %04X broke", no.netId);
            }
        } else {
            no.broken = false;
            CVector pos = no.obj->GetPosition();
            Quat rot = RotationOf(no.obj);
            float turn = std::fabs(rot.x - no.rot.x) + std::fabs(rot.y - no.rot.y) + std::fabs(rot.z - no.rot.z) +
                         std::fabs(rot.w - no.rot.w);
            bool attached = no.obj->AttachedTo() != nullptr;
            float scale = Field<float>(no.obj, GAME_FIELD_OFFSET("CObject", "m_fScale", 0x15C));
            uint8_t flags = no.heldBy != 0xFF ? no.flags : FlagsOf(no.obj) | (no.flags & OBJ_SCM);  // carried by the partner: as it was
            int8_t area = (int8_t)no.obj->AreaCode();  // a crate carried out of the house goes into the street's area
            // and again every 2 s at rest: the state channel can lose the last one, and a pushed box stood half-way there
            bool moved = (pos - no.pos).Length() > 0.02f || turn > 0.01f || attached != no.attached || scale != no.scale ||
                         flags != no.flags || area != no.area;
            if ((moved && NowMs() - no.sentMs >= 100) || NowMs() - no.sentMs >= 2000) {
                no.pos = pos;
                no.rot = rot;
                no.attached = attached;
                no.scale = scale;
                no.flags = flags;
                no.area = area;
                no.sentMs = NowMs();
                Writer w(proto::G_OBJ_SYNC);
                w.U16(no.netId);
                w.Vec({pos.x, pos.y, pos.z});
                rot.Write(w);
                w.U8(attached);
                w.F32(scale);
                w.U8(flags);
                w.I8(area);
                WriteRide(w, no.obj);
                Net().Send(proto::CH_STATE, w);
            }
        }
        ++it;
    }
}

// partner: break the copy as the host's object broke (the same damage path shows the same shards)
void BreakCopy(NetObject& no, uint8_t weapon) {
    if (!Alive(no) || Broken(no.obj)) return;
    CVector p = no.obj->GetPosition(), d{0, 0, 1};
    g_applying = true;
    CallMethod<0x5A0D90>(no.obj, 10000.0f, &p, &d, (CEntity*)nullptr, (int)weapon);  // CObject::ObjectDamage
    g_applying = false;
    if (!Broken(no.obj)) {  // nothing to smash on it: just gone
        Cmd(0x0750).I(no.handle).I(0).Run();  // SET_OBJECT_VISIBLE
        Cmd(0x0382).I(no.handle).I(0).Run();  // SET_OBJECT_COLLISION
    }
}

void DeleteCopy(NetObject& no) {
    if (Alive(no) && !no.adopted) Cmd(0x0108).I(no.handle).Run();  // DELETE_OBJECT
}

// The same object in the same place, not a copy yet: the host's world, loaded here, brought it along. One of main.scm's
// own is this game's as well wherever it stands nearby (this world not the host's yet, an older mission moved it): a
// copy beside it left it as it was, and the partner ran into an invisible wall at the open shutter of "You've Had Your
// Chips" (31.10).
CObject* FindTwin(const NetObject& no) {
    CPoolHeader* pool = ObjectPool();
    CObject* best = nullptr;
    float bestD = no.flags & OBJ_SCM ? 15.0f : 0.25f;
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
        float d = (o->GetPosition() - no.pos).Length();
        if (o->ModelIndex() != no.model || d > bestD || FindByObject(g_mirrors, o)) continue;
        best = o, bestD = d;
    }
    return best;
}

void ClearCopies() {
    g_crateHintShown = false;
    for (auto& [id, no] : g_mirrors) DeleteCopy(no);
    g_mirrors.clear();
    g_pending.clear();
}

// the copy can be taken up here while the host's object can be, and nobody carries it
void ApplyLiftable(NetObject& no) {
    if (!Alive(no) || no.adopted) return;
    bool lift = (no.flags & OBJ_LIFTABLE) && !(no.flags & OBJ_HELD_HOST);
    ObjectFlags(no.obj) = lift ? ObjectFlags(no.obj) | kLiftable : ObjectFlags(no.obj) & ~kLiftable;
}

// partner: our player carries the copy of a host's object (taken up with the game's enter button)
uint16_t g_holding = 0;    // its net id, 0: none
bool g_enterWas = false;  // the enter button, for its press
void SendHold(uint8_t op, uint16_t id, const NetObject* no = nullptr) {
    Writer w(proto::G_OBJ_HOLD);
    w.U8(op);
    w.U16(id);
    if (op == RELEASE && no) {
        CVector p = no->obj->GetPosition();
        w.Vec({p.x, p.y, p.z});
        RotationOf(no->obj).Write(w);
    }
    Net().Send(proto::CH_RELIABLE, w);
}
// "Home Invasion" shows its player GUNS118 ("press ... to pick the box up") by a crate, once: the partner gets its own
void CrateHint(CPlayerPed* me, bool holding) {
    if (g_crateHintShown || holding || me->InVehicle()) return;
    for (auto& [id, no] : g_mirrors) {
        if (!Alive(no) || !(no.flags & OBJ_LIFTABLE) || (no.flags & OBJ_HELD_HOST)) continue;
        CVector d = no.obj->GetPosition() - me->GetPosition();
        if (std::fabs(d.x) > 1.5f || std::fabs(d.y) > 1.5f || std::fabs(d.z) > 1.5f) continue;
        const char* text = CallMethod<0x6A0050, const char*>((void*)game::ResolveKey(0xC1B340), "GUNS118");  // CText::Get: its table is here
        if (text && *text) Cmd(0x03E5).S8("GUNS118").Run();  // PRINT_HELP
        g_crateHintShown = true;
        return;
    }
}

// "End of the Line" drops car wrecks on the streets, and a car at speed knocks them away. The copies are frozen: a wall
// that stopped the partner's car dead, while the host's wreck flew off from that car's copy there (20.12). By our own car a
// copy is let go of, so the same hit moves it here; its way goes to the host's, which lies down where ours does. One that
// anything else moves here (a copy of another player's car) goes back to the host's word at once.
bool OtherGames(CEntity* e);
void PushLoose() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    CVehicle* car = me->InVehicle() ? me->Vehicle() : nullptr;
    NetVehicle* nv = car ? Vehicles::Instance().Find(car) : nullptr;
    if (nv && Vehicles::Instance().IsMirror(*nv)) car = nullptr;
    for (auto& [id, no] : g_mirrors) {
        if ((!(no.flags & OBJ_LOOSE) && !no.unfrozen) || !Alive(no)) continue;
        CVector at = no.obj->GetPosition();
        float away = (at - me->GetPosition()).Length();
        if (no.pushed) {
            bool over = !Moving(no.obj) || away > 150.0f;  // far away the ground under it is not loaded
            if (!over && NowMs() - no.sentMs < 100) continue;
            no.sentMs = NowMs();
            no.pos = at;
            no.rot = RotationOf(no.obj);
            CVector v = ((CPhysical*)no.obj)->MoveSpeed(), t = ((CPhysical*)no.obj)->TurnSpeed();
            Writer w(proto::G_OBJ_HOLD);
            w.U8(PUSH);
            w.U16(id);
            w.Vec({at.x, at.y, at.z});
            no.rot.Write(w);
            w.Vec({v.x, v.y, v.z});
            w.Vec({t.x, t.y, t.z});
            w.U8(Moving(no.obj));  // too far from us and still flying: the host's physics lands it
            Net().Send(over ? proto::CH_RELIABLE : proto::CH_STATE, w);
            if (!over) continue;
            no.pushed = false;
            no.pushedMs = NowMs();
            PlaceAs(no.obj, no.pos, no.rot, false);
        } else if (no.unfrozen && Moving(no.obj)) {
            CEntity* by = Field<CEntity*>(no.obj, GAME_FIELD_OFFSET("CPhysical", "m_pDamageEntity", 0xDC));  // CPhysical::m_pDamageEntity
            if (car && !(by && OtherGames(by)) && away < 12.0f) {
                no.pushed = true;
                no.slideMs = no.sentMs = 0;
                LOGI("Mission object %04X: our car knocks it away", id);
                continue;
            }
            if (!no.slideMs) PlaceAs(no.obj, no.pos, no.rot, false);  // else Slide puts it on its way right after
        }
        bool want = car && (no.flags & OBJ_LOOSE) && !no.attached && !(no.flags & OBJ_NO_COLLISION) &&
                    away < (no.unfrozen ? 35.0f : 25.0f);
        if (want == no.unfrozen) continue;
        if (want) PlaceAs(no.obj, at, RotationOf(no.obj), false);
        Cmd(0x0550).I(no.handle).I(want ? 0 : 1).Run();  // FREEZE_OBJECT_POSITION
        no.unfrozen = want;
    }
}

// partner: a wreck the host's game moves, between its states (ten a second: behind a fast car it jumped by 2 m)
void SlideTo(NetObject& no, const CVector& pos, const Quat& rot) {
    if (no.pushed || NowMs() - no.pushedMs < 1500) return;  // ours to move, or the host does not have our last word yet
    no.pos = pos;
    no.rot = rot;
    no.slideFrom = no.obj->GetPosition();
    no.slideRot = RotationOf(no.obj);
    no.slideMs = 0;
    float far = (pos - no.slideFrom).Length();
    float same = std::fabs(rot.x * no.slideRot.x + rot.y * no.slideRot.y + rot.z * no.slideRot.z + rot.w * no.slideRot.w);
    if (far > 8.0f) PlaceAs(no.obj, pos, rot, false);
    else if (far > 0.01f || same < 0.9999f) no.slideMs = NowMs();
}
void Slide() {
    for (auto& [id, no] : g_mirrors) {
        if (!no.slideMs || !Alive(no)) continue;
        float t = std::min(1.0f, (NowMs() - no.slideMs) / 100.0f);
        PlaceAs(no.obj, no.slideFrom + (no.pos - no.slideFrom) * t, Quat::Slerp(no.slideRot, no.rot, t), false);
        if (t >= 1.0f) no.slideMs = 0;
    }
}

bool g_putWas = false;    // our put down, for its start
void WatchHold() {
    CPlayerPed* me = FindPlayerPed(0);
    CEntity* e = Held(me);
    uint16_t now = 0;
    for (auto& [id, no] : g_mirrors)
        if (Alive(no) && (CEntity*)no.obj == e) now = id;
    CrateHint(me, e != nullptr);
    bool enter = GetPad(0)->NewState.ButtonTriangle != 0;
    if (now && now == g_holding && enter && !g_enterWas) SendHold(HOLD_ENTER, now);
    g_enterWas = enter;
    bool put = now && now == g_holding && PuttingDown(me);
    if (put && !g_putWas) SendHold(HOLD_PUT, now);
    g_putWas = put;
    if (now == g_holding) return;
    if (g_holding) {
        auto it = g_mirrors.find(g_holding);
        if (it != g_mirrors.end() && Alive(it->second)) SendHold(RELEASE, g_holding, &it->second);
        else SendHold(RELEASE, g_holding);
        LOGI("Mission object %04X: put down", g_holding);
    }
    g_holding = now;
    if (now) {
        SendHold(HOLD, now);
        LOGI("Mission object %04X: taken up", now);
    }
}

// "New Model Army" for two: the partner's RC Goblin over the war table carries a magnet as the host's does (the players'
// choice of 02.11). The mission's own magnet is its script (GET_OFFSET_FROM_CAR_IN_WORLD_COORDS 0,0,-1, LOCATE_OBJECT_3D
// of 1 m, the fire button, ATTACH_OBJECT_TO_CAR): the partner's takes up the copies of the table's barrels and planks with
// the fire button the same way and drops them, and the host's game carries the real ones under its copy of the toy. The
// bomb stays the host's: the script blows up only the one its own magnet dropped.
int UsedModel(const char* name) {  // a model of main.scm's list (CTheScripts::UsedObjectArray: name, index)
    for (int i = 1, n = game::UsedObjectCount(); i < n; ++i)
        if (!_stricmp((const char*)(game::ResolveKey(0xA44B70) + (uintptr_t)i * GAME_CLASS_SIZE("UsedObjects", 0x1C) + GAME_FIELD_OFFSET("UsedObjects", "Name", 0x00)), name)) return Ref<int32_t>(game::ResolveKey(0xA44B70) + (uintptr_t)i * GAME_CLASS_SIZE("UsedObjects", 0x1C) + GAME_FIELD_OFFSET("UsedObjects", "Index", 0x18));
    return -1;
}
bool TableToy(CVehicle* v) { return v && v->ModelIndex() == 501 && v->AreaCode() == 10; }  // an RC Goblin in the war room
float MagnetTurn(uint16_t model) { return model == UsedModel("BARREL2") ? 90.0f : 0.0f; }  // as ZERO4 hangs them

// a MINI_MAGNET under the toy, as ZERO4 hangs its own (no collision: it only shows)
int HangMagnet(CVehicle* toy) {
    int model = UsedModel("MINI_MAGNET");
    if (model <= 0) return -1;
    if (!IsModelLoaded(model)) {
        RequestModel(model);
        return -1;
    }
    if (!HasRoom(ObjectPool(), kKeepObjects, "object")) return -1;
    CVector p = toy->GetPosition();
    int h = -1;
    Cmd(0x0107).I(model).F(p.x).F(p.y).F(p.z - 0.2f).Out(&h).Run();  // CREATE_OBJECT
    CObject* o = h >= 0 ? GetObject(h) : nullptr;
    if (!o) return -1;
    Cmd(0x0382).I(h).I(0).Run();  // SET_OBJECT_COLLISION
    Cmd(0x0681).I(h).I(GetVehicleRef(toy)).F(0.0f).F(0.0f).F(-0.2f).F(0.0f).F(0.0f).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
    o->AreaCode() = toy->AreaCode();
    return h;
}
void TakeDownMagnet(int& h) {
    if (h >= 0 && GetObject(h)) Cmd(0x0108).I(h).Run();  // DELETE_OBJECT
    h = -1;
}

int g_magnetObj = -1;   // partner: the magnet under our toy
uint16_t g_magnet = 0;  // partner: the copy it carries, 0: none
std::map<uint8_t, int> g_theirMagnets;  // host: the magnet under each other player's toy

// partner: the copy off our magnet, where it hangs now: the host's game drops the real one there
void DropMagnet() {
    if (!g_magnet) return;
    auto it = g_mirrors.find(g_magnet);
    if (it != g_mirrors.end() && Alive(it->second)) {
        NetObject& no = it->second;
        if (no.obj->AttachedTo()) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
        SendHold(RELEASE, g_magnet, &no);
        Cmd(0x0550).I(no.handle).I(1).Run();  // FREEZE_OBJECT_POSITION: a copy again, moved by the host's falls
        ApplyRide(no);
    } else {
        SendHold(RELEASE, g_magnet);
    }
    LOGI("Mission object %04X: off our magnet", g_magnet);
    g_magnet = 0;
}

void PartnerMagnet() {
    CVehicle* toy = PlayerInfos()[0].RemoteVehicle();
    if (!TableToy(toy)) {
        DropMagnet();
        TakeDownMagnet(g_magnetObj);
        return;
    }
    if (g_magnetObj < 0 || !GetObject(g_magnetObj)) g_magnetObj = HangMagnet(toy);
    const CPad* pad = GetPad(0);
    if (!pad->NewState.ButtonCircle || pad->OldState.ButtonCircle) return;  // the fire button, ZERO4's button 17
    if (g_magnet) return DropMagnet();
    CMatrix* m = toy->Matrix();
    CVector at = m ? m->pos - m->up : toy->GetPosition();  // GET_OFFSET_FROM_CAR_IN_WORLD_COORDS 0,0,-1
    int barrel = UsedModel("BARREL2"), plank = UsedModel("KMB_PLANK");
    NetObject* best = nullptr;
    float bestD = 0.0f;
    for (auto& [id, no] : g_mirrors) {
        if (!Alive(no) || Broken(no.obj) || no.attached || (no.model != barrel && no.model != plank)) continue;
        CVector d = no.obj->GetPosition() - at;
        if (std::fabs(d.x) > 1.0f || std::fabs(d.y) > 1.0f || std::fabs(d.z) > 1.0f) continue;  // LOCATE_OBJECT_3D 1 m
        if (!best || d.Length() < bestD) best = &no, bestD = d.Length();
    }
    if (!best) return;
    g_magnet = best->netId;
    Cmd(0x0550).I(best->handle).I(0).Run();  // FREEZE_OBJECT_POSITION off: it rides the toy
    Cmd(0x0382).I(best->handle).I(0).Run();  // SET_OBJECT_COLLISION
    Cmd(0x0681).I(best->handle).I(GetVehicleRef(toy)).F(0.0f).F(0.0f).F(-1.2f).F(0.0f).F(MagnetTurn(best->model)).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
    SendHold(MAGNET, g_magnet);
    LOGI("Mission object %04X: on our magnet", g_magnet);
}

// host: the real one off the other player's magnet, where that player's copy hung (it falls from there)
void ReleaseMagnet(NetObject& no, const CVector* pos, const Quat* rot) {
    no.magnetBy = 0xFF;
    if (!Alive(no)) return;
    if (no.obj->AttachedTo()) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
    if (pos && rot) Place(no.obj, *pos, *rot);
}

// host: the magnets under the other players' toys, and what they carry: let go when the toy is gone or another magnet
// took it (the mission's own, the host's or Berkley's, attaches it to its toy)
void HostMagnets() {
    for (auto& [id, rp] : Players::Instance().All()) {
        CVehicle* toy = RemoteToy(rp);
        auto it = g_theirMagnets.find(id);
        int h = it != g_theirMagnets.end() ? it->second : -1;
        if (TableToy(toy) && (h < 0 || !GetObject(h))) h = HangMagnet(toy);
        else if (!TableToy(toy)) TakeDownMagnet(h);
        g_theirMagnets[id] = h;
    }
    for (auto& [netId, no] : g_owned) {
        if (no.magnetBy == 0xFF) continue;
        const RemotePlayer* rp = Players::Instance().Get(no.magnetBy);
        CVehicle* toy = rp ? RemoteToy(*rp) : nullptr;
        if (!toy || !Alive(no)) {
            ReleaseMagnet(no, nullptr, nullptr);
        } else if (no.obj->AttachedTo() != (CEntity*)toy) {
            Writer w(proto::G_OBJ_HOLD);  // to its game: taken off its magnet
            w.U8(HOLD_DENY);
            w.U16(netId);
            Net().Send(proto::CH_RELIABLE, w);
            no.magnetBy = 0xFF;
            LOGI("Mission object %04X: taken off player %d's magnet", netId, rp->id);
        }
    }
}

// host: the partner's copy carries the real one, taken up by the game's task; a copy that did not take it within 2 s (busy
// with something else) holds it in front of its chest
void FollowHolder(NetObject& no) {
    const RemotePlayer* rp = Players::Instance().Get(no.heldBy);
    if (!rp || !rp->ped || !Alive(no)) return;
    no.obj->AreaCode() = rp->ped->AreaCode();  // through the house's door with its carrier (seen only in its own area)
    if (Held(rp->ped) == (CEntity*)no.obj) {
        no.copyHeld = true;
        return;
    }
    if (no.copyHeld || NowMs() - no.heldMs < 2000) return;  // put down by its copy (the release is on its way), or lifting
    if (no.obj->AttachedTo() != (CEntity*)rp->ped) {
        Cmd(0x069B).I(no.handle).I(rp->pedHandle).F(0.0f).F(0.45f).F(0.25f).F(0.0f).F(0.0f).F(0.0f).Run();  // ATTACH_OBJECT_TO_CHAR
        no.obj->AreaCode() = rp->ped->AreaCode();
    }
}

void ReleaseHeld(NetObject& no, const CVector* pos, const Quat* rot) {
    if (no.heldBy == 0xFF) return;
    const RemotePlayer* rp = Players::Instance().Get(no.heldBy);
    no.heldBy = 0xFF;
    if (!Alive(no)) return;
    LetGo(rp ? rp->ped : nullptr, no.obj);
    if (no.obj->AttachedTo()) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
    if (pos && rot) Place(no.obj, *pos, *rot);
    Cmd(0x0382).I(no.handle).I(1).Run();  // SET_OBJECT_COLLISION
    if (no.flags & OBJ_LIFTABLE) ObjectFlags(no.obj) |= kLiftable;
}

void HandleHold(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    if (!r.Ok() || !core::IsPlayerReady() || from == Net().MyId()) return;
    if (op == HOLD_DENY) {  // to the partner: the host's player took it first
        if (from == Net().HostId() && id && id == g_magnet) {  // another magnet has it: ours lets go
            if (auto it = g_mirrors.find(id); it != g_mirrors.end() && Alive(it->second)) {
                if (it->second.obj->AttachedTo()) Cmd(0x0682).I(it->second.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
                Cmd(0x0550).I(it->second.handle).I(1).Run();  // FREEZE_OBJECT_POSITION
                ApplyRide(it->second);
            }
            g_magnet = 0;
            LOGI("Mission object %04X: another magnet took it from ours", id);
            return;
        }
        if (from != Net().HostId() || id != g_holding) return;
        Cmd(0x070B).I(GetPedRef(FindPlayerPed(0))).I(0).Run();  // DROP_OBJECT
        LOGI("Mission object %04X: the host has it, ours dropped", id);
        return;
    }
    if (!Net().IsHost()) return;
    auto it = g_owned.find(id);
    if (it == g_owned.end() || !Alive(it->second)) return;
    NetObject& no = it->second;
    if (op == MAGNET) {
        const RemotePlayer* rp = Players::Instance().Get(from);
        CVehicle* toy = rp ? RemoteToy(*rp) : nullptr;
        // on a magnet already (the host's, Berkley's), or carried
        if (!toy || no.obj->AttachedTo() || no.heldBy != 0xFF || (no.magnetBy != 0xFF && no.magnetBy != from)) {
            Writer w(proto::G_OBJ_HOLD);
            w.U8(HOLD_DENY);
            w.U16(id);
            Net().Send(proto::CH_RELIABLE, w);
            return;
        }
        no.magnetBy = from;
        int th = GetVehicleRef(toy);
        Cmd(0x0681).I(no.handle).I(th).F(0.0f).F(0.0f).F(-1.2f).F(0.0f).F(MagnetTurn(no.model)).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
        Cmd(0x050E).I(no.handle).I(th).Run();  // SORT_OUT_OBJECT_COLLISION_WITH_CAR, as ZERO4
        LOGI("Mission object %04X: on player %d's magnet", id, from);
        return;
    }
    if (op == PUSH) {
        Vec3 p = r.Vec();
        Quat q;
        q.Read(r);
        Vec3 v = r.Vec(), t = r.Vec();
        bool moving = r.U8() != 0;
        auto ok = [](const Vec3& a, float most) {
            return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) <= most &&
                   std::fabs(a.y) <= most && std::fabs(a.z) <= most;
        };
        if (!r.Ok() || !ok(p, 1e5f) || !ok(v, 5.0f) || !ok(t, 5.0f) || !Loose(no.obj) || Broken(no.obj) || no.obj->AttachedTo())
            return;
        CVector pos{p.x, p.y, p.z};
        if ((pos - no.obj->GetPosition()).Length() > 100.0f) return;
        if (NowMs() - no.pushedMs > 2000) LOGI("Mission object %04X: knocked away by player %d's car", id, from);
        no.pushedMs = NowMs();
        PlaceAs(no.obj, pos, q, moving, moving ? CVector{v.x, v.y, v.z} : CVector{}, moving ? CVector{t.x, t.y, t.z} : CVector{});
        return;
    }
    if (op == RELEASE && no.magnetBy == from) {
        Vec3 p = r.Vec();
        Quat q;
        q.Read(r);
        CVector pos{p.x, p.y, p.z};
        bool placed = r.Ok() && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        ReleaseMagnet(no, placed ? &pos : nullptr, placed ? &q : nullptr);
        LOGI("Mission object %04X: dropped by player %d's magnet", id, from);
        return;
    }
    if (op == HOLD) {
        if (Held(FindPlayerPed(0)) == (CEntity*)no.obj || (no.heldBy != 0xFF && no.heldBy != from)) {
            Writer w(proto::G_OBJ_HOLD);
            w.U8(HOLD_DENY);
            w.U16(id);
            Net().Send(proto::CH_RELIABLE, w);
            return;
        }
        no.heldBy = from, no.enterMs = 0, no.heldMs = NowMs(), no.copyHeld = false;
        Cmd(0x0382).I(no.handle).I(0).Run();  // SET_OBJECT_COLLISION: carried
        ObjectFlags(no.obj) &= ~kLiftable;   // our player cannot take it from the partner's hands
        if (const RemotePlayer* rp = Players::Instance().Get(from); rp && rp->ped) TakeUp(rp->ped, no.obj);
        LOGI("Mission object %04X: carried by player %d", id, from);
    } else if (op == RELEASE) {
        Vec3 p = r.Vec();
        Quat q;
        q.Read(r);
        if (no.heldBy != from) return;
        CVector pos{p.x, p.y, p.z};
        bool placed = r.Ok() && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        ReleaseHeld(no, placed ? &pos : nullptr, placed ? &q : nullptr);
        LOGI("Mission object %04X: put down by player %d", id, from);
    } else if (op == HOLD_ENTER && no.heldBy == from) {
        no.enterMs = NowMs();
    } else if (op == HOLD_PUT && no.heldBy == from) {  // its owner's put down began: its copy's too, if it still holds it
        const RemotePlayer* rp = Players::Instance().Get(from);
        if (rp && rp->ped && Held(rp->ped) == (CEntity*)no.obj && !PuttingDown(rp->ped)) {
            PutDown(rp->ped);
            LOGI("Mission object %04X: player %d's copy puts it down", id, from);
        }
    }
}

void CreatePending() {
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        NetObject no = it->second;
        if (!IsModelLoaded(no.model)) {
            RequestModel(no.model);
            ++it;
            continue;
        }
        if (!HasRoom(ObjectPool(), kKeepObjects, "object")) break;
        it = g_pending.erase(it);
        int h = -1;
        CObject* o = FindTwin(no);
        no.adopted = o != nullptr;
        float off = o ? (o->GetPosition() - no.pos).Length() : 0.0f;
        if (o) h = GetObjectRef(o);
        else Cmd(0x029B).I(no.model).F(no.pos.x).F(no.pos.y).F(no.pos.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
        if (!o) {
            o = h >= 0 ? GetObject(h) : nullptr;
            if (o) Field<uint8_t>(o, GAME_FIELD_OFFSET("CObject", "ObjectCreatedBy", 0x13C)) = 6;  // OBJECT_MISSION2: kept out of saves (see Props)
        }
        if (!o) continue;
        Cmd(0x0550).I(h).I(1).Run();  // FREEZE_OBJECT_POSITION
        o->AreaCode() = no.area;
        Place(o, no.pos, no.rot);
        no.obj = o;
        no.handle = h;
        bool broken = no.broken;
        no.broken = false;
        NetObject& copy = g_mirrors[no.netId] = no;
        ApplyRide(copy);
        ApplyLiftable(copy);
        if (broken) BreakCopy(copy, 0);
        if (no.adopted) LOGI("Mission object %04X (model %d) found here (%.1f m off)", no.netId, no.model, off);
        else LOGI("Mission object %04X (model %d) copied", no.netId, no.model);
    }
}

// The partner's player hits a copy: the host's object takes it. Nothing else damages a copy.
using ObjectDamageFn = void(__fastcall*)(CObject*, void*, float, CVector*, CVector*, CEntity*, int);
ObjectDamageFn g_origObjectDamage = nullptr;
// the other game's car or person, as this game's copy of it
bool OtherGames(CEntity* e) {
    if (e->IsVehicle()) {
        NetVehicle* nv = Vehicles::Instance().Find((CVehicle*)e);
        return nv && Vehicles::Instance().IsMirror(*nv);
    }
    if (!e->IsPed()) return false;
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.ped == e) return true;
    NetPed* np = Peds::Instance().Find((CPed*)e);
    return np && np->owner != Net().MyId();
}

void __fastcall HookObjectDamage(CObject* o, void* edx, float damage, CVector* origin, CVector* dir, CEntity* damager,
                                 int weapon) {
    // A map object (a lamp post, a sign) breaks in the game whose car or person really hit it, and WorldObjects sends
    // that over. This game's copy of the other game's car runs a little off the real one's path: it broke posts
    // the real one went past, and the other player saw them fall by themselves.
    // The host's mission objects the same: the other player's game sends its hits (G_OBJ_DAMAGE), and the replayed shots
    // of its copy here counted them twice. So do the targets of our joint range round (Props, RangeHit).
    if (!g_applying && damager && Net().Online() && (Field<uint8_t>(o, GAME_FIELD_OFFSET("CObject", "ObjectCreatedBy", 0x13C)) == 1 || FindByObject(g_owned, o) || RangeTarget(o)) &&
        OtherGames(damager))
        return;
    // our copy of a target of the other player's range round: our shot goes to its game, nothing lands here
    if (!g_applying && Net().Online() && PropCopyHit(o, damager, damage, weapon)) return;
    if (!g_applying && Net().Online() && !g_mirrors.empty()) {
        if (NetObject* no = FindByObject(g_mirrors, o)) {
            CPlayerPed* me = FindPlayerPed(0);
            if (damager && me && (damager == me || (me->InVehicle() && damager == (CEntity*)me->Vehicle()))) {
                Writer w(proto::G_OBJ_DAMAGE);
                w.U16(no->netId);
                w.F32(damage);
                w.U8((uint8_t)weapon);
                Net().Send(proto::CH_RELIABLE, w);
            }
            return;
        }
    }
    g_origObjectDamage(o, edx, damage, origin, dir, damager, weapon);
}

// The host's mission asks whether its people and objects were photographed ("Badlands", "Photo Opportunity",
// "Architectural Espionage"), and the partner's camera marked only their copies: the partner's game tells the host which.
constexpr uint32_t kPedPhotographed = 1u << 18;  // CPed::bHasBeenPhotographed (the second flags)
constexpr uint32_t kObjectPhotographed = 0x1000;  // CObject::bIsPhotographed
using TakePhotoFn = bool(__fastcall*)(void*, void*, CEntity*, CVector*);
TakePhotoFn g_origTakePhoto = nullptr;
bool __fastcall HookTakePhotograph(void* weapon, void* edx, CEntity* owner, CVector* point) {
    bool taken = g_origTakePhoto(weapon, edx, owner, point);  // false for the other player's camera (Players)
    LOGI("Camera shot by %s: %s (camera mode %d)", owner == (CEntity*)FindPlayerPed(0) ? "us" : "another", taken ? "taken" : "none",
         (int)cam::Mode());
    if (!taken || !Net().Online() || Net().IsHost() || !core::IsPlayerReady()) return taken;
    std::vector<uint16_t> peds, objects;
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        NetPed* np = Peds::Instance().Find(p);
        if (!np || np->owner != Net().HostId() || !(p->PedFlags2() & kPedPhotographed) || peds.size() >= 100) continue;
        p->PedFlags2() &= ~kPedPhotographed;  // told once
        peds.push_back(np->netId);
    }
    for (auto& [id, no] : g_mirrors)
        if (Alive(no) && (Field<uint32_t>(no.obj, GAME_FIELD_OFFSET("CObject", "m_nObjectFlags", 0x140)) & kObjectPhotographed) && objects.size() < 100) {
            Field<uint32_t>(no.obj, GAME_FIELD_OFFSET("CObject", "m_nObjectFlags", 0x140)) &= ~kObjectPhotographed;
            objects.push_back(id);
        }
    if (peds.empty() && objects.empty()) return taken;
    Writer w(proto::G_PHOTO);
    w.U8((uint8_t)peds.size());
    for (uint16_t id : peds) w.U16(id);
    w.U8((uint8_t)objects.size());
    for (uint16_t id : objects) w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Our photo holds %d of the host's people and %d of its objects", (int)peds.size(), (int)objects.size());
    return taken;
}

void HandlePhoto(uint8_t from, Reader& r) {
    if (!Net().IsHost() || !core::IsPlayerReady()) return;
    int peds = 0, objects = 0;
    for (int n = r.U8(); n > 0 && r.Ok(); --n)
        if (CPed* p = Peds::Instance().FindOwned(r.U16()); p && r.Ok()) p->PedFlags2() |= kPedPhotographed, ++peds;
    for (int n = r.U8(); n > 0 && r.Ok(); --n)
        if (auto it = g_owned.find(r.U16()); r.Ok() && it != g_owned.end() && Alive(it->second))
            Field<uint32_t>(it->second.obj, GAME_FIELD_OFFSET("CObject", "m_nObjectFlags", 0x140)) |= kObjectPhotographed, ++objects;
    LOGI("Player %d photographed %d of our people and %d of our objects", from, peds, objects);
}

class Objects : public Module {
public:
    const char* Name() const override { return "Objects"; }

    void OnInstallHooks() override {
        mem::HookFnShift<&HookObjectDamage>(0x5A0D90, &g_origObjectDamage, "CObject::ObjectDamage");
#ifdef _WIN64
        mem::RedirectCallInShift<&HookTakePhotograph>("?Fire@CWeapon@@QEAA_NPEAVCEntity@@PEAVCVector@@1011@Z",
                                                      "?TakePhotograph@CWeapon@@QEAA_NPEAVCEntity@@PEAVCVector@@@Z", 0,
                                                      &g_origTakePhoto, "CWeapon::Fire -> TakePhotograph (Objects)");
#else
        mem::RedirectCallFn(0x74278B, &HookTakePhotograph, &g_origTakePhoto);  // CWeapon::Fire, the camera (Players' too)
#endif
        Net().SetHandler(proto::G_PHOTO, &HandlePhoto);
        Net().SetHandler(proto::G_OBJ_HOLD, &HandleHold);
        Net().SetHandler(proto::G_OBJ_CREATE, [](uint8_t from, Reader& r) {
            NetObject no;
            no.netId = r.U16();
            no.model = r.U16();
            Vec3 p = r.Vec();
            no.pos = {p.x, p.y, p.z};
            no.rot.Read(r);
            no.area = r.I8();
            no.broken = r.U8() != 0;
            no.attached = r.U8() != 0;
            no.scale = r.F32();
            no.flags = r.U8();
            if (!std::isfinite(no.scale) || no.scale <= 0.0f || no.scale > 50.0f) no.scale = 1.0f;
            // not in the game yet (a partner waits in the menu): the host announces them again once it is (resync)
            if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady()) return;
            if (!IsObjectModel(no.model)) {  // a model of a mod this game lacks: the streamer crashes on it
                LOGW("Mission object %04X has an unknown model %d", no.netId, no.model);
                return;
            }
            if (auto it = g_mirrors.find(no.netId); it != g_mirrors.end()) {
                // announced again for another partner whose game started over (the host's resync goes to all): ours stays,
                // made again it vanished for a moment and dropped from the hands that held it (10.11 audit)
                if (Alive(it->second) && it->second.model == no.model) return;
                DeleteCopy(it->second);
                g_mirrors.erase(it);
            }
            g_pending[no.netId] = no;
            RequestModel(no.model);
        });
        Net().SetHandler(proto::G_OBJ_SYNC, [](uint8_t from, Reader& r) {
            uint16_t id = r.U16();
            Vec3 p = r.Vec();
            Quat q;
            q.Read(r);
            bool attached = r.U8() != 0;
            float scale = r.F32();
            uint8_t flags = r.U8();
            int8_t area = r.I8();
            if (!r.Ok() || from != Net().HostId() || !core::IsPlayerReady()) return;
            Ride ride;
            bool rides = attached && ReadRide(r, ride);
            if (!std::isfinite(scale) || scale <= 0.0f || scale > 50.0f) scale = 1.0f;
            if (auto it = g_pending.find(id); it != g_pending.end()) {
                it->second.pos = {p.x, p.y, p.z};
                it->second.rot = q;
                it->second.attached = attached;
                it->second.scale = scale;
                it->second.flags = flags;
                it->second.area = area;
            } else if (auto m = g_mirrors.find(id); m != g_mirrors.end() && Alive(m->second)) {
                NetObject& no = m->second;
                if (no.flags != flags) {
                    bool ride = (no.flags ^ flags) & (OBJ_NO_COLLISION | OBJ_TARGET);
                    no.flags = flags;
                    ApplyLiftable(no);
                    if (ride) ApplyRide(no);
                }
                if (id == g_holding || id == g_magnet) return;  // in our player's hands or on our magnet: moved here
                no.area = area;
                no.obj->AreaCode() = area;
                // in the host's hands: on its copy's chest (the copy plays the host's carry, Anims), through the doors with it
                const RemotePlayer* host = Players::Instance().Get(Net().HostId());
                if ((flags & OBJ_HELD_HOST) && host && host->ped) {
                    no.copyHeld = true;
                    no.rides = nullptr;  // on the host's copy's chest instead
                    if (no.obj->AttachedTo() != (CEntity*)host->ped)
                        Cmd(0x069B).I(no.handle).I(host->pedHandle).F(0.0f).F(0.45f).F(0.25f).F(0.0f).F(0.0f).F(0.0f).Run();  // ATTACH_OBJECT_TO_CHAR
                    no.obj->AreaCode() = host->ped->AreaCode();
                    return;
                }
                if (no.copyHeld) {
                    no.copyHeld = false;
                    if (no.obj->AttachedTo()) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
                }
                if (!rides || !RideAlong(no, ride)) {
                    StopRiding(no);
                    if ((flags & OBJ_LOOSE) && !attached) SlideTo(no, {p.x, p.y, p.z}, q);
                    else Place(no.obj, {p.x, p.y, p.z}, q);
                }
                if (m->second.attached != attached || m->second.scale != scale) {
                    m->second.attached = attached;
                    m->second.scale = scale;
                    ApplyRide(m->second);
                }
            }
        });
        Net().SetHandler(proto::G_OBJ_REMOVE, [](uint8_t from, Reader& r) {
            uint16_t id = r.U16();
            uint8_t kind = r.U8(), weapon = r.U8();
            if (!r.Ok() || from != Net().HostId() || !core::IsPlayerReady()) return;
            if (kind == REMOVE_BROKE) {
                if (auto it = g_pending.find(id); it != g_pending.end()) it->second.broken = true;
                if (auto it = g_mirrors.find(id); it != g_mirrors.end()) BreakCopy(it->second, weapon);
                return;
            }
            g_pending.erase(id);
            if (auto it = g_mirrors.find(id); it != g_mirrors.end()) {
                DeleteCopy(it->second);
                g_mirrors.erase(it);
            }
        });
        Net().SetHandler(proto::G_OBJ_DAMAGE, [](uint8_t from, Reader& r) {
            uint16_t id = r.U16();
            float damage = r.F32();
            uint8_t weapon = r.U8();
            if (!r.Ok() || !Net().IsHost() || !core::IsPlayerReady()) return;
            auto it = g_owned.find(id);
            if (it == g_owned.end() || !Alive(it->second)) return;
            CObject* o = it->second.obj;
            CVector p = o->GetPosition(), d{0, 0, 1};
            // the mission counts its player's hits: the partner's count as his
            CallMethod<0x5A0D90>(o, damage, &p, &d, (CEntity*)FindPlayerPed(0), (int)weapon);  // CObject::ObjectDamage
            LOGI("Mission object %04X hit by player %d (%.0f)", id, from, damage);
        });
    }

    void OnSessionEnd() override {
        if (core::IsPlayerReady()) {
            TakeDownMagnet(g_magnetObj);
            for (auto& [id, h] : g_theirMagnets) TakeDownMagnet(h);
        }
        g_magnet = 0;
        g_magnetObj = -1;
        g_theirMagnets.clear();
        ClearCopies();
        g_owned.clear();
    }
    void OnPeerLeave(uint8_t id) override {
        for (auto& [netId, no] : g_owned) {
            if (no.heldBy == id) ReleaseHeld(no, nullptr, nullptr);  // it falls where its carrier left it
            if (no.magnetBy == id) ReleaseMagnet(no, nullptr, nullptr);
        }
        if (auto it = g_theirMagnets.find(id); it != g_theirMagnets.end()) {
            TakeDownMagnet(it->second);
            g_theirMagnets.erase(it);
        }
        if (id == Net().HostId() || Net().IsHost()) ClearCopies();
    }
    void OnPeerResync(uint8_t id) override {
        if (!Net().IsHost()) {  // the host's game started over: the objects of its old world are gone
            if (id == Net().HostId()) ClearCopies();
            return;
        }
        for (auto& [netId, no] : g_owned)
            if (Alive(no)) SendCreate(no);
    }
    void OnGameStarted() override {  // a new world: the objects of the old one are gone
        g_holding = g_magnet = 0;
        g_magnetObj = -1;
        g_theirMagnets.clear();
        g_owned.clear();
        g_mirrors.clear();
        g_pending.clear();
    }
    void OnGameShutdown() override { OnGameStarted(); }  // nothing to touch while the world loads

    void OnPostProcess() override {
        if (!Net().Online() || !core::IsPlayerReady()) return;
        if (Net().IsHost()) {
            if (NowMs() - g_scanMs >= 100) {
                g_scanMs = NowMs();
                HostScan();
            }
            for (auto& [netId, no] : g_owned)
                if (no.heldBy != 0xFF) FollowHolder(no);
            HostMagnets();
        } else {
            if (!g_pending.empty()) CreatePending();
            WatchHold();
            PartnerMagnet();
            PushLoose();  // before Slide: that lays the wreck still again, and our car's hit of this frame was lost
            Slide();
        }
    }

    static Objects& Instance() {
        static Objects m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Objects::Instance()); }
} g_reg;
}  // namespace

bool MissionObjectCopy(void* object) {
    for (auto& [id, no] : g_mirrors)
        if (no.obj == object && Alive(no)) return true;
    return false;
}

uint16_t MissionObjectNetId(void* object) {
    for (auto& [id, no] : g_owned)
        if (no.obj == object && Alive(no)) return id;
    return 0;
}

// A story mission moves one of main.scm's own objects (Missions.cpp): announced at once, before it moves, where the
// partner's own one stands (FindTwin adopts that one there); HostScan reports its moves from then on
void AnnounceScmObject(int handle) {
    game::CObject* o = game::GetObject(handle);
    if (!o || FindByObject(g_owned, o)) return;
    for (int i = 0, n = game::MissionCleanupSlots(); i < n; ++i)  // the mission's own (a bottle of "Nines and AKs" turned by SET_OBJECT_HEADING): HostScan's
        if (uintptr_t e = game::ResolveKey(kMissionCleanUp) + (uintptr_t)i * GAME_CLASS_SIZE("cleanup_entity_struct", 8); Ref<uint8_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Type", 0)) == 3 && Ref<int32_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Id", 4)) == handle) return;
    Announce(handle, o, true);
}

void AnnounceKeptObject(int handle) {
    game::CObject* o = game::GetObject(handle);
    if (o && !FindByObject(g_owned, o)) Announce(handle, o);
}

int MissionObjectCopyHandle(uint16_t netId) {
    auto it = g_mirrors.find(netId);
    return it != g_mirrors.end() && Alive(it->second) ? it->second.handle : -1;
}

bool PartnerHolds(void* object, void** holder, uint64_t* enterMs) {
    if (!object) return false;
    for (auto& [id, no] : g_owned) {
        if (no.obj != object || no.heldBy == 0xFF || !Alive(no)) continue;
        const RemotePlayer* rp = Players::Instance().Get(no.heldBy);
        if (!rp || !rp->ped) return false;
        if (holder) *holder = rp->ped;
        if (enterMs) *enterMs = no.enterMs;
        return true;
    }
    return false;
}

}  // namespace coop
