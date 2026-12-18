#pragma once
#include <memory>

#include "shared/ui/Page.h"

namespace coop::launcher::pages {

// 01 Главная: the concept's screen (logo, Vinewood, the menu in the corner, what is new, the bar and «Начать игру»);
// it shows the update, its end («Миссия пройдена!») and what keeps the game from starting.
std::unique_ptr<ui::Page> MakeMain();
// tests (--shot ... --hero N): the main screen starts with character N, and the order after it is always the same
void FixHeroes(int n);

}  // namespace coop::launcher::pages
