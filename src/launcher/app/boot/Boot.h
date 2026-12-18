#pragma once
#include "shared/ui/Ui.h"

namespace coop::launcher::boot {

// The launcher's settings, the copy of the game (found in the usual places when none is chosen), its sounds, the
// releases from GitHub and the update check.
void Start();
void Stop();
ui::PageId FirstPage();  // the installation until there is a game with the mod

}  // namespace coop::launcher::boot
