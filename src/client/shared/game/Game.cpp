#include "shared/game/Game.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "common/lib/log/Log.h"
#include "shared/lib/memory/Memory.h"

namespace game {

CPoolHeader* PedPool() { return Ref<CPoolHeader*>(addr::PedPool); }
CPoolHeader* VehiclePool() { return Ref<CPoolHeader*>(addr::VehiclePool); }
CPoolHeader* ObjectPool() { return Ref<CPoolHeader*>(addr::ObjectPool); }

#ifdef _WIN64
namespace {
int PoolRef(CPoolHeader* pool, const void* p, int elemSize) {
    if (!pool || !p) return -1;
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool->objects;
    if (off % (uintptr_t)elemSize) return -1;
    int idx = (int)(off / (uintptr_t)elemSize);
    if (idx < 0 || idx >= pool->size) return -1;
    return (idx << 8) + (uint8_t)pool->byteMap[idx];
}
void* PoolGet(CPoolHeader* pool, int handle, int elemSize) {
    if (!pool || handle < 0) return nullptr;
    int idx = handle >> 8;
    if (idx < 0 || idx >= pool->size || (uint8_t)pool->byteMap[idx] != (uint8_t)(handle & 0xFF)) return nullptr;
    return pool->objects + (size_t)idx * elemSize;
}
}  // namespace
int GetPedRef(CPed* p) { return PoolRef(PedPool(), p, kPedPoolElemSize); }
CPed* GetPed(int h) { return (CPed*)PoolGet(PedPool(), h, kPedPoolElemSize); }
int GetVehicleRef(CVehicle* v) { return PoolRef(VehiclePool(), v, kVehiclePoolElemSize); }
CVehicle* GetVehicle(int h) { return (CVehicle*)PoolGet(VehiclePool(), h, kVehiclePoolElemSize); }
int GetObjectRef(CObject* o) { return PoolRef(ObjectPool(), o, kObjectPoolElemSize); }
CObject* GetObject(int h) { return (CObject*)PoolGet(ObjectPool(), h, kObjectPoolElemSize); }
#else
int GetPedRef(CPed* ped) { return ped ? Call<0x54FF60, int>(ped) : -1; }
CPed* GetPed(int handle) { return handle < 0 ? nullptr : Call<0x54FF90, CPed*>(handle); }
int GetVehicleRef(CVehicle* v) { return v ? Call<0x54FFC0, int>(v) : -1; }
CVehicle* GetVehicle(int handle) { return handle < 0 ? nullptr : Call<0x54FFF0, CVehicle*>(handle); }
int GetObjectRef(CObject* o) { return o ? Call<0x550020, int>(o) : -1; }
CObject* GetObject(int handle) { return handle < 0 ? nullptr : Call<0x550050, CObject*>(handle); }
#endif

static bool IsInPool(CPoolHeader* pool, void* p, int elemSize) {
    if (!pool || !p) return false;
    uintptr_t base = (uintptr_t)pool->objects;
    uintptr_t addr = (uintptr_t)p;
    if (addr < base) return false;
    uintptr_t off = addr - base;
    if (off % (uintptr_t)elemSize) return false;
    uintptr_t idx = off / (uintptr_t)elemSize;
    if (idx >= (uintptr_t)pool->size) return false;
    return pool->byteMap[idx] >= 0;  // bit 7 clear = slot in use
}

bool IsPedValid(CPed* ped) { return IsInPool(PedPool(), ped, kPedPoolElemSize); }
bool IsVehicleValid(CVehicle* v) { return IsInPool(VehiclePool(), v, kVehiclePoolElemSize); }
bool IsObjectValid(CObject* o) { return IsInPool(ObjectPool(), o, kObjectPoolElemSize); }

bool HasRoom(CPoolHeader* pool, int keep, const char* what) {
    if (!pool) return false;
    int free = 0;
    for (int i = 0; i < pool->size; ++i) free += pool->byteMap[i] < 0;
    if (free > keep) return true;
    static uint32_t warnedMs = 0;
    if (TimeMs() - warnedMs > 10000) {
        warnedMs = TimeMs();
        LOGW("The %s pool is nearly full (%d of %d free): copies wait", what, free, pool->size);
    }
    return false;
}

void RequestModel(int model, int flags) { Call<0x4087E0>(model, flags); }
void LoadAllRequestedModels(bool onlyPriority) { Call<0x40EA10>(onlyPriority); }
// CStreaming::ms_aInfoForModel's load states where the game itself reads them: the game's HAS_MODEL_LOADED does it at
// 0x47EFFF (cmp byte [edx*4 + 0x8E4CD0], 1). A limit adjuster (fastman92's) moves the table and corrects the game's
// places: its old place read "not loaded" for good, and no copy of the other game's people, cars or props was ever made
// (#82, in both games).
#ifdef _WIN64
// sa_modern exposes the tables and counts directly; the legacy code-byte probes (legacy low addresses) are not valid.
static uintptr_t LoadStates() { return addr::StreamingInfo + GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10); }
uintptr_t ModelInfoTable() { return addr::ModelInfoPtrs; }
int ModelCount() { return 32768; }         // sa_modern v0.5.0 NUM_MODEL_INFOS
int IfpBase() { return 25575; }
int ResourceCount() { return 51685; }      // sa_modern v0.5.0 NUM_RESOURCE_IDS_ALL
int UsedObjectCount() {
    static uint16_t* count = reinterpret_cast<uint16_t*>(binding::Symbol("?NumberOfUsedObjects@CTheScripts@@2GA"));
    return count ? (int)std::min<uint16_t>(*count, 4096) : 395;
}
uintptr_t AnimBlocksTable() { return ResolveKey(0xB5D4A0); }   // CAnimManager::ms_aAnimBlocks
uintptr_t AnimationsTable() { return ResolveKey(0xB4EA40); }   // CAnimManager::ms_aAnimations
bool ModelTablesKnown() { return true; }
#else
static uintptr_t LoadStates() {
    static const uint8_t kCmp[] = {0x80, 0x3C, 0x95};  // cmp byte [edx*4 + disp32], imm8
    uintptr_t at = memcmp((const void*)0x47EFFF, kCmp, sizeof kCmp) ? addr::StreamingInfo + GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10) : Ref<uint32_t>(0x47F002);
    static bool told = false;
    if (!told) {
        told = true;
        if (at != addr::StreamingInfo + GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10)) LOGI("The streaming table is at %08X, not at 008E4CC0: a limit adjuster moved it", at - GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10));
        ModelTablesKnown();  // says once where the model tables are
    }
    return at;
}
// an imm32 after the opcode bytes at `at`, or the game's own value when the bytes differ (ok cleared)
static uint32_t ImmAfter(uintptr_t at, std::initializer_list<uint8_t> op, uint32_t own, bool* ok = nullptr) {
    bool same = !memcmp((const void*)at, op.begin(), op.size());
    if (ok) *ok = *ok && same;
    return same ? Ref<uint32_t>(at + op.size()) : own;
}
// a count read from the code: the game's when it is out of reason
static int Sane(uint32_t v, uint32_t own) { return v >= own && v <= 0x40000 ? (int)v : (int)own; }

