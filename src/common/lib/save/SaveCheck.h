#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::save {

// The game's loader (CGenericGameStorage::GenericLoad, 0x5D17B0) takes a save's counts, sizes, pool handles, indices,
// models and script offsets as they are: the size of the script variables is copied into CTheScripts::ScriptSpace with
// no bound (0x5D4FD0), a count of garages, zones, restart points or shop items runs past its array, a handle puts an
// object or the player outside its pool, a weapon type reads a weapon's info past its table and asks the streaming for
// a model past its own. A world from another player's game is checked with this before the game reads it (the security
// check of 09.12.2026: a host from the list of open games could write over the game's memory of whoever joined).

// What the loading game holds. The defaults are the game's own (1.0 US without a limit adjuster); the mod fills in the
// pools and the loops it reads from the running game.
struct Room {
    uint32_t scriptSpaceAt = 0xA49960, scriptSpace = 269000;  // CTheScripts::ScriptSpace: a script's base must lie in it
    // The variables of this game's main.scm (the target of its first GOTO): the save's must fit in them, its code lies
    // past them, and a running script's place must be in that code. 0 = not known: the save is refused. (The security
    // check of 09.12: a save could write its own bytes over main.scm's code, or set a script going in its variables:
    // with CLEO a script calls any function of Windows.)
    uint32_t varSpace = 0;
    uint32_t scriptsArray = 96;     // CTheScripts::ScriptsArray
    uint32_t streamedScripts = 86;  // ids of script.img past the first SCM resource
    uint32_t pedPool = 140, objectPool = 350, buildingPool = 13000, dummyPool = 2500, vehiclePool = 110;
    uint32_t enexPool = 400, stuntJumpPool = 256;
    uint32_t resources = 26316;     // CStreaming::Load reads a byte for each (0x5D29E0)
    uint32_t iplSlots = 255;        // CIplStore::Load reads a byte for each slot from the first (0x5D54A0)
    uint32_t carGenerators = 500;   // CTheCarGenerators::Load reads only the ones below (0x5D3A04)
    // Arrays no loader bounds: the game's own sizes, or what this game already holds in them when that is more (a build
    // of another map with a limit adjuster has 53 garages, and its players' worlds fit each other).
    uint32_t garages = 50, navZones = 380, zoneInfos = 380, mapZones = 39;
    // CShopping::ms_bHasBought is 560 bytes, and a modded shopping.dat has more items: a save made with one holds 578,
    // the game loads it, and the check of 0.3.6 refused it (issue #218). The bytes past the array go into
    // ms_statModifiers behind it (560 x 4: which stat an item changes and by how much, a signed byte each, no pointers),
    // so up to that array's end they harm nothing.
    uint32_t boughtItems = 560 + 560 * 4;
    // CTagManager::ms_numTags: the game reads that many bytes of the tags' block, whatever the save says it holds. The
    // save's own count must be the same, else the game would read the next blocks elsewhere than this check does.
    uint32_t tags = 100;
    // A limit adjuster's pickups (fastman92's "Pickups = 1020": the array moved, CPickups::Save and Load its own).
    // 0: the game's own 620, saved as the game does. Else how many that game holds: the save's pickups block is then the
    // adjuster's ("fastman92_pickups", VER2: a count and that many records of 46 bytes), walked as such. One of the game's
    // own format is taken as before (the adjuster reads those too).
    uint32_t adjusterPickups = 0;
    // The limit adjuster reads the streaming block itself (CStreaming::Load's loop is its own): the block is then
    // its "fastman92_modelFlags" (u8 version 1, u32 count, count bytes). 0: the game's own loader. Else this game's count
    // of resources as the adjuster set it, with some room (game::SaveRoom): a block of more is refused.
    uint32_t adjusterResources = 0;
    // Whether this game's CPickups::Load drops the object of an unused pickup (app/patches). Its own code keeps it, a
    // pointer of the other game: an honest save of a modded game had one, and the check of 0.3.6 refused it (issue #218).
    bool dropsPickupObjects = false;
    // A model of this game: 'p' a person, 'v' a vehicle, 'o' an object (known, neither), '*' any known one.
    // Null: anything from 0 to 19999.
    bool (*model)(int32_t id, char kind) = nullptr;
    bool (*weapon)(int32_t type) = nullptr;  // a weapon type of this game's table; null: 0-46
};

// Walks the save as the game reads it, block by block. Empty when everything the game would take from it stays inside
// its arrays, pools and script space; else what is wrong and where (for the log).
// blocks, when given, gets where each block's data starts (for the tests).
std::string Check(const std::vector<uint8_t>& save, const Room& room, std::vector<size_t>* blocks = nullptr);

// The host's mods may give its world garages this game has not: two lines of the game's own map have no name and are no
// garages, and a mod that mends them makes 52 of 50 (23.12). own: this game's garages by name, in its order. When the
// save has all of them in that order and some more between, those are taken out, and kept says which of the save's each of
// ours was. False: nothing was done.
bool DropGarages(std::vector<uint8_t>& save, const Room& room, const std::vector<std::string>& own, std::vector<uint8_t>& kept);

}  // namespace coop::save
