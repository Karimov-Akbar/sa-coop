#include "common/lib/save/SaveCheck.h"

#include <cstring>
#include <set>

#include "common/lib/util/Util.h"

namespace coop::save {

namespace {

// The blocks in the order GenericLoad reads them. Every read below mirrors one of the game's, size for size: the format
// is the game's own (1.0 US), checked against its loaders' code (0x5D17B0 and the ones it calls) and against 219 real
// saves of this computer, which all walk to their padding.
const char* const kBlocks[28] = {"simple variables", "scripts", "pools", "garages", "game logic", "paths", "pickups",
                                 "phone", "restarts", "radar", "zones", "gangs", "car generators", "ped generators",
                                 "audio objects", "player info", "stats", "set pieces", "streaming", "ped types", "tags",
                                 "IPLs", "shopping", "gang wars", "stunt jumps", "entry exits", "radio", "3D markers"};

// arrays of the game that have no variable size
constexpr int32_t kDeathPoints = 16, kNodeSwitches = 64, kRestarts = 10, kRadarTraces = 175;
constexpr int32_t kGangs = 10, kPlates = 15, kSetPieces = 210;
constexpr int32_t kPriceModifiers = 20, kEnexStack = 4, kPickups = 620;

class Walk {
public:
    Walk(const std::vector<uint8_t>& d, const Room& room, std::vector<size_t>* blocks) : m_d(d), m_room(room), m_blocks(blocks) {}

    std::string Run() {
        for (m_block = 0; m_block < 28 && m_err.empty(); ++m_block) {
            const uint8_t* tag = Take(5);
            if (tag && memcmp(tag, "BLOCK", 5) != 0) Bad("no block here");
            if (!m_err.empty()) break;
            if (m_blocks) m_blocks->push_back(m_at);
            switch (m_block) {
            case 0: SimpleVariables(); break;
            case 1: Scripts(); break;
            case 2: Pools(); break;
            case 3: Garages(); break;
            case 4: GameLogic(); break;
            case 5: Paths(); break;
            case 6: Pickups(); break;
            case 8: Restarts(); break;
            case 9: Radar(); break;
            case 10: Zones(); break;
            case 11: Gangs(); break;
            case 12: CarGenerators(); break;
            case 15: Take(4 + 0x28); break;
            case 16: Take(0x148 + 0x37C + 0x80 + 8 + 0x38 + 0x190 + 128); break;
            case 17: SetPieces(); break;
            case 18: Streaming(); break;
            case 19: Take(32 * 5 * 4); break;
            case 20: Tags(); break;
            case 21: Take(4 + (size_t)m_room.iplSlots); break;
            case 22: Shopping(); break;
            case 23: GangWars(); break;
            case 24: Count<int32_t>(m_room.stuntJumpPool, "stunt jumps", 0x44); break;
            case 25: EntryExits(); break;
            case 26: Take(14 * 272 + 28); break;
            case 27: Take(5 * 0x1C); break;
            default: break;  // 7, 13, 14: nothing past the tag
            }
        }
        return m_err;
    }

private:
    const std::vector<uint8_t>& m_d;
    const Room& m_room;
    std::vector<size_t>* m_blocks;
    size_t m_at = 0;
    int m_block = -1;
    std::string m_err;