uintptr_t ModelInfoTable() { return ImmAfter(0x4089CF, {0x8B, 0x1C, 0xB5}, addr::ModelInfoPtrs); }  // mov ebx, [esi*4 + table]
int ModelCount() { return Sane(ImmAfter(0x4089C6, {0x81, 0xFE}, 20000), 20000); }                     // cmp esi, models
int IfpBase() { return Sane(ImmAfter(0x408A76, {0x81, 0xFE}, 25575), 25575); }                        // cmp esi, first IFP
int ResourceCount() { return Sane(ImmAfter(0x408AAA, {0x81, 0xFE}, 26230), 26230) + 86; }              // cmp esi, first SCM
int UsedObjectCount() { return 395; }
uintptr_t AnimBlocksTable() { return ImmAfter(0x4D39A5, {0x2D}, 0xB5D4A0); }                         // sub eax, ms_aAnimBlocks
uintptr_t AnimationsTable() { return ImmAfter(0x4CDE57, {0x8E, 0x04, 0xC5}, 0xB4EA40); }             // lea eax, [eax*8 + table]

bool ModelTablesKnown() {
    bool ok = true;
    ImmAfter(0x4089CF, {0x8B, 0x1C, 0xB5}, 0, &ok);
    ImmAfter(0x4089C6, {0x81, 0xFE}, 0, &ok);
    ImmAfter(0x408A76, {0x81, 0xFE}, 0, &ok);
    ImmAfter(0x408AAA, {0x81, 0xFE}, 0, &ok);
    static bool told = false;
    if (!told) {
        told = true;
        if (!ok) LOGW("The game's model code is not as expected (another mod replaced it): the game's own model tables are used");
        else if (ModelInfoTable() != addr::ModelInfoPtrs || ModelCount() != 20000 || IfpBase() != 25575)
            LOGI("Model tables moved by a limit adjuster: infos at %08X, %d models, IFPs from %d, %d resources, anim blocks at %08X",
                 (unsigned)ModelInfoTable(), ModelCount(), IfpBase(), ResourceCount(), (unsigned)AnimBlocksTable());
    }
    return ok;
}
#endif
bool IsModelLoaded(int model) {
    // models, then txds, cols, ipls, dats, ifps, rrrs and scms
    return model >= 0 && model < ResourceCount() &&
           Ref<uint8_t>(LoadStates() + (uintptr_t)model * GAME_CLASS_SIZE("CStreamingInfo", 0x14)) == 1;
}
int ModelLoadState(int model) {
    return model >= 0 && model < ResourceCount()
               ? Ref<uint8_t>(LoadStates() + (uintptr_t)model * GAME_CLASS_SIZE("CStreamingInfo", 0x14))
               : -1;
}
uint8_t* StreamingInfoOf(int model) {
    if (model < 0 || model >= ResourceCount()) return nullptr;
    return (uint8_t*)(LoadStates() - GAME_FIELD_OFFSET("CStreamingInfo", "m_status", 0x10) +
                      (uintptr_t)model * GAME_CLASS_SIZE("CStreamingInfo", 0x14));
}
bool LoadModelNow(int model) {
    if (!IsValidModel(model)) return false;
    if (IsModelLoaded(model)) return true;
    RequestModel(model, 2 | 0x10 /* GAME_REQUIRED | PRIORITY_REQUEST */);
    LoadAllRequestedModels(false);
    return IsModelLoaded(model);
}
// A copy's model. A plain request does not last here: each frame CStreaming::StreamVehiclesAndPeds lets go of the police, FBI
// and army models no wanted level of ours calls for, and that removes a model still only asked for (SetModelIsDeletable), a
// request's PRIORITY flag does not save it. In the other game they stand on a mission's request. The soldiers of "Robbing
// Uncle Sam" never came, their Patriots drove empty (found 04.11). KEEP_IN_MEMORY is what the game streams its own
// cars and people with: it survives that and PurgeRequestList, and once loaded the model is an ordinary one, nothing to let go.
void RequestCopyModel(int model, bool mission) { RequestModel(model, mission ? 0x8 | 0x10 /* first */ : 0x8); }

