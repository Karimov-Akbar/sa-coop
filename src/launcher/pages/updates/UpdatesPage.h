#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 07: the releases from GitHub, what is new in each
std::unique_ptr<ui::Page> MakeUpdates();

}  // namespace coop::launcher::pages
