#pragma once
#include <string>

#include "shared/ui/Ui.h"

namespace coop::launcher::launch {

enum class Mode { Solo, Host, Join };

// Starts the game of the current folder. Hosting or joining sets [connect] of coop.ini (auto_connect, mode, host,
// password; the host's own options are written by its page) so the mod starts the game or joins by itself; hosting
// copies the saves first. Returns what went wrong, empty when the game started.
// listed: the code came from a host of the list of open games, a stranger (the game's Config::listedCode).
std::wstring Start(Mode mode, const std::string& address = "", const std::string& password = "", bool listed = false);
// What the launcher does once the game has started, as its settings say: minimizes, closes or stays.
void AfterStart(ui::Ui& ui);
// The game has started and not read coop.ini yet: the launcher waits for it before it closes.
bool Watching();
// At start: the player's own auto_connect, left changed by a launcher that closed before the game read it, goes back.
void Recover();

}  // namespace coop::launcher::launch