// A player going through a door: for the ~2 s of the fade the game parks up to 32 things around the door in area 13
// (CEntryExitManager::SetAreaCodeForVisibleObjects) and puts them back after it. Area 13 is a real interior too, so read
// plainly an empty car by the door stood where no player is: it left the network, the other game took its copy over, and
// after the fade both games had two (a car at Binco, found 04.11).
int8_t TrueArea(CEntity* e) {
    auto* list = reinterpret_cast<CEntity**>(ResolveKey(0x96A738));  // ms_visibleEntityList
    if (!list) return e ? e->AreaCode() : 0;
    for (int i = 0, n = std::min(Ref<int32_t>(0x96A7DC) /* ms_numVisibleEntities */, 32); i < n; ++i)
        if (list[i] == e) return (int8_t)Ref<int32_t>(0x96A734);  // ms_oldAreaCode
    return e->AreaCode();
}

// A script can show an interior with SET_AREA_VISIBLE alone and leave CJ's own area at 0: the game culls the map and the
// cars by area but no people (CRenderer::SetupEntityVisibility), so its CJ never minded. HEIST2 puts CJ into the dam's
// hall (area 17) so, the mod told the other games area 0, and the partner it moved there stood in the open desert in
// the middle of the dam (06.12). A cutscene shows its own interior while CJ waits elsewhere: CJ's own then.
int8_t PlayerArea(CEntity* me) {
    int8_t own = me ? me->AreaCode() : 0;
    int32_t shown = Ref<int32_t>(0xB72914);  // CGame::currArea
    if (own != 0 || shown <= 0 || shown > 127 || Ref<uint8_t>(0xB5F851)) return own;  // CCutsceneMgr::ms_running
    return (int8_t)shown;
}

void MarkModelNotNeeded(int model) {
    // CStreaming::SetModelIsDeletable
    if (IsValidModel(model)) Call<0x409C10>(model);
}

void* ModelInfoOf(int model) {
    if (model < 0 || model >= ModelCount()) return nullptr;
    return Ref<void*>(ModelInfoTable() + (uintptr_t)model * sizeof(void*));
}
static int ModelType(int model) {
    void* mi = ModelInfoOf(model);
    return mi ? CallVirtual<4, uint8_t>(mi) : 0;
}
bool IsValidModel(int model) { return ModelInfoOf(model) != nullptr; }
bool IsVehicleModel(int model) { return ModelType(model) == 6; }
bool IsPedModel(int model) { return ModelType(model) == 7; }
bool IsObjectModel(int model) { return IsValidModel(model) && !IsVehicleModel(model) && !IsPedModel(model); }