    void Bad(const std::string& what) {
        if (m_err.empty())
            m_err = Format("%s (block %d, %s, byte %u)", what.c_str(), m_block, m_block >= 0 && m_block < 28 ? kBlocks[m_block] : "-",
                           (unsigned)m_at);
    }
    const uint8_t* Take(size_t n) {
        if (!m_err.empty()) return nullptr;
        if (n > m_d.size() - m_at) {
            Bad("the save ends");
            return nullptr;
        }
        const uint8_t* p = m_d.data() + m_at;
        m_at += n;
        return p;
    }
    template <class T>
    T Get() {
        T v{};
        if (const uint8_t* p = Take(sizeof v)) memcpy(&v, p, sizeof v);
        return v;
    }
    template <class T>
    static T At(const uint8_t* p, size_t off) {
        T v;
        memcpy(&v, p + off, sizeof v);
        return v;
    }
    // a count the game loops over with an array of max behind it: the count, then that many records of the size
    template <class T>
    int64_t Count(int64_t max, const char* what, size_t record) {
        int64_t n = (int64_t)Get<T>();
        if (n < 0 || n > max) {
            Bad(Format("%lld %s of %lld", (long long)n, what, (long long)max));
            return 0;
        }
        Take((size_t)n * record);
        return n;
    }
    bool Model(int32_t id, char kind) const { return m_room.model ? m_room.model(id, kind) : id >= 0 && id < 20000; }
    bool Weapon(int32_t type) const { return m_room.weapon ? m_room.weapon(type) : type >= 0 && type <= 46; }
    // a handle of a pool (index << 8 | counter), or -1
    static bool Handle(int32_t h, uint32_t pool) { return h == -1 || (h >= 0 && (uint32_t)(h >> 8) < pool); }

    void SimpleVariables() {
        const uint8_t* s = Take(0x138);
        // FrontEndMenuManager.m_nTargetBlipIndex: CRadar::ClearBlip clears the trace its low half names
        if (s && At<int32_t>(s, 0x130) && (At<uint32_t>(s, 0x130) & 0xFFFF) >= (uint32_t)kRadarTraces) Bad("the map target's blip");
    }

    // a place in this game's own main.scm: past the variables the save writes, in the script space
    bool InCode(uint32_t offset) const { return offset >= m_room.varSpace && offset < m_room.scriptSpace; }

    void Scripts() {
        uint32_t vars = Get<uint32_t>();
        if (!m_room.varSpace || m_room.varSpace > m_room.scriptSpace) return Bad("this game's main.scm is not known");
        if (vars > m_room.varSpace) return Bad(Format("%u bytes of script variables, main.scm has %u", vars, m_room.varSpace));
        Take(vars);
        for (int i = 0; i < 70; ++i) {  // CScriptsForBrains: the streamed script is asked of the streaming by its id
            const uint8_t* b = Take(0x14);
            if (b && At<int16_t>(b, 0) != -1 && (At<int16_t>(b, 0) < 0 || (uint32_t)At<int16_t>(b, 0) >= m_room.streamedScripts))
                return Bad("a script brain's script");
        }
        Take(8);  // OnAMissionFlag, LastMissionPassedTime
        for (int i = 0; i < 25; ++i) {  // BuildingSwapArray: a building of the pool gets the new model (0x5D50CA)
            uint32_t type = Get<uint32_t>(), ref = Get<uint32_t>();
            int32_t now = Get<int32_t>(), was = Get<int32_t>();
            if (type == 2 && (ref == 0 || ref > m_room.buildingPool || !Model(now, '*') || !Model(was, '*'))) return Bad("a building swap");
        }
        for (int i = 0; i < 20; ++i) {  // InvisibilitySettingArray: the entity of the pool loses its flags (0x5D51F2)
            uint32_t type = Get<uint32_t>(), ref = Get<uint32_t>();
            uint32_t pool = type == 2 ? m_room.buildingPool : type == 3 ? m_room.objectPool : type == 4 ? m_room.dummyPool : 0;
            if (pool && (ref == 0 || ref > pool)) return Bad("an invisible entity");
        }
        Take(20 * 4);  // VehicleModelsBlockedByScript: compared only
        for (int i = 0; i < 10 * 2; ++i)  // ScriptConnectLodsObjects: objects' handles
            if (!Handle(Get<int32_t>(), m_room.objectPool)) return Bad("a LOD link");
        for (int i = 0; i < 8; ++i) {  // ScriptAttachedAnimGroups: the model's info gets the IFP's name (0x474800)
            const uint8_t* g = Take(0x14);
            if (!g) return;
            int32_t model = At<int32_t>(g, 0);
            if (model != -1 && (!Model(model, 'p') || !memchr(g + 4, 0, 16))) return Bad("an anim group of a model");
        }
        Take(2 + 4 + 4 + 2 + 2 + 4);
        uint32_t scripts = Get<uint32_t>();
        if (scripts > m_room.scriptsArray) return Bad(Format("%u running scripts of %u", scripts, m_room.scriptsArray));
        std::set<uint16_t> slots;
        for (uint32_t i = 0; i < scripts && m_err.empty(); ++i) {
            uint16_t slot = Get<uint16_t>();  // StartNewScript(0, slot) takes that one of ScriptsArray: null when it is not idle
            if (slot >= m_room.scriptsArray || !slots.insert(slot).second) return Bad("a running script's slot");
            const uint8_t* s = Take(0xE0);  // CRunningScript as it was, its list links kept
            if (!s) return;
            uint32_t base = At<uint32_t>(s, 0x10);
            int32_t skip = At<int32_t>(s, 0xD8);
            uint32_t baseAt = base - m_room.scriptSpaceAt;  // wraps far past the space when below it
            bool baseIn = base == 0 || (base >= m_room.scriptSpaceAt && InCode(baseAt));
            // UpdatePC: a cutscene's skip is ScriptSpace + it, or base + -it (0x469FF2 area)
            bool skipIn = skip == 0 || (skip > 0 && InCode((uint32_t)skip)) ||
                          (skip < 0 && skip != INT32_MIN && base && InCode(baseAt + (uint32_t)-skip));
            if (At<uint16_t>(s, 0x38) > 8 || !baseIn || !skipIn) return Bad("a running script's state");
            uint32_t ip = Get<uint32_t>();  // its place: an offset in ScriptSpace (0x5D534F)
            if (!InCode(ip)) return Bad("a running script's place");
            for (int k = 0; k < 8; ++k) {  // its stack of returns: none, or places in the code too
                uint32_t back = Get<uint32_t>();
                if (back && !InCode(back)) return Bad("a running script's return");
            }
        }
    }

