// Population control for co-op:
//  * near the host only the host generates random peds, traffic and parked cars (the partner sees the
//    host's population through Peds/Vehicles sync), unless the partner is wanted (police chases);
//  * entities owned by this game are not removed while the other player is close to them
//    (CPopulation::ManagePed / CCarCtrl::PossiblyRemoveVehicle measure distance to the nearest player);
//  * farther from this game's player, an ordinary ped or car the other player is nearer to goes to the other game
//    instead of being dropped here (it vanished in front of the other player).
#include <algorithm>
#include <cmath>

#include "features/population/Population.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;

// partner closer than this to the host: the host's population (spawned 40-55 m around the host) covers both
constexpr float kShareRadius = 60.0f;
constexpr float kShareRadiusOff = 90.0f;  // hysteresis

bool g_suppress = false;
// The game whose people cover ours makes the parked cars here while our player is wanted as well: the chase is our
// traffic's and police's. A wanted partner's game made its own cars on the same spots of a car park as the host's,
// both announced them at once and each one's copy cleared the other's (08.11, four players).
bool g_covered = false;
// in an interior only the game of the player who came in first makes its people: the second one filled the attractors
// the copies stand on (copies use none) before they were even spawned, and the host's generation never stopped
bool g_guest = false;
// partner: the host's game made the people of this interior (G_INTERIOR_POP)
int8_t g_hostPopArea = 0;
CVector g_hostPopAt;
uint64_t g_hostPopMs = 0;

bool OtherPlayerInside(const CVector& at);

int LocalWantedLevel() {
    void* wanted = Call<0x56E230, void*>(-1);  // FindPlayerWanted
    return wanted ? Field<int32_t>(wanted, GAME_FIELD_OFFSET("CWanted", "m_WantedLevel", 0x2C)) : 0;
}

void UpdateSuppression() {
    bool want = false, covered = false;
    // whose people and cars cover two players together: the host's, and while a joint side activity runs, its leader's.
    // A taxi job's fares, a pimp's clients and a vigilante's targets are the leading game's own people and cars: led by
    // the partner near the host, the job had none (#2)
    uint8_t source = SideLeading() ? Net().MyId() : SideLeader() != 0xFF ? SideLeader() : Net().HostId();
    if (Net().Online() && source != Net().MyId() && core::IsPlayerReady()) {
        CPlayerPed* me = FindPlayerPed(0);
        float limit = g_suppress || g_covered ? kShareRadiusOff : kShareRadius;
        auto covers = [&](const RemotePlayer* src) {
            if (!src || !src->hasState) return false;
            // a remote-controlled toy: the engine makes the people and cars around it (FindPlayerCentreOfWorld), not
            // around its player. Both CJs on Zero's roof, the partner's toy had none of its own and none of the host's
            // (31.10).
            CVector ours = me->GetPosition(), theirs = src->state.pos;
            if (CVehicle* toy = PlayerInfos()[0].RemoteVehicle()) ours = toy->GetPosition();
            if (CVehicle* t = RemoteToy(*src)) theirs = t->GetPosition();
            return src->state.area == game::PlayerArea(me) && (theirs - ours).Length2D() < limit;
        };
        const RemotePlayer* host = Players::Instance().Get(source);
        covered = covers(host);
        // two partners together away from the host: the people of the first of them, or the street had both games' at once
        for (auto& [id, rp] : Players::Instance().All()) {
            if (covered || source != Net().HostId() || id == source || id > Net().MyId() || !covers(&rp)) continue;
            bool byHost = host && host->hasState && host->state.area == rp.state.area && (host->state.pos - rp.state.pos).Length2D() < limit;
            if (!byHost) covered = true, source = id;  // that one makes its own
        }
        want = covered && LocalWantedLevel() == 0;
    }
    static bool wantedThere = false;
    if (covered && !want && !wantedThere) LOGI("Our player is wanted near player %d: our traffic and police, that game's parked cars", source);
    wantedThere = covered && !want;
    g_covered = covered;
    if (Net().Online() && core::IsPlayerReady()) {
        CPlayerPed* me = FindPlayerPed(0);
        if (me->AreaCode() == 0) g_guest = false;
        else want = want || (g_guest && OtherPlayerInside(me->GetPosition()));
        // indoors during the host's mission: its interiors hold who its script put there. The game fills a house's chairs
        // and television (its attractors) by the density, and "Home Invasion" puts it back to 1 while the host is out:
        // the partner alone in the house had people standing about
        if (!Net().IsHost() && me->AreaCode() != 0 && HostMissionRecent(0)) want = true;
    }
    if (want != g_suppress) LOGI("Population generation %s (player %d's)", want ? "handed over" : "local", want ? source : Net().MyId());
    // The engine adds one ped a frame at the edge of view: the empty streets around would fill slowly. The countdowns of
    // a game's start (and of a respawn) fill them at once, but they place people 10 m away in view and park cars next to
    // the player ("NPCs and cars pop up in front of me"): only behind a dark screen.
    // Not indoors: the countdown filled the house of "Home Invasion" with people behind its fades.
    if (g_suppress && !want && Ref<float>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_fFloatingFade", 0xBFC)) > 200.0f &&  // CCamera's fade alpha
        core::IsPlayerReady() && FindPlayerPed(0)->AreaCode() == 0) {
        Ref<uint8_t>(0xC0EC23) = 2;  // CPopulation::m_CountDownToPedsAtStart
        Ref<uint8_t>(0x9690C0) = 2;  // CCarCtrl::CountDownToCarsAtStart
    }
    g_suppress = want;
}

