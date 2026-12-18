#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 10: the network check: what decides whether friends get in by the code
std::unique_ptr<ui::Page> MakeNetwork();

}  // namespace coop::launcher::pages
