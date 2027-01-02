// Separate progression and looks.
//  * the host progresses in its own save; the partner keeps a profile on the server (money, every stat:
//    fat, muscle, stamina, lung capacity, weapon/driving skills..., clothes with haircut and tattoos, what it
//    bought (the wardrobe's list), weapons, fighting style, max health/armour and the rewards of side missions: no tiring, fast reload,
//    fireproof, free jail and hospital). It is applied over the host's world after each world load and saved back
//    when it changes, and at once when the host saves its game. A partner without a profile starts from what the
//    world gave him. Each game of the host has the profiles of its own: a new game starts them over, a save of an
//    older game brings that game's back;
//  * both players broadcast their look (clothes description incl. fat/muscle) and their stats block: the
//    other game rebuilds the remote ped's clothes and uses those stats while processing it;
//  * each player has a look of its own: a partner brings the CJ of its own game into the host's world (the game it
//    played before joining, else its newest save) instead of keeping the host's CJ the world came with.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <tuple>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/session/Flow.h"
#include "entities/skin/OwnSkins.h"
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

constexpr uint32_t kProfileMagic = 0x46504353;  // "SCPF"
constexpr uint16_t kProfileVersion = 6;  // 2: the rewards of side missions (CPlayerInfo +0x14C..+0x152); 3: whose look;
                                         // 4: the gym's moves (CPed::m_nAllowedAttackMoves); 5: side activities (SideProgress);
                                         // 6: what was bought (CShopping::ms_bHasBought)
constexpr size_t kStatsSize = 0x4C8;
// stats the world owns, not the player (CStats::StatTypesInt, id - 120): the profile keeps the values of the world it was
// saved in, and laid over a newer one it took the city back (STAT_CITY_UNLOCKED: wanted stars over the bridges, the
// hospitals, the radio) and the story's accomplished missions, gang strength and territory
// The collectibles' counts too (snapshots 231, horseshoes 241, oysters 243; the tags are counted on the map itself): what
// is left to pick up is the world's, and a partner's own count ran apart from it for good once the host's world rolled
// back to its last save (50 of 50 against 20 of 50, #4)
constexpr int kWorldStats[][2] = {{146, 148}, {180, 181}, {213, 213}, {231, 231}, {241, 241}, {243, 243},
                                  {302, 342}};  // missions tried, passed, in game; no more hurricanes, city; cars exported;
                                                // collectibles; story
// and the story's progress (CStats::StatTypesFloat at +0x380: STAT_PROGRESS_MADE, STAT_TOTAL_PROGRESS): the menu's per cent
// stood where the partner's profile began (3.21% for a whole story played together, issue #59)
constexpr size_t kFloatStats = 0x380;
constexpr int kWorldFloatStats = 2;
constexpr size_t kClothesSize = sizeof(CPedClothesDesc);

void RebuildPlayer(CPlayerPed* ped, bool keepDescFatMuscle) { Call<0x5A82C0>(ped, keepDescFatMuscle); }  // CClothes::RebuildPlayer

// The partner's look in the host's world is its own, or one it was given (the host's CJ the world came with, on a
// first visit with no CJ of its own to bring, or in a profile older than version 3): that one gives way to its own CJ
// once there is one, unless the partner changed its clothes meanwhile.
bool g_lookOwn = false;
uint32_t g_givenKeys[28] = {};   // the clothes (model and texture keys) of a given look
std::vector<uint8_t> g_ownLook;  // the CJ of the last game of its own this player played (not a host's world)
// and kept on disk: joined right after the game's start, the CJ was taken from the newest save, often the host's world
// the player had saved as a partner, and the host's clothes became the partner's own
// in the player's own user files (next to the saves): copies of the game on one PC, each with its user_dir, keep their own
std::wstring OwnLookPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_own_look.bin";
}
bool g_foreignGame = false;      // the game was started as a partner: a host's world, kept after leaving it too

// The game the host plays: the server keeps the partners' profiles per game. A new game moved the old profiles aside,
// and the partner who came back to an older save with the host found nothing of it (01.11). The game of each save
// slot is in coop_games.ini next to the saves, a new game takes a new id.
uint32_t g_gameId = 0;      // 0: a save never saved with the mod (made before 0.3.3), the profiles kept before
bool g_newGame = false;     // this game's prologue was seen
uint64_t g_gameStartMs = 0;
uint32_t g_gameSent = 0;
bool g_gameSentOk = false;  // g_gameSent went to this session's server

int SlotOfSave(const char* path) {  // "...\GTASAsf3.b" -> 3, else 0
    std::string s(path, strnlen(path, 260));
    size_t at = s.rfind("GTASAsf");
    if (at == std::string::npos || s.size() != at + 10 || s.compare(at + 8, 2, ".b") != 0) return 0;
    int slot = s[at + 7] - '0';
    return slot >= 1 && slot <= 8 ? slot : 0;
}
std::wstring GamesPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_games.ini";
}
uint32_t GameOfSlot(int slot) {
    wchar_t v[16] = L"";
    std::wstring path = GamesPath();
    if (slot && !path.empty())
        GetPrivateProfileStringW(L"games", (L"slot" + std::to_wstring(slot)).c_str(), L"", v, 16, path.c_str());
    return wcstoul(v, nullptr, 16);
}
void NoteSavedGame() {
    int slot = SlotOfSave((const char*)game::ResolveKey(0xC16DB8));  // CGenericGameStorage::ms_SaveFileNameJustSaved
    std::wstring path = GamesPath();
    if (!slot || path.empty()) return;
    wchar_t v[16];
    swprintf(v, 16, L"%08X", g_gameId);
    WritePrivateProfileStringW(L"games", (L"slot" + std::to_wstring(slot)).c_str(), v, path.c_str());
}

bool LookIsOwn() { return g_lookOwn || memcmp(FindPlayerPed(0)->ClothesDesc(), g_givenKeys, sizeof g_givenKeys) != 0; }

// CJ's clothes in a save of this game: block 2 holds the player peds (pool ref, model, ped type, the CPed part with its
// size, then the CPlayerPedDataSaveStructure with its size: 0x84 bytes, the clothes at +8)
bool LookFromSave(const std::wstring& path, std::vector<uint8_t>& look) {
    std::vector<uint8_t> b;
    if (!ReadFileBytes(path, b)) return false;
    auto next = [&](size_t from) {
        for (size_t i = from; i + 5 <= b.size(); ++i)
            if (!memcmp(&b[i], "BLOCK", 5)) return i;
        return b.size();
    };
    size_t p = next(next(next(0) + 5) + 5) + 5;
    auto u32 = [&](size_t at) { return at + 4 <= b.size() ? *(const uint32_t*)&b[at] : 0xFFFFFFFFu; };
    uint32_t peds = u32(p);
    p += 4;
    for (uint32_t i = 0; i < peds && i < 8; ++i) {
        uint32_t type = u32(p + 8), size = u32(p + 12);
        if (size > 0x1000) return false;
        p += 16 + size;
        uint32_t dataSize = u32(p);
        p += 4;
        if (type == PED_TYPE_PLAYER1 && dataSize == 0x84 && p + 8 + kClothesSize <= b.size()) {
            look.assign(&b[p + 8], &b[p + 8] + kClothesSize);
            return true;
        }
        if (dataSize > 0x1000) return false;
        p += dataSize;
    }
    return false;
}

std::wstring NewestSave() {
    std::wstring newest;
    FILETIME newestTime{};
    for (int slot = 1; slot <= 8; ++slot) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        std::wstring path = core::SlotPath(slot);
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) &&
            (newest.empty() || CompareFileTime(&a.ftLastWriteTime, &newestTime) > 0))
            newest = path, newestTime = a.ftLastWriteTime;
    }
    return newest;
}

// Puts the player's own CJ on: with its body on a first visit (later the body is that of the profile's stats)
bool WearOwnLook(bool body) {
    std::vector<uint8_t> look = g_ownLook;
    std::wstring newest;
    if (look.empty() && (!ReadFileBytes(OwnLookPath(), look) || look.size() != kClothesSize)) look.clear();
    if (look.empty()) {
        newest = NewestSave();
        if (newest.empty() || !LookFromSave(newest, look)) return false;
    }
    const auto* desc = (const CPedClothesDesc*)look.data();
    CPlayerPed* me = FindPlayerPed(0);
    if (!memcmp(look.data(), me->ClothesDesc(), sizeof g_givenKeys)) {  // the host's world's own CJ: nothing of ours
        LOGI("The look found (%s) is the world's CJ: not taken as ours", newest.empty() ? "kept" : WideToUtf8(newest).c_str());
        return false;
    }
    if (body) game::StatsFloat()[21] = desc->fatStat, game::StatsFloat()[23] = desc->muscleStat;  // CStats: fat, muscle
    memcpy(me->ClothesDesc(), look.data(), kClothesSize);
    RebuildPlayer(me, false);  // fat and muscle from the stats
    LOGI("Own look put on (%s): torso %08X, head %08X", newest.empty() ? "the game played before" : WideToUtf8(newest).c_str(),
         desc->textureKeys[0], desc->textureKeys[1]);
    return true;
}

// What was bought is the list the wardrobe goes by (wardrobe.scm: HAS_PLAYER_BOUGHT_ITEM over each shop's stock; clothes.scm
// marks what is owned). It is in the save, so each load of the host's world put the host's list here: the partner's
// wardrobe held the host's clothes and none of its own (04.11). The profile keeps it by key: shopping.dat is each game's.
constexpr uintptr_t kShopBought = 0xA972A0;  // CShopping::ms_bHasBought: a byte per item
constexpr uintptr_t kShopKeys = 0xA97D90;    // CShopping::ms_keys
constexpr uintptr_t kShopItems = 0xA9A310;   // CShopping::ms_numBuyableItems
constexpr uint32_t kShopMax = 560;           // the size of both (GetItemIndex, 0x49AB10)
uint32_t ShopItems() { return std::min(Ref<uint32_t>(kShopItems), kShopMax); }
uint32_t ShopKey(uint32_t i) { return Ref<uint32_t>(game::ResolveKey(kShopKeys) + (uintptr_t)i * 4); }
uint8_t& Bought(uint32_t i) { return Ref<uint8_t>(game::ResolveKey(kShopBought) + i); }

