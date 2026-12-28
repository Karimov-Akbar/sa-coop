// The story of a host that plays on a phone (G_HOST_VARS). Its world cannot come as a PC save, so the partner plays its
// own world (entities/session Flow: PhoneHost), and the host's game sends the values of its story's variables by the
// offsets of our main.scm: the phone pairs its mainv1.scm's variables with ours by lining up the two scripts' commands
// (its tools/scm_map.py and VarMap), values only (a handle names a thing of the phone's world). They go over our own
// world's values, which are kept:
//  * a save of ours meanwhile (CTheScripts::Save from CGenericGameStorage::GenericSave, 0x5D14D5) is written with them;
//  * the session's end puts them back, unless another game was loaded meanwhile (its own values are in place then).
// The mission flag's variable ($ONMISSION, CTheScripts::OnAMissionFlag) stays ours, and values wait while a mission of
// ours runs (a side job: its scripts read them every frame). The partner asks for them as it plays (a game loaded or
// started); the host sends them as a partner joins and after its missions.
#include <algorithm>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;

enum : uint8_t { OP_ASK = 1, OP_VALUES = 2 };
constexpr uint32_t kGlobalsEnd = 0xAB20;   // our main.scm's variables' space (what CTheScripts::Save writes of it)
constexpr uintptr_t kOnMissionFlag = 0xA476AC;  // CTheScripts::OnAMissionFlag: the offset of $ONMISSION

std::map<uint16_t, int32_t> g_own;      // our world's values under the host's
std::vector<std::pair<uint16_t, int32_t>> g_waiting;  // the host's last values, put in when nothing of ours holds them
bool g_hasWaiting = false;
bool g_asked = false;
bool g_told = false;

int32_t& Var(uint16_t off) { return Ref<int32_t>(addr::ScriptSpace + off); }

void PutBack() {
    flow::SetHostStoryOn(false);
    for (auto& [off, v] : g_own) Var(off) = v;
    if (!g_own.empty()) LOGI("The phone host's story: our own world's %zu values back", g_own.size());
    g_own.clear();
}

void Apply() {
    int changed = 0;
    for (auto& [off, v] : g_waiting) {
        if (!g_own.count(off)) g_own[off] = Var(off);
        if (Var(off) != v) Var(off) = v, ++changed;
    }
    g_hasWaiting = false;
    flow::SetHostStoryOn(true);  // our own story's threads stand still under them
    int held = 0;
    for (void* s = Ref<void*>(0xA8B42C); s; s = ScriptNext(s)) held += flow::HoldsOwnStory(s);  // pActiveScripts
    LOGI("The phone host's story: %d of %zu values taken on, %d threads of our own story stand still", changed,
         g_waiting.size(), held);
    if (!g_told) {
        g_told = true;
        ui::TheChat().AddSystem(TR("Сейчас у вас прогресс сюжета хоста. В ваших сохранениях остаётся ваш "
                                   "собственный, и после игры он вернётся.",
                                   "You now have the host's story progress. Your saves keep your own, and it comes "
                                   "back after the game."));
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& net = Net();
    if (!r.Ok() || op != OP_VALUES || from != net.HostId() || net.IsHost() || !flow::PhoneHost()) return;
    uint16_t n = r.U16();
    // our main.scm's own variables at most: a changed one with fewer has its code there (audit 09.12)
    uint32_t end = std::min<uint32_t>(kGlobalsEnd, ScriptVariables());
    if (!r.Ok() || n > kGlobalsEnd / 4 || end < 12) return;
    int32_t flag = Ref<int32_t>(kOnMissionFlag);
    std::vector<std::pair<uint16_t, int32_t>> values;
    values.reserve(n);
    for (uint16_t i = 0; i < n; ++i) {
        uint16_t off = r.U16();
        int32_t v = r.I32();
        if (!r.Ok() || off < 8 || off % 4 || off + 4 > end) return;  // the whole message checked first
        if (off != flag) values.emplace_back(off, v);
    }
    g_waiting = std::move(values);
    g_hasWaiting = true;
}

// CTheScripts::Save: our own values into the save, the host's again after it
using SaveFn = void(__cdecl*)();
SaveFn g_origSave = nullptr;
void __cdecl HookSave() {
    if (g_own.empty()) return g_origSave();
    std::map<uint16_t, int32_t> host;
    for (auto& [off, v] : g_own) host[off] = Var(off), Var(off) = v;
    g_origSave();
    for (auto& [off, v] : host) Var(off) = v;
    LOGI("Saved with our own world's story (%zu values)", host.size());
}

class HostVars : public Module {
public:
    const char* Name() const override { return "HostVars"; }
    void OnInstallHooks() override {
#ifdef _WIN64
        mem::RedirectCallIn("?GenericSave@CGenericGameStorage@@SA_NH@Z", "?Save@CTheScripts@@SAXXZ", 0, &HookSave,
                            &g_origSave, "GenericSave -> CTheScripts::Save");
#else
        mem::RedirectCallFn(0x5D14D5, &HookSave, &g_origSave);  // CGenericGameStorage::GenericSave -> CTheScripts::Save
#endif
        Net().SetHandler(proto::G_HOST_VARS, &Handle);
    }
    void OnPostProcess() override {
        if (!flow::PhoneHost() || !core::IsPlayerReady()) return;
        if (!g_asked) {  // our game plays: its story is the host's from now on
            g_asked = true;
            Writer w(proto::G_HOST_VARS);
            w.U8(OP_ASK);
            Net().Send(proto::CH_RELIABLE, w);
        }
        if (g_hasWaiting && !core::IsOnMission()) Apply();  // a side job of ours reads them every frame
    }
    // another game loaded: its own values are in place, and its story is the host's again
    void OnGameStarted() override {
        flow::SetHostStoryOn(false);  // until the host's values are on it again
        g_own.clear();
        g_asked = false;
    }
    void OnSessionEnd() override {
        PutBack();  // the scripts' space is there in a loading screen too, and a world loaded after it brings its own
        g_own.clear();
        g_waiting.clear();
        g_hasWaiting = g_asked = g_told = false;
    }
    void OnHostChanged(uint8_t) override { OnSessionEnd(); }  // a PC host's world comes instead

    static HostVars& Instance() {
        static HostVars m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&HostVars::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
