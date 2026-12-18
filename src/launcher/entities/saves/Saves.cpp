#include "entities/saves/Saves.h"

#include <windows.h>

#include "common/lib/save/SaveTitle.h"
#include "common/lib/util/Util.h"
#include "shared/lib/i18n/Lang.h"

namespace coop::launcher::saves {

std::wstring SlotPath(const std::wstring& userFiles, int number) { return userFiles + L"GTASAsf" + std::to_wstring(number) + L".b"; }

std::vector<Slot> List(const std::wstring& userFiles) {
    std::vector<Slot> out;
    for (int n = 1; n <= 8; ++n) {
        Slot s;
        s.number = n;
        std::wstring path = SlotPath(userFiles, n);
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) {
            std::vector<uint8_t> data;
            if (ReadFileBytes(path, data) && data.size() > 0x200 && memcmp(data.data(), "BLOCK", 5) == 0) {
                s.exists = true;
                s.time = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
                s.title = save::Title(data);
            }
        }
        out.push_back(s);
    }
    return out;
}

std::wstring SlotLabel(int slot, const std::vector<Slot>& list) {
    if (slot == -1) return TR(L"Новая игра", L"New game");
    if (slot < 1 || slot > 8) return TR(L"Выбрать в игре", L"Choose in the game");
    std::wstring label = TR(L"Слот ", L"Slot ") + std::to_wstring(slot);
    for (const Slot& s : list)
        if (s.number == slot) {
            if (!s.exists) return label + TR(L": пусто", L": empty");
            if (!s.title.empty()) return label + L": " + Utf8ToWide(s.title);
        }
    return label;
}

std::wstring When(uint64_t fileTime) {
    FILETIME ft{(DWORD)fileTime, (DWORD)(fileTime >> 32)}, local;
    SYSTEMTIME st{}, now{};
    FileTimeToLocalFileTime(&ft, &local);
    FileTimeToSystemTime(&local, &st);
    GetLocalTime(&now);
    wchar_t clock[16];
    swprintf(clock, 16, L"%02u:%02u", st.wHour, st.wMinute);
    if (st.wYear == now.wYear && st.wMonth == now.wMonth && st.wDay == now.wDay)
        return std::wstring(TR(L"Сегодня в ", L"Today at ")) + clock;
    return MonthDay(st.wDay, st.wMonth) + TR(L" в ", L" at ") + clock;
}

}  // namespace coop::launcher::saves