std::vector<uint32_t> BoughtKeys() {
    std::vector<uint32_t> keys;
    for (uint32_t i = 0; i < ShopItems(); ++i)
        if (Bought(i)) keys.push_back(ShopKey(i));
    return keys;
}
void SetBought(const std::vector<uint32_t>& keys) {
    for (uint32_t i = 0; i < ShopItems(); ++i) Bought(i) = std::find(keys.begin(), keys.end(), ShopKey(i)) != keys.end();
}

// The list of the last game of its own, kept on disk as its look is
std::vector<uint32_t> g_ownBought;
std::wstring OwnBoughtPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_own_bought.bin";
}

// A save's list (block 22, CShopping::Save): price modifiers, the items' count, a byte per item, the next block's tag. Known
// by that layout, the tags being no sure count: another count of items is another shopping.dat, and its bytes mean nothing here.
void BoughtFromSave(const std::wstring& path, std::vector<uint32_t>& keys) {
    std::vector<uint8_t> b;
    uint32_t items = ShopItems();
    if (!ReadFileBytes(path, b)) return;
    for (size_t i = 0; i + 13 <= b.size(); ++i) {
        if (memcmp(&b[i], "BLOCK", 5)) continue;
        uint32_t mods = *(const uint32_t*)&b[i + 5];
        size_t at = i + 9 + (size_t)mods * 8;
        if (mods > 20 || at + 4 + items + 5 > b.size() || *(const uint32_t*)&b[at] != items ||
            memcmp(&b[at + 4 + items], "BLOCK", 5))
            continue;
        for (uint32_t k = 0; k < items; ++k)
            if (b[at + 4 + k]) keys.push_back(ShopKey(k));
        return;
    }
}

// A first visit, or a profile older than the list: what it bought in its own game comes along with its CJ. With no game of
// its own to go by the world's list stays, the clothes it came with. What it wears is its own in any case: the wardrobe
// would not take it back to them, and nothing else knows what it bought in the host's world before the profile kept it.
void BringOwnBought() {
    std::vector<uint32_t> keys = g_ownBought;
    std::vector<uint8_t> file;
    if (keys.empty() && ReadFileBytes(OwnBoughtPath(), file) && !file.empty() && file.size() % 4 == 0) {
        keys.resize(file.size() / 4);
        memcpy(keys.data(), file.data(), file.size());
    }
    if (keys.empty()) BoughtFromSave(NewestSave(), keys);
    if (!keys.empty()) SetBought(keys);
    const uint32_t* worn = FindPlayerPed(0)->ClothesDesc()->textureKeys;
    for (uint32_t i = 0; i < ShopItems(); ++i)
        if (std::find(worn, worn + 18, ShopKey(i)) != worn + 18) Bought(i) = 1;
    LOGI("Bought items: %zu from its own game, %zu with what it wears", keys.size(), BoughtKeys().size());
}

// The side activities keep their progress in main.scm globals of the world (schools, jobs, the gym, burglary),
// and the host's world brought its own at every load: the partner's lessons, levels and medals started over, and the
// unique stunt jumps paid again. The profile keeps them and puts them back, with what is engine state: the jumps, the
// reward cars' generators and the assets' revenue pickups. Story globals, handles, the "running" flags and the
// girlfriends stay the world's: their agent script redoes a date the world has not seen, moving the dating stats.
struct GlobalRange {
    uint16_t first, last;
};
constexpr GlobalRange kSideGlobals[] = {
    {53, 53}, {86, 86}, {91, 92}, {94, 94}, {96, 98}, {100, 103}, {105, 105}, {107, 107}, {5187, 5187}, {7417, 7419},  // driving
    {1962, 1967}, {1969, 1987}, {2162, 2162}, {2164, 2191}, {2201, 2201},  // boat and bike schools
    {8159, 8159}, {8171, 8171}, {8174, 8180},                            // trucking, quarry
    {1487, 1493}, {180, 180}, {163, 163}, {8239, 8240}, {1900, 1900}, {1991, 1994},  // jobs done, taxi, freight, valet, ...
    {8153, 8158}, {5347, 5349},                                          // gym: trainers beaten, styles, today's workout
    {1790, 1791},                                                        // burglary
};
// the flight school's, only in a world whose story has passed "Learning to Fly" ($87): before that the school is the story's
constexpr GlobalRange kFlightGlobals[] = {{1942, 1952}, {1954, 1955}, {1959, 1961}};
// globals holding the reward cars' generators (an index into CTheCarGenerators::CarGeneratorArray, the same in both games)
constexpr uint16_t kRewardGenerators[] = {5178, 5183, 5184, 5185, 5186, 1988, 1989, 1990, 2192, 2193, 2194, 2759, 2760};
constexpr uint16_t kFlightGenerators[] = {1956, 1957, 1958, 5214};
struct Asset {
    uint16_t done;  // the global set when the job is done
    float x, y, z;  // where its revenue pickup is (the job's own CREATE_PROTECTION_PICKUP)
};
constexpr Asset kAssets[] = {{1492, -82.269f, -1135.526f, 0.585f},   {1493, 818.258f, 853.887f, 10.806f},
                             {1900, -1757.668f, 961.782f, 24.383f},  {1992, 1345.859f, -1757.432f, 13.008f},
                             {1994, -2593.882f, 59.247f, 3.836f},    {1993, 1887.997f, 2073.008f, 10.555f}};
constexpr uintptr_t kCarGenerators = 0xC27AD0;  // CTheCarGenerators::CarGeneratorArray: 500 x 0x20
constexpr uintptr_t kStuntJumps = 0xA9A888;     // CStuntJumpManager::mp_poolStuntJumps: 256 x 0x44, +0x40 done, +0x41 found

int32_t& Global(uint16_t n) { return Ref<int32_t>(addr::ScriptSpace + (uintptr_t)n * 4); }
template <size_t N>
bool Listed(const GlobalRange (&ranges)[N], uint16_t n) {
    for (const GlobalRange& r : ranges)
        if (n >= r.first && n <= r.last) return true;
    return false;
}
template <size_t N>
bool Listed(const uint16_t (&list)[N], uint16_t n) {
    return std::find(std::begin(list), std::end(list), n) != std::end(list);
}
uint8_t* Generator(uint16_t global) {
    int32_t i = Global(global);
    return i >= 0 && i < 500 ? (uint8_t*)(game::ResolveKey(kCarGenerators) + (uintptr_t)i * GAME_CLASS_SIZE("CCarGenerator", 0x20)) : nullptr;
}
// CPool<CStuntJump>: objects, byte map (bit 7: free), size
uint8_t* StuntJump(int i) {
    auto* pool = Ref<uint8_t*>(kStuntJumps);
    if (!pool || i >= std::min(Ref<int32_t>((uintptr_t)pool + GAME_FIELD_OFFSET("CPool<CStuntJump,CStuntJump>", "m_nSize", 0x08)), 256) || (Ref<uint8_t*>((uintptr_t)pool + GAME_FIELD_OFFSET("CPool<CStuntJump,CStuntJump>", "m_aFlags", 0x04))[i] & 0x80)) return nullptr;
    return Ref<uint8_t*>((uintptr_t)pool + GAME_FIELD_OFFSET("CPool<CStuntJump,CStuntJump>", "m_aStorage", 0x00)) + (size_t)i * GAME_CLASS_SIZE("CStuntJump", 0x44);
}
// A jump is known by its place (start and end boxes, camera): its slot changes when the world is loaded again in the
// same game (the pool's new entries go on from the last slot it gave out)
uint32_t JumpKey(const uint8_t* j) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 0x3C; ++i) h = (h ^ j[i]) * 16777619u;
    return h;
}

// A job's asset pays through a revenue pickup kept in the save: the host's world has the host's only. Made as the job's
// script makes it, where it is missing.
int AssetPickups() {
    int made = 0;
    for (const Asset& a : kAssets) {
        if (!Global(a.done)) continue;
        bool there = false;
        for (int i = 0; i < 620 && !there; ++i) {
            uintptr_t pu = game::ResolveKey(0x9788C0) + (uintptr_t)i * GAME_CLASS_SIZE("CPickup", 0x20);  // CPickups::aPickUps
            CVector at{Ref<int16_t>(pu + GAME_FIELD_OFFSET("CPickup", "CoorsX", 0x10)) / 8.0f, Ref<int16_t>(pu + GAME_FIELD_OFFSET("CPickup", "CoorsY", 0x12)) / 8.0f, Ref<int16_t>(pu + GAME_FIELD_OFFSET("CPickup", "CoorsZ", 0x14)) / 8.0f};
            there = Ref<uint8_t>(pu + GAME_FIELD_OFFSET("CPickup", "Type", 0x1C)) == 16 && (at - CVector{a.x, a.y, a.z}).Length() < 3.0f;  // PICKUP_ASSET_REVENUE
        }
        if (there) continue;
        int h = -1;
        Cmd(0x04A6).F(a.x).F(a.y).F(a.z).I(2000).I(2000).Out(&h).Run();  // CREATE_PROTECTION_PICKUP
        ++made;
    }
    return made;
}

