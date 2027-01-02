#include "shared/lib/memory/Memory.h"

#include <MinHook.h>

#include <map>
#include <string>
#include <vector>
#include <windows.h>

#include "common/lib/log/Log.h"
#include "shared/game/Binding.h"
#include "shared/game/GameTarget.h"

namespace coop::mem {

// On the x86-64 target every original 1.0 US instruction/data address is <= 32 bits; a raw legacy patch or
// redirect still written against such an address must not touch unrelated low memory. Converted x64 callers use
// resolved addresses (> 4 GB) or named RedirectCallIn/Hook, so isolating low addresses keeps the modern target safe.
static bool LegacyAddressOnModern(uintptr_t addr) {
    return game::binding::Modern() && addr <= 0xFFFFFFFFu;
}

bool Init() {
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) {
        LOGE("MinHook init failed: %s", MH_StatusToString(s));
        return false;
    }
    return true;
}

void Shutdown() {
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
}

void Write(uintptr_t addr, const void* data, size_t size) {
    if (LegacyAddressOnModern(addr)) {
        LOGW("x64: legacy byte write at %08X skipped (not converted yet)", (unsigned)addr);
        return;
    }
    DWORD old;
    VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)addr, data, size);
    VirtualProtect((void*)addr, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, size);
}

void Nop(uintptr_t addr, size_t size) {
    if (LegacyAddressOnModern(addr)) {
        LOGW("x64: legacy Nop at %08X skipped (not converted yet)", (unsigned)addr);
        return;
    }
    DWORD old;
    VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &old);
    memset((void*)addr, 0x90, size);
    VirtualProtect((void*)addr, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, size);
}

void Jump(uintptr_t addr, const void* target) {
    uint8_t code[5];
    code[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)target - (addr + 5));
    memcpy(code + 1, &rel, 4);
    Write(addr, code, 5);
}

void Ret(uintptr_t addr, uint16_t popBytes) {
    if (popBytes == 0) {
        Put<uint8_t>(addr, 0xC3);
    } else {
        uint8_t code[3] = {0xC2, (uint8_t)(popBytes & 0xFF), (uint8_t)(popBytes >> 8)};
        Write(addr, code, 3);
    }
}

uintptr_t CallTarget(uintptr_t addr) {
    uint8_t op = *(uint8_t*)addr;
    if (op != 0xE8 && op != 0xE9) return 0;
    return addr + 5 + *(int32_t*)(addr + 1);
}

bool RedirectCall(uintptr_t addr, const void* newTarget, void** previous) {
    if (LegacyAddressOnModern(addr)) {
        LOGW("x64: legacy call redirect at %08X skipped (not converted yet)", (unsigned)addr);
        return false;
    }
    if (*(uint8_t*)addr != 0xE8) {
        LOGE("RedirectCall: no call instruction at %08X (byte %02X)", (unsigned)addr, *(uint8_t*)addr);
        return false;
    }
    if (previous) *previous = (void*)CallTarget(addr);
    int32_t rel = (int32_t)((uintptr_t)newTarget - (addr + 5));
    Write(addr + 1, &rel, 4);
    return true;
}

namespace {
// RedirectCallIn may patch an earlier call to the same callee; a later hook of another occurrence must still see
// the original call sites, so the first scan's complete list is kept by caller/callee name.
std::map<std::string, std::vector<uintptr_t>> g_knownSites;
}  // namespace

uintptr_t FindCallSite(const char* callerName, const char* calleeName, int occurrence, const char* name) {
    if (!game::binding::Modern()) {
        LOGE("FindCallSite %s -> %s: only for a modern target", name ? name : callerName, calleeName);
        return 0;
    }
    const game::GameTarget* target = game::binding::Target();
    uintptr_t begin = 0, end = 0;
    if (!target || !target->symbols.Extent(callerName, begin, end)) {
        LOGE("FindCallSite %s: caller %s is not in this build's symbols", name ? name : callerName, callerName);
        return 0;
    }
    uintptr_t callee = target->symbols.Find(calleeName);
    if (!callee) {
        LOGE("FindCallSite %s: callee %s is not in this build's symbols", name ? name : callerName, calleeName);
        return 0;
    }
    // Identical Code Folding lets several functions with the same body share one address; a call to that address
    // does not say which of them it meant, so refusing is the only honest answer.
    size_t folded = target->symbols.NamesAt(callee);
    if (folded > 1) {
        LOGE("FindCallSite %s: callee %s shares its address with %zu other symbol(s) (folded code); calls cannot be told apart",
             name ? name : callerName, calleeName, folded - 1);
        return 0;
    }
    std::string cacheKey = std::string(callerName) + "\n" + calleeName;
    auto known = g_knownSites.find(cacheKey);
    if (known == g_knownSites.end()) {
        std::vector<uintptr_t> sites;
        const uint8_t* code = (const uint8_t*)begin;
        size_t size = end > begin ? (size_t)(end - begin) : 0;
        if (size >= 5) {
            for (size_t i = 0; i + 5 <= size; ++i) {
                if (code[i] != 0xE8) continue;
                int32_t rel = 0;
                memcpy(&rel, code + i + 1, sizeof rel);
                uintptr_t to = begin + i + 5 + (uintptr_t)(intptr_t)rel;
                if (to == callee) sites.push_back(begin + i);
            }
        }
        known = g_knownSites.emplace(cacheKey, std::move(sites)).first;
    }
    if (occurrence >= 0 && (size_t)occurrence < known->second.size()) return known->second[(size_t)occurrence];
    LOGE("FindCallSite %s: no call %s -> %s (occurrence %d) among %zu sites", name ? name : callerName, callerName,
         calleeName, occurrence, known->second.size());
    return 0;
}

