#include "shared/game/Binding.h"

#include <windows.h>

#include <unordered_map>

#include "common/lib/log/Log.h"
#include "shared/game/GameTarget.h"

namespace game::binding {

namespace {

struct Entry {
    uint32_t legacy;
    const char* symbol;
};

const Entry kCatalog[] = {
#include "shared/game/CatalogData.inc"
};

GameTarget g_targetStorage;  // Install() copies the target here: callers often pass a stack local
const GameTarget* g_target = nullptr;
bool g_modern = false;
std::unordered_map<uint32_t, uintptr_t> g_byKey;

}  // namespace

Stats Install(const GameTarget& target) {
    Clear();
    g_targetStorage = target;
    g_target = &g_targetStorage;
    g_modern = g_target->Modern();
    Stats stats;
    stats.entries = sizeof(kCatalog) / sizeof(kCatalog[0]);
    if (!g_modern) return stats;
    g_byKey.reserve(stats.entries * 2 + 16);
    for (const Entry& e : kCatalog) {
        uintptr_t address = g_target->Sym(e.symbol);
        if (address) {
            g_byKey.emplace(e.legacy, address);
            ++stats.resolved;
        } else {
            ++stats.missing;
            LOGW("catalog: %08X %s is not in this build's symbols", (unsigned)e.legacy, e.symbol);
        }
    }
    LOGI("catalog: %zu entries, %zu resolved, %zu missing in this build", stats.entries, stats.resolved, stats.missing);
    return stats;
}

void Clear() {
    g_target = nullptr;
    g_targetStorage = GameTarget{};
    g_modern = false;
    g_byKey.clear();
}

bool Modern() { return g_modern; }

const GameTarget* Target() { return g_target; }

uintptr_t Resolve(uintptr_t address) {
    if (!g_modern) return address;
    // A value above 32 bits is already a pointer in the modern process (e.g. an addr:: global resolved once and
    // used with Ref/Field), not a legacy address key.
    if (address > 0xFFFFFFFFu) return address;
    auto it = g_byKey.find((uint32_t)address);
    return it == g_byKey.end() ? 0 : it->second;
}

uintptr_t Symbol(std::string_view symbolName) {
    return g_modern ? g_target->symbols.Find(symbolName) : 0;
}

int FieldOffset(std::string_view cls, std::string_view member) {
    return g_modern ? g_target->layouts.Find(cls, member) : -1;
}

int SizeOf(const char* cls) {
    return g_modern ? g_target->layouts.SizeOf(cls) : -1;
}

int RequiredSize(const char* cls) {
    int size = SizeOf(cls);
    if (size < 0) {
        LOGE("layout has no size for %s: this build's layout file does not describe the class", cls);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    return size;
}

int RequiredFieldOffset(const char* cls, const char* member) {
    int offset = FieldOffset(cls, member);
    if (offset < 0) {
        LOGE("layout has no %s::%s: this build's layout file does not describe the field", cls, member);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    return offset;
}

}  // namespace game::binding