// ---------------------------------------------------------------- side jobs and challenges done for both
// A job or a challenge one player finishes counts for the other too: its "done" global, its first-completion reward (as
// the job's script gives it: max health, armour, fireproof, taxis with nitro...) and, in the host's world, its progress
// and odd job. The world's own (the challenges) were the host's only: a partner's run was gone at its next reload.
enum : uint8_t {
    RW_NONE, RW_PARAMEDIC, RW_VIGILANTE, RW_FIREFIGHTER, RW_BURGLARY, RW_TAXI, RW_PIMP, RW_ASSET, RW_STAMINA, RW_BLOOD_BOWL
};
struct DoneFlag {
    uint16_t global;
    uint8_t reward;
    bool progress, oddJob;  // PLAYER_MADE_PROGRESS 1, REGISTER_ODDJOB_MISSION_PASSED: the host's world
    bool world;             // the world's flag (not kept in the partner's profile)
};
constexpr DoneFlag kDoneFlags[] = {
    {1487, RW_PARAMEDIC, true, true, false},   {1488, RW_VIGILANTE, true, true, false},  {1489, RW_FIREFIGHTER, true, true, false},
    {1490, RW_BURGLARY, false, false, false},  {1491, RW_TAXI, true, true, false},       {1492, RW_ASSET, true, true, false},
    {1493, RW_ASSET, true, true, false},       {1991, RW_PIMP, true, true, false},       {1992, RW_ASSET, true, true, false},
    {1993, RW_ASSET, true, true, false},       {1994, RW_ASSET, true, true, false},      {8240, RW_NONE, false, true, false},
    {8239, RW_NONE, true, true, false},        {1900, RW_ASSET, false, false, false},  // freight 1 and 2, valet
    {90, RW_NONE, true, true, true},           {1941, RW_BLOOD_BOWL, true, true, true},  {1806, RW_STAMINA, false, true, true},
    {2795, RW_NONE, true, false, true},        {2796, RW_NONE, true, false, true},       {1801, RW_NONE, true, true, true},
};  // the last six: Kickstart, Blood Bowl, the triathlons, the BMX and NRG-500 challenges, the Chiliad Challenge
std::map<uint16_t, int32_t> g_doneSeen;  // the flags as this game last saw them (a change of ours goes out)
// The missions passed of trucking ($32636, global 8159) and of the quarry ($32684, 8171): the next one goes by it and the
// reward comes at all of them (8, 7). Each game counted its own, and two players doing half each never got it. The
// passes of either count for both (the players' choice, 02.11): what ours added goes out in G_SIDE_DONE, the other's is
// added here. The one who gets to the end first gets the reward, its flag gives it to the other player.
constexpr uint16_t kSharedCounters[] = {8159, 8171};
std::map<uint16_t, int32_t> g_counterSeen;

const DoneFlag* DoneFlagOf(uint16_t global) {
    for (const DoneFlag& d : kDoneFlags)
        if (d.global == global) return &d;
    return nullptr;
}

void SendDone(const std::vector<std::pair<uint16_t, int32_t>>& done) {
    if (done.empty()) return;
    Writer w(proto::G_SIDE_DONE);
    w.U8((uint8_t)done.size());
    for (auto [g, v] : done) w.U16(g), w.I32(v);
    Net().Send(proto::CH_RELIABLE, w);
}

// the other player's completion here: the flag, its reward, and in the host's world its progress
void TakeDone(const DoneFlag& d, int32_t value) {
    if (Global(d.global)) return;  // done here already: the reward came then
    Global(d.global) = value;
    g_doneSeen[d.global] = value;
    CPlayerPed* me = FindPlayerPed(0);
    switch (d.reward) {
    case RW_PARAMEDIC: Call<0x55C180>((uint16_t)24, Call<0x558E40, float>((uint16_t)24) * 1.5f); break;  // max health x2.5
    case RW_VIGILANTE: Cmd(0x055F).I(0).I(50).Run(), Cmd(0x035F).I(GetPedRef(me)).I(150).Run(); break;  // max armour, armour
    case RW_FIREFIGHTER: Cmd(0x055D).I(0).I(1).Run(); break;  // MAKE_PLAYER_FIRE_PROOF
    case RW_BURGLARY: Cmd(0x0330).I(0).I(1).Run(); break;     // SET_PLAYER_NEVER_GETS_TIRED
    case RW_TAXI: Ref<uint8_t>(game::ResolveKey(0x969130) + 91) = 1; break;     // CCheat::m_aCheatsActive: taxis with nitro (not toggled)
    case RW_PIMP: Ref<uint8_t>(game::ResolveKey(0x969130) + 90) = 1; break;     // the pimp's cheat
    case RW_ASSET: AssetPickups(); break;
    case RW_STAMINA: {
        float& stamina = game::StatsFloat()[22];
        stamina = std::max(stamina, 1000.0f);
        break;
    }
    case RW_BLOOD_BOWL:
        if (Net().IsHost()) Cmd(0x014C).I(Global(5188)).I(101).Run();  // SWITCH_CAR_GENERATOR: its reward car, for good
        break;
    }
    if (Net().IsHost()) {  // the world's progress and its odd jobs (the partner's follow the host's world)
        if (d.progress) Cmd(0x030C).I(1).Run();  // PLAYER_MADE_PROGRESS
        if (d.oddJob) Cmd(0x0595).Run();        // REGISTER_ODDJOB_MISSION_PASSED
    }
    LOGI("The other player's completion %u: here too (reward %u)", d.global, d.reward);
}

void HandleDone(uint8_t from, Reader& r) {
    std::vector<std::pair<uint16_t, int32_t>> done(r.U8());
    for (auto& [g, v] : done) g = r.U16(), v = r.I32();
    if (!r.Ok() || from == Net().MyId() || !core::IsPlayerReady() || !flow::InSharedWorld()) return;
    for (auto [g, v] : done) {
        if (const DoneFlag* d = DoneFlagOf(g); d && v > 0 && v < 256) TakeDone(*d, v);
        if (Listed(kSharedCounters, g) && v > 0 && v < 20) {  // the passes the other player's game added
            Global(g) += v;
            g_counterSeen[g] += v;
            LOGI("The other player's side job passes: global %u +%d (now %d)", g, v, Global(g));
        }
    }
}

// every second: a flag of ours newly up goes to the other player
void WatchDone(bool rebase) {
    std::vector<std::pair<uint16_t, int32_t>> up;
    for (const DoneFlag& d : kDoneFlags) {
        int32_t v = Global(d.global), &seen = g_doneSeen[d.global];
        if (!rebase && v > 0 && seen == 0) up.push_back({d.global, v});
        seen = v;
    }
    for (uint16_t c : kSharedCounters) {  // a pass of ours; a drop is the script starting over, no pass
        int32_t v = Global(c), &seen = g_counterSeen[c];
        if (!rebase && v > seen) up.push_back({c, v - seen});
        seen = v;
    }
    SendDone(up);
}

std::map<uint16_t, int32_t> WorldDoneFlags() {
    std::map<uint16_t, int32_t> world;
    for (const DoneFlag& d : kDoneFlags)
        if (!d.world) world[d.global] = Global(d.global);
    return world;
}

// The partner's profile goes over the host's world: of the jobs either finished while the other was away, the host's
// reward comes here and the partner's goes to the host
void MergeDoneFlags(const std::map<uint16_t, int32_t>& world) {
    std::vector<std::pair<uint16_t, int32_t>> ours;
    for (const DoneFlag& d : kDoneFlags) {
        if (d.world) continue;
        int32_t mine = Global(d.global), theirs = world.at(d.global);
        if (mine > 0 && theirs == 0) ours.push_back({d.global, mine});
        if (theirs > 0 && mine == 0) TakeDone(d, theirs);
    }
    SendDone(ours);
    WatchDone(true);
}

// ---------------------------------------------------------------- the stats tab, shared
// Both players' stats tab goes on together: each game sends what changed in it every second, counters as amounts added
// (distances, fares, kills, photos...), records as values (the higher, a best time or place the lower), and the host the
// world's own. What each game counts by itself stays its own: the body and the gym, lungs, guns, money, dates, respect.
// The skills hard to get (driving, flying, a bike, a bicycle, gambling) go to the better of the two.
enum : uint8_t { R_ADD = 1, R_MAX = 2, R_MIN = 3, R_SET = 4 };
struct StatRange {
    uint16_t first, last;
    uint8_t rule;
};
constexpr StatRange kSharedStats[] = {
    {3, 9, R_ADD},       {26, 27, R_ADD},     {36, 36, R_ADD},     {41, 41, R_ADD},     {121, 132, R_ADD},  // distances, kills
    {138, 138, R_ADD},   {149, 155, R_ADD},   {161, 163, R_ADD},   {166, 169, R_ADD},   {171, 171, R_ADD},  // jobs, gangs
    {173, 173, R_ADD},   {177, 179, R_ADD},   {182, 183, R_ADD},   {191, 192, R_ADD},   {194, 197, R_ADD},
    {201, 201, R_ADD},   {217, 218, R_ADD},   {234, 235, R_ADD},   {238, 240, R_ADD},
    {2, 2, R_MAX},       {10, 12, R_MAX},     {17, 19, R_MAX},     {40, 40, R_MAX},     {51, 51, R_MAX},    // records
    {81, 81, R_MAX},     {139, 143, R_MAX},   {157, 160, R_MAX},   {174, 175, R_MAX},   {205, 211, R_MAX},  // and skills
    {215, 215, R_MAX},   {223, 223, R_MAX},   {229, 230, R_MAX},
    {48, 49, R_MIN},     {172, 172, R_MIN},   {202, 202, R_MIN},   {212, 212, R_MIN},   {219, 222, R_MIN},  // best times
    {246, 250, R_MIN},   {258, 301, R_MIN},
    {0, 1, R_SET},       {146, 148, R_SET},   {180, 181, R_SET},   {302, 342, R_SET},  // the world's, host -> partner
    {213, 213, R_SET},   {231, 231, R_SET},   {241, 241, R_SET},   {243, 243, R_SET},  // its exports and collectibles (kWorldStats)
};
uint8_t RuleOf(uint16_t id) {
    for (const StatRange& r : kSharedStats)
        if (id >= r.first && id <= r.last) return r.rule;
    return 0;
}
uint32_t& StatBits(uint16_t id) {  // ids 0..81 are floats (StatTypesFloat), 120..342 ints
    return id < 82 ? *reinterpret_cast<uint32_t*>(&game::StatsFloat()[id]) : *reinterpret_cast<uint32_t*>(&game::StatsInt()[id - 120]);
}
double StatNum(uint16_t id, uint32_t bits) {
    if (id >= 82) return (double)(int32_t)bits;
    float f;
    memcpy(&f, &bits, 4);
    return f;
}
uint32_t StatBitsOf(uint16_t id, double v) {
    if (id >= 82) return (uint32_t)(int32_t)std::llround(v);
    float f = (float)v;
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}