namespace {
// A "mov rax, target; jmp rax" stub within reach of a call site, for a detour that lies farther than rel32
// reaches from the game's code (a 64-bit DLL is often mapped more than 2 GB away from the executable).
void* AllocateRelay(uintptr_t site, const void* target) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    uintptr_t low = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t high = (uintptr_t)si.lpMaximumApplicationAddress;
    const intptr_t reach = 0x7FFF0000;  // just under 2 GB
    uintptr_t around = site & ~(gran - 1);
    for (intptr_t delta = gran; delta < reach; delta += gran) {
        uintptr_t candidates[2] = {around + (uintptr_t)delta, around - (uintptr_t)delta};
        for (uintptr_t at : candidates) {
            if (at < low || at >= high || at + 0x1000 < at) continue;
            void* mem = VirtualAlloc((void*)at, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (!mem) continue;
            intptr_t dist = (intptr_t)mem - (intptr_t)(site + 5);
            if (dist < INT32_MIN || dist > INT32_MAX) {  // should not happen inside the reach window
                VirtualFree(mem, 0, MEM_RELEASE);
                continue;
            }
            uint8_t stub[12] = {0x48, 0xB8};  // mov rax, imm64
            uint64_t to = (uint64_t)(uintptr_t)target;
            memcpy(stub + 2, &to, sizeof to);
            stub[10] = 0xFF;                  // jmp rax
            stub[11] = 0xE0;
            memcpy(mem, stub, sizeof stub);
            FlushInstructionCache(GetCurrentProcess(), mem, sizeof stub);
            return mem;
        }
    }
    return nullptr;
}
}  // namespace

bool RedirectCallIn(const char* callerName, const char* calleeName, int occurrence, const void* newTarget,
                    void** previous, const char* name) {
    uintptr_t site = FindCallSite(callerName, calleeName, occurrence, name);
    if (!site) return false;
    if (previous) *previous = (void*)CallTarget(site);
    intptr_t dist = (intptr_t)(uintptr_t)newTarget - (intptr_t)(site + 5);
    uintptr_t to = (uintptr_t)newTarget;
    if (dist < INT32_MIN || dist > INT32_MAX) {
        void* relay = AllocateRelay(site, newTarget);
        if (!relay) {
            LOGE("RedirectCallIn %s: no memory within reach of %p for a relay to %p", name ? name : callerName,
                 (void*)site, newTarget);
            return false;
        }
        to = (uintptr_t)relay;
        LOGD("RedirectCallIn %s: relay %p for detour %p", name ? name : callerName, relay, newTarget);
    }
    int32_t rel = (int32_t)((intptr_t)to - (intptr_t)(site + 5));
    if (*(uint8_t*)site != 0xE8) {
        LOGE("RedirectCallIn %s: no call opcode at %p", name ? name : callerName, (void*)site);
        return false;
    }
    Write(site + 1, &rel, sizeof rel);
    LOGI("Redirected call %s -> %s at %p (occurrence %d)%s", callerName, calleeName, (void*)site, occurrence,
         to == (uintptr_t)newTarget ? "" : " via a relay");
    return true;
}

bool Hook(uintptr_t addr, void* detour, void** original, const char* name) {
    // On a modern target the numbers written in the source are the original 1.0 US address keys, which the
    // catalog bound to this build's symbols (Binding.h). An address already past 32 bits is a real target address
    // (code written against names) and is used as it is. A key the catalog does not bind fails here, logged,
    // instead of installing a hook at an address of the old game.
    if (game::binding::Modern() && addr <= 0xFFFFFFFFu) {
        uintptr_t resolved = game::binding::Resolve(addr);
        if (!resolved) {
            LOGE("Hook %s @%08X: no symbol bound to this address in this build", name, (unsigned)addr);
            return false;
        }
        addr = resolved;
    }
    MH_STATUS s = MH_CreateHook((void*)addr, detour, original);
    if (s != MH_OK) {
        LOGE("Hook %s @%08X: create failed: %s", name, (unsigned)addr, MH_StatusToString(s));
        return false;
    }
    s = MH_EnableHook((void*)addr);
    if (s != MH_OK) {
        LOGE("Hook %s @%08X: enable failed: %s", name, (unsigned)addr, MH_StatusToString(s));
        return false;
    }
    LOGD("Hooked %s @%08X", name, (unsigned)addr);
    return true;
}

void* SwapVTable(void** vtable, int index, void* fn) {
    void* old = vtable[index];
    Write((uintptr_t)&vtable[index], &fn, sizeof(fn));
    return old;
}

void* SwapVTableKey(uintptr_t addr, int index, void* fn, const char* name) {
    uintptr_t resolved = game::binding::Modern() ? game::binding::Resolve(addr) : addr;
    if (!resolved) {
        LOGW("SwapVTableKey %s: no symbol for %08X", name ? name : "?", (unsigned)addr);
        return nullptr;
    }
    void** vtable = (void**)resolved;
    if (index < 0 || index >= 256 || !IsReadable(vtable + index, sizeof(void*)) || !vtable[index] || !IsCode(vtable[index])) {
        LOGW("SwapVTableKey %s: invalid slot %d at %p", name ? name : "?", index, (void*)vtable);
        return nullptr;
    }
    return SwapVTable(vtable, index, fn);
}

bool Check(uintptr_t addr, const void* expected, size_t size) {
    if (LegacyAddressOnModern(addr)) return false;
    return memcmp((void*)addr, expected, size) == 0;
}

bool IsCode(const void* addr) {
    MEMORY_BASIC_INFORMATION mbi{};
    return VirtualQuery(addr, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
           (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

bool IsReadable(const void* addr, size_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    return VirtualQuery(addr, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
           (uintptr_t)addr + size <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

}  // namespace coop::mem
