#include "shared/lib/i18n/Lang.h"

#include <windows.h>

namespace coop::launcher {

namespace {
bool g_english = PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_RUSSIAN;
}

bool English() { return g_english; }
void SetEnglish(bool english) { g_english = english; }

std::wstring MonthDay(int day, int month) {
    const wchar_t* const months[] = {TR(L"января", L"January"),  TR(L"февраля", L"February"), TR(L"марта", L"March"),
                                     TR(L"апреля", L"April"),    TR(L"мая", L"May"),          TR(L"июня", L"June"),
                                     TR(L"июля", L"July"),       TR(L"августа", L"August"),   TR(L"сентября", L"September"),
                                     TR(L"октября", L"October"), TR(L"ноября", L"November"),  TR(L"декабря", L"December")};
    if (month < 1 || month > 12) return std::to_wstring(day);
    return English() ? std::wstring(months[month - 1]) + L" " + std::to_wstring(day) : std::to_wstring(day) + L" " + months[month - 1];
}

}  // namespace coop::launcher