// Past the game's own types its table holds the skills' copies of its guns and then no weapon at all, so those stay
// out. A limit adjuster moves the table and adds weapons to it (issue #143: type 70 of fastman92's with ProperAddWeapons),
// and the game's own CWeaponInfo::GetWeaponInfo (0x743C60, which the adjuster corrects or replaces) says where: such a
// type counts when its entry has a slot and a weapon's model. With the table where the game has it nothing changes.
namespace {
uint32_t PoolSize(uintptr_t at, uint32_t own) {
    auto* pool = Ref<CPoolHeader*>(at);
    return pool && pool->size > 0 ? (uint32_t)pool->size : own;
}
bool SaveModel(int32_t id, char kind) {
    switch (kind) {
    case 'p': return IsPedModel(id);
    case 'v': return IsVehicleModel(id);
    case 'o': return IsObjectModel(id);
    default: return IsValidModel(id);
    }
}
bool SaveWeapon(int32_t type) { return WeaponInTable(type); }
}  // namespace

uint32_t ScriptVariables() {  // cached once read: one main.scm a run
    static uint32_t vars = 0;
    if (!vars) {
        const uint8_t* head = (const uint8_t*)addr::ScriptSpace;
        uint32_t v = 0;
        if (head[0] == 0x02 && head[1] == 0x00 && head[2] == 0x01) memcpy(&v, head + 3, 4);  // GOTO, an int32
        if (v >= 8 && v < 269000) vars = v;
    }
    return vars;
}

coop::save::Room SaveRoom() {
    coop::save::Room r;
#ifdef _WIN64
    // PC-format saves write script pointers as PC_SCRIPT_SPACE (0xA49960) + offset, not as this
    // process's ScriptSpace address: truncating addr::ScriptSpace made save::Check reject every
    // valid mission/base script save (2027-01-02 save-format audit).
    r.scriptSpaceAt = 0xA49960;
    r.varSpace = ScriptVariables();
    r.pedPool = PoolSize(addr::PedPool, r.pedPool);
    r.vehiclePool = PoolSize(addr::VehiclePool, r.vehiclePool);
    r.objectPool = PoolSize(addr::ObjectPool, r.objectPool);
    r.buildingPool = PoolSize(0xB74498, r.buildingPool);
    r.dummyPool = PoolSize(0xB744A0, r.dummyPool);
    r.enexPool = PoolSize(0x96A7D8, r.enexPool);
    r.stuntJumpPool = PoolSize(0xA9A888, r.stuntJumpPool);
    r.resources = 26316;
    r.iplSlots = 255;
    r.carGenerators = 500;
    r.tags = (uint32_t)std::max(0, Ref<int32_t>(0xA9AD70));
    r.garages = std::max(r.garages, (uint32_t)std::max(0, Ref<int32_t>(0x96C024)));
    r.navZones = std::max(r.navZones, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA3794)));
    r.zoneInfos = std::max(r.zoneInfos, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA1DE8)));
    r.mapZones = std::max(r.mapZones, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA1900)));
    r.dropsPickupObjects = false;
#else
    r.scriptSpaceAt = ImmAfter(0x5D5020, {0x8D, 0x8F}, addr::ScriptSpace);  // lea ecx, [edi + ScriptSpace] (CTheScripts::Load)
    // the loaded main.scm's first command: GOTO (02 00, an int32 01) past its variables; zeros before CTheScripts::Init
    const uint8_t* head = (const uint8_t*)r.scriptSpaceAt;
    uint32_t vars = 0;
    if (head[0] == 0x02 && head[1] == 0x00 && head[2] == 0x01) memcpy(&vars, head + 3, 4);
    r.varSpace = vars >= 8 && vars < r.scriptSpace ? vars : 0;
    r.pedPool = PoolSize(addr::PedPool, r.pedPool);
    r.vehiclePool = PoolSize(addr::VehiclePool, r.vehiclePool);
    r.objectPool = PoolSize(addr::ObjectPool, r.objectPool);
    r.buildingPool = PoolSize(0xB74498, r.buildingPool);
    r.dummyPool = PoolSize(0xB744A0, r.dummyPool);
    r.enexPool = PoolSize(0x96A7D8, r.enexPool);     // CEntryExitManager::mp_poolEntryExits
    r.stuntJumpPool = PoolSize(0xA9A888, r.stuntJumpPool);  // CStuntJumpManager::mp_poolStuntJumps
    // CStreaming::Load: mov esi, first info + 6 ... cmp esi, end (0x14 a model)
    uint32_t from = ImmAfter(0x5D29E2, {0xBE}, 0x8E4CC6), to = ImmAfter(0x5D2A0A, {0x81, 0xFE}, 0x9654B6);
    if (to > from && (to - from) % 0x14 == 0) r.resources = (to - from) / 0x14;
    r.iplSlots = ImmAfter(0x5D5514, {0x81, 0xFF}, 0x3400) / 0x34 - 1;            // CIplStore::Load: cmp edi, slots * 0x34
    r.carGenerators = ImmAfter(0x5D3A04, {0x66, 0x3D}, 500) & 0xFFFF;            // CTheCarGenerators::Load: cmp ax, count
    r.tags = (uint32_t)Ref<int32_t>(0xA9AD70);                                   // CTagManager::ms_numTags
    r.garages = std::max(r.garages, (uint32_t)std::max(0, Ref<int32_t>(0x96C024)));        // CGarages::NumGarages
    r.navZones = std::max(r.navZones, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA3794)));    // CTheZones' counts
    r.zoneInfos = std::max(r.zoneInfos, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA1DE8)));
    r.mapZones = std::max(r.mapZones, (uint32_t)std::max<int16_t>(0, Ref<int16_t>(0xBA1900)));
    if (ImmAfter(0x5D3E8C, {0x68}, 0) != 0xA972A0)  // CShopping::Load: push ms_bHasBought; moved, what is behind it is not known
        r.boughtItems = std::max(560u, Ref<uint32_t>(0xA9A310));                           // CShopping::ms_numBuyableItems
    r.dropsPickupObjects = Ref<uint16_t>(0x5D35BA) == 0x9090;  // app/patches
