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
    // CTagManager::ms_numTags: the game reads that many bytes of the tags' block, whatever the save says it holds. The
    // save's own count must be the same, else the game would read the next blocks elsewhere than this check does.
    uint32_t tags = 100;
    // A model of this game: 'p' a person, 'v' a vehicle, 'o' an object (known, neither), '*' any known one.
    // Null: anything from 0 to 19999.
    bool (*model)(int32_t id, char kind) = nullptr;
    bool (*weapon)(int32_t type) = nullptr;  // a weapon type of this game's table; null: 0-46
};

// Walks the save as the game reads it, block by block. Empty when everything the game would take from it stays inside
// its arrays, pools and script space; else what is wrong and where (for the log).
// blocks, when given, gets where each block's data starts (for the tests).
std::string Check(const std::vector<uint8_t>& save, const Room& room, std::vector<size_t>* blocks = nullptr);

}  // namespace coop::save
