// Entrances (shops, barbers, houses) open and close as in the host's game. Its missions open some for their time
// (the prologue closes the barbers, "Ryder" opens one for the haircut): the partner's game does not run those
// missions and kept them shut. Each entrance keeps its state in its flags (they are what a save stores), and the host
// sends them when they change, except the bits about where this game's player went in. An entrance is found by its
// name and place: with other mods (more interiors) or entrances a script made later its slot here can differ.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "entities/mission/Mission.h"
#include "entities/session/Flow.h"
#include "entities/session/Overlay.h"
#include "common/lib/util/Util.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
using namespace game;

constexpr uintptr_t kEnexPool = 0x96A7D8;  // CEntryExitManager::mp_poolEntryExits, CEntryExit 0x3C bytes
// ENTERED_WITHOUT_EXIT, USED_REWARD_ENTRANCE: this player's history. DELETE_ENEX too: this game's streaming sets it as the
// door's building goes while its player is inside (CEntity::RemoveEffects), and the door is deleted as that player comes
// out. The host's, here, deleted the partner's door of the burglary house the host was in: its marker went (28.10).
constexpr uint16_t kOwnBits = 0x8000 | 0x2000 | 0x10;

CPoolHeader* Pool() { return Ref<CPoolHeader*>(kEnexPool); }
uintptr_t Entry(CPoolHeader* pool, int i) { return (uintptr_t)pool->objects + (uintptr_t)i * GAME_CLASS_SIZE("CEntryExit", 0x3C); }  // +0 m_szName[8]
uint16_t* Flags(CPoolHeader* pool, int i) { return &Ref<uint16_t>(Entry(pool, i) + GAME_FIELD_OFFSET("CEntryExit", "flags", 0x30)); }
void Center(uintptr_t e, float& x, float& y) {  // of CEntryExit::m_recEntrance
    const float* r = &Ref<float>(e + GAME_FIELD_OFFSET("CEntryExit", "rect", 0x08));
    x = (r[0] + r[2]) * 0.5f;
    y = (r[1] + r[3]) * 0.5f;
}

std::vector<int32_t> g_sent;  // host: what the partner has, -1 for a free slot
uint64_t g_scanMs = 0;
std::map<int, uint16_t> g_hostFlags;  // partner beside a phone host: its flags by our entrance, again after a load of ours
uint32_t g_restarts = 0;

// The host's mission can shut an interior behind its own CJ ("Cleaning the Hood" switches LACRAK off once CJ and Ryder
// are out of the crack den): a partner still inside was locked in, and a reload of the host's world put it back there
// (the save keeps the den shut). The ways out of the interior our player stands in stay open here.
void KeepWayOut(CPoolHeader* pool) {
    int8_t area = FindPlayerPed(0)->AreaCode();
    if (area == 0) return;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0 || Ref<int8_t>(Entry(pool, i) + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) != area || (*Flags(pool, i) & 0x4000)) continue;  // m_nArea
        if (overlay::Active()) overlay::Keep(Flags(pool, i), 2);
        *Flags(pool, i) |= 0x4000;  // ENABLE_ACCESS
    }
}

