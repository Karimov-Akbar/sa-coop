#pragma once
#include <string>

#include "common/lib/i18n/I18n.h"

namespace coop::launcher {

// The launcher speaks the language of the mod in the chosen game folder ([player] language of coop.ini), or of
// Windows before there is one (i18n::Use).
// «4 декабря» / «December 4»; month 1..12
std::wstring MonthDay(int day, int month);

}  // namespace coop::launcher

// A text of the interface where it is used, in Russian and English: TR(L"Начать игру", L"Start game"). The other languages
// are found by the English one (common/lib/i18n).
#define TR(ru, en) (::coop::i18n::Tr(ru, en))