    void Pools() {
        int32_t peds = Get<int32_t>();
        if (peds < 0 || (uint32_t)peds > m_room.pedPool) return Bad(Format("%d player peds", peds));
        std::set<int32_t> slots;
        for (int32_t i = 0; i < peds && m_err.empty(); ++i) {
            int32_t ref = Get<int32_t>();
            Get<int32_t>();  // the model: CPlayerPed(0) takes CJ's
            int32_t type = Get<int32_t>();
            // only the player is loaded: of another type the game calls Load of a ped it did not make (0x5D2DDD)
            if (type != 0) return Bad(Format("a ped of type %d", type));
            if (ref < 0 || (uint32_t)(ref >> 8) >= m_room.pedPool || !slots.insert(ref >> 8).second) return Bad("a ped's handle");
            Take(4);
            const uint8_t* p = Take(0x18C);  // CPedSaveStructure, read by 0x5D44B0
            if (!p) return;
            for (int w = 0; w < 13; ++w) {
                int32_t gun = At<int32_t>(p, 0x14 + w * 0x1C);
                if (gun && !Weapon(gun)) return Bad(Format("a weapon of type %d", gun));
            }
            int8_t slot = At<int8_t>(p, 0x181);
            uint8_t style = p[0x188];
            int32_t exit = At<int32_t>(p, 0x184);
            if (slot < -1 || slot > 12 || style < 4 || style > 16 || (exit != -1 && (exit < 0 || (uint32_t)exit >= m_room.enexPool)))
                return Bad("the player's weapon slot, fighting style or door");
            Take(4);
            const uint8_t* d = Take(0x84);  // CPlayerPedDataSaveStructure: the low bytes are taken
            if (d && (d[4] > 6 || d[0x80] > 12)) return Bad("the player's wanted level or chosen weapon");
        }
        slots.clear();
        int32_t objects = Get<int32_t>();
        if (objects < 0 || (uint32_t)objects > m_room.objectPool) return Bad(Format("%d objects", objects));
        for (int32_t i = 0; i < objects && m_err.empty(); ++i) {
            int32_t ref = Get<int32_t>(), model = Get<int32_t>();
            if (ref < 0 || (uint32_t)(ref >> 8) >= m_room.objectPool || !slots.insert(ref >> 8).second || !Model(model, 'o'))
                return Bad("an object's handle or model");
            Take(4 + 0x30);
        }
    }