// A house with no way out, off any mission, in a game of one's own too (Verdant Meadows: 10.11, 17.11, #195). A save
// keeps every entrance's flags and link. Till 18.11 a partner's game put the host's flags of that house's door (shut until
// the house is bought) on its way out, the two having one name (the G_ENEX handler), and the co-op save made so kept it
// shut for good: a guess by the code, no such save was seen. The game's scripts shut no house their player stands in but in
// a mission (every SWITCH_ENTRY_EXIT of main.scm read), so with no way out open and linked by him the shut one is opened,
// and one that lost its link gets the door of its name back (CEntryExitManager::Update shows and takes only a linked one).
void OpenLockedHouse(CPoolHeader* pool) {
    static uint64_t since = 0;
    CPlayerPed* me = FindPlayerPed(0);
    int8_t area = me->AreaCode();
    if (area == 0 || core::IsOnMission() || GetPad(0)->DisablePlayerControls || Ref<uint8_t>(0xB5F851) ||  // ms_running
        Ref<int32_t>(0x96A7CC) != 0) {                                                                      // ms_exitEnterState
        since = 0;
        return;
    }
    if (!since) since = NowMs();
    if (NowMs() - since < 3000) return;
    since = NowMs();
    CVector p = me->GetPosition();
    auto link = [&](int i) -> uintptr_t& { return Ref<uintptr_t>(Entry(pool, i) + GAME_FIELD_OFFSET("CEntryExit", "pLink", 0x38)); };  // m_pLink
    std::vector<int> closed;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0 || Ref<int8_t>(Entry(pool, i) + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) != area) continue;  // m_nArea
        float x, y;
        Center(Entry(pool, i), x, y);
        if (std::fabs(x - p.x) > 60.0f || std::fabs(y - p.y) > 60.0f) continue;  // another house of this interior's number
        if ((*Flags(pool, i) & 0x4000) && link(i)) return;                       // a way out
        closed.push_back(i);
    }
    for (int i : closed) {
        int door = -1, doors = 0;
        for (int k = 0; k < pool->size; ++k)
            if (pool->byteMap[k] >= 0 && k != i && Ref<int8_t>(Entry(pool, k) + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) == 0 &&
                !_strnicmp((const char*)Entry(pool, i), (const char*)Entry(pool, k), 8))
                door = k, ++doors;
        bool relink = !link(i) && doors == 1 && *(const char*)Entry(pool, i);
        if (!link(i) && !relink) continue;
        LOGW("Interior %d has no way out: entrance %d (%.8s) %s%s, opened again", area, i, (const char*)Entry(pool, i),
             (*Flags(pool, i) & 0x4000) ? "open" : "shut", relink ? " and without its door" : "");
        *Flags(pool, i) |= 0x4000;  // ENABLE_ACCESS
        if (!relink) continue;
        link(i) = Entry(pool, door);
        if (!link(door)) link(door) = Entry(pool, i);
    }
}

// Our player has come into an interior: the entrances by it go to the log (a house with no way out, above).
void LogDoorsInside(CPoolHeader* pool) {
    static int8_t was = 0;
    CPlayerPed* me = FindPlayerPed(0);
    int8_t area = me->AreaCode();
    if (area == was || Ref<int32_t>(0x96A7CC) != 0) return;  // CEntryExitManager::ms_exitEnterState: still walking in
    was = area;
    if (area == 0) return;
    CVector p = me->GetPosition();
    for (int i = 0, n = 0; i < pool->size && n < 8; ++i) {
        float x, y;
        if (pool->byteMap[i] < 0) continue;
        uintptr_t e = Entry(pool, i);
        Center(e, x, y);
        if (std::fabs(x - p.x) > 30.0f || std::fabs(y - p.y) > 30.0f) continue;
        ++n;
        uintptr_t link = Ref<uintptr_t>(e + GAME_FIELD_OFFSET("CEntryExit", "pLink", 0x38));  // m_pLink
        LOGI("In interior %d, entrance %d (%.8s) at %.1f,%.1f,%.1f: flags %04X, area %d, hours %d-%d, link %d", area, i,
             (const char*)e, x, y, Ref<float>(e + GAME_FIELD_OFFSET("CEntryExit", "pz", 0x18)) - 1.0f, *Flags(pool, i), Ref<int8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)), Ref<uint8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "openTime", 0x34)),
             Ref<uint8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "shutTime", 0x35)), link ? (int)((link - (uintptr_t)pool->objects) / GAME_CLASS_SIZE("CEntryExit", 0x3C)) : -1);
    }
    LOGI("In interior %d at %.1f,%.1f,%.1f: all entrances off %d, controls off %04X, drawn area %d", area, p.x, p.y, p.z,
         Ref<int8_t>(0x96A7C8), GetPad(0)->DisablePlayerControls, Ref<int32_t>(0xB72914));  // ms_bDisabled, CGame::currArea
}

class Entrances : public Module {
public:
    const char* Name() const override { return "Entrances"; }

