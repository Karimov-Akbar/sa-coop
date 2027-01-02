// Cheats that change the shared world (weather, game speed, traffic, pedestrians, themes, car behaviour) work in both
// games: the other game applies the same cheat (CCheat::ApplyCheat), a switch only when its own state differs. Cheats
// for the player alone (weapons, money, health, wanted level, vehicles, body, skills) stay in the game where they were
// typed, and so do a theme's clothes and katana. The host may turn the partners' cheat codes off.
// "Everyone fights" is also undone when it is switched off and in a save made with it (EndMayhem).
#include <cstring>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "entities/session/Flow.h"
#include "common/lib/util/Util.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr uintptr_t kCheatString = 0x969110;   // CCheat::m_CheatString[30], the newest key first
constexpr uintptr_t kCheatsActive = 0x969130;  // CCheat::m_aCheatsActive[92]
constexpr uintptr_t kHashKeys = 0x8A5CC8;      // CCheat::m_aCheatHashKeys[92]
constexpr int kCheats = 92;

bool WorldCheat(int id) {
    switch (id) {
    case 6: case 7: case 8: case 9: case 10:  // weather
    case 11: case 12: case 13:                // faster clock, faster and slower gameplay
    case 14: case 15: case 16:                // mayhem, bounty, everyone armed
    case 26: case 27: case 28:                // blow up all cars, invisible cars, perfect handling
    case 30: case 31: case 32: case 33: case 34: case 35:  // green lights, aggressive drivers, pink/black traffic, water
    case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49:  // themes, gangs
    case 53: case 54: case 55: case 56: case 57: case 58:  // nitro, floating cars, midnight, orange sky, storms
    case 69: case 70: case 74: case 75:       // riot, funhouse, reduced and country traffic
        return true;
    }
    return false;
}
bool OneShot(int id) { return (id >= 6 && id <= 10) || id == 12 || id == 13 || id == 26 || id == 57 || id == 58; }
bool Active(int id) { return Ref<uint8_t>(game::ResolveKey(kCheatsActive) + id) != 0; }
#ifdef _WIN64
// CCheat::ApplyCheat is inlined into the typed-cheat path in sa_modern; run the same function table/toggle.
void ApplyCheatCompat(int id) {
    static const uintptr_t active = game::binding::Symbol("CCheat::m_aCheatsActive");
    static const uintptr_t funcs = game::binding::Symbol("CCheat::m_aCheatFunctions");
    if (!active || !funcs || id < 0 || id >= kCheats) return;
    void* fn = Ref<void*>(funcs + (uintptr_t)id * sizeof(void*));
    if (fn) reinterpret_cast<void(__cdecl*)()>(fn)();
    else Ref<uint8_t>(active + (uintptr_t)id) ^= 1;
}
#endif

// CKeyGen::GetKey(const char*, int): the sa_modern build only emits the one-argument overload; the legacy key
// 0x53CED0 is the length-bounded one (legacy disassembly reads length at [esp+0xC]). Same reflected CRC-32, no
// final complement, so typed-cheat matching over every suffix of the 29-byte string stays identical.
uint32_t KeyGen(const char* data, int len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < len; ++i) {
        uint32_t b = (crc ^ (uint8_t)data[i]) & 0xFFu;
        for (int k = 0; k < 8; ++k) b = (b & 1u) ? (b >> 1) ^ 0xEDB88320u : b >> 1;
        crc = (crc >> 8) ^ b;
    }
    return crc;
}

// the cheat the game just matched: its own search over the typed string (CCheat::AddToCheatString), the newest keys
// first and the longest run first
int Matched(const char* s) {
    for (int len = (int)strnlen(s, 29); len >= 6; --len) {
        uint32_t hash = KeyGen(s, len);
        for (int j = 0; j < kCheats; ++j)
            if (Ref<uint32_t>(game::ResolveKey(kHashKeys) + (uintptr_t)j * 4) == hash) return j;
    }
    return -1;
}

// CCheat::AddToCheatString counts a matched cheat (CStats::IncrementStat(STAT_TIMES_CHEATED)) right before applying
// it, with the typed string still whole. The function's own first bytes stay as they are: GInput reads the
// cutscene flag's address out of them and crashed on a hook there.
using IncrementStatFn = void(__cdecl*)(uint16_t, float);
IncrementStatFn g_origIncrementStat = nullptr;
void __cdecl HookCheatCounted(uint16_t stat, float value) {
    g_origIncrementStat(stat, value);
    if (!flow::InSharedWorld()) return;
    int id = Matched((const char*)game::ResolveKey(kCheatString));
    if (id < 0 || !WorldCheat(id)) return;
    Writer w(proto::G_CHEAT);
    w.U8((uint8_t)id);
    w.U8(!Active(id));  // applied right after this: a switch flips
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Cheat %d typed: sent", id);
}