    void Garages() {
        int32_t garages = Get<int32_t>();
        if (garages < 0 || (uint32_t)garages > m_room.garages) return Bad(Format("%d garages of %u", garages, m_room.garages));
        Take(3 + 12 + 16 + 4);
        for (int i = 0; i < 20 * 4; ++i) {  // CStoredCar: RestoreCar asks for the model and puts the parts on
            const uint8_t* c = Take(0x40);
            if (!c) return;
            uint16_t model = At<uint16_t>(c, 0x12);
            if (model && !Model(model, 'v')) return Bad("a stored car's model");
            for (int k = 0; model && k < 15; ++k) {
                int16_t part = At<int16_t>(c, 0x14 + k * 2);
                if (part != 0 && part != -1 && !Model(part, '*')) return Bad("a stored car's part");
            }
        }
        Take((size_t)garages * 0x50);
    }

    void GameLogic() {
        int32_t points = Get<int32_t>();
        if (points < 0 || points > kDeathPoints) return Bad(Format("%d death start points of %d", points, kDeathPoints));
        Take(1 + 1 + 1 + 4 + (size_t)points * 16);
    }

    void Paths() { Count<uint32_t>(kNodeSwitches, "node switches", 0x1C); }

    // Fastman92's limit adjuster writes the block itself when it moved the pickups: char[28] "fastman92_pickups",
    // u32 (0xFE), "VER2", u32 count, count x 46 bytes, then the game's own tail (2 + 1 + 20 * 4) and 4 more of its own.
    // Read off saves of 16-19.12 (its loader is not open): another version, or a count past this game's array, is refused.
    bool AdjusterPickups() {
        static const char kName[] = "fastman92_pickups";
        if (m_d.size() - m_at < 0x28 || memcmp(m_d.data() + m_at, kName, sizeof(kName)) != 0) return false;
        if (!m_room.adjusterPickups) return Bad("a limit adjuster's pickups, and this game has none"), true;
        const uint8_t* h = Take(0x28);
        if (memcmp(h + 0x20, "VER2", 4) != 0) return Bad("a limit adjuster's pickups of an unknown version"), true;
        uint32_t n = At<uint32_t>(h, 0x24);
        if (n > m_room.adjusterPickups) return Bad(Format("%u pickups of %u", n, m_room.adjusterPickups)), true;
        Take((size_t)n * 46);
        Take(2 + 1 + 20 * 4 + 4);
        return true;
    }

    void Streaming() {
        static const char kName[] = "fastman92_modelFlags";  // 20 letters, no end zero in the save
        if (m_d.size() - m_at < 25 || memcmp(m_d.data() + m_at, kName, 20) != 0) return (void)Take(m_room.resources);
        if (!m_room.adjusterResources) return Bad("a limit adjuster's streaming block, and this game has none");
        const uint8_t* h = Take(25);
        if (h[20] != 1) return Bad("a limit adjuster's streaming block of an unknown version");
        uint32_t n = At<uint32_t>(h, 21);
        if (n > m_room.adjusterResources) return Bad(Format("%u resources of %u", n, m_room.adjusterResources));
        Take(n);
    }

