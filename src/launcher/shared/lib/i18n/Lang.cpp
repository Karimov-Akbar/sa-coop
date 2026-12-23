#include "shared/lib/i18n/Lang.h"

namespace coop::launcher {

std::wstring MonthDay(int day, int month) {
    const wchar_t* const months[] = {TR(L"января", L"January"),  TR(L"февраля", L"February"), TR(L"марта", L"March"),
                                     TR(L"апреля", L"April"),    TR(L"мая", L"May"),          TR(L"июня", L"June"),
                                     TR(L"июля", L"July"),       TR(L"августа", L"August"),   TR(L"сентября", L"September"),
                                     TR(L"октября", L"October"), TR(L"ноября", L"November"),  TR(L"декабря", L"December")};
    if (month < 1 || month > 12) return std::to_wstring(day);
    std::wstring out = TR(L"{d} {m}", L"{m} {d}");  // each language's own order: "4 de dezembro"
    out.replace(out.find(L"{m}"), 3, months[month - 1]);
    out.replace(out.find(L"{d}"), 3, std::to_wstring(day));
    return out;
}

}  // namespace coop::launcher
