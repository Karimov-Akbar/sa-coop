#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 06: the mod's coop.ini (game, voice, keys) and the launcher's own settings, one section at a time
std::unique_ptr<ui::Page> MakeSettings();

}  // namespace coop::launcher::pages
