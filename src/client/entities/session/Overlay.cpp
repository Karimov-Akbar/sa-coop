#include "entities/session/Overlay.h"

#include <cstring>
#include <map>
#include <vector>

#include "common/lib/log/Log.h"
#include "entities/session/Flow.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::overlay {

namespace {

std::map<uintptr_t, std::vector<uint8_t>> g_own;
uint32_t g_restarts = 0;

using GenericSaveFn = bool(__cdecl*)(int);
GenericSaveFn g_origSave = nullptr;
bool __cdecl HookGenericSave(int file) {
    std::vector<std::pair<uintptr_t, std::vector<uint8_t>>> session;
    session.reserve(g_own.size());
    for (auto& [at, own] : g_own) {
        session.push_back({at, std::vector<uint8_t>((uint8_t*)at, (uint8_t*)at + own.size())});
        memcpy((void*)at, own.data(), own.size());
    }
    bool ok = g_origSave(file);
    for (auto& [at, now] : session) memcpy((void*)at, now.data(), now.size());
    if (!session.empty()) LOGI("A save: %zu places of ours under the phone host's world written as they were", session.size());
    return ok;
}

class Overlay : public Module {
public:
    const char* Name() const override { return "Overlay"; }
    void OnInstallHooks() override { mem::HookFn(0x5D13E0, &HookGenericSave, &g_origSave, "CGenericGameStorage::GenericSave"); }
    // a load or a new game: what is there now is that game's own
    void OnGameShutdown() override {
        if (!g_own.empty()) LOGI("The game restarts: %zu places kept under the phone host's world are its own again", g_own.size());
        g_own.clear();
    }
    void OnGameStarted() override { ++g_restarts; }

    static Overlay& Instance() {
        static Overlay m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Overlay::Instance()); }
} g_reg;

}  // namespace

bool Active() { return flow::PhoneHost(); }

void Keep(void* at, size_t n) {
    if (!at || !n || g_own.count((uintptr_t)at)) return;
    g_own[(uintptr_t)at].assign((uint8_t*)at, (uint8_t*)at + n);
}

void KeepAs(void* at, const void* own, size_t n) {
    if (!at || !n || g_own.count((uintptr_t)at)) return;
    g_own[(uintptr_t)at].assign((const uint8_t*)own, (const uint8_t*)own + n);
}

const uint8_t* Own(const void* at) {
    auto it = g_own.find((uintptr_t)at);
    return it == g_own.end() ? nullptr : it->second.data();
}

void PutBack(void* at) {
    auto it = g_own.find((uintptr_t)at);
    if (it == g_own.end()) return;
    memcpy(at, it->second.data(), it->second.size());
    g_own.erase(it);
}

void Drop(const void* at) { g_own.erase((uintptr_t)at); }

void PutBackAll() {
    if (!g_own.empty()) LOGI("The session ended: %zu places of ours under the phone host's world are ours again", g_own.size());
    for (auto& [at, own] : g_own) memcpy((void*)at, own.data(), own.size());
    g_own.clear();
}

uint32_t Restarts() { return g_restarts; }

}  // namespace coop::overlay