#endif
    r.model = SaveModel;
    r.weapon = SaveWeapon;
    return r;
}
std::vector<std::string> GarageNames() {
    std::vector<std::string> names;
    int32_t n = std::min<int32_t>((int32_t)Ref<int32_t>(game::ResolveKey(0x96C024)), 50);
    for (int32_t i = 0; i < n; ++i) {
        const char* name = (const char*)(game::ResolveKey(0x96C048) + (uintptr_t)i * GAME_CLASS_SIZE("CGarage", 0xD8) +
                                         GAME_FIELD_OFFSET("CGarage", "Name", 0x44));  // CGarage::m_anName
        names.emplace_back(name, strnlen(name, 8));
    }
    return names;
}

bool WeaponInTable(int type) {
    if (type >= 0 && type <= 46) return true;
#ifdef _WIN64
    static void* const weaponInfoBase = reinterpret_cast<void*>(binding::Symbol("?aWeaponInfo@@3PAVCWeaponInfo@@A"));
    static const bool moved = Call<0x743C60, void*>(0, 1) != weaponInfoBase;  // aWeaponInfo, by the standard skill
#else
    static const bool moved = Call<0x743C60, void*>(0, 1) != (void*)0xC8AAB8;  // aWeaponInfo, by the standard skill
#endif
    if (!moved || type < 0 || type > 0x7FFF) return false;                     // the game's index is 16 bits
    auto* info = Call<0x743C60, uint8_t*>(type, 1);
    if (!coop::mem::IsReadable(info, 0x70)) return false;  // past the end of the adjuster's table
    int model = Field<int32_t>(info, GAME_FIELD_OFFSET("CWeaponInfo", "m_modelId", 0x0C)), slot = Field<int32_t>(info, GAME_FIELD_OFFSET("CWeaponInfo", "m_nWeaponSlot", 0x14));  // CWeaponInfo: m_nModelId1, m_nSlot
    return slot >= 0 && slot < 13 && model > 0 && ModelType(model) == 4;       // MODEL_INFO_WEAPON
}
int WeaponModelId(int type) {
    if (type < 0 || type > 46) return -1;
    auto* info = Call<0x743C60, uint8_t*>(type, 1);
    if (!coop::mem::IsReadable(info, 0x70)) return -1;
    int model = Field<int32_t>(info, GAME_FIELD_OFFSET("CWeaponInfo", "m_modelId", 0x0C));  // CWeaponInfo: m_nModelId1
    return model > 0 ? model : -1;
}

