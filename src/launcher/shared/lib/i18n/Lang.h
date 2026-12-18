#pragma once
#include <string>

namespace coop::launcher {

// The launcher speaks the language of the mod in the chosen game folder ([player] language of coop.ini), or of
// Windows before there is one.
bool English();
void SetEnglish(bool english);
// «4 декабря» / «December 4»; month 1..12
std::wstring MonthDay(int day, int month);

}  // namespace coop::launcher

// A text of the interface in both languages, where it is used: TR("Начать игру", "Start game").
#define TR(ru, en) (::coop::launcher::English() ? (en) : (ru))