// "Everyone fights" (CCheat::MayhemCheat, 0x439B20) writes hate for the ped types 0-19 to the types 4-22 and for 4-22 to
// everybody alive; switched off, it only drops its flag. The types' table goes into the save (CPedType::Save, 0x5D3CD0),
// so people fought in that game forever, and a mission whose scene needs them alive never went on (22.12).
constexpr int kMayhem = 14;
constexpr uintptr_t kPedTypes = 0xC0BBE8;  // CPedType::ms_apPedTypes
struct Relations {                         // CAcquaintance: a bit is a ped type
    uint32_t word[5];                      // respect, like, ignore, dislike, hate
    constexpr uint32_t Hate() const { return word[4]; }
    // Hate for every type from civilians to firemen: nobody has it in ped.dat or from a script. A type that hated one of
    // them before is passed over whole by the cheat (CAcquaintance::SetAsAcquaintance, 0x608DA0): the police, the gangs. The
    // players' bits do not count, a script moves them (SET_RELATIONSHIP for civilians in one of the missions).
    constexpr bool Raging() const { return (Hate() & 0xFFFF0) == 0xFFFF0; }
    // The bits of the mask that are still hate, back where `from` has them: the others were moved by a script since
    constexpr void Calm(const Relations& from, uint32_t mask) {
        mask &= Hate();
        for (int i = 0; i < 5; ++i) word[i] = (word[i] & ~mask) | (from.word[i] & mask);
    }
    constexpr bool operator==(const Relations&) const = default;
};
static_assert([] {
    constexpr Relations civil{{0x30, 0, 0, 0, 0}};
    Relations saved{{0, 0, 0, 0, 0x010FFFFF}}, liked{{0, 1, 0, 0, 0xFFFFE}}, gang{{0x80, 0, 0, 0, 0x1FF00}};
    if (!saved.Raging() || !liked.Raging() || gang.Raging()) return false;
    saved.Calm(civil, 0xFFFFF), liked.Calm(civil, 0xFFFFF);
    return saved == Relations{{0x30, 0, 0, 0, 0x01000000}} && liked == Relations{{0x30, 1, 0, 0, 0}};
}());

// The table as ped.dat has it, taken before a save is read over it. ped.dat may be another mod's.
Relations g_pedDat[32];
bool g_pedDatRead = false, g_mayhem = false;  // g_mayhem: the cheat was on
void(__cdecl* g_origLoadPedData)() = nullptr;
void __cdecl HookLoadPedData() {
    g_origLoadPedData();
    memcpy(g_pedDat, Ref<void*>(kPedTypes), sizeof g_pedDat);
    g_pedDatRead = true;
}

// Only after a world load and when the cheat goes off, not every frame: a mod may set people on each other on purpose
void EndMayhem() {
    auto* types = Ref<Relations*>(kPedTypes);
    if (!types || !g_pedDatRead) return;
    int rows = 0, people = 0;
    for (int t = PED_TYPE_CIVMALE; t <= PED_TYPE_PROSTITUTE; ++t)
        if (types[t].Raging()) types[t].Calm(g_pedDat[t], 0xFFFFF), ++rows;
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        auto& own = Field<Relations>(ped, GAME_FIELD_OFFSET("CPed", "m_acquaintances", 0x4E0));  // CPed::m_acquaintances
        if (ped->IsPlayer() || (uint32_t)ped->PedType() >= 32 || !own.Raging()) continue;
        // made with the cheat on: its type's row, the hate for all four player types in it. Alive before it: the types 4-22
        // alone, and hate for the player is the mission's own.
        own.Calm(types[ped->PedType()], (own.Hate() & 0xE) == 0xE ? 0x7FFFFF : 0x7FFFF0), ++people;
    }
    if (rows || people) LOGI("Everyone fights: off, %d ped types and %d people calmed down", rows, people);
}

class Cheats : public Module {
public:
    const char* Name() const override { return "Cheats"; }