struct StatEntry {
    uint16_t id;
    uint8_t rule;
    uint32_t bits;
};
uint32_t g_statBase[343];  // the shared stats as last seen: what changed since goes out
bool g_statBased = false;  // false: rebase first (a world loaded, a profile went on, a player came)
std::vector<StatEntry> g_statQueue;  // arrived before this game could take them (a world loading, no profile yet)
bool g_statAnswer = false;  // a full set came: ours goes back once we are ready

template <typename F>
void ForSharedStats(F f) {
    for (const StatRange& r : kSharedStats)
        for (uint16_t id = r.first; id <= r.last; ++id) f(id, r.rule);
}

void SendStats(uint8_t full, const std::vector<StatEntry>& out) {
    for (size_t at = 0; at < out.size(); at += 200) {
        size_t n = std::min<size_t>(200, out.size() - at);
        Writer w(proto::G_STAT_SYNC);
        w.U8(full);
        w.U8((uint8_t)n);
        for (size_t i = at; i < at + n; ++i) w.U16(out[i].id), w.U8(out[i].rule), w.U32(out[i].bits);
        Net().Send(proto::CH_RELIABLE, w);
    }
}

// all our records, skills and (the host) world stats: a newcomer takes the better ones
void SendFullStats(uint8_t full) {
    std::vector<StatEntry> out;
    ForSharedStats([&](uint16_t id, uint8_t rule) {
        if (rule == R_ADD || (rule == R_SET && !Net().IsHost())) return;
        out.push_back({id, rule, StatBits(id)});
    });
    SendStats(full, out);
}

void ApplyStat(const StatEntry& e) {
    uint32_t& cur = StatBits(e.id);
    double a = StatNum(e.id, cur), b = StatNum(e.id, e.bits);
    if (e.rule == R_ADD) {
        b = std::clamp(b, 0.0, e.id < 82 ? 1e6 : 100000.0);
        cur = StatBitsOf(e.id, a + b);
        g_statBase[e.id] = StatBitsOf(e.id, StatNum(e.id, g_statBase[e.id]) + b);  // ours did not change: nothing goes back
        return;
    }
    if (e.rule == R_MAX && b > a) cur = e.bits;
    else if (e.rule == R_MIN && b > 0 && (a == 0 || b < a)) cur = e.bits;
    else if (e.rule == R_SET && !Net().IsHost()) cur = e.bits;
    g_statBase[e.id] = cur;
}

void HandleStatSync(uint8_t from, Reader& r) {
    uint8_t full = r.U8();
    std::vector<StatEntry> in(r.U8());
    for (StatEntry& e : in) e.id = r.U16(), e.rule = r.U8(), e.bits = r.U32();
    if (!r.Ok() || from == Net().MyId()) return;
    for (const StatEntry& e : in) {
        // only the listed stats with their own rule: the message comes from another game
        if (e.id > 342 || (e.id >= 82 && e.id < 120) || RuleOf(e.id) != e.rule || (e.rule == R_SET && from != Net().HostId()))
            continue;
        if (g_statQueue.size() < 2000) g_statQueue.push_back(e);
    }
    if (full == 1) g_statAnswer = true;
    LOGD("Shared stats: %zu from player %u%s", in.size(), from, full ? " (all records)" : "");
}

// every second, in the shared world (the partner: once its profile is on)
void StatTick(bool ready) {
    if (!ready) return;
    if (!g_statBased) {  // a load nobody's stats came from: taken as it is, then our records go out
        ForSharedStats([](uint16_t id, uint8_t) { g_statBase[id] = StatBits(id); });
        g_statBased = true;
        SendFullStats(1);
        WatchDone(true);
    }
    for (const StatEntry& e : g_statQueue) ApplyStat(e);
    g_statQueue.clear();
    if (g_statAnswer) g_statAnswer = false, SendFullStats(2);
    std::vector<StatEntry> out;
    ForSharedStats([&](uint16_t id, uint8_t rule) {
        uint32_t cur = StatBits(id), &base = g_statBase[id];
        if (cur == base || (rule == R_SET && !Net().IsHost())) return;
        if (rule != R_ADD) out.push_back({id, rule, cur});
        else if (double d = StatNum(id, cur) - StatNum(id, base); d > 0) out.push_back({id, rule, StatBitsOf(id, d)});
        base = cur;  // a counter that went down (a fare folded into the odd jobs' total) only moves the base
    });
    // many at once is a world or a profile nobody announced: taken as it is
    if (out.size() > 40) LOGI("Shared stats: %zu changed at once, taken as they are", out.size());
    else SendStats(0, out);
    // The taxi job counts its fares twice, in $720 (global 180) and the stats tab (stat 150), and gives the nitro once
    // $720 is past 49 at a fare's end. The tab is both players' now, $720 was each game's own: two players at 50 fares
    // together never got the nitro (02.11). $720 goes by the tab: the next fare gives it, the flag (1491)
    // gives it to the other player too.
    if (int32_t fares = (int32_t)StatBits(150); Global(180) < fares) Global(180) = fares;
    // So the burglary's $10000: $7160 (global 1790) and stat 41 (a float) both add up each haul's value, the stat for both
    // players, $7160 for its own game's
    if (int32_t loot = (int32_t)StatNum(41, StatBits(41)); Global(1790) < loot) Global(1790) = loot;
    WatchDone(false);
}

void WriteSideProgress(Writer& w) {
    std::vector<uint16_t> globals;
    for (const GlobalRange& r : kSideGlobals)
        for (uint16_t n = r.first; n <= r.last; ++n) globals.push_back(n);
    for (const GlobalRange& r : kFlightGlobals)
        for (uint16_t n = r.first; n <= r.last; ++n) globals.push_back(n);
    w.U16((uint16_t)globals.size());
    for (uint16_t n : globals) w.U16(n), w.I32(Global(n));
    std::vector<uint16_t> gens(std::begin(kRewardGenerators), std::end(kRewardGenerators));
    gens.insert(gens.end(), std::begin(kFlightGenerators), std::end(kFlightGenerators));
    w.U8((uint8_t)gens.size());
    for (uint16_t g : gens) {
        uint8_t* gen = Generator(g);
        w.U16(g);
        w.U16(gen ? Field<uint16_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "GenerateCount", 0x1A)) : 0);  // CCarGenerator::m_nGenerateCount: 0 off
        w.U8(gen ? Field<uint8_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "bPlayerHasAlreadyOwnedCar", 0x0D)) & 0x08 : 0);  // bPlayerHasAlreadyOwnedCar
    }
    std::vector<std::pair<uint32_t, uint8_t>> jumps;
    for (int i = 0; i < 256; ++i)
        if (const uint8_t* j = StuntJump(i)) jumps.push_back({JumpKey(j), (uint8_t)((j[GAME_FIELD_OFFSET("CStuntJump", "m_bPassed", 0x40)] ? 1 : 0) | (j[GAME_FIELD_OFFSET("CStuntJump", "m_bFound", 0x41)] ? 2 : 0))});
    w.U16((uint16_t)jumps.size());
    for (auto [key, bits] : jumps) w.U32(key), w.U8(bits);
}

struct SideProgress {
    std::vector<std::pair<uint16_t, int32_t>> globals;
    std::vector<std::tuple<uint16_t, uint16_t, uint8_t>> generators;
    std::vector<std::pair<uint32_t, uint8_t>> jumps;  // the jump's key, done (1) and found (2)
};

bool ReadSideProgress(Reader& r, SideProgress& p) {
    uint16_t globals = r.U16();
    if (!r.Ok() || globals > 4096) return false;
    for (int n = globals; n > 0; --n) {
        uint16_t g = r.U16();
        int32_t v = r.I32();
        if (!r.Ok()) return false;
        p.globals.push_back({g, v});
    }
    uint8_t gens = r.U8();
    if (!r.Ok()) return false;
    for (int n = gens; n > 0; --n) {
        uint16_t g = r.U16(), count = r.U16();
        uint8_t owned = r.U8();
        if (!r.Ok()) return false;
        p.generators.push_back({g, count, owned});
    }
    uint16_t jumps = r.U16();
    if (!r.Ok() || jumps > 256) return false;
    for (int n = jumps; n > 0; --n) {
        uint32_t key = r.U32();
        uint8_t bits = r.U8();
        if (!r.Ok()) return false;
        p.jumps.push_back({key, bits});
    }
    return r.Ok();
}