    void OnInstallHooks() override {
        Net().SetHandler(proto::G_ENEX, [](uint8_t from, Reader& r) {
            int n = r.U16();
            CPoolHeader* pool = Pool();
            if (from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() || !pool) return;
            for (int k = 0; k < n; ++k) {
                char name[8];
                r.Raw(name, 8);
                float x = r.F32(), y = r.F32();
                uint16_t flags = r.U16();
                if (!r.Ok()) return;
                // The nearest of that name: the house of Verdant Meadows has its way in and its way out under one name
                // (DESHOUS) 1.8 m apart on the map, its room lying under it, and the first one found took the flags
                // of both: the way out got the door's (shut until the house is bought), the door got none (18.11).
                int at = -1;
                float best = 2.0f;
                for (int i = 0; i < pool->size; ++i) {
                    float ex, ey;
                    if (pool->byteMap[i] < 0 || _strnicmp(name, (const char*)Entry(pool, i), 8)) continue;
                    Center(Entry(pool, i), ex, ey);
                    float d = std::max(std::fabs(ex - x), std::fabs(ey - y));
                    if (d <= best) best = d, at = i;
                }
                if (at < 0) continue;
                uint16_t* f = Flags(pool, at);
                // a gym's door, which the host's GYM thread shuts on any mission of its outdoors (a taxi fare): the
                // partner's own stays open but in the host's story mission (#34)
                if (!_strnicmp(name, "GYM", 3) && !(flags & 0x4000) && !HostMissionRecent(0)) flags |= *f & 0x4000;
                if (n < 10) LOGD("Entrance %d (%.8s): flags %04X -> %04X", at, name, *f, flags);
                // beside a phone host our world is our own save: ours stay in our saves, back at the session's end
                if (overlay::Active()) overlay::Keep(f, 2), g_hostFlags[at] = flags;
                *f = (uint16_t)((*f & kOwnBits) | (flags & ~kOwnBits));
            }
            LOGD("Entrances: %d from the host", n);
        });
    }
    void OnSessionEnd() override {
        g_sent.clear();
        g_hostFlags.clear();
    }
    void OnGameStarted() override { g_sent.clear(); }
    void OnPeerResync(uint8_t) override { g_sent.clear(); }  // the next scan sends them all

    void OnPostProcess() override {
        CPoolHeader* pool = Pool();
        if (!core::IsPlayerReady() || !pool) return;
        if (!Net().Online() || Net().IsHost()) OpenLockedHouse(pool);  // a partner's: KeepWayOut
        if (!Net().Online()) return;
        LogDoorsInside(pool);
        if (!Net().IsHost() && g_restarts != overlay::Restarts()) {  // a load of ours beside a phone host: its flags again
            g_restarts = overlay::Restarts();
            for (auto& [i, flags] : g_hostFlags)
                if (i < pool->size && pool->byteMap[i] >= 0) overlay::Keep(Flags(pool, i), 2), *Flags(pool, i) = (uint16_t)((*Flags(pool, i) & kOwnBits) | (flags & ~kOwnBits));
        }
        if (!Net().IsHost()) return KeepWayOut(pool);
        if (NowMs() - g_scanMs < 500) return;
        g_scanMs = NowMs();
        bool all = g_sent.size() != (size_t)pool->size;
        g_sent.resize(pool->size, -1);
        std::vector<std::pair<uint16_t, uint16_t>> changed;
        for (int i = 0; i < pool->size; ++i) {
            int32_t now = pool->byteMap[i] < 0 ? -1 : (*Flags(pool, i) & ~kOwnBits);
            if (!all && now == g_sent[i]) continue;
            g_sent[i] = now;
            if (now >= 0) changed.emplace_back((uint16_t)i, (uint16_t)now);
        }
        if (changed.empty() || Net().Peers().empty()) return;
        for (size_t at = 0; at < changed.size(); at += 200) {
            size_t n = std::min<size_t>(200, changed.size() - at);
            Writer w(proto::G_ENEX);
            w.U16((uint16_t)n);
            for (size_t k = at; k < at + n; ++k) {
                uintptr_t e = Entry(pool, changed[k].first);
                float x, y;
                Center(e, x, y);
                w.Raw((const void*)e, 8);
                w.F32(x);
                w.F32(y);
                w.U16(changed[k].second);
            }
            Net().Send(proto::CH_RELIABLE, w);
        }
        if (!all) LOGD("Entrances: %zu changed", changed.size());  // mostly entrances the map streams in and out
    }

    static Entrances& Instance() {
        static Entrances m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Entrances::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
