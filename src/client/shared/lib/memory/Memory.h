#pragma once
// Memory patching and function hooking helpers for gta_sa.exe 1.0 US.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace coop::mem {

bool Init();      // MH_Initialize
void Shutdown();  // disable & remove all hooks

// Writes bytes with VirtualProtect, flushes the instruction cache.
void Write(uintptr_t addr, const void* data, size_t size);
template <typename T>
inline void Put(uintptr_t addr, T value) {
    Write(addr, &value, sizeof(T));
}
template <typename T>
inline T Get(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}
void Nop(uintptr_t addr, size_t size);
// Writes "jmp target" (5 bytes) at addr.
void Jump(uintptr_t addr, const void* target);
// Writes "ret N" at addr (useful to disable a function).
void Ret(uintptr_t addr, uint16_t popBytes = 0);

// Absolute target of a "call rel32" / "jmp rel32" instruction located at addr, or 0.
uintptr_t CallTarget(uintptr_t addr);

// Redirects an existing "call rel32" at addr to newTarget. The previous call target (which may
// already be another mod's hook) is stored in *previous so the detour can chain to it.
// Returns false if there is no E8 call at the address.
bool RedirectCall(uintptr_t addr, const void* newTarget, void** previous);

// Modern target: the address of the call to calleeName inside callerName (both symbols of the running build),
// found by scanning the caller's bytes for a call rel32 whose target is the callee. occurrence chooses among
// several calls to the same callee in one function (0 is the first in address order). 0 when not found.
uintptr_t FindCallSite(const char* callerName, const char* calleeName, int occurrence, const char* name = nullptr);

// Modern target: redirects that call site to newTarget, setting *previous to the original callee address.
// newTarget may lie farther than a rel32 reaches from the site: a small relay near the site is allocated for it.
bool RedirectCallIn(const char* callerName, const char* calleeName, int occurrence, const void* newTarget,
                    void** previous, const char* name = nullptr);

// The typed form: detour and *previous are a function pointer and a pointer to the same type, as with
// RedirectCallFn; the casts to void are done here.
template <typename F>
inline bool RedirectCallIn(const char* callerName, const char* calleeName, int occurrence, F detour, F* previous,
                           const char* name = nullptr) {
    return RedirectCallIn(callerName, calleeName, occurrence, reinterpret_cast<const void*>(detour),
                          reinterpret_cast<void**>(previous), name);
}

// Inline hook through MinHook. *original receives the trampoline.
bool Hook(uintptr_t addr, void* detour, void** original, const char* name);

template <typename F>
inline bool HookFn(uintptr_t addr, F detour, F* original, const char* name) {
    return Hook(addr, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), name);
}

namespace detail {
#ifdef _WIN64
// The 1.0 US hooks are written for 32-bit __fastcall methods: a dummy `void* edx` follows `this`. On Windows
// x86-64 the dummy would shift every real argument by one register. ShiftHook adapts a detour written with the
// dummy to the modern ABI on entry and adapts its saved original pointer back on the way out.
template <auto Detour, typename F = decltype(Detour)>
struct ShiftHook;
template <auto Detour, typename R, typename A0, typename A1, typename... Rest>
struct ShiftHook<Detour, R (*)(A0, A1, Rest...)> {
    using Orig = R (*)(A0, Rest...);
    static inline Orig trampoline = nullptr;
    static R Entry(A0 a0, Rest... rest) { return Detour(a0, A1{}, rest...); }
    static R OrigThunk(A0 a0, A1, Rest... rest) { return trampoline(a0, rest...); }
};
#endif
}  // namespace detail

#ifdef _WIN64
template <auto Detour, typename F>
inline bool HookFnShift(uintptr_t addr, F* original, const char* name) {
    using S = detail::ShiftHook<Detour, F>;
    void* tramp = nullptr;
    if (!Hook(addr, reinterpret_cast<void*>(&S::Entry), &tramp, name)) return false;
    S::trampoline = reinterpret_cast<typename S::Orig>(tramp);
    *original = reinterpret_cast<F>(&S::OrigThunk);
    return true;
}
template <auto Detour, typename F>
inline bool HookResolvedFnShift(uintptr_t resolved, F* original, const char* name) {
    using S = detail::ShiftHook<Detour, F>;
    void* tramp = nullptr;
    if (!Hook(resolved, reinterpret_cast<void*>(&S::Entry), &tramp, name)) return false;
    S::trampoline = reinterpret_cast<typename S::Orig>(tramp);
    *original = reinterpret_cast<F>(&S::OrigThunk);
    return true;
}
template <auto Detour, typename F>
inline bool RedirectCallInShift(const char* callerName, const char* calleeName, int occurrence, F* previous,
                                const char* name = nullptr) {
    using S = detail::ShiftHook<Detour, F>;
    void* real = nullptr;
    if (!RedirectCallIn(callerName, calleeName, occurrence, reinterpret_cast<const void*>(&S::Entry), &real, name))
        return false;
    S::trampoline = reinterpret_cast<typename S::Orig>(real);
    *previous = reinterpret_cast<F>(&S::OrigThunk);
    return true;
}
#else
template <auto Detour, typename F>
inline bool HookResolvedFnShift(uintptr_t resolved, F* original, const char* name) {
    return Hook(resolved, reinterpret_cast<void*>(Detour), reinterpret_cast<void**>(original), name);
}
template <auto Detour, typename F>
inline bool HookFnShift(uintptr_t addr, F* original, const char* name) {
    return HookFn(addr, Detour, original, name);
}
template <auto Detour, typename F>
inline bool RedirectCallInShift(const char* callerName, const char* calleeName, int occurrence, F* previous,
                                const char* name = nullptr) {
    return RedirectCallIn(callerName, calleeName, occurrence, Detour, previous, name);
}
#endif

template <typename F>
inline bool RedirectCallFn(uintptr_t addr, F detour, F* previous) {
    return RedirectCall(addr, reinterpret_cast<const void*>(detour), reinterpret_cast<void**>(previous));
}

// Replaces a vtable slot, returns the previous function.
void* SwapVTable(void** vtable, int index, void* fn);
// Resolves a legacy vtable address (on x64 through the catalog), validates the slot, and swaps it.
void* SwapVTableKey(uintptr_t addr, int index, void* fn, const char* name = nullptr);

// Checks that the expected bytes are at addr (used to detect other versions / conflicting mods).
bool Check(uintptr_t addr, const void* expected, size_t size);

// Whether addr lies in committed executable memory (VirtualQuery: slow, for rare checks or cached answers).
bool IsCode(const void* addr);
// Whether [addr, addr + size) lies in one committed, readable region (VirtualQuery: slow, as IsCode).
bool IsReadable(const void* addr, size_t size);

}  // namespace coop::mem