void ApplySideProgress(const SideProgress& p) {
    bool flight = Global(87) == 1;  // the world's "Learning to Fly" passed: read before anything is written
    int globals = 0, generators = 0, jumps = 0, done = 0, pickups = 0;
    std::map<uint16_t, int32_t> world = WorldDoneFlags();  // the host's completions, before the profile's go over them
    for (auto [n, v] : p.globals)  // only the listed ones: a profile is a file from the server
        if (Listed(kSideGlobals, n) || (flight && Listed(kFlightGlobals, n))) Global(n) = v, ++globals;
    // the gym's "enough for today" is a date ($21388 day, $21392 month): one of the partner's later than the world's (the
    // host's older save) kept every machine shut for days (#34). As the gym itself sees the date: CClock's day and month.
    int day = Ref<uint8_t>(0xB70154), month = Ref<uint8_t>(0xB70155);
    if (Global(5348) > month || (Global(5348) == month && Global(5347) > day)) {
        LOGI("The gym's workout of %d.%d is past the world's date (%d.%d): the machines are free", Global(5347), Global(5348),
             day, month);
        Global(5347) = Global(5348) = Global(5349) = 0;
    }
    for (auto [g, count, owned] : p.generators) {
        uint8_t* gen = Listed(kRewardGenerators, g) || (flight && Listed(kFlightGenerators, g)) ? Generator(g) : nullptr;
        if (!gen || !count || Field<uint16_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "GenerateCount", 0x1A))) continue;  // only one the partner earned and the world has off
        Cmd(0x014C).I(Global(g)).I(count > 100 ? 101 : count).Run();  // SWITCH_CAR_GENERATOR (101: for good)
        Field<uint8_t>(gen, GAME_FIELD_OFFSET("CCarGenerator", "bPlayerHasAlreadyOwnedCar", 0x0D)) |= owned & 0x08;
        ++generators;
    }
    for (int i = 0; i < 256; ++i) {
        uint8_t* j = StuntJump(i);
        if (!j) continue;
        uint32_t key = JumpKey(j);
        for (auto [k, bits] : p.jumps)
            if (k == key) j[GAME_FIELD_OFFSET("CStuntJump", "m_bPassed", 0x40)] = bits & 1, j[GAME_FIELD_OFFSET("CStuntJump", "m_bFound", 0x41)] = (bits >> 1) & 1, ++jumps;
        done += j[GAME_FIELD_OFFSET("CStuntJump", "m_bPassed", 0x40)] != 0;
    }
    if (!p.jumps.empty()) Ref<int32_t>(0xA9A8A0) = done;  // CStuntJumpManager::m_iNumCompleted: all done pays the bonus
    MergeDoneFlags(world);
    pickups = AssetPickups();
    LOGI("Side progress back: %d values, %d reward cars, %d stunt jumps (%d done), %d asset pickups", globals, generators,
         jumps, done, pickups);
}

// Wasted or busted, the player keeps the weapons till it comes back, and the game takes them then (CGameLogic::Update:
// PunishPlayer, unless a girlfriend's perk, a mission's rule or a game of two on one PC spares them). A profile taken
// meanwhile (a leave, a quit) kept them, and the partner had them again at its next join (#164, 29.11).
bool WeaponsGoAtRestart() {
    CPlayerInfo& info = PlayerInfos()[0];
    const auto* p = (const uint8_t*)&info;
    uint8_t state = info.PlayerState();
    bool penalty = state == 1   ? Ref<uint8_t>(0x8A5E48) && !p[GAME_FIELD_OFFSET("CPlayerInfo", "bFreeHealthCare", 0x152)]  // HAS_DIED: bPenaltyForDeathApplies, m_bFreeHealthCare
                   : state == 2 ? Ref<uint8_t>(0x8A5E49) && !p[GAME_FIELD_OFFSET("CPlayerInfo", "bGetOutOfJailFree", 0x151)]  // HAS_BEEN_ARRESTED: ..ForArrest.., m_bGetOutOfJailFree
                                : false;
    return penalty && !Call<0x441390, bool>();  // CGameLogic::IsCoopGameGoingOn
}

std::vector<uint8_t> CaptureProfile() {
    CPlayerPed* me = FindPlayerPed(0);
    CPlayerInfo& info = PlayerInfos()[0];
    bool weaponsGo = WeaponsGoAtRestart();
    Writer w;
    w.U32(kProfileMagic);
    w.U16(kProfileVersion);
    w.I32(info.Money());
    { uint8_t stats[kStatsSize]; game::ReadStatsBlock(stats, sizeof stats); w.Bytes(stats, sizeof stats); }
    uint8_t clothes[kClothesSize];
    memcpy(clothes, me->ClothesDesc(), kClothesSize);
    MissionClothesUnder(clothes);  // a mask the host's mission put on is not the player's own
    w.Bytes(clothes, kClothesSize);
    w.U8(NUM_WEAPON_SLOTS);
    std::string guns;
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
        int type = me->Weapons()[i].type, ammo = me->Weapons()[i].ammoTotal;
        MissionWeaponUnder(type, ammo);  // a gun the host's mission gave is not the player's own
        if (weaponsGo) type = ammo = 0;
        // a mod's weapon numbered past a byte (#143, #180): kept here as a byte it came back as another weapon (300 as 44)
        if (type > 0xFF) type = ammo = 0;
        w.U8((uint8_t)type);
        w.I32(ammo);
        if (type > 0) guns += " " + std::to_string(type) + "x" + std::to_string(ammo);
    }
    // a partner left with no weapons after a load (29.10): what the profile holds, said when it changes
    static std::string lastGuns = "-";
    if (guns != lastGuns) LOGI("Profile weapons:%s", guns.empty() ? " none" : guns.c_str()), lastGuns = guns;
    w.U8(me->FightingStyle());
    w.U8(info.MaxHealth());
    w.U8(info.MaxArmour());
    const uint8_t* perks = (const uint8_t*)&info + GAME_FIELD_OFFSET("CPlayerInfo", "DoesNotGetTired", 0x14C);  // m_bDoesNotGetTired, m_bFastReload, m_bFireProof
    w.U8(perks[0]);
    w.U8(perks[1]);
    w.U8(perks[2]);
    w.U8(perks[5]);  // m_bGetOutOfJailFree
    w.U8(perks[6]);  // m_bFreeHealthCare
    w.U8(LookIsOwn());
    w.U8(Field<uint8_t>(me, GAME_FIELD_OFFSET("CPed", "m_nExtraMeleeComboFlags", 0x72E)));  // CPed::m_nAllowedAttackMoves
    WriteSideProgress(w);
    std::vector<uint32_t> bought = BoughtKeys();
    w.U16((uint16_t)bought.size());
    for (uint32_t key : bought) w.U32(key);
    return w.Buffer();
}

struct Slot {
    uint8_t type;
    int32_t ammo;
};

void GiveWeapons(int h, const Slot* slots) {
    Cmd(0x048F).I(h).Run();  // REMOVE_ALL_CHAR_WEAPONS
    std::string guns;
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
        const Slot& s = slots[i];
        if (s.type == 0 || !WeaponInTable(s.type)) continue;  // eWeaponType ends with the parachute, but for a limit adjuster's
        int model = -1;
        Cmd(0x0781).I(s.type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
        if (model > 0) LoadModelNow(model);
        Cmd(0x01B2).I(h).I(s.type).I(std::clamp(s.ammo, 1, 99999)).Run();  // GIVE_WEAPON_TO_CHAR
        guns += " " + std::to_string(s.type) + "x" + std::to_string(s.ammo);
    }
    LOGI("Profile weapons given:%s", guns.empty() ? " none" : guns.c_str());
    Cmd(0x01B9).I(h).I(0).Run();  // fists in hand
}

// What the partner carried when the host last saved. The profile is the partner's latest state and no save's: died after
// the save, it had nothing when the host loaded it, the host having its guns back (11c). The user's word, 04.11:
// only the weapons go back. On the partner's disk: the load may come days later. load: the host's load of that save.
// save: the mark of the host's save they are of (SaveMark). A file had the game and the load alone, and every campaign
// begun before 0.3.3 is game 0: with another host of such a campaign its load gave the partner the weapons kept at the
// first host's save, and took what it carried (18.11). The older files ("SGUN") are not read.
constexpr uint32_t kSavedGunsMagic = 0x32554753;  // "SGU2"
struct SavedGuns {
    uint32_t magic, game, load, save;
    Slot slots[NUM_WEAPON_SLOTS];
};
std::wstring SavedGunsPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_saved_guns.bin";
}
uint32_t g_hostLoad = 0, g_hostLoadSent = 0;  // host: this load of its game, a new number each time
uint64_t g_hostLoadSentMs = 0;
// A save's own mark: the checksum of its file, 0 for none (a new game). The host's is that of the save its game was
// loaded from or last saved to.
uint32_t SaveMark(int slot) {
    std::vector<uint8_t> b;
    return slot && ReadFileBytes(core::SlotPath(slot), b) ? Crc32(b.data(), b.size()) : 0;
}
uint32_t g_saveMark = 0, g_saveMarkSent = 0;

// A fighting style of the game (eFightingStyle: 4-7 the gym's, 8-16 the melee weapons'): the fight code picks its moves
// by it from tables of that size. One from the host's server or another player's game goes no further (the security
// check of 09.12): another value read the tables past their end.
uint8_t GameFightStyle(uint8_t style) { return style >= 4 && style <= 16 ? style : 4; }