using UpdatePopFn = void(__cdecl*)(bool);
UpdatePopFn g_origPopUpdate = nullptr;
void __cdecl HookPopulationUpdate(bool generate) { g_origPopUpdate(generate && !g_suppress); }

using VoidFn = void(__cdecl*)();
VoidFn g_origGenerateRandomCars = nullptr;
void __cdecl HookGenerateRandomCars() {
    if (g_suppress) return;
    g_origGenerateRandomCars();
}

VoidFn g_origCarGenerators = nullptr;
void __cdecl HookCarGeneratorsProcess() {
    if (g_suppress || g_covered) return;
    g_origCarGenerators();
}

// the other player is in the game (states keep coming): what it is given goes nowhere while it loads a world
bool CanTake(uint8_t who) {
    const RemotePlayer* rp = Players::Instance().Get(who);
    return rp && rp->ped && NowMs() - rp->stateRecvMs < 1500;
}

// nearest remote player position (same interior) within maxDist, or nullptr
const CVector* NearestRemote(const CVector& p, float maxDist, int8_t area, uint8_t* who = nullptr) {
    const CVector* best = nullptr;
    float bestD = maxDist;
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.hasState || rp.state.area != area) continue;
        float d = (rp.state.pos - p).Length2D();
        if (d < bestD) {
            bestD = d;
            best = &rp.state.pos;
            if (who) *who = id;
        }
    }
    return best;
}

// The other player looks at p: within 60 m of its camera and ~60 degrees of where it looks (its state carries the
// camera). The engine's culling knows only this game's camera: off it and over 25 m a ped went in 4 s, in front of the
// other player ("they vanish when my partner turns around").
bool RemoteSees(const CVector& p, int8_t area, float within = 60.0f) {
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.hasState || rp.state.area != area || NowMs() - rp.stateRecvMs > 1500) continue;
        CVector d = p - (rp.state.pos + rp.state.cam.sourceOffset);
        const CVector& f = rp.state.cam.front;
        float len = d.Length();
        if (len < within && d.x * f.x + d.y * f.y + d.z * f.z > len * 0.5f) return true;
    }
    return false;
}