    void Pickups() {
        if (AdjusterPickups()) return;
        for (int i = 0; i < kPickups && m_err.empty(); ++i) {
            const uint8_t* p = Take(0x20);
            if (!p) return;
            // the object of an unused one is kept as it was (0x5D35BA), unless the mod's patch drops it: a pointer of the
            // other game
            if (!m_room.dropsPickupObjects && p[0x1C] == 0 && At<uint32_t>(p, 4)) return Bad("an unused pickup's object");
            if (p[0x1C] != 0 && !Model(At<int16_t>(p, 0x18), '*')) return Bad("a pickup's model");
        }
        Take(2 + 1 + 20 * 4);
    }

    void Restarts() {
        Count<uint16_t>(kRestarts, "hospital restarts", 20);
        Count<uint16_t>(kRestarts, "police restarts", 20);
        Take(1 + 12 + 1 + 1 + 12 + 4 + 4 + 12 + 4 + 4);
    }

    void Radar() {
        for (int i = 0; i < kRadarTraces; ++i) {  // a door's index becomes a pointer into the pool (0x5D53E4)
            const uint8_t* t = Take(0x28);
            if (t && At<uint32_t>(t, 0x20) && At<uint32_t>(t, 0x20) - 1 >= m_room.enexPool) return Bad("a blip's door");
        }
    }

    void Zones() {
        Take(4);
        uint16_t nav = Get<uint16_t>(), infos = Get<uint16_t>(), map = Get<uint16_t>();
        if (nav > m_room.navZones || infos > m_room.zoneInfos || map > m_room.mapZones) return Bad(Format("zones %u, %u, %u", nav, infos, map));
        for (int i = 0; i < nav + infos + map && m_err.empty(); ++i) {
            if (i >= nav && i < nav + infos) {
                Take(0x11);
                continue;
            }
            const uint8_t* z = Take(0x20);  // CZone: its info's index (gang strengths are written through it)
            if (z && (At<int16_t>(z, 0x1C) < 0 || (uint32_t)At<int16_t>(z, 0x1C) >= m_room.zoneInfos)) return Bad("a zone's info");
        }
        Take(100 + 4);
    }

    void Gangs() {
        for (int i = 0; i < kGangs; ++i) {
            const uint8_t* g = Take(0x10);
            for (int k = 0; g && k < 3; ++k)
                if (At<int32_t>(g, 4 + k * 4) && !Weapon(At<int32_t>(g, 4 + k * 4))) return Bad("a gang's weapon");
        }
    }

    void CarGenerators() {
        uint32_t count = Get<uint32_t>();
        if (count > m_room.carGenerators) return Bad(Format("%u car generators of %u", count, m_room.carGenerators));
        Take(2);
        for (uint32_t i = 0; i < count && m_err.empty(); ++i) {
            if (Get<uint16_t>() >= m_room.carGenerators) continue;  // the game skips it without its record
            const uint8_t* g = Take(0x20);
            if (!g) return;
            // a model, -1 for any, or minus the one it made last (CCarGenerator::DoInternalProcessing)
            int16_t model = At<int16_t>(g, 0);
            bool modelOk = model == -1 || Model(model < 0 ? -model : model, 'v');
            if (!modelOk || !Handle(At<int16_t>(g, 0x18), m_room.vehiclePool)) return Bad("a car generator's model or car");
        }
        Count<uint32_t>(kPlates, "plates", 0);
        Take(15 * 0x10);
    }

    void SetPieces() {
        uint32_t n = Get<uint32_t>();
        if (n > (uint32_t)kSetPieces) return Bad(Format("%u set pieces of %d", n, kSetPieces));
        Take(kSetPieces * 0x20);
    }

    void Tags() {
        uint32_t own = Get<uint32_t>();  // the game writes over it and reads its own count of bytes (0x5D3DA0)
        if (own != m_room.tags) return Bad(Format("%u tags in the save, %u in this game", own, m_room.tags));
        Take(m_room.tags);
    }

    void Shopping() {
        Count<uint32_t>(kPriceModifiers, "price modifiers", 8);
        Count<uint32_t>(m_room.boughtItems, "bought items", 1);
    }