bool ApplyProfile(const std::vector<uint8_t>& blob, bool& lookOwn, bool& boughtOwn) {
    Reader r(blob.data(), blob.size());
    if (r.U32() != kProfileMagic) return false;
    uint16_t version = r.U16();
    if (version < 1 || version > kProfileVersion) return false;
    int32_t money = r.I32();
    std::vector<uint8_t> stats = r.Bytes(kStatsSize);
    std::vector<uint8_t> clothes = r.Bytes(kClothesSize);
    uint8_t n = r.U8();
    if (!r.Ok() || n > NUM_WEAPON_SLOTS) return false;
    Slot slots[NUM_WEAPON_SLOTS] = {};
    for (int i = 0; i < n; ++i) slots[i] = {r.U8(), r.I32()};
    uint8_t fight = r.U8(), maxHealth = r.U8(), maxArmour = r.U8();
    uint8_t perks[5] = {};
    if (version >= 2)
        for (uint8_t& b : perks) b = r.U8();
    uint8_t own = version >= 3 ? r.U8() : 0;
    uint8_t moves = version >= 4 ? r.U8() : 0;
    SideProgress side;
    if (version >= 5 && !ReadSideProgress(r, side)) return false;
    std::vector<uint32_t> bought;
    uint32_t boughtCount = version >= 6 ? r.U16() : 0;
    if (!r.Ok() || boughtCount > kShopMax) return false;
    for (uint32_t i = 0; i < boughtCount; ++i) {
        bought.push_back(r.U32());
        if (!r.Ok()) return false;
    }
    if (!r.Ok() || stats.size() != kStatsSize || clothes.size() != kClothesSize) return false;
    // The profile is a remote blob (server profile file / S_PROFILE): reject non-finite stat floats,
    // non-finite body stats and clothing keys this game cannot build before putting them on CJ.
    for (int i = 0; i < (int)((kStatsSize - kFloatStats) / 4); ++i) {
        float v;
        memcpy(&v, stats.data() + kFloatStats + i * 4, 4);
        if (!std::isfinite(v)) return false;
    }
    CPedClothesDesc desc;
    memcpy(&desc, clothes.data(), kClothesSize);
    if (!std::isfinite(desc.fatStat) || !std::isfinite(desc.muscleStat)) return false;
    if (TakeOffUnknownClothes(desc) < 0) return false;
    memcpy(clothes.data(), &desc, kClothesSize);
    lookOwn = own != 0;
    boughtOwn = version >= 6;

    CPlayerPed* me = FindPlayerPed(0);
    CPlayerInfo& info = PlayerInfos()[0];
    int h = GetPedRef(me);
    info.Money() = info.DisplayMoney() = money;
    int32_t world[kStatsSize / 4];
    game::ReadStatsBlock(world, sizeof world);
    game::WriteStatsBlock(stats.data(), kStatsSize);
    for (const auto& range : kWorldStats)
        for (int id = range[0]; id <= range[1]; ++id) game::StatsInt()[id - 120] = world[id - 120];
    for (int id = 0; id < kWorldFloatStats; ++id)
        memcpy(&game::StatsFloat()[id], &world[kFloatStats / 4 + id], 4);  // the floats' bits
    memcpy(me->ClothesDesc(), clothes.data(), kClothesSize);
    RebuildPlayer(me, false);  // body from the profile's fat/muscle stats
    GiveWeapons(h, slots);
    me->FightingStyle() = GameFightStyle(fight);
    if (version >= 4) Field<uint8_t>(me, GAME_FIELD_OFFSET("CPed", "m_nExtraMeleeComboFlags", 0x72E)) = moves;
    info.MaxHealth() = maxHealth;
    info.MaxArmour() = maxArmour;
    if (version >= 2) {  // the host's rewards came with its world: the partner has its own
        uint8_t* own = (uint8_t*)&info + GAME_FIELD_OFFSET("CPlayerInfo", "DoesNotGetTired", 0x14C);
        own[0] = perks[0] ? 1 : 0, own[1] = perks[1] ? 1 : 0, own[2] = perks[2] ? 1 : 0,
        own[5] = perks[3] ? 1 : 0, own[6] = perks[4] ? 1 : 0;
    }
    if (version >= 5) ApplySideProgress(side);
    if (boughtOwn) SetBought(bought);
    return true;
}

struct RemoteLook {
    std::vector<uint8_t> desc;
    uint16_t model = 0;    // a skin mod's player model (SET_PLAYER_MODEL), 0 = CJ in his clothes
    std::string special;   // a special character's (models 290-299 are filled by name, each game its own), or an own
                           // skin's (coop\skins: its number differs between games)
    uint8_t style = 0, moves = 0;  // the gym's fighting style (CPed +0x72D, +0x72E): the copy fights as its owner does
    int appliedTo = -1;    // handle of the ped it was last rebuilt on: a respawned ped can reuse the old one's address
    uint64_t waitMs = 0;   // a special character asked for here since
};
std::map<uint8_t, RemoteLook> g_looks;

constexpr uint64_t kSpecialWaitMs = 10000;  // a special character that does not come in this long: CJ instead

void HandleLook(uint8_t from, Reader& r) {
    std::vector<uint8_t> desc = r.Bytes(kClothesSize);
    uint16_t model = r.U16();
    std::string special = r.Str(64);
    uint8_t style = r.U8(), moves = r.U8();
    if (!r.Ok() || desc.size() != kClothesSize || from == Net().MyId()) return;
    RemoteLook& l = g_looks[from];
    if (l.style != style) LOGI("Player %d fights in style %d (moves %d)", from, style, moves);
    l.style = style ? GameFightStyle(style) : 0;  // 0: not said, the copy keeps the game's own
    l.moves = moves;
    if (l.desc != desc || l.model != model || l.special != special) l.appliedTo = -1, l.waitMs = 0;
    l.desc = std::move(desc);
    l.model = model;
    l.special = std::move(special);
}

void HandleStats(uint8_t from, Reader& r) {
    std::vector<uint8_t> stats = r.Bytes(kStatsSize);
    if (!r.Ok() || stats.size() != kStatsSize || from == Net().MyId()) return;
    if (RemotePlayer* rp = Players::Instance().Get(from)) rp->stats = std::move(stats);
}

