#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 05: the invite code (from the clipboard when it holds one) or an address, and the open games, joined by a request
std::unique_ptr<ui::Page> MakeJoin();

}  // namespace coop::launcher::pages
