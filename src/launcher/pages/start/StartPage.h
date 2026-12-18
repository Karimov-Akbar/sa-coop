#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 03: the copy of the game, then host a game, join one or play alone
std::unique_ptr<ui::Page> MakeStart();

}  // namespace coop::launcher::pages