using ManagePedFn = void(__cdecl*)(CPed*, const CVector*);
ManagePedFn g_origManagePed = nullptr;
void __cdecl HookManagePed(CPed* ped, const CVector* centre) {
    // a script let it go to fade out (REMOVE_CHAR_ELEGANTLY: CPed::bFadeOut, +0x470 bit 3): kept or handed over, a
    // failed mission's Catalina stood twice at the restart
    if (Net().Online() && ped && centre && !(ped->PedFlags2() & 8)) {
        CVector p = ped->GetPosition();
        float local = (p - *centre).Length2D();
        int8_t area = AreaOf(ped);
        uint8_t who = 0;
        const CVector* r = NearestRemote(p, local, area, &who);
        // far from this game's player and clearly nearer the other one: the other game keeps it (the margin keeps a ped
        // from going back and forth between two players standing together). Past this game's ground (collision loads
        // ~120 m around its player) it goes even in view here: it would fall through the map
        if (r && local > 60.0f && (p - *r).Length2D() < local - 30.0f && CanTake(who) &&
            Peds::Instance().QueueGiveAway(ped, who, local >= 100.0f))
            return;
        // the other player still needs it (next to it, or in its view) while this game has ground under it
        if (local < 100.0f && ped->Health() > 0.0f && ((r && (p - *r).Length2D() < 50.0f) || RemoteSees(p, area))) return;
        if (r) {
            g_origManagePed(ped, r);
            return;
        }
    }
    g_origManagePed(ped, centre);
}

// Through a door this game deletes all its passers-by (CEntryExit::TransitionFinished -> CPopulation::
// RemoveAllRandomPeds): the street around the other player emptied whenever this player entered a shop, and the
// interior's people vanished for the one who stayed inside when the other walked out. Those near the other player go
// to its game first.
VoidFn g_origRemoveAllRandom = nullptr;
void __cdecl HookRemoveAllRandomPeds() {
    CPoolHeader* pool = PedPool();
    for (int i = 0; Net().Online() && core::IsPlayerReady() && pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        NetPed* np = Peds::Instance().Find(ped);
        if (!np || np->owner != Net().MyId() || !Peds::CanGiveAwayType(*np) || ped->Health() <= 0.0f ||
            ped->CreatedBy() != 1 /* PED_GAME */ || ped->InVehicle() || (ped->PedFlags2() & 8) ||  // fading out
            !CallMethod<0x5DF100, bool>(ped))  // CPed::CanBeDeleted
            continue;
        // our player is in the new area already while it still stands at the door: a street ped is the street's
        int8_t area = ped->GetPosition().z > 900.0f ? AreaOf(ped) : ped->AreaCode();
        uint8_t who = 0;
        if (NearestRemote(ped->GetPosition(), 60.0f, area, &who) && CanTake(who)) Peds::Instance().GiveAway(np->netId, who);
    }
    g_origRemoveAllRandom();
}

uint64_t g_carGivenMs = 0;

using PossiblyRemoveFn = void(__cdecl*)(CVehicle*);
PossiblyRemoveFn g_origPossiblyRemove = nullptr;
void __cdecl HookPossiblyRemoveVehicle(CVehicle* v) {
    // kept for the other player while this game has ground under it (see HookManagePed), then given to it; a wreck
    // goes as usual (kept, they filled the vehicle pool around two players)
    if (!v || !IsVehicleValid(v)) {
        LOGW("PossiblyRemoveVehicle called on an invalid vehicle %p: skipped", (void*)v);
        return;
    }
    {
        CPed* d = v->Driver();
        bool bad = d && !IsPedValid(d);
        for (int i = 0; i < 8; ++i) {
            CPed* p = v->Passengers()[i];
            if (p && !IsPedValid(p)) bad = true;
        }
        if (bad) {
            LOGW("PossiblyRemoveVehicle: vehicle %p model %d handle %d has invalid occupant pointers (driver %p passengers %p %p): skipped",
                 (void*)v, (int)v->ModelIndex(), GetVehicleRef(v), (void*)d, (void*)v->Passengers()[0], (void*)v->Passengers()[1]);
            return;
        }
    }
    uint8_t who = 0;
    if (Net().Online() && v && v->Status() != 5 /* STATUS_WRECKED */)
        if (const CVector* r = NearestRemote(v->GetPosition(), 140.0f, v->AreaCode(), &who)) {
            CVector me = FindPlayerPed(0)->GetPosition();
            float local = (v->GetPosition() - me).Length2D();
            if (local < 100.0f) return;
            // The game makes its traffic around its camera: one far from the player (a cutscene, the host's scene
            // watched through the host's camera) made cars "far" at once, which went to the other game and were made
            // again, 299 in 4 minutes into the host's full pool (#6). Given only then: our camera near our player, the
            // other player looking at it, one a second.
            if ((cam::Source() - me).Length() < 50.0f && (v->GetPosition() - *r).Length2D() < local - 40.0f &&
                RemoteSees(v->GetPosition(), v->AreaCode(), 140.0f) && CanTake(who)) {
                if (NowMs() - g_carGivenMs < 1000) return;  // kept till its turn
                if (Vehicles::Instance().QueueGiveAway(v, who)) {
                    g_carGivenMs = NowMs();
                    return;
                }
            }
        }
    g_origPossiblyRemove(v);
}