// models\player.img's directory: CClothesBuilder::playerImg (0xBC12C0, CDirectory {entries, capacity, count}), read by
// CClothesBuilder::LoadCdDirectory (0x5A4190) at each build of a player. Before the first one it is empty: read here.
bool ClothesPieceKnown(uint32_t key, bool model) {
    constexpr uintptr_t kPlayerImg = 0xBC12C0;
    if (!key) return true;
#ifdef _WIN64
    auto* dir = reinterpret_cast<uint8_t*>(game::ResolveKey(kPlayerImg));
    auto count = [dir] { return game::Field<uint32_t>(dir, GAME_FIELD_OFFSET("CDirectory", "m_number", 0x08)); };
    if (!dir) return true;
    if (!count()) {  // CClothesBuilder::LoadCdDirectory is inlined in sa_modern
        static auto init = reinterpret_cast<void(__fastcall*)(void*, int, void*)>(
            game::binding::Symbol("?Init@CDirectory@@QEAAXHPEAX@Z"));
        static auto read = reinterpret_cast<void(__fastcall*)(void*, const char*)>(
            game::binding::Symbol("?ReadDirFile@CDirectory@@QEAAXPEBD@Z"));
        void* buf = reinterpret_cast<void*>(game::binding::Symbol("directoryBuffer"));
        if (init && read && buf) init(dir, 550, buf), read(dir, "MODELS\\PLAYER.IMG");
    }
    if (!count()) return true;
    uint32_t name = Call<0x53CF70, uint32_t>(key, model ? ".DFF" : ".TXD");  // CKeyGen::AppendStringToKey
    uint32_t pos = 0, size = 0;
    return CallMethod<0x5324D0, bool>(dir, name, &pos, &size);  // CDirectory::FindItem by key
#else
    if (!Ref<uint32_t>(kPlayerImg + 8)) Call<0x5A4190>();  // CClothesBuilder::LoadCdDirectory
    if (!Ref<uint32_t>(kPlayerImg + 8)) return true;       // no directory to look in: the game's own way
    uint32_t name = Call<0x53CF70, uint32_t>(key, model ? ".DFF" : ".TXD");  // CKeyGen::AppendStringToKey
    uint32_t pos = 0, size = 0;
    return CallMethod<0x5324D0, bool>((void*)kPlayerImg, name, &pos, &size);  // CDirectory::FindItem by key
#endif
}

int TakeOffUnknownClothes(CPedClothesDesc& d) {
    static int told = 0;
    for (int i = 0; i < 5; ++i)  // the body: torso, head, hands, legs, shoes
        if (!ClothesPieceKnown(d.modelKeys[i], true)) {
            if (told++ < 10) LOGW("Clothes: body model %d (%08X) is no piece of this game: the look is not put on", i, d.modelKeys[i]);
            return -1;
        }
    for (int t = 0; t < 4; ++t)
        if (!ClothesPieceKnown(d.textureKeys[t], false)) {
            if (told++ < 10) LOGW("Clothes: body texture %d (%08X) is no piece of this game: the look is not put on", t, d.textureKeys[t]);
            return -1;
        }
    int cut = 0;
    for (int i = 5; i < 10; ++i) {  // necklace, watch, glasses, hat, extra1: model i with texture 8 + i
        if (ClothesPieceKnown(d.modelKeys[i], true) && ClothesPieceKnown(d.textureKeys[8 + i], false)) continue;
        if (told++ < 10)
            LOGW("Clothes: accessory %d (model %08X, texture %08X) is no piece of this game: taken off", i, d.modelKeys[i], d.textureKeys[8 + i]);
        d.modelKeys[i] = d.textureKeys[8 + i] = 0;
        ++cut;
    }
    for (int t = 4; t <= 12; ++t) {  // the tattoos
        if (ClothesPieceKnown(d.textureKeys[t], false)) continue;
        if (told++ < 10) LOGW("Clothes: tattoo %d (texture %08X) is no piece of this game: taken off", t, d.textureKeys[t]);
        d.textureKeys[t] = 0;
        ++cut;
    }
    return cut;
}

// CJ's csplay and player have bones 301 and 302 where the upper arms are; the game's people have them 16-20 cm away on the
// chest, and the skin packs' 5-95 cm (four of the beta pack are rigged as CJ). The upper arm's matrix copied into them
// (CPed::ShoulderBoneRotation) pulls the chest up to the shoulders, so that turn is for a model rigged as CJ alone. (The
// skins crooked in the cutscenes on 11.11 had another cause: features/skins, HookSetCutsceneAnim.) Read from the skin's
// own bones at rest: its skin-to-bone matrices (right, up, at, pos; a bone's origin is -pos in its axes).
bool ShoulderHelpers(void* clump) {
    void* atomic = clump ? Call<0x734820, void*>(clump) : nullptr;                     // GetFirstAtomic
    void* skin = atomic ? Call<0x7C7550, void*>(Field<void*>(atomic, GAME_FIELD_OFFSET("RpAtomic", "geometry", 0x18))) : nullptr;  // RpSkinGeometryGetSkin(geometry)
    void* hier = skin ? Call<0x734A40, void*>(clump) : nullptr;                        // GetAnimHierarchyFromSkinClump
    auto* m = hier ? Call<0x7C7810, const float*>(skin) : nullptr;                     // RpSkinGetSkinToBoneMatrices
    int bones = m ? Call<0x7C77E0, int>(skin) : 0;                                     // RpSkinGetNumBones
    auto origin = [&](int bone, CVector& p) {
        int i = Call<0x7C51A0, int>(hier, bone);  // RpHAnimIDGetIndex: the skin's bones are in the hierarchy's order
        if (i < 0 || i >= bones) return false;
        const float* r = m + i * 16;
        p = {-(r[12] * r[0] + r[13] * r[1] + r[14] * r[2]), -(r[12] * r[4] + r[13] * r[5] + r[14] * r[6]),
             -(r[12] * r[8] + r[13] * r[9] + r[14] * r[10])};
        return true;
    };
    CVector arm, breast;
    for (auto [a, b] : {std::pair{22, 301}, std::pair{32, 302}})
        if (!origin(a, arm) || !origin(b, breast) || (arm - breast).Length() > 0.01f) return false;
    return true;
}

