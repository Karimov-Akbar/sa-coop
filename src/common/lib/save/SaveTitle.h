#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::save {

// What to call a GTA SA save (GTASAsfN.b) in a list: its own name when it is plain ASCII, else the English title of the
// mission it was made after ("Ryder", "Just Business"), else empty. The game's slot list (coop.asi) and the launcher's.
std::string Title(const std::vector<uint8_t>& data);

// The English title of a story mission by its GXT key ("SWEET_1": the key of its big title and of
// CStats::LastMissionPassedName), null for another key
const char* MissionTitle(const std::string& key);
// ... by the key's hash as the game's text tables keep it (CKeyGen::GetUppercaseKey: JAMCRC of the upper-case key)
const char* MissionTitleOfHash(uint32_t hash);

}  // namespace coop::save