// The people of an interior (the entrance's: a police station's officers, a shop's customers; a furnished house's) come
// in the game of the player who is there first, and the other player sees that game's (Peds): each game had its own,
// and none of the other's.
// `at`: where in the interior (one area holds several interiors far apart)
bool OtherPlayerInside(const CVector& at) {
    int area = Ref<int32_t>(0xB72914);  // CGame::currArea: the interior this game's player is in (or just came into)
    if (!Net().Online() || !core::IsPlayerReady() || area == 0) return false;
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.state.area == area && (rp.state.pos - at).Length() < 80.0f) return true;
    return false;
}

bool HostPopulated(int8_t area, const CVector& at) {
    return !Net().IsHost() && NowMs() - g_hostPopMs < 5000 && g_hostPopArea == area && (g_hostPopAt - at).Length() < 80.0f;
}

// A house's people (InteriorGroup_c::SetupPeds, its family about the furniture) during the host's mission: none here.
using SetupPedsFn = void(__fastcall*)(void*, void*);
SetupPedsFn g_origSetupPeds = nullptr;
void __fastcall HookSetupPeds(void* group, void* edx) {
    if (Net().Online() && !Net().IsHost() && HostMissionRecent(0)) return;
    g_origSetupPeds(group, edx);
}

using PopulateInteriorFn = void(__cdecl*)(int, CVector);
PopulateInteriorFn g_origPopulateInterior = nullptr;
void __cdecl HookPopulateInterior(int count, CVector at) {  // CEntryExit::GenerateAmbientPeds, on coming in
    int8_t area = (int8_t)Ref<int32_t>(0xB72914);  // CGame::currArea
    // our player is still at the door outside, `at` is in the interior
    g_guest = OtherPlayerInside(at) || HostPopulated(area, at);
    if (g_guest) {
        LOGI("The interior's people are the other game's (%d not made here)", count);
        return;
    }
    // the host's mission runs: its interiors hold who its script put there ("Home Invasion"'s house, through the door the
    // mission opens, had a family walking about in the partner's game only)
    if (!Net().IsHost() && Net().Online() && HostMissionRecent(0)) {
        LOGI("The host's mission runs: no people of our own in this interior (%d not made)", count);
        return;
    }
    g_origPopulateInterior(count, at);
    // two through the door at once: each saw the other still outside. The host says so, and with two or more partners
    // each of them does (two partners at once with the host elsewhere both made the people, 10.11 audit)
    if (Net().Online() && (Net().IsHost() || Net().Peers().size() > 1)) {
        Writer w(proto::G_INTERIOR_POP);
        w.I8(area);
        w.Vec({at.x, at.y, at.z});
        Net().Send(proto::CH_RELIABLE, w);
    }
}

