#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 08: the logs for a bug report, the network check, the files' check, the site's answers and the community
std::unique_ptr<ui::Page> MakeHelp();

}  // namespace coop::launcher::pages
