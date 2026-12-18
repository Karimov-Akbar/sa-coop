#pragma once
#include <string>

namespace coop::coopini {

// The commented coop.ini of a new install. The mod writes it at its first start; the launcher, when the player
// hosts or joins from it before the game has ever run with the mod.
void WriteDefault(const std::wstring& path);

}  // namespace coop::coopini
