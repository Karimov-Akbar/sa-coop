#pragma once
#include <cstdint>

namespace coop::launcher::steaminvite {

// A Steam invite accepted while no game runs: Steam hands it to the running Spacewar (480), and with none it starts
// Spacewar itself. While the launcher is open and no game runs it is that Spacewar (the game's coop\steam_api.dll, the
// mod's own way), so the invite comes here. Every call (about once a second): `gameRunning` lets Steam go, as does
// [steam] enabled = 0 of coop.ini. Returns the friend's lobby of an accepted invite, else 0.
uint64_t Tick(bool gameRunning);
void Stop();  // before the launcher starts the game: the game is the only Spacewar then

}  // namespace coop::launcher::steaminvite