// CPopulation::Update keeps the interior's attractors filled (Ammu-Nation's customers) by this game's own count: the
// other game's people there are copies on no attractor, so a player who came in second put a second one on each
using AttractorPedsFn = int(__cdecl*)(CVector, float, float, float, float, int, int);
AttractorPedsFn g_origAttractorPeds = nullptr;
int __cdecl HookAttractorPeds(CVector at, float r1, float r2, float r3, float r4, int dm, int count) {
    return OtherPlayerInside(at) ? 0 : g_origAttractorPeds(at, r1, r2, r3, r4, dm, count);
}

// We came in together with the host, each before the other's state said so: the host's people stay, ours go. The same
// with a partner who goes before ours (PartnerRank), when there are two or more of them.
void HandleInteriorPop(uint8_t from, Reader& r) {
    int8_t area = r.I8();
    Vec3 v = r.Vec();
    bool theirs = from == Net().HostId() || (Net().Peers().size() > 1 && PartnerRank(from) < PartnerRank(Net().MyId()));
    if (!r.Ok() || !theirs || Net().IsHost() || !core::IsPlayerReady()) return;
    CVector at{v.x, v.y, v.z};
    g_hostPopArea = area, g_hostPopAt = at, g_hostPopMs = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (g_guest || area == 0 || me->AreaCode() != area || (me->GetPosition() - at).Length() > 80.0f) return;
    int n = 0;
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        NetPed* np = Peds::Instance().Find(ped);
        if (ped->IsPlayer() || ped->CreatedBy() != 1 /* PED_GAME */ || ped->InVehicle() || (np && np->owner != Net().MyId()) ||
            (ped->GetPosition() - at).Length() > 80.0f || !CallMethod<0x5DF100, bool>(ped))  // CPed::CanBeDeleted
            continue;
        Call<0x610F20>(ped);  // CPopulation::RemovePed (the host's copies of ours go as they vanish: Peds)
        ++n;
    }
    g_guest = true;
    LOGI("Came into interior %d with player %d: its game's people stay, ours (%d) go", area, from, n);
}

using SetupPedsFn = void(__fastcall*)(void*, void*);
SetupPedsFn g_origSetupInteriorPeds = nullptr;
void __fastcall HookSetupInteriorPeds(void* group, void* edx) {  // InteriorGroup_c::Update asks again every frame
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !OtherPlayerInside(me->GetPosition())) g_origSetupInteriorPeds(group, edx);
}

// This game judges a new person's or car's spot by its own camera alone: the other player nearby saw people appear
// 5-45 m in front of it and cars just ahead (their copies). A spot in its view waits for the next try, as one in ours.
int g_skipped[2] = {};  // spots skipped for the other player's view: people, cars (logged every 10 s)
uint64_t g_skippedMs = 0;

bool SeenByOther(const CVector& p, float within) {
    if (!Net().Online() || !core::IsPlayerReady() || !RemoteSees(p, FindPlayerPed(0)->AreaCode(), within)) return false;
    ++g_skipped[within > 50.0f ? 1 : 0];
    if (NowMs() - g_skippedMs > 10000) {
        LOGD("Spots in the other player's view skipped: %d for people, %d for cars", g_skipped[0], g_skipped[1]);
        g_skipped[0] = g_skipped[1] = 0;
        g_skippedMs = NowMs();
    }
    return true;
}

using ClearForPedFn = bool(__cdecl*)(const CVector&, float, int, CEntity**, bool, bool, bool);
ClearForPedFn g_origClearForPed = nullptr;
bool __cdecl HookClearForPed(const CVector& p, float r, int n, CEntity** out, bool cars, bool peds, bool objects) {
    return !SeenByOther(p, 42.5f) && g_origClearForPed(p, r, n, out, cars, peds, objects);
}

