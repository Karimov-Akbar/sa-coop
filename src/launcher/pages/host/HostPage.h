#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 04: the host's game: its save, players, password, the list of games and the rules of the F9 window
std::unique_ptr<ui::Page> MakeHost();

}  // namespace coop::launcher::pages