// CAnimManager::ms_aAnimAssocGroups (0x14 bytes each: the block, its associations) by the number of animgrp.dat's sets;
// block 0 is ped.ifp, read first (CAnimManager::LoadAnimFiles)
bool PedWalkGroup(int group) {
    if (group < 0 || group >= (int)Ref<uint32_t>(game::ResolveKey(0xB4EA28))) return false;  // ms_numAnimAssocDefinitions
    uintptr_t g = Ref<uintptr_t>(game::ResolveKey(0xB4EA34)) + (uintptr_t)group * GAME_CLASS_SIZE("CAnimBlendAssocGroup", 0x14);
    uintptr_t ped = AnimBlocksTable();
    return Ref<uintptr_t>(g) == ped &&
           Ref<void*>(g + GAME_FIELD_OFFSET("CAnimBlendAssocGroup", "m_aAssociationArray", 0x04)) &&
           Ref<uint8_t>(ped + GAME_FIELD_OFFSET("CAnimBlock", "m_loaded", 0x10));  // CAnimBlock::bLoaded
}
// ms_aAnimAssocDefinitions (0x30 bytes each on 32-bit, 0x38 on x86-64; the name first): the game's 118 and animgrp.dat's
// after them (man is 118, woman 129, skate 138), as many as ms_numAnimAssocDefinitions says
int WalkGroupByName(const char* name) {
    int n = std::min<int>((int)Ref<uint32_t>(game::ResolveKey(0xB4EA28)), 200);
    const int stride = GAME_CLASS_SIZE("CAnimManager::AnimAssocDefinition", 0x30);
    for (int i = 0; name && *name && i < n; ++i)
        if (!_strnicmp((const char*)(game::ResolveKey(0x8AA5A8) + (uintptr_t)i * stride), name, 16)) return i;
    return -1;
}

void WorldAdd(CEntity* e) { Call<0x563220>(e); }

bool GarageIsPointInside(const void* g, const CVector& p) {
    if (!g) return false;
    const auto RF = [&](int off) { return Field<float>(g, off); };
    const float baseX = RF(GAME_FIELD_OFFSET("CGarage", "BaseX", 0x00));
    const float baseY = RF(GAME_FIELD_OFFSET("CGarage", "BaseY", 0x04));
    const float baseZ = RF(GAME_FIELD_OFFSET("CGarage", "BaseZ", 0x08));
    const float ceilingZ = RF(GAME_FIELD_OFFSET("CGarage", "CeilingZ", 0x1C));
    if (p.z < baseZ || p.z > ceilingZ) return false;
    const float d1x = RF(GAME_FIELD_OFFSET("CGarage", "Delta1X", 0x0C));
    const float d1y = RF(GAME_FIELD_OFFSET("CGarage", "Delta1Y", 0x10));
    const float d1len = RF(GAME_FIELD_OFFSET("CGarage", "Delta1Length", 0x20));
    float dot = (p.x - baseX) * d1x + (p.y - baseY) * d1y;
    if (dot < 0.0f || dot > d1len) return false;
    const float d2x = RF(GAME_FIELD_OFFSET("CGarage", "Delta2X", 0x14));
    const float d2y = RF(GAME_FIELD_OFFSET("CGarage", "Delta2Y", 0x18));
    const float d2len = RF(GAME_FIELD_OFFSET("CGarage", "Delta2Length", 0x24));
    dot = (p.x - baseX) * d2x + (p.y - baseY) * d2y;
    return dot >= 0.0f && dot <= d2len;
}