// A car generator makes its car out of its own player's way (CCarGenerator::CheckIfWithinRangeOfAnyPlayers) and nobody
// else's: the burglary van's (CREATE_CAR_GENERATOR 609, high priority) came up 2 m from the other player, inside the van of
// their joint burglary there, the two blew up and the job failed (03.11). Its car waits while the other player is by its
// spot or sees it, as a random car's spot does.
using CarGenBlockageFn = bool(__fastcall*)(void*, void*, int);
CarGenBlockageFn g_origCarGenBlockage = nullptr;
bool __fastcall HookCarGenBlockage(void* gen, void* edx, int model) {
    if (g_origCarGenBlockage(gen, edx, model)) return true;
    if (!Net().Online() || !core::IsPlayerReady()) return false;
    CVector at{Field<int16_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "nX", 0x04)) / 8.0f, Field<int16_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "nY", 0x06)) / 8.0f, Field<int16_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "nZ", 0x08)) / 8.0f};  // CompressedLargeVector
    if (!NearestRemote(at, 20.0f, 0) && !SeenByOther(at, 90.0f)) return false;
    static uint64_t toldMs = 0;
    if (NowMs() - toldMs > 30000) toldMs = NowMs(), LOGI("A car generator's car (model %d) waits: the other player is by its spot or sees it", model);
    return true;
}

using CarCoorsFn = bool(__cdecl*)(CVector, float, float, float, bool, float, float, CVector*, void*, void*, float*, bool, bool);
CarCoorsFn g_origCarCoors = nullptr;
bool __cdecl HookCarCoors(CVector at, float r, float dx, float dy, bool anyDir, float a6, float a7, CVector* out, void* node1,
                          void* node2, float* dist, bool invert, bool room) {
    return g_origCarCoors(at, r, dx, dy, anyDir, a6, a7, out, node1, node2, dist, invert, room) && !SeenByOther(*out, 90.0f);
}

