#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::launcher::saves {

struct Slot {
    int number = 0;           // 1..8
    bool exists = false;
    uint64_t time = 0;        // the file's time (FILETIME as one number)
    std::string title;        // its mission ("Ryder"), empty when unknown
};

std::vector<Slot> List(const std::wstring& userFiles);
std::wstring SlotPath(const std::wstring& userFiles, int number);
// What the host loads ([connect] load_slot): «Слот 3: Ryder» for 1..8, «Новая игра» for -1, «Выбрать в игре» for 0
std::wstring SlotLabel(int slot, const std::vector<Slot>& list);
// «8 декабря в 21:14» / «December 8 at 21:14»; «сегодня в 20:02» for today
std::wstring When(uint64_t fileTime);

}  // namespace coop::launcher::saves
