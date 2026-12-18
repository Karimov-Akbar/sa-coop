#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 09: the game's folder, what the launcher found in it, and the mod put in from the newest release
std::unique_ptr<ui::Page> MakeInstall();

}  // namespace coop::launcher::pages