    // The host turned cheat codes off (#118), since 0.3.6 its own too (#185): the keys typed here are forgotten every
    // frame before CPad::DoCheats (CGame::Process) adds the new ones, and CCheat::AddToCheatString looks for a code only
    // in 6 keys or more. The host's world cheats are still taken (G_CHEAT): a 0.3.5 or phone host bans only partners.
    void OnPreProcess() override {
        if (Net().Online() && !Net().PartnerCheats()) memset((void*)game::ResolveKey(kCheatString), 0, 30);
        if (Active(kMayhem)) g_mayhem = true;
        else if (g_mayhem) g_mayhem = false, EndMayhem();
    }

    void OnGameStarted() override {
        if (!Active(kMayhem)) g_mayhem = false, EndMayhem();
    }

    void OnInstallHooks() override {
#ifdef _WIN64
        // CCheat::AddToCheatString is not in the x64 symbols; hook CStats::IncrementStat instead and filter on the
        // typed cheat string inside HookCheatCounted. CPedType::Initialise tail-jumps to LoadPedData, so hook that.
        if (uintptr_t fn = game::binding::Symbol("?IncrementStat@CStats@@SAXGM@Z"))
            mem::Hook(fn, (void*)&HookCheatCounted, (void**)&g_origIncrementStat, "CStats::IncrementStat (cheat count)");
        else LOGW("CStats::IncrementStat is missing from this build");
        if (uintptr_t fn = game::binding::Symbol("?LoadPedData@CPedType@@SAXXZ"))
            mem::Hook(fn, (void*)&HookLoadPedData, (void**)&g_origLoadPedData, "CPedType::LoadPedData");
        else LOGW("CPedType::LoadPedData is missing from this build");
#else
        mem::RedirectCallFn(0x438565, &HookCheatCounted, &g_origIncrementStat);  // in CCheat::AddToCheatString
        mem::RedirectCallFn(0x608EC8, &HookLoadPedData, &g_origLoadPedData);     // in CPedType::Initialise
#endif
        Net().SetHandler(proto::G_CHEAT, [](uint8_t from, Reader& r) {
            int id = r.U8();
            bool on = r.U8() != 0;
            if (!r.Ok() || !WorldCheat(id) || !core::IsPlayerReady() || !flow::InSharedWorld()) return;
            // a partner whose game types cheats all the same (the ban is its own game's to keep): not here
            if (from != Net().HostId() && !Net().PartnerCheats()) return;
            CPlayerPed* me = FindPlayerPed(0);
            CPedClothesDesc look = *me->ClothesDesc();
            int melee = me->Weapons()[1].type, current = me->ActiveWeapon().type;  // the hand weapon's slot
#ifdef _WIN64
            if (OneShot(id) || Active(id) != on) ApplyCheatCompat(id);  // CCheat::ApplyCheat
#else
            if (OneShot(id) || Active(id) != on) Call<0x438370>(id);  // CCheat::ApplyCheat
#endif
            if (id == kMayhem && on) g_mayhem = true;                 // off again may come in the same frame
            // A theme dresses whoever applies it (the beach party, the gimp suit, the funhouse, country) and the ninja one
            // arms him with a katana: the theme is the world's, the look and the katana the typing player's (issue #43)
            if (memcmp(me->ClothesDesc(), &look, sizeof look) != 0) {
                *me->ClothesDesc() = look;
                if (me->PedState() != 50) Call<0x5A82C0>(me, false);  // not PEDSTATE_DRIVING: CClothes::RebuildPlayer
                LOGD("Cheat %d: our clothes kept", id);
            }
            if (int h = GetPedRef(me); me->Weapons()[1].type == 8 && melee != 8) {  // WEAPON_KATANA
                Cmd(0x0555).I(h).I(8).Run();                         // REMOVE_WEAPON_FROM_CHAR
                if (melee) Cmd(0x01B2).I(h).I(melee).I(1).Run();     // GIVE_WEAPON_TO_CHAR: its own back
                Cmd(0x01B9).I(h).I(current).Run();                   // SET_CURRENT_CHAR_WEAPON
                LOGD("Cheat %d: its katana taken back (%d in hand)", id, current);
            }
            ui::TheChat().AddSystem(
                Format(TR("Чит-код игрока %s сработал и у вас.", "%s's cheat works for you too."), Net().PeerName(from).c_str()));
            LOGI("Cheat %d from player %d applied", id, from);
        });
    }

    static Cheats& Instance() {
        static Cheats m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Cheats::Instance()); }
} g_reg;
}  // namespace

#ifdef COOP_TESTBOT
int TestCheatMatch(const char* s) { return Matched(s); }
#endif

}  // namespace coop
