#pragma once
// Steam without its overlay: steam_api.dll loads the Steam folder's gameoverlayrenderer.dll itself at the end of
// SteamAPI_Init when none is in the process (REA 13.12: LoadLibraryExW, then LoadLibraryExA, then once more by name, all
// through its own two imports of KERNEL32.dll). Its two import slots are turned to these, which refuse that one file and
// pass every other through: nobody else's calls see them. Header-only for unit\test_steam_no_overlay.cpp.
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace coop::steam::nooverlay {

inline int refused = 0;  // loads of the overlay refused: steam::Start writes it to the log

inline bool IsOverlayW(const wchar_t* path) {
    const wchar_t* name = path;
    for (const wchar_t* p = path; p && *p; ++p)
        if (*p == L'\\' || *p == L'/') name = p + 1;
    return name && !_wcsicmp(name, L"gameoverlayrenderer.dll");
}
inline bool IsOverlayA(const char* path) {
    const char* name = path;
    for (const char* p = path; p && *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name && !_stricmp(name, "gameoverlayrenderer.dll");
}

inline HMODULE WINAPI LoadW(LPCWSTR path, HANDLE file, DWORD flags) {
    if (IsOverlayW(path)) {
        ++refused;
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    return LoadLibraryExW(path, file, flags);
}
inline HMODULE WINAPI LoadA(LPCSTR path, HANDLE file, DWORD flags) {
    if (IsOverlayA(path)) {
        ++refused;
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    return LoadLibraryExA(path, file, flags);
}

// steam_api.dll's own imports of LoadLibraryExW and LoadLibraryExA from KERNEL32.dll, by name: true when both are ours
inline bool Refuse(HMODULE dll) {
    auto* base = (uint8_t*)dll;
    if (!base || ((IMAGE_DOS_HEADER*)base)->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = (IMAGE_NT_HEADERS32*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (nt->Signature != IMAGE_NT_SIGNATURE || !imports.VirtualAddress) return false;
    int patched = 0;
    for (auto* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + imports.VirtualAddress); d->Name; ++d) {
        if (!d->OriginalFirstThunk || _stricmp((const char*)(base + d->Name), "KERNEL32.dll")) continue;
        auto* name = (IMAGE_THUNK_DATA32*)(base + d->OriginalFirstThunk);
        auto* slot = (IMAGE_THUNK_DATA32*)(base + d->FirstThunk);
        for (; name->u1.AddressOfData; ++name, ++slot) {
            if (name->u1.Ordinal & IMAGE_ORDINAL_FLAG32) continue;
            const char* fn = (const char*)((IMAGE_IMPORT_BY_NAME*)(base + name->u1.AddressOfData))->Name;
            void* to = !strcmp(fn, "LoadLibraryExW") ? (void*)&LoadW : !strcmp(fn, "LoadLibraryExA") ? (void*)&LoadA : nullptr;
            DWORD was;
            if (!to || !VirtualProtect(&slot->u1.Function, sizeof slot->u1.Function, PAGE_READWRITE, &was)) continue;
            slot->u1.Function = (DWORD)(uintptr_t)to;
            VirtualProtect(&slot->u1.Function, sizeof slot->u1.Function, was, &was);
            ++patched;
        }
    }
    return patched == 2;
}

}  // namespace coop::steam::nooverlay