class Population : public Module {
public:
    const char* Name() const override { return "Population"; }
    void OnInstallHooks() override {
#ifdef _WIN64
        // In sa_modern InteriorGroup_c::Update calls the split SetupHousePeds / SetupShopPeds functions directly;
        // hook both calls with the two legacy detours chained.
        for (const char* setup : {"?SetupHousePeds@InteriorGroup_c@@AEAAXXZ", "?SetupShopPeds@InteriorGroup_c@@AEAAXXZ"}) {
            mem::RedirectCallInShift<&HookSetupInteriorPeds>("?Update@InteriorGroup_c@@QEAAXXZ", setup, 0,
                                                             &g_origSetupInteriorPeds,
                                                             "InteriorGroup_c::Update -> SetupPeds (inside)");
            mem::RedirectCallInShift<&HookSetupPeds>("?Update@InteriorGroup_c@@QEAAXXZ", setup, 0, &g_origSetupPeds,
                                                     "InteriorGroup_c::Update -> SetupPeds (house)");
        }
        mem::RedirectCallIn("?TransitionFinished@CEntryExit@@QEAA_NPEAVCPed@@@Z", "?RemoveAllRandomPeds@CPopulation@@SAXXZ",
                            0, &HookRemoveAllRandomPeds, &g_origRemoveAllRandom,
                            "CEntryExit::TransitionFinished -> RemoveAllRandomPeds");
#else
        mem::RedirectCallFn(0x59690F, &HookSetupInteriorPeds, &g_origSetupInteriorPeds);  // InteriorGroup_c::Update
        mem::RedirectCallFn(0x43E983, &HookPopulateInterior, &g_origPopulateInterior);    // CEntryExit::GenerateAmbientPeds
        mem::RedirectCallFn(0x59690F, &HookSetupPeds, &g_origSetupPeds);                // InteriorGroup_c::Update
        mem::RedirectCallFn(0x4407B7, &HookRemoveAllRandomPeds, &g_origRemoveAllRandom);  // CEntryExit::TransitionFinished
#endif
#ifdef _WIN64
        // Hook the whole functions in sa_modern: the legacy internal caller names for IsPositionClearForPed and
        // GenerateCarCreationCoors2 are not all in the symbol file, and these guards apply to every caller.
        if (uintptr_t fn = game::binding::Symbol("?GeneratePedsAtAttractors@CPopulation@@SAHVCVector@@MMMMHH@Z"))
            mem::Hook(fn, (void*)&HookAttractorPeds, (void**)&g_origAttractorPeds, "CPopulation::GeneratePedsAtAttractors");
        else LOGW("CPopulation::GeneratePedsAtAttractors is missing from this build");
        if (uintptr_t fn = game::binding::Symbol("?IsPositionClearForPed@CPedPlacement@@SA_NAEBVCVector@@MHPEAPEAVCEntity@@EEE@Z"))
            mem::Hook(fn, (void*)&HookClearForPed, (void**)&g_origClearForPed, "CPedPlacement::IsPositionClearForPed");
        else LOGW("CPedPlacement::IsPositionClearForPed is missing from this build");
        if (uintptr_t fn = game::binding::Symbol("?GenerateCarCreationCoors2@CCarCtrl@@SA_NVCVector@@MMM_NMMPEAV2@PEAVCNodeAddress@@3PEAM11@Z"))
            mem::Hook(fn, (void*)&HookCarCoors, (void**)&g_origCarCoors, "CCarCtrl::GenerateCarCreationCoors2");
        else LOGW("CCarCtrl::GenerateCarCreationCoors2 is missing from this build");
#else
        mem::RedirectCallFn(0x616837, &HookAttractorPeds, &g_origAttractorPeds);          // CPopulation::Update
        // CPedPlacement::IsPositionClearForPed in AddToPopulation where "not clear" gives up (its other two calls use
        // the entities it lists, or go on when it says no), CCarCtrl::GenerateCarCreationCoors2 in GenerateOneRandomCar
        for (uintptr_t at : {0x614C8F, 0x6151FA}) mem::RedirectCallFn(at, &HookClearForPed, &g_origClearForPed);
        mem::RedirectCallFn(0x430455, &HookCarCoors, &g_origCarCoors);
        // and the same spot search where the police, an ambulance or a fire engine come out (GenerateOneEmergencyServicesCar)
        // and at 0x444B37: they came out right in front of the other player ("out of nowhere", 27.10)
        for (uintptr_t at : {0x42B86A, 0x444B37}) mem::RedirectCallFn(at, &HookCarCoors, &g_origCarCoors);
#endif
        Net().SetHandler(proto::G_INTERIOR_POP, &HandleInteriorPop);
        mem::HookFn(0x616650, &HookPopulationUpdate, &g_origPopUpdate, "CPopulation::Update");
        mem::HookFn(0x4341C0, &HookGenerateRandomCars, &g_origGenerateRandomCars, "CCarCtrl::GenerateRandomCars");
        // at its only call (CGame::Process) and not at its first bytes: a game with many plugins fell twice right at its
        // start into freed memory with the same low 16 bits, the way a plugin's own hook there copying our jump without
        // fixing its offset would end (crash.log of 08.12, a guess); with ours on the call, its first bytes stay the game's
#ifdef _WIN64
        mem::RedirectCallIn("?Process@CGame@@SAXXZ", "?Process@CTheCarGenerators@@SAXXZ", 0, &HookCarGeneratorsProcess,
                            &g_origCarGenerators, "CGame::Process -> CTheCarGenerators::Process");
#else
        mem::RedirectCallFn(0x53C06A, &HookCarGeneratorsProcess, &g_origCarGenerators);  // CTheCarGenerators::Process
#endif
        mem::HookFnShift<&HookCarGenBlockage>(0x6F32E0, &g_origCarGenBlockage, "CCarGenerator::CheckForBlockage");
        mem::HookFn(0x611FC0, &HookManagePed, &g_origManagePed, "CPopulation::ManagePed");
        mem::HookFn(0x424F80, &HookPossiblyRemoveVehicle, &g_origPossiblyRemove, "CCarCtrl::PossiblyRemoveVehicle");
    }
    void OnPreProcess() override { UpdateSuppression(); }
    void OnSessionEnd() override { g_suppress = g_guest = g_covered = false; }
};

Population g_pop;
struct Reg {
    Reg() { core::RegisterModule(&g_pop); }
} g_reg;
}  // namespace

bool PopulationSuppressed() { return g_suppress; }

}  // namespace coop
