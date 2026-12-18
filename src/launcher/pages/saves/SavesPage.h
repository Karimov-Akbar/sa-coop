#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 04б: the slot the host loads, and the copies made before each game it hosted
std::unique_ptr<ui::Page> MakeSaves();

}  // namespace coop::launcher::pages
