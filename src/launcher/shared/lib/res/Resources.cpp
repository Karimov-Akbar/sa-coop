#include "shared/lib/res/Resources.h"

#include <windows.h>

namespace coop::launcher::res {

std::string_view Bytes(const wchar_t* name) {
    HMODULE self = GetModuleHandleW(nullptr);
    HRSRC found = FindResourceW(self, name, MAKEINTRESOURCEW(10));  // RT_RCDATA
    if (!found) return {};
    HGLOBAL loaded = LoadResource(self, found);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    return data ? std::string_view((const char*)data, SizeofResource(self, found)) : std::string_view{};
}

}  // namespace coop::launcher::res
