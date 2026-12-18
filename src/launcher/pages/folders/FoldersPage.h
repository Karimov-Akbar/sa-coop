#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 12: the copies of the game the launcher knows: one is the current, more can be added
std::unique_ptr<ui::Page> MakeFolders();

}  // namespace coop::launcher::pages