    void GangWars() {
        Take(4);
        const uint8_t* g = Take(0x58);  // CGangWarsSaveStructure::Extract makes pointers of the zones' indices
        if (!g) return;
        uint32_t info = At<uint32_t>(g, 12), nav = At<uint32_t>(g, 16), gang1 = At<uint32_t>(g, 32), gang2 = At<uint32_t>(g, 36);
        int32_t blip = At<int32_t>(g, 72);
        if ((info != 0xFFFFFFFF && info >= m_room.zoneInfos) || (nav != 0xFFFFFFFF && nav >= m_room.navZones) ||
            gang1 >= (uint32_t)kGangs || gang2 >= (uint32_t)kGangs || (blip && (uint32_t)(blip & 0xFFFF) >= (uint32_t)kRadarTraces))
            Bad("the gang war");
    }

    void EntryExits() {
        uint32_t stack = Get<uint32_t>();
        if (stack > (uint32_t)kEnexStack) return Bad(Format("%u doors on the stack", stack));
        for (uint32_t i = 0; i < stack; ++i)
            if (Get<uint16_t>() >= m_room.enexPool) return Bad("a door on the stack");
        for (int16_t door = Get<int16_t>(); door != -1 && m_err.empty(); door = Get<int16_t>()) {
            Take(2);
            int16_t link = Get<int16_t>();
            if (door < 0 || (uint32_t)door >= m_room.enexPool || (link != -1 && (link < 0 || (uint32_t)link >= m_room.enexPool)))
                return Bad("a door or its pair");
        }
    }
};

}  // namespace

std::string Check(const std::vector<uint8_t>& save, const Room& room, std::vector<size_t>* blocks) {
    if (blocks) blocks->clear();
    return Walk(save, room, blocks).Run();
}

bool DropGarages(std::vector<uint8_t>& save, const Room& room, const std::vector<std::string>& own, std::vector<uint8_t>& kept) {
    constexpr size_t kBeforeRecords = 4 + 3 + 12 + 16 + 4 + 20 * 4 * 0x40, kRecord = 0x50, kName = 0x44;  // as Walk::Garages
    std::vector<size_t> blocks;
    Check(save, room, &blocks);
    if (blocks.size() != 4 || own.empty() || own.size() > room.garages) return false;  // it stops at the garages, the block 3
    int32_t count = 0;
    size_t records = blocks[3] + kBeforeRecords;
    if (blocks[3] + 4 <= save.size()) memcpy(&count, save.data() + blocks[3], 4);
    if (count <= (int32_t)room.garages || count > 255 || records + count * kRecord + 4 > save.size()) return false;
    std::vector<uint8_t> left, which;
    for (int i = 0; i < count && which.size() < own.size(); ++i) {
        const uint8_t* r = save.data() + records + i * kRecord;
        const char* name = (const char*)r + kName;
        if (std::string(name, strnlen(name, 8)) != own[which.size()]) continue;
        left.insert(left.end(), r, r + kRecord);
        which.push_back((uint8_t)i);
    }
    if (which.size() != own.size()) return false;
    std::vector<uint8_t> out(save.begin(), save.begin() + records);
    int32_t now = (int32_t)which.size();
    memcpy(out.data() + blocks[3], &now, 4);
    out.insert(out.end(), left.begin(), left.end());
    out.insert(out.end(), save.begin() + records + count * kRecord, save.end() - 4);
    out.resize(save.size() - 4);  // the file's size stays; the game reads nothing of its end
    uint32_t sum = 0;             // the last 4 bytes: the sum of the rest (CGenericGameStorage::CheckDataNotCorrupt)
    for (uint8_t b : out) sum += b;
    out.insert(out.end(), (const uint8_t*)&sum, (const uint8_t*)&sum + 4);
    save = std::move(out);
    kept = std::move(which);
    return true;
}

}  // namespace coop::save