// The profile's stats go over the world's at once: the game takes the jump for a rise and shows its "Respect -
// Upgraded" help (GXT hash 3B797709), over the cutscene too. That help goes for a few seconds after a profile.
bool ShowsRespectUpgrade() {
    struct Key {
        const char* text;
        uint32_t hash;
    };
    const auto* keys = Field<Key*>((const void*)game::ResolveKey(0xC1B340), GAME_FIELD_OFFSET("CKeyArray", "pBuffer", 0x00));   // TheText's main table: sorted by hash
    uint32_t n = Field<uint32_t>((const void*)game::ResolveKey(0xC1B340), GAME_FIELD_OFFSET("CKeyArray", "Count", 0x04)), lo = 0, hi = n;
    while (keys && lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (keys[mid].hash == 0x3B797709u) return !strncmp((const char*)game::ResolveKey(0xBAA7A0), keys[mid].text, 40);  // CHud::m_pHelpMessage
        if (keys[mid].hash < 0x3B797709u) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

using GenericSaveFn = bool(__cdecl*)(int);
GenericSaveFn g_origMenuSave = nullptr;
void PartnerSaved();
bool __cdecl HookMenuSave(int file) {
    bool ok = g_origMenuSave(file);
    if (ok && (!Net().Online() || Net().IsHost())) NoteSavedGame();  // a partner's save is the host's game
    if (ok && (!Net().Online() || Net().IsHost())) g_saveMark = SaveMark(SlotOfSave((const char*)game::ResolveKey(0xC16DB8)));  // ms_SaveFileNameJustSaved
    if (ok && Net().Online() && Net().IsHost()) {
        Writer saved(proto::G_HOST_SAVED);
        saved.U32(g_saveMark);
        Net().Send(proto::CH_RELIABLE, saved);
        flow::RequestFreshWorld();  // the server keeps the world as saved
        LOGI("The host saved its game: the partners save their profiles");
    } else if (ok && Net().Online()) {
        PartnerSaved();  // at a save point of his own game: his money, skills and look go to the host's server too
    }
    return ok;
}

class Progress : public Module {
public:
    const char* Name() const override { return "Progress"; }

    void OnInstallHooks() override {
#ifdef _WIN64
        mem::RedirectCallIn("?SaveSlot@C_PcSave@@QEAACH@Z", "?GenericSave@CGenericGameStorage@@SA_NH@Z", 0,
                            &HookMenuSave, &g_origMenuSave, "C_PcSave::SaveSlot -> GenericSave");
#else
        mem::RedirectCallFn(0x619081, &HookMenuSave, &g_origMenuSave);  // C_PcSave::SaveSlot -> GenericSave
#endif
        Net().onProfile = [](const std::vector<uint8_t>& blob, uint32_t game) {
            Progress& p = Instance();
            // The profile of another game of the host (it loaded a save of another story) while we play the world it left:
            // put over that world at once, it took the old world's finished side jobs for its own, and from it they went
            // to the host's other game with their rewards and progress (18.11). It waits for that game's world, as below.
            if (p.m_profileReceived && game != p.m_profileGame && flow::InHostWorld()) p.m_otherGame = true;
            p.m_profileGame = game;
            // an empty profile after a real one, or during a prologue, in the same session (the first one of a session
            // is the newcomer's): the host began a new game, which this game is not in yet
            if (blob.empty() && p.m_profileReceived && (!p.m_profile.empty() || !flow::InHostWorld())) p.m_resetPending = true;
            p.m_profile = blob;
            p.m_profileReceived = true;
            p.m_applied = p.m_newer = false;
        };
        Net().SetHandler(proto::G_PLAYER_LOOK, &HandleLook);
        Net().SetHandler(proto::G_PLAYER_STATS, &HandleStats);
        Net().SetHandler(proto::G_STAT_SYNC, &HandleStatSync);
        Net().SetHandler(proto::G_SIDE_DONE, &HandleDone);
        Net().SetHandler(proto::G_HOST_LOADED, [](uint8_t from, Reader& r) {
            uint32_t load = r.U32(), save = r.Remaining() >= 4 ? r.U32() : 0;
            if (r.Ok() && from == Net().HostId() && !Net().IsHost()) Instance().m_hostLoad = load, Instance().m_hostSave = save;
        });
        Net().SetHandler(proto::G_HOST_SAVED, [](uint8_t from, Reader& r) {
            uint32_t save = r.Remaining() >= 4 ? r.U32() : 0;
            if (from != Net().HostId() || Net().IsHost() || !Instance().m_applied || Instance().m_newer || !core::IsPlayerReady())
                return;
            Instance().m_hostSave = save;  // the host plays on from it
            Instance().SaveNow(true);
            Instance().KeepWeaponsOfSave();
            ui::TheChat().AddSystem(TR("Хост сохранил игру. Ваши деньги, навыки и внешность тоже сохранены.",
                                       "The host has saved the game. Your money, skills and appearance are saved too."));
        });
    }

    void OnSessionEnd() override {
        m_hostLoad = m_loadChecked = m_hostSave = 0;
        g_hostLoadSent = 0;
        m_profileReceived = m_applied = m_resetPending = m_reset = m_newer = m_otherGame = false;
        m_profile.clear();
        g_looks.clear();
        g_statBased = false;
        g_statQueue.clear();
    }
    void OnSessionStart() override {
        g_statBased = false;
        g_gameSentOk = false;
    }
    void OnPeerJoin(uint8_t) override { g_statBased = false; }  // the newcomer gets our records and skills
    // the next player under that number wore its look until its own came
    void OnPeerLeave(uint8_t id) override { g_looks.erase(id); }
    // A dedicated server made us the host in the middle of the game: the world we play is still the old host's game, and
    // the id of the file it was loaded from (partner_world.b: none, or our own eighth slot's) moved every partner to
    // another game's profile. The game the profiles came under stays, and our next save carries it on.
    void OnHostChanged(uint8_t id) override {
        if (id != Net().MyId() || !m_profileReceived) return;
        g_gameId = m_profileGame;
        g_gameSent = g_gameId, g_gameSentOk = true;
    }
    void OnGameStarted() override {  // a new world: the partner's profile goes on top again
        m_applied = false;
        std::random_device load;
        do g_hostLoad = load();
        while (!g_hostLoad);
        g_statBased = false;
        g_foreignGame = Net().Online() && !Net().IsHost();
        g_gameId = GameOfSlot(SlotOfSave((const char*)game::ResolveKey(0xC15FC8)));  // CGenericGameStorage::ms_LoadFileName: the save loaded
        g_saveMark = SaveMark(SlotOfSave((const char*)game::ResolveKey(0xC15FC8)));
        g_newGame = false;
        g_gameStartMs = NowMs();
        if (m_resetPending && flow::InHostWorld()) m_reset = true, m_resetPending = false;  // the new game's world
        if (flow::InHostWorld()) m_otherGame = false;                                        // the other game's world
    }

    void OnPostProcess() override {
        // a new game runs its prologue from its first frames (the file the menu read last is no save of it)
        if (!g_newGame && NowMs() - g_gameStartMs < 10000 && core::IsPlayerReady() && core::InPrologue()) {
            g_newGame = true;
            std::random_device rd;
            do g_gameId = rd();
            while (!g_gameId);
            g_saveMark = 0;  // of no save
            LOGI("A new game: game %08X", g_gameId);
        }
        if (core::IsPlayerReady() && !g_foreignGame) {  // a game of its own: the look it brings along
            const auto* d = (const uint8_t*)FindPlayerPed(0)->ClothesDesc();
            bool clothes = g_ownLook.size() != kClothesSize || memcmp(g_ownLook.data(), d, sizeof g_givenKeys);
            g_ownLook.assign(d, d + kClothesSize);
            if (clothes) WriteFileBytes(OwnLookPath(), d, kClothesSize);  // on a change of clothes (fat and muscle drift)
            if (std::vector<uint32_t> bought = BoughtKeys(); bought != g_ownBought) {
                g_ownBought = std::move(bought);
                WriteFileBytes(OwnBoughtPath(), g_ownBought.data(), g_ownBought.size() * 4);
            }
        }
        if (!Net().Online() || !core::IsPlayerReady()) return;
        CPlayerPed* me = FindPlayerPed(0);
        uint64_t now = NowMs();
        // back from wasted or busted: what the restart left goes to the server at once, not up to 30 s later (#164)
        bool down = PlayerInfos()[0].PlayerState() == 1 || PlayerInfos()[0].PlayerState() == 2;
        if (m_wasDown && !down) SaveNow();
        m_wasDown = down;
        if (Net().IsHost() && (g_newGame || now - g_gameStartMs > 5000) && (!g_gameSentOk || g_gameSent != g_gameId)) {
            Writer w(proto::C_GAME_ID);
            w.U32(g_gameId);
            Net().Send(proto::CH_RELIABLE, w);
            g_gameSent = g_gameId;
            g_gameSentOk = true;
            LOGI("The host plays game %08X: the partners get its profiles", g_gameId);
        }
        // again now and then: a partner who came later has it
        if (Net().IsHost() && !Net().Peers().empty() &&
            (g_hostLoadSent != g_hostLoad || g_saveMarkSent != g_saveMark || now - g_hostLoadSentMs >= 15000)) {
            Writer w(proto::G_HOST_LOADED);
            w.U32(g_hostLoad);
            w.U32(g_saveMark);
            Net().Send(proto::CH_RELIABLE, w);
            g_hostLoadSent = g_hostLoad, g_saveMarkSent = g_saveMark;
            g_hostLoadSentMs = now;
        }

        // only in the host's world: a game of its own (joined from single player, waiting) or an old world during a
        // new game's prologue is no profile, it would have gone to the server as one
        bool hostWorld = flow::InHostWorld() && !flow::PhoneHost();  // next to a phone host: our own world, its own
        if (!Net().IsHost() && hostWorld && m_profileReceived && !m_applied && !m_resetPending && !m_otherGame) {
            m_applied = true;
            bool own = false, boughtOwn = false;
            // The host's new game: a new CJ for the partner too, in the clothes and body the game starts with. The look of
            // its own single player game went on as on a first visit, and the old CJ came into the new game (31.10).
            bool fresh = m_profile.empty() && (m_reset || flow::IsFollower());
            if (m_profile.empty()) {
                // the gym's "enough for today" (5347 day, 5348 month, 5349 the day's workout: gymbench.scm's $21388..$21396)
                // came with the host's world, and a partner here for the first time could not train once the host had (#132)
                if (Global(5347) || Global(5348) || Global(5349))
                    LOGI("First visit: the gym's workout of the host's world (%d.%d) is not ours, the machines are free",
                         Global(5347), Global(5348));
                Global(5347) = Global(5348) = Global(5349) = 0;
                ui::TheChat().AddSystem(fresh ? TR("Хост начал новую игру. Ваши деньги, оружие, навыки и внешность "
                                                   "тоже начинаются с нуля.",
                                                   "The host has started a new game. Your money, weapons, skills and "
                                                   "appearance start from scratch too.")
                                              : TR("Вы здесь впервые. Теперь у вас будут свои деньги, навыки и "
                                                   "внешность.",
                                                   "This is your first time here. From now on you have your own "
                                                   "money, skills and appearance."));
                m_reset = false;
            } else if (ApplyProfile(m_profile, own, boughtOwn)) {
                LOGI("Profile applied (%zu bytes)", m_profile.size());
                m_quietUntil = now + 5000;
                ui::TheChat().AddSystem(TR("Ваши деньги, навыки и внешность загружены.",
                                           "Your money, skills and appearance have been loaded."));
            } else {
                // A profile of a newer mod than this one (its version is past ours: the players went back to an older
                // build) cannot be read here. It stays on the server as it is: the world's state played from now went
                // there 30 s later in its place, and everything the player had was gone.
                Reader head(m_profile.data(), m_profile.size());
                m_newer = head.U32() == kProfileMagic && head.U16() > kProfileVersion && head.Ok();
                LOGW("Profile rejected (%s), starting from the world's state", m_newer ? "a newer mod's: it is kept, nothing is saved"
                                                                                       : "bad format");
                if (m_newer)
                    ui::TheChat().AddError(TR("Ваш профиль у хоста сохранён более новой версией мода. Он останется "
                                              "без изменений, а прогресс этой игры не сохранится. Обновите мод.",
                                              "Your profile on the host's side was saved by a newer version of the "
                                              "mod. It will stay as it is, and progress from this game will not be "
                                              "saved. Please update the mod."));
            }
            g_lookOwn = own || (!fresh && WearOwnLook(m_profile.empty()));
            if (!g_lookOwn) memcpy(g_givenKeys, me->ClothesDesc(), sizeof g_givenKeys);
            if (!boughtOwn && !fresh) BringOwnBought();
            m_saved = m_profile;
            m_lastSaveMs = now;
            g_statBased = false;  // the profile's stats are ours: the shared ones start from them
        }

        if (!Net().IsHost() && hostWorld && m_applied && m_hostLoad != m_loadChecked && !me->InVehicle() && me->Health() > 0.0f &&
            !HostMissionRecent(0)) {
            m_loadChecked = m_hostLoad;
            BackToWeaponsOfSave();
        }

        if (m_quietUntil && Ref<uint8_t>(0xB5F851)) m_quietUntil = std::max(m_quietUntil, now + 3000);  // a cutscene: later
        if (now < m_quietUntil && ShowsRespectUpgrade()) {
            Cmd(0x03E6).Run();  // CLEAR_HELP
            m_quietUntil = 0;
            LOGI("The respect help the profile caused is cleared");
        }

        // look for the other game: at once when it changes (a changing room's items came by a check a second, in bursts
        // with some left out, #21), and every 10 s for late joiners
        {
            std::vector<uint8_t> desc((uint8_t*)me->ClothesDesc(), (uint8_t*)me->ClothesDesc() + kClothesSize);
            uint16_t model = me->ModelIndex();
            uint16_t fight = me->FightingStyle() | Field<uint8_t>(me, GAME_FIELD_OFFSET("CPed", "m_nExtraMeleeComboFlags", 0x72E)) << 8;
            bool changed = desc != m_sentLook || model != m_sentModel || fight != m_sentFight;
            if (changed && !m_sentLook.empty()) m_lookChangedMs = now;
            if ((changed && now - m_lookSentMs >= 200) || now - m_lookSentMs > 10000) {
                Writer w(proto::G_PLAYER_LOOK);
                w.Bytes(desc.data(), desc.size());
                w.U16(model);
                w.Str(model >= 290 && model <= 299 ? Peds::Instance().SpecialName(model) : skin::OwnName(model), 64);
                w.U8((uint8_t)fight);
                w.U8((uint8_t)(fight >> 8));
                Net().Send(proto::CH_RELIABLE, w);
                m_sentLook = std::move(desc);
                m_sentModel = model;
                m_sentFight = fight;
                m_lookSentMs = now;
            }
        }
        // stats: on change (3 s apart at most) and every 10 s
        if (now - m_lastLookMs >= 1000) {
            m_lastLookMs = now;
            StatTick(Net().IsHost() ? flow::InSharedWorld() && !Net().Peers().empty() : hostWorld && m_applied);
            std::vector<uint8_t> stats(kStatsSize); game::ReadStatsBlock(stats.data(), stats.size());
            if ((stats != m_sentStats && now - m_statsSentMs > 3000) || now - m_statsSentMs > 10000) {
                Writer w(proto::G_PLAYER_STATS);
                w.Bytes(stats.data(), stats.size());
                Net().Send(proto::CH_RELIABLE, w);
                m_sentStats = std::move(stats);
                m_statsSentMs = now;
            }
        }

        // remote looks: rebuild the remote ped once per new description (on foot: the rebuild swaps its clump)
        for (auto& [id, l] : g_looks) {
            RemotePlayer* rp = Players::Instance().Get(id);
            if (rp && rp->ped && l.style) rp->ped->FightingStyle() = l.style, Field<uint8_t>(rp->ped, GAME_FIELD_OFFSET("CPed", "m_nExtraMeleeComboFlags", 0x72E)) = l.moves;
            if (!rp || !rp->ped || (rp->pedHandle == l.appliedTo && !rp->lookStale) || rp->ped->InVehicle()) continue;
            int model = l.model;
            if (model >= 290 && model <= 299) {  // here it is in whichever slot holds that name
                model = Peds::Instance().SpecialModelFor(l.special);
                if (model < 0) {
                    if (!l.waitMs) l.waitMs = now;
                    if (now - l.waitMs < kSpecialWaitMs) continue;  // still coming in
                    model = 0;
                }
            } else if (!l.special.empty()) {  // an own skin: ours of that name, else the game's ped of that name, else CJ
                int own = skin::OwnModel(l.special);
                model = own > 0 ? own : std::max(skin::StandardModel(l.special), 0);
            }
            bool skin = model != 0 && Players::SetModel(rp->ped, model);
            if (skin) Peds::Instance().SpecialWorn(model);
            // Its pieces this game lacks off first: the builder streamed garbage for one (a clothes mod of the other
            // player's) and the partner's game hung as it built the host's copy (#163, 29.11). With none of the body
            // the copy keeps the look it has.
            CPedClothesDesc look;
            memcpy(&look, l.desc.data(), kClothesSize);
            if (!skin && TakeOffUnknownClothes(look) >= 0) {
                Players::SetModel(rp->ped, 0);
                memcpy(rp->ped->ClothesDesc(), &look, kClothesSize);
                MuscleFrom muscle(rp->ped->ClothesDesc());
                // In focus for it, as when it is processed: Cheat Menu replaces the call of ConstructPedModel in RebuildPlayer
                // (0x5A834D) with one that builds FindPlayerPed()'s clothes, and each player saw the other in its own (#106,
                // found 04.11). Skins go another way and showed.
                int8_t focus = PlayerInFocus();
                CPlayerPed* slot = PlayerInfo(1)->Ped();
                PlayerInFocus() = 1, PlayerInfo(1)->Ped() = rp->ped;
                RebuildPlayer(rp->ped, true);  // fat/muscle from the description, not from our stats
                PlayerInFocus() = focus, PlayerInfo(1)->Ped() = slot;
            }
            l.appliedTo = rp->pedHandle;
            rp->lookStale = false;
            LOGI("Look of player %d applied (model %d%s%s)", id, skin ? model : 0, l.special.empty() ? "" : ", ",
                 l.special.c_str());
        }

        // the partner's profile goes to the server when it changed (checked every 30 s), and 3 s after a new look settled
        // (bought clothes, a haircut): the host's world, reloaded at the next mission's marker, took the purchase back (#21)
        bool lookToSave = !Net().IsHost() && m_lookChangedMs > m_lastSaveMs && now - m_lookChangedMs >= 3000;
        if ((now - m_lastSaveMs >= 30000 || lookToSave) && hostWorld) SaveNow();
    }

    // the host saved: what we carry now is what its load brings back. Dead, we carry nothing we had: the last save's stay.
    void KeepWeaponsOfSave() {
        CPlayerPed* me = FindPlayerPed(0);
        std::wstring path = SavedGunsPath();
        if (!me || me->Health() <= 0.0f || path.empty()) return;
        SavedGuns s{kSavedGunsMagic, m_profileGame, m_hostLoad, m_hostSave, {}};
        for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
            int type = me->Weapons()[i].type, ammo = me->Weapons()[i].ammoTotal;
            MissionWeaponUnder(type, ammo);  // a gun the host's mission gave is not the player's own
            if (type > 0xFF) type = ammo = 0;  // a byte here too, as in the profile
            s.slots[i] = {(uint8_t)type, ammo};
        }
        WriteFileBytes(path, &s, sizeof s);
    }

    // the host's game was loaded anew since that save (reconnecting to the same load changes nothing)
    void BackToWeaponsOfSave() {
        std::wstring path = SavedGunsPath();
        std::vector<uint8_t> bytes;
        SavedGuns s;
        bool read = !path.empty() && ReadFileBytes(path, bytes) && bytes.size() == sizeof s;
        if (read) memcpy(&s, bytes.data(), sizeof s);
        // No save of the host seen in this game (it saved before we came): what we came with is the nearest to it. With
        // nothing kept a death and the host's load gave nothing back.
        if (!read || s.magic != kSavedGunsMagic || s.game != m_profileGame) return KeepWeaponsOfSave();
        if (s.load == m_hostLoad) return;
        // The host loaded another save than the one these weapons are of (it saved alone since, or this is another host's
        // game), or one with no mark: they are not that save's. What we carry stays, and is what its next load brings back.
        if (!m_hostSave || s.save != m_hostSave) {
            LOGI("The host's load is of another save (%08X, ours of %08X): our weapons stay", m_hostSave, s.save);
            return KeepWeaponsOfSave();
        }
        s.load = m_hostLoad;
        WriteFileBytes(path, &s, sizeof s);
        GiveWeapons(GetPedRef(FindPlayerPed(0)), s.slots);
        SaveNow(true);
        ui::TheChat().AddSystem(TR("Хост загрузил игру. У вас снова то оружие, которое было при этом сохранении.",
                                   "The host has loaded a save. You have the weapons you had when it was made."));
    }

    void SaveNow(bool always = false) {
        if (!Net().Online() || Net().IsHost() || !m_applied || m_newer || !core::IsPlayerReady() || !flow::InHostWorld()) return;
        m_lastSaveMs = NowMs();
        std::vector<uint8_t> blob = CaptureProfile();
        if (blob == m_saved && !always) return;
        Writer w(proto::C_PROFILE_SAVE);
        w.Bytes(blob.data(), blob.size());
        w.U32(m_profileGame);
        Net().Send(proto::CH_RELIABLE, w);
        m_saved = std::move(blob);
        m_profile = m_saved;  // a reload of the world re-applies the latest state
        LOGI("Profile saved (%zu bytes)", m_saved.size());
    }

    bool Kept() const { return m_newer; }  // the server's profile is a newer mod's: nothing of this game is saved over it
    bool Applied() const { return m_applied; }

    static Progress& Instance() {
        static Progress p;
        return p;
    }

private:
    std::vector<uint8_t> m_profile, m_saved, m_sentLook, m_sentStats;
    uint16_t m_sentModel = 0;
    uint16_t m_sentFight = 0;
    bool m_profileReceived = false, m_applied = false;
    bool m_resetPending = false, m_reset = false;  // a new game emptied the profile: applied in the next world
    bool m_newer = false;                          // the profile received is of a newer mod: not read, not replaced
    bool m_otherGame = false;                      // ... is of another game of the host than the world we play: it waits
    uint32_t m_profileGame = 0;  // the host's game the profile is of: the server drops a save made for another
    uint32_t m_hostLoad = 0, m_loadChecked = 0;  // the host's load of its game (G_HOST_LOADED), and the one looked at
    uint32_t m_hostSave = 0;                     // the mark of the save the host's game comes from (0: none known)
    uint64_t m_lastSaveMs = 0, m_lastLookMs = 0, m_lookSentMs = 0, m_statsSentMs = 0, m_quietUntil = 0;
    uint64_t m_lookChangedMs = 0;  // our look last changed
    bool m_wasDown = false;        // wasted or busted in the last frame
};

void PartnerSaved() {
    if (!flow::InHostWorld() || flow::PhoneHost() || Progress::Instance().Kept()) return;
    Progress::Instance().SaveNow(true);
    ui::TheChat().AddSystem(TR("Ваши деньги, навыки и внешность сохранены и у хоста.",
                               "Your money, skills and appearance are now saved on the host's side too."));
}

struct Reg {
    Reg() { core::RegisterModule(&Progress::Instance()); }
} g_reg;
}  // namespace

void SaveProfileNow() { Progress::Instance().SaveNow(); }
#ifdef COOP_TESTBOT
bool TestApplyProfile(const std::vector<uint8_t>& blob) {
    bool own = false, boughtOwn = false;
    return ApplyProfile(blob, own, boughtOwn);
}
std::vector<uint8_t> TestCaptureProfile() { return CaptureProfile(); }
#endif
bool ProfileApplied() { return !Net().Online() || Net().IsHost() || flow::PhoneHost() || Progress::Instance().Applied(); }

}  // namespace coop