bool EntryExitIsInArea(const void* enex, const CVector& p) {
    if (!enex) return false;
    const float* r = &Field<float>(enex, GAME_FIELD_OFFSET("CEntryExit", "rect", 0x08));
    const float left = r[0], top = r[1], right = r[2], bottom = r[3];
    const float pz = Field<float>(enex, GAME_FIELD_OFFSET("CEntryExit", "pz", 0x18));
    const float prot = Field<float>(enex, GAME_FIELD_OFFSET("CEntryExit", "prot", 0x1C));
    auto inside = [&](float x, float y) { return x >= left && x <= right && y >= bottom && y <= top; };
    if (fabsf(p.z - pz) >= 1.0f) return false;
    if (prot == 0.0f) return inside(p.x, p.y);
    const float cx = left + (right - left) * 0.5f, cy = bottom + (top - bottom) * 0.5f;
    const float rx = p.x - cx, ry = p.y - cy;
    const float c = cosf(prot), s = sinf(prot);
    const float x = rx * c - ry * s + cx, y = rx * s + ry * c + cy;
    return inside(x, y);
}

void SetEntityPosition(CEntity* e, const CVector& pos) {
    if (!e) return;
    e->SetPositionRaw(pos);
    CallMethod<0x446F90>(e);  // CEntity::UpdateRW
    CallMethod<0x532B00>(e);  // CEntity::UpdateRwFrame
}

bool WorldToScreen(const CVector& world, float& sx, float& sy, float& depth) {
    RwV3d in{world.x, world.y, world.z}, out{};
    float w = 0, h = 0;
    // CSprite::CalcScreenCoors(const RwV3d& in, RwV3d* out, float* w, float* h, bool checkMaxVisible, bool checkMinVisible)
    // clip checks disabled: CDraw near/far values are not valid at the end of the frame; depth is checked here
    Call<0x70CE30, bool>(&in, &out, &w, &h, false, false);
    sx = out.x;
    sy = out.y;
    depth = out.z;
    return out.z > 1.0f && out.z < 1000.0f;
}
void WorldRemove(CEntity* e) { Call<0x563280>(e); }

CVector DoorSpot(void* enex) {
    const float* r = &Ref<float>((uintptr_t)enex + GAME_FIELD_OFFSET("CEntryExit", "rect", 0x08));  // CEntryExit::m_recEntrance
    return CVector{(r[0] + r[2]) * 0.5f, (r[1] + r[3]) * 0.5f, Ref<float>((uintptr_t)enex + GAME_FIELD_OFFSET("CEntryExit", "pz", 0x18))};  // m_fEntranceZ
}

void* StreetDoorOf(int area, const CVector& inside, const CVector& hint) {
    auto* pool = Ref<CPoolHeader*>(0x96A7D8);  // CEntryExitManager::mp_poolEntryExits
    void* best = nullptr;
    float bestD = 1e30f;
    for (int i = 0; area != 0 && pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        uintptr_t e = (uintptr_t)pool->objects + (uintptr_t)i * GAME_CLASS_SIZE("CEntryExit", 0x3C);
        uintptr_t link = Ref<uintptr_t>(e + GAME_FIELD_OFFSET("CEntryExit", "pLink", 0x38));  // m_pLink: the door on the other side
        if (Ref<int8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) != 0 || !link || Ref<int8_t>(link + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) != area) continue;  // m_nArea: on the street
        CVector in = DoorSpot((void*)link);
        if ((in - inside).Length2D() > 150.0f) continue;  // another building of that area
        float d = (DoorSpot((void*)e) - hint).Length2D();
        if (d < bestD) bestD = d, best = (void*)e;
    }
    return best;
}

void LightArea(int area, const CVector& pos) {
    int sky = 0;
    float best = 150.0f * 150.0f;
    auto* pool = Ref<CPoolHeader*>(0x96A7D8);  // CEntryExitManager::mp_poolEntryExits, CEntryExit 0x3C bytes
    for (int i = 0; area != 0 && pool && i < pool->size; ++i) {
        uintptr_t e = (uintptr_t)pool->objects + (uintptr_t)i * GAME_CLASS_SIZE("CEntryExit", 0x3C);
        if (pool->byteMap[i] < 0 || Ref<int8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "areacode", 0x32)) != area) continue;  // m_nArea: the door is in this interior
        const float* r = &Ref<float>(e + GAME_FIELD_OFFSET("CEntryExit", "rect", 0x08));  // m_recEntrance
        float dx = (r[0] + r[2]) * 0.5f - pos.x, dy = (r[1] + r[3]) * 0.5f - pos.y;
        if (dx * dx + dy * dy < best) best = dx * dx + dy * dy, sky = Ref<uint8_t>(e + GAME_FIELD_OFFSET("CEntryExit", "extracol", 0x33));  // m_nSkyColor
    }
    if (sky) Call<0x55FEC0>(sky - 1, false);  // CTimeCycle::StartExtraColour
    else Call<0x55FF20>(false);              // CTimeCycle::StopExtraColour
}

}  // namespace game
