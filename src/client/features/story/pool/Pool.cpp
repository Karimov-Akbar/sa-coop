// Pool for two over the network (see Pool.h). 27.10: a pool contest had each player at a table of its own, and the
// second one never came to the first one's. The second player's turns run in the owner's POOL2 from its buttons; the
// owner's game sends it the camera, the opponent's place and animation (the second player's own), and the balls.
#include "features/story/pool/Pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/vehicle/VehicleState.h"
#include "features/story/contest/Contest.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::pool {

namespace {
using namespace game;
using game::anim::Timed;
using game::script::Cmd;
using game::script::NextArg;
using game::script::OutVar;

enum : uint8_t {
    OP_START = 1, OP_END = 2, OP_FAIL = 3, OP_VIEW = 4, OP_OBJECTS = 5, OP_INPUT = 6, OP_RESULT = 7, OP_TABLE = 8, OP_STAKE = 9,
    OP_BUSY = 10
};
constexpr uintptr_t kMissionLocals = 0xA48960;   // CTheScripts::LocalVariablesForCurrentMission
constexpr uintptr_t kMissionCleanUp = 0xA90850;  // CTheScripts::MissionCleanUp: mission cleanup list
inline int32_t* ScriptParamsPtr() { return game::ScriptParams(); }    // CTheScripts::ScriptParams: the last command's arguments
constexpr uintptr_t kMouse = 0xB73418;           // CPad::NewMouseControllerState: the move at +0x0C, +0x10
// POOL2's (mission 8) locals: our cue, the opponent's, the opponent (the second player's place), the mode for two, whose
// pad it is
constexpr int kOurCue = 106, kTheirCue = 107, kOpponent = 214, kTwoPlayers = 178, kTurn = 180, kTable = 163;
// kAskMs: the owner's time to make its bet once the other player said yes. The contest's own 3 minutes end first, and tell
// both who was late; with a minute a bet made 75 s after the yes began a game with the bar's player (22.12)
constexpr uint64_t kAskMs = 185000, kExpectMs = kAskMs + 10000;
// Our own table is left so long after our yes: the owner's game says at once when it has no bet screen to offer (OP_FAIL),
// and ours is still up then
constexpr uint64_t kLeaveAfterMs = 1500;
// kQuietMs: with no word of the second player's pad its turns are the owner's. The owner's view is waited for longer: a
// window minimized for a moment ended the game for two
constexpr uint64_t kViewMs = 50, kQuietMs = 10000, kViewQuietMs = 20000, kGlideMs = 60, kTableMs = 1000, kTableQuietMs = 3000;
// the corner's cue ball and the point on it the cue strikes (DRAW_SPRITE 1 and 2 of LD_POOL): x, y, width, height of each
constexpr int kSpinBall = 618, kSpinPoint = 622;
constexpr int kBet = 155;   // POOL2's bet on its bet screen ($ 50..1000, no more than its player has)
// POOL2's part (0 its start, 1 the bet, 2 and on a game), that part's stage (the bet's: 3 its screen, 99 the bet made), its
// exit button still down from before (1 at its start: it counts once let go), and the exit taken
constexpr int kPart = 34, kStage = 35, kExitHeld = 127, kExit = 108;

int32_t& Money() { return PlayerInfos()[0].Money(); }
void SendStake(uint8_t to, int32_t stake) {
    Writer w(proto::G_POOL);
    w.U8(OP_STAKE), w.U8(to), w.I32(stake);
    Net().Send(proto::CH_RELIABLE, w);
}
// the loser of a game for two gives the stake to the winner: each game pays or takes its own player's share
void Settle(int32_t stake, bool won) {
    if (stake <= 0) return;
    Money() += won ? stake : -stake;
    if (!Net().IsHost()) SaveProfileNow();  // a world reload puts the profile's money back
    ui::TheChat().AddSystem(Format(won ? TR("Выигрыш: $%d.", "You win $%d.") : TR("Проигрыш: $%d.", "You lose $%d."), stake));
    LOGI("Pool for two: %s $%d", won ? "won" : "lost", stake);
}

int32_t Local(int n) { return Ref<int32_t>(game::ResolveKey(kMissionLocals) + (uintptr_t)n * 4); }
void* Pool2() {
    void* s = RunningMission();
    return s && !_strnicmp(ScriptLabel(s), "pool2", 8) ? s : nullptr;
}
bool BetScreen() { return Local(kPart) == 1 && Local(kStage) == 3; }
bool BetMade() { return Local(kPart) > 1 || (Local(kPart) == 1 && Local(kStage) == 99); }
bool TableModel(int model) { return model == 2964 || model == 3094; }  // k_pooltablesm, k_pooltableb
std::string Name(uint8_t id) { return Net().PeerName(id); }
void Send(uint8_t op, uint8_t to, uint8_t value = 0) {
    Writer w(proto::G_POOL);
    w.U8(op), w.U8(to), w.U8(value);
    Net().Send(proto::CH_RELIABLE, w);
}
// a pad state's first 20 values are in the order of the buttons' ids (0 the left stick's x .. 19 the right shock)
int16_t Button(const CControllerState& pad, int b) {
    int16_t v[24];
    memcpy(v, &pad, sizeof v);
    return b >= 0 && b < 20 ? v[b] : 0;
}
// ---------------------------------------------------------------- the owner: the table is ours
struct Owner {
    uint8_t with = 0xFF;      // the second player
    uint64_t askUntil = 0;    // asked of the bet screen, not on yet
    bool on = false;
    bool alone = false;       // it left mid-game: our own pad plays its turns (POOL2 waited for the second pad for good)
    bool quiet = false;       // ... but only its game stands: its copy stays at the table, its next pad takes its turns back
    bool ballTold = false;    // a ball of ours logged once a game, to compare with the second player's
    bool accepted = false;    // our bet made on the bet screen: the game for two starts with it
    int32_t stake = 0;        // what the loser gives the winner
    CControllerState pad{};   // its buttons and sticks
    bool joypad = false;
    float mx = 0.0f, my = 0.0f;  // its mouse since the game last read it
    int turn = 0;
    int opponent = -1;        // the bar's opponent, hidden while the copy stands in its place
    int cue = -1;             // its cue, in the copy's hand meanwhile (HandCue)
    uint64_t sentMs = 0;
    uint64_t inputMs = 0;     // its pad last came (OP_INPUT)
    uint64_t spinMs = 0;      // POOL2 last drew the corner's cue ball then
} g_own;

// The opponent's cue in our copy's hand. Held by the hidden opponent, it hid with it (CTaskSimpleHoldEntity::
// SetPedPosition shows a held thing as its holder) in both games: the second player aimed and struck with empty hands
// (28.10). POOL2 still plays the cue's own animation in step with the hidden one's, and asks whether that one holds it
// (Answer says so).
void HandCue() {
    const RemotePlayer* rp = Players::Instance().Get(g_own.with);
    int cue = Local(kTheirCue);
    if (!rp || !rp->ped || rp->ped->InVehicle() || !GetObject(cue)) return;
    if (Cmd(0x0737).I(g_own.opponent).I(cue).Run()) Cmd(0x070B).I(g_own.opponent).I(0).Run();  // IS_CHAR_HOLDING_OBJECT, DROP_OBJECT
    Cmd(0x06AB).I(rp->pedHandle).I(1).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE, as POOL2 hides both players' weapons
    // TASK_PICK_UP_OBJECT as POOL2 gives it: into the right hand, no animation (what the copy held dropped first)
    if (!Cmd(0x0737).I(rp->pedHandle).I(cue).Run()) {
        CallMethod<0x5E0360>(rp->ped, false);  // CPed::DropEntityThatThisPedIsHolding
        Cmd(0x070A).I(rp->pedHandle).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    g_own.cue = cue;
}

// the cue back to the bar's opponent: POOL2 picks it up again once told the truth
void CueBack() {
    const RemotePlayer* rp = g_own.cue >= 0 && g_own.with != 0xFF ? Players::Instance().Get(g_own.with) : nullptr;
    if (rp && rp->ped && GetObject(g_own.cue) && Cmd(0x0737).I(rp->pedHandle).I(g_own.cue).Run())
        Cmd(0x070B).I(rp->pedHandle).I(0).Run();  // DROP_OBJECT
    if (rp && rp->ped) Cmd(0x06AB).I(rp->pedHandle).I(0).Run();  // its weapon shown again
    g_own.cue = -1;
}

void OwnerStart() {
    g_own.on = true, g_own.askUntil = 0;
    g_own.inputMs = NowMs();
    // POOL2 gives the bet back when its second pad joins and pays nothing to either player: the game for money is ours
    g_own.stake = g_own.accepted ? std::clamp(Local(kBet), 0, 1000) : 0;
    Send(OP_START, g_own.with);
    if (g_own.stake > 0) SendStake(g_own.with, g_own.stake);
    contest::Drop();  // played together now: the game's winner is the result
    ui::TheChat().AddSystem(Format(TR("Партия вдвоём. Вторым играет %s. Вы бьёте по очереди.",
                                      "A game for two. %s plays second. You take turns."),
                                   Name(g_own.with).c_str()));
    if (g_own.stake > 0)
        ui::TheChat().AddSystem(Format(TR("Ставка $%d. Проигравший отдаёт её победителю.",
                                          "The stake is $%d. The loser pays it to the winner."),
                                       g_own.stake));
    LOGI("Pool for two with %s at our table, stake $%d", Name(g_own.with).c_str(), g_own.stake);
}

// the second player plays at our table, or will as soon as its game goes on
bool AtOurTable() { return g_own.on && (!g_own.alone || g_own.quiet); }

void OwnerEnd() {
    if (CPed* npc = GetPed(g_own.opponent)) npc->Flags() |= 0x80u;  // CEntity::m_bIsVisible
    CueBack();
    if (g_own.with != 0xFF) Players::Instance().SetAvatar(g_own.with, -1);
    if (!g_own.on) {
        Send(OP_FAIL, g_own.with, Pool2() ? 0 : 1);  // the bet screen was behind us (our game had begun alone), or we left it
        LOGI("Pool for two: our game began alone or the table was left");
    } else if (AtOurTable()) {
        Send(OP_END, g_own.with);
        LOGI("Pool for two over");
    }
    g_own = {};
}

// The second player's turns are ours. Gone mid-game, or in a game of its own, the bar's opponent stands there again. Quiet
// (a window minimized, a phone put away: 13 s of it ended a game for two for good, 22.12) its copy plays on at the table by
// our pad, and its first new pad brings it back (OwnerBack).
void OwnerAlone(bool busy = false, bool quiet = false) {
    bool told = g_own.alone;  // quiet before it was gone
    g_own.alone = true, g_own.quiet = quiet;
    if (!quiet) {
        if (CPed* npc = GetPed(g_own.opponent)) npc->Flags() |= 0x80u;
        CueBack();
        Players::Instance().SetAvatar(g_own.with, -1);
    }
    LOGI("Pool for two: %s %s, its shots are ours", Name(g_own.with).c_str(), quiet ? "is quiet" : busy ? "plays its own game" : "is gone");
    if (told) return;
    ui::TheChat().AddSystem(Format(busy    ? TR("У игрока %s началась своя партия. Теперь за второго игрока бьёте вы.",
                                                "%s has started their own game. You now take the second player's shots.")
                                   : quiet ? TR("Игрок %s не отвечает. Теперь за второго игрока бьёте вы.",
                                                "%s is not responding. You now take the second player's shots.")
                                           : TR("Игрок %s вышел из игры. Теперь за второго игрока бьёте вы.",
                                                "%s has left the game. You now take the second player's shots."),
                                   Name(g_own.with).c_str()));
}

void OwnerBack() {
    g_own.alone = g_own.quiet = false;
    g_own.inputMs = NowMs();
    g_own.mx = g_own.my = 0.0f;
    ui::TheChat().AddSystem(Format(TR("Игрок %s вернулся и снова играет вторым.", "%s is back and plays second again."),
                                   Name(g_own.with).c_str()));
    LOGI("Pool for two: %s is back at our table", Name(g_own.with).c_str());
}

void Won(uint8_t second) {
    Send(OP_RESULT, g_own.with, second);
    ui::TheChat().AddSystem(second ? Format(TR("Партия окончена. Побеждает %s.",
                                               "The game is over. %s wins."), Name(g_own.with).c_str())
                                   : TR("Партия окончена. Вы победили.", "The game is over. You win."));
    LOGI("Pool for two: %s won", second ? "the second player" : "we");
    Settle(g_own.stake, !second);
    g_own.stake = 0;
}

// a cue's own animation (POOL_*_O) and its IFP block, null and -1 for none
void* CueAnim(int cue, int& block) {
    block = -1;
    CObject* o = GetObject(cue);
    auto* clump = o ? (uint8_t*)o->RwObject() : nullptr;
    if (!clump || clump[0] != 2 || !Call<0x4D6760, bool>(clump)) return nullptr;  // an RpClump, RpAnimBlendClumpIsInitialized
    void* a = anim::Main(clump);
    int idx = -1;
    if (!a || !anim::Locate(anim::Hierarchy(a), block, idx)) block = -1;
    return a;
}

void SendView(CPed* npc) {
    uintptr_t c = addr::TheCamera;
    CVector src, front;
    float fov;
    if (Ref<uint8_t>(c + GAME_FIELD_OFFSET("CCamera", "m_uiTransitionState", 0x58))) {  // m_bTransitionState: the drawn pose is interpolated in CCamera, not in the cam
        src = Ref<CVector>(c + GAME_FIELD_OFFSET("CCamera", "m_cameraMatrix", 0x974) + GAME_FIELD_OFFSET("CMatrix", "tx", 0x30)), front = Ref<CVector>(c + GAME_FIELD_OFFSET("CCamera", "m_cameraMatrix", 0x974) + GAME_FIELD_OFFSET("CMatrix", "xy", 0x10)), fov = Ref<float>(c + GAME_FIELD_OFFSET("CCamera", "FOVDuringInter", 0xEC));
    } else {
        src = cam::Source(), front = cam::Front(), fov = cam::Fov();
    }
    CVector at = npc->GetPosition();
    void* a = anim::Main(npc->RwObject());
    int block = -1, idx = -1;
    if (!a || !anim::Locate(anim::Hierarchy(a), block, idx)) block = -1;  // Locate leaves an unknown block's number
    // the opponent's cue's own animation (POOL_*_O, in step with its holder's): the second player's hand holds its mirror
    int cueBlock = -1;
    void* ca = CueAnim(Local(kTheirCue), cueBlock);
    Writer w(proto::G_POOL);
    w.U8(OP_VIEW), w.U8(g_own.with);
    w.Vec({src.x, src.y, src.z}), w.Vec({front.x, front.y, front.z}), w.F32(fov);
    w.Vec({at.x, at.y, at.z}), w.F32(npc->CurrentRotation());
    w.U32(block >= 0 ? anim::BlockKey(block) : 0), w.U32(a ? anim::NameKey(anim::Hierarchy(a)) : 0);
    w.F32(a ? anim::CurrentTime(a) : 0.0f), w.F32(a ? Field<float>(a, GAME_FIELD_OFFSET("CAnimBlendAssociation", "m_fSpeed", 0x24)) : 1.0f), w.U16(a ? anim::Flags(a) : 0);
    w.U8((uint8_t)g_own.turn);
    w.I8(npc->AreaCode());
    w.U32(cueBlock >= 0 ? anim::BlockKey(cueBlock) : 0), w.U32(ca ? anim::NameKey(anim::Hierarchy(ca)) : 0);
    w.F32(ca ? anim::CurrentTime(ca) : 0.0f), w.U16(ca ? anim::Flags(ca) : 0);
    // Our own player and its cue (0.3.6.1, last: older games stop reading before it). Their copies there start each
    // animation when ours does and run it at its speed: the backswing, held by the script at speed 0, never showed
    CPlayerPed* me = FindPlayerPed(0);
    void* o = me ? anim::Main(me->RwObject()) : nullptr;
    int ourBlock = -1;
    if (!o || !anim::Locate(anim::Hierarchy(o), ourBlock, idx)) ourBlock = -1;
    w.U32(ourBlock >= 0 ? anim::BlockKey(ourBlock) : 0), w.U32(o ? anim::NameKey(anim::Hierarchy(o)) : 0);
    w.F32(o ? anim::CurrentTime(o) : 0.0f), w.F32(o ? Field<float>(o, GAME_FIELD_OFFSET("CAnimBlendAssociation", "m_fSpeed", 0x24)) : 1.0f);
    void* oc = CueAnim(Local(kOurCue), cueBlock);
    w.U32(cueBlock >= 0 ? anim::BlockKey(cueBlock) : 0), w.U32(oc ? anim::NameKey(anim::Hierarchy(oc)) : 0);
    w.F32(oc ? anim::CurrentTime(oc) : 0.0f);
    // the corner's cue ball: drawn now, and the struck point from its middle to its edge (-1..1)
    auto f = [](int n) { return Ref<float>(game::ResolveKey(kMissionLocals) + (uintptr_t)n * 4); };
    float bw = f(kSpinBall + 2), bh = f(kSpinBall + 3);
    bool spin = NowMs() - g_own.spinMs < 200 && bw > 1.0f && bh > 1.0f;
    w.U8(spin ? 1 : 0);
    w.F32(spin ? (f(kSpinPoint) - f(kSpinBall)) / (bw * 0.5f) : 0.0f), w.F32(spin ? (f(kSpinPoint + 1) - f(kSpinBall + 1)) / (bh * 0.5f) : 0.0f);
    Net().Send(proto::CH_STATE, w);
}

// the game's objects (the balls, the opponent's cue, the aiming one): ours is in our copy's hand there (Props), the
// opponent's in the second player's own hand there
void SendObjects() {
    struct Entry {
        uint8_t slot;
        uint16_t model;
        CVector pos;
        float q[4];
        uint8_t look;  // 1: shown, 2: held there
    };
    std::vector<Entry> list;
    int ourCue = Local(kOurCue), theirCue = Local(kTheirCue);
    for (int i = 0, n = game::MissionCleanupSlots(); i < n; ++i) {
        uintptr_t e = game::ResolveKey(kMissionCleanUp) + (uintptr_t)i * GAME_CLASS_SIZE("cleanup_entity_struct", 8);
        int h = Ref<int32_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Id", 4));
        CObject* o = Ref<uint8_t>(e + GAME_FIELD_OFFSET("cleanup_entity_struct", "Type", 0)) == 3 ? GetObject(h) : nullptr;  // MISSION_CLEANUP_ENTITY_TYPE_OBJECT
        if (!o || h == ourCue) continue;
        // Shown as here. The aiming line's ten small cue balls (347@, SET_OBJECT_SCALE 0.3) are made anew each frame and
        // have no model in place yet when sent: asked for one too, they went out hidden and the second player aimed
        // with no line (30.10). Their size goes in bits 2-7 of the look, in 32nds (older games read bits 0-1).
        int scale = std::clamp((int)std::lround(Field<float>(o, GAME_FIELD_OFFSET("CObject", "m_fScale", 0x15C)) * 32.0f), 1, 63);  // CObject::m_fScale
        Entry x{(uint8_t)i, (uint16_t)o->ModelIndex(), o->GetPosition(), {0, 0, 0, 1},
                (uint8_t)((o->IsVisible() ? 1 : 0) | (h == theirCue ? 2 : 0) | (scale << 2))};
        // its matrix (CPlaceable), as the other copies of objects go (Props, Objects). GET_OBJECT_QUATERNION read the
        // model's (CEntity::GetModellingMatrix), none while no model is in place: the owner's game crashed at the table's
        // start (0x0059C3E4)
        if (CMatrix* mx = o->Matrix()) {
            Quat r = Quat::FromMatrix(*mx);
            x.q[0] = r.x, x.q[1] = r.y, x.q[2] = r.z, x.q[3] = r.w;
        }
        list.push_back(x);
        if (!g_own.ballTold && h != theirCue && (x.look & 1)) {
            g_own.ballTold = true;
            LOGI("Pool for two: our object %d (model %d) at %.2f,%.2f,%.2f, area %d", i, (int)x.model, x.pos.x, x.pos.y, x.pos.z,
                 (int)o->AreaCode());
        }
    }
    Writer w(proto::G_POOL);
    w.U8(OP_OBJECTS), w.U8(g_own.with);
    w.U8((uint8_t)list.size());
    for (const Entry& x : list) {
        w.U8(x.slot), w.U16(x.model), w.Vec({x.pos.x, x.pos.y, x.pos.z});
        for (float f : x.q) w.F32(f);
        w.U8(x.look);
    }
    Net().Send(proto::CH_STATE, w);
}

void OwnerUpdate() {
    if (g_own.with == 0xFF) return;
    if (!Pool2() || (g_own.on && Local(kTwoPlayers) != 1)) return OwnerEnd();  // the game is over
    if (!g_own.on) {
        if (Local(kTwoPlayers) == 1) OwnerStart();
        else if (BetMade() || NowMs() > g_own.askUntil) OwnerEnd();
        return;
    }
    int turn = Local(kTurn);
    if (turn != g_own.turn) g_own.mx = g_own.my = 0.0f;  // the mouse moved before its turn aims nothing
    g_own.turn = turn;
    if (g_own.alone && !g_own.quiet) return;
    // the second player's game stands (a window minimized, a hang): its pad comes every frame, and with none for 10 s
    // POOL2 would wait for its shot for good
    if (!g_own.alone && NowMs() - g_own.inputMs > kQuietMs) OwnerAlone(false, true);
    g_own.opponent = Local(kOpponent);
    CPed* npc = GetPed(g_own.opponent);
    if (!npc) return;
    npc->Flags() &= ~0x80u;  // the copy stands there instead
    Players::Instance().SetAvatar(g_own.with, g_own.opponent);
    HandCue();
    if (g_own.alone || NowMs() - g_own.sentMs < kViewMs) return;
    g_own.sentMs = NowMs();
    SendView(npc);
    SendObjects();
}

void ReadInput(Reader& r) {
    int16_t v[24] = {};
    for (int i = 0; i < 20; ++i) v[i] = r.I16();
    bool joypad = r.U8() != 0;
    float mx = r.F32(), my = r.F32();
    if (!r.Ok() || !std::isfinite(mx) || !std::isfinite(my)) return;
    for (int i = 0; i < 4; ++i) v[i] = std::clamp<int16_t>(v[i], -128, 128);  // the sticks, as a pad of the game has them
    memcpy(&g_own.pad, v, sizeof v);
    g_own.joypad = joypad;
    g_own.inputMs = NowMs();
    if (g_own.turn == 1)
        g_own.mx = std::clamp(g_own.mx + std::clamp(mx, -200.0f, 200.0f), -2000.0f, 2000.0f),
        g_own.my = std::clamp(g_own.my + std::clamp(my, -200.0f, 200.0f), -2000.0f, 2000.0f);
}

// ---------------------------------------------------------------- the second player: the table is the owner's
struct Mirror {
    int handle = -1;
    uint16_t model = 0;
    CVector from, to;  // a view moves it from where it was shown to where it is there, in kGlideMs
    float qFrom[4] = {0, 0, 0, 1}, qTo[4] = {0, 0, 0, 1};
    uint64_t ms = 0;
};
struct Joined {
    uint8_t from = 0xFF;
    bool begun = false;       // our player is its second one: not while our own POOL2 still goes (JoinBegin)
    uint64_t viewMs = 0;      // the owner's last view came then
    CVector src, front;       // the owner's camera
    float fov = 70.0f;
    bool camOn = false;
    CVector shownSrc, shownFront;
    float shownFov = 70.0f;
    uint64_t shownMs = 0;
    CVector at, start;        // the opponent's place now and at our first view (where our bar's own opponent waits)
    float heading = 0.0f;
    Timed body;               // the opponent's animation
    uint16_t flags = 0;
    int8_t area = 0;
    bool placed = false;      // brought to the owner's table (its interior's door used as a door)
    void* applied = nullptr;  // the animation our player plays of the opponent's
    Timed cue;                // the opponent's cue's own animation there
    uint16_t cueFlags = 0;
    Timed ownerBody, ownerCue;  // the owner's own player's and its cue's (none from an owner's game before 0.3.6.1)
    bool spin = false;          // the owner's screen shows the corner's cue ball
    float spinX = 0.0f, spinY = 0.0f, spinShownX = 0.0f, spinShownY = 0.0f;  // the struck point on it, there and here
    int cueSlot = -1;                    // its mirror's: in our player's hand here
    void* cueApplied = nullptr;
    std::map<uint8_t, Mirror> mirrors;  // the owner's objects by their cleanup slot
    std::vector<CPed*> hidden;          // our bar's own opponent at the table
    uint64_t hideMs = 0;
    int told = -1;                      // the objects shown and hidden last logged (shown << 8 | hidden)
    bool ballTold = false;              // a ball's state here logged once a game (29.10: made, shown and not seen)
    int32_t stake = 0;                  // what the loser gives the winner (ours: no more than we have)
} g_join;

void DeleteMirror(Mirror& m) {
    if (m.handle >= 0 && GetObject(m.handle)) Cmd(0x0108).I(m.handle).Run();  // DELETE_OBJECT
    m.handle = -1;
}

// the mirror of the opponent's cue, in our player's hand: -1 while there is none
int CueMirror() {
    auto it = g_join.mirrors.find((uint8_t)g_join.cueSlot);
    return g_join.cueSlot >= 0 && it != g_join.mirrors.end() && it->second.handle >= 0 && GetObject(it->second.handle) ? it->second.handle : -1;
}

void StopCamera() {
    if (!g_join.camOn) return;
    g_join.camOn = false;
    Cmd(0x0925).Run();  // CAMERA_RESET_NEW_SCRIPTABLES
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
}

// the second player: we said yes to that player's pool contest and its bet comes (Expect): our own table offers no game
// meanwhile. With the owner betting (0.3.3) the second player started one at its own table, and the game for two then
// put the owner's cue in its hand over its own POOL2's one, which went out of the world: its POOL2 crashed (31.10).
uint8_t g_expectFrom = 0xFF;
uint64_t g_expectMs = 0;  // since then

bool Expected() { return g_expectFrom != 0xFF && NowMs() - g_expectMs < kExpectMs; }
bool Coming() { return g_join.from != 0xFF && !g_join.begun; }  // its game has begun, our own POOL2 still goes

// a game of our own runs all the same: the owner plays the second player's shots itself
void JoinBusy(uint8_t from) {
    Send(OP_BUSY, from);
    ui::TheChat().AddSystem(Format(TR("Вы начали свою партию. За столом игрока %s за второго игрока теперь бьёт "
                                      "он сам.",
                                      "You have started your own game. At %s's table they now take the second "
                                      "player's shots."),
                                   Name(from).c_str()));
    LOGI("Pool for two at %s's table refused: a POOL2 of our own runs", Name(from).c_str());
}

void JoinBegin() {
    g_join.begun = true;
    g_join.viewMs = NowMs();
    Cmd(0x01B4).I(0).I(0).Run();  // SET_PLAYER_CONTROL off: our buttons play at the owner's table
    Cmd(0x0581).I(0).Run();       // DISPLAY_RADAR off, as at a table of our own
    Cmd(0x0826).I(0).Run();       // DISPLAY_HUD
    if (CPlayerPed* me = FindPlayerPed(0)) {
        Cmd(0x04D7).I(GetPedRef(me)).I(1).Run();  // FREEZE_CHAR_POSITION: placed by the view
        Cmd(0x06AB).I(GetPedRef(me)).I(1).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE: the cue in hand, as POOL2 has it
    }
}

void JoinStart(uint8_t from) {
    // Only the game we said yes to, in its time. A start from anyone froze our player at that table, in the host's
    // mission too: a contest called off for a mission left its owner a minute to bet, and that bet started the game.
    if (from != g_expectFrom || !Expected()) {
        Send(OP_BUSY, from, 1);
        LOGI("Pool for two at %s's table refused: not a game we wait for", Name(from).c_str());
        return;
    }
    g_expectFrom = 0xFF;
    if (Pool2() && BetMade()) return JoinBusy(from);
    g_join = {};
    g_join.from = from;
    g_join.viewMs = NowMs();
    contest::Drop();  // played together now
    ui::TheChat().AddSystem(Format(TR("Партия вдвоём за столом игрока %s. Вы играете вторым. Вы бьёте по очереди.",
                                      "A game for two at %s's table. You play second. You take turns."),
                                   Name(from).c_str()));
    LOGI("Pool for two at %s's table%s", Name(from).c_str(), Pool2() ? ", once our own one is left" : "");
    // Our own POOL2, left at its bet screen for this game (Answer), takes some frames to end, and gives our player its place
    // and its control back at that end: this game begins after it (JoinUpdate)
    if (!Pool2()) JoinBegin();
}

void LetGo(CPlayerPed* me);

void JoinEnd() {
    if (g_join.from == 0xFF) return;
    if (!g_join.begun) {  // our own POOL2 still has our player
        g_join = {};
        return;
    }
    if (CPlayerPed* me = FindPlayerPed(0); me && CueMirror() >= 0 && Cmd(0x0737).I(GetPedRef(me)).I(CueMirror()).Run())
        Cmd(0x070B).I(GetPedRef(me)).I(0).Run();  // IS_CHAR_HOLDING_OBJECT, DROP_OBJECT: the cue out of our hand before it goes
    for (auto& [slot, m] : g_join.mirrors) DeleteMirror(m);
    for (CPed* p : g_join.hidden)
        if (IsPedValid(p)) p->Flags() |= 0x80u;
    StopCamera();
    if (CPlayerPed* me = FindPlayerPed(0)) {
        if (void* clump = me->RwObject())
            for (void* a = anim::First(clump); a; a = anim::Next(a))
                if (anim::Hierarchy(a) == g_join.applied && anim::BlendDelta(a) >= 0.0f) anim::FadeOut(a);
        LetGo(me);  // frozen until it stands on the floor
        Cmd(0x06AB).I(GetPedRef(me)).I(0).Run();  // HIDE_CHAR_WEAPON_FOR_SCRIPTED_CUTSCENE off
        Cmd(0x0792).I(GetPedRef(me)).Run();       // CLEAR_CHAR_TASKS_IMMEDIATELY: its own stance back
    }
    Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL
    Cmd(0x0581).I(1).Run();       // DISPLAY_RADAR
    Cmd(0x0826).I(1).Run();       // DISPLAY_HUD
    LOGI("Pool for two at %s's table: over", Name(g_join.from).c_str());
    g_join = {};
}

void ReadView(Reader& r) {
    Vec3 s = r.Vec(), f = r.Vec();
    float fov = r.F32();
    Vec3 at = r.Vec();
    float heading = r.F32();
    int16_t block = (int16_t)anim::BlockByKey(r.U32());  // by names: each game's indices are its own
    uint32_t key = r.U32();
    float time = r.F32(), speed = r.F32();
    uint16_t flags = r.U16();
    r.U8();  // whose turn: the owner's game decides it
    int8_t area = r.I8();
    int16_t cueBlock = (int16_t)anim::BlockByKey(r.U32());
    uint32_t cueKey = r.U32();
    float cueTime = r.F32();
    uint16_t cueFlags = r.U16();
    CVector front{f.x, f.y, f.z};
    float fl = front.Length();
    if (!r.Ok() || !std::isfinite(s.x) || !std::isfinite(at.x) || !(fl > 0.5f && fl < 1.5f) || !(fov > 5.0f && fov < 170.0f) ||
        !std::isfinite(time) || !std::isfinite(speed) || !std::isfinite(cueTime))
        return;
    g_join.src = {s.x, s.y, s.z}, g_join.front = front, g_join.fov = fov;
    g_join.at = {at.x, at.y, at.z}, g_join.heading = heading;
    g_join.body.Take(block, key, time, speed), g_join.flags = flags;
    g_join.cue.Take(cueBlock, cueKey, cueTime, speed), g_join.cueFlags = cueFlags;  // POOL2 keeps it at its holder's time
    if (r.Remaining() >= 37) {
        int16_t ob = (int16_t)anim::BlockByKey(r.U32());
        uint32_t ok = r.U32();
        float ot = r.F32(), os = r.F32();
        g_join.ownerBody.Take(ob, ok, ot, os);
        int16_t ocb = (int16_t)anim::BlockByKey(r.U32());
        uint32_t ock = r.U32();
        g_join.ownerCue.Take(ocb, ock, r.F32(), os);
        bool spin = r.U8() == 1;
        float x = r.F32(), y = r.F32();
        g_join.spinX = std::clamp(x, -1.0f, 1.0f), g_join.spinY = std::clamp(y, -1.0f, 1.0f);
        if (spin && !g_join.spin) g_join.spinShownX = g_join.spinX, g_join.spinShownY = g_join.spinY;
        g_join.spin = spin && r.Ok();
    }
    g_join.area = area;
    g_join.viewMs = NowMs();
    if (!g_join.placed) {  // into the owner's bar, by its door
        if (const RemotePlayer* owner = Players::Instance().Get(g_join.from)) Players::Instance().GoTo(*owner, g_join.at, true);
        g_join.start = g_join.at;
        g_join.placed = true;
    }
    if (!g_join.camOn) {
        CVector look = g_join.src + g_join.front * 10.0f;
        Cmd(0x015F).F(g_join.src.x).F(g_join.src.y).F(g_join.src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
        Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();  // POINT_CAMERA_AT_POINT, a jump cut: the script's camera
        Cmd(0x0925).Run();                                     // CAMERA_RESET_NEW_SCRIPTABLES
        Cmd(0x0930).I(1).Run();                                // CAMERA_PERSIST_POS
        Cmd(0x092F).I(1).Run();                                // CAMERA_PERSIST_TRACK
        Cmd(0x0931).I(1).Run();                                // CAMERA_PERSIST_FOV
        g_join.shownSrc = g_join.src, g_join.shownFront = g_join.front, g_join.shownFov = g_join.fov, g_join.shownMs = NowMs();
        g_join.camOn = true;
    }
}

// A view comes each 50 ms or so, and a ball rolled up to half a metre in between: shown there at once, the balls jumped
// across the table (28.10). Each glides from where it is shown to its newest place in kGlideMs.
float Glide(const Mirror& m, uint64_t now) { return std::clamp((float)(now - m.ms) / (float)kGlideMs, 0.0f, 1.0f); }
void Shown(const Mirror& m, float k, CVector& at, float q[4]) {
    at = m.from + (m.to - m.from) * k;
    float dot = 0.0f, len = 0.0f;
    for (int i = 0; i < 4; ++i) dot += m.qFrom[i] * m.qTo[i];
    float s = dot < 0.0f ? -1.0f : 1.0f;  // the shorter way round
    for (int i = 0; i < 4; ++i) q[i] = m.qFrom[i] + (s * m.qTo[i] - m.qFrom[i]) * k, len += q[i] * q[i];
    len = std::sqrt(len);
    for (int i = 0; i < 4; ++i) q[i] = len > 1e-6f ? q[i] / len : m.qTo[i];
}
// As the other copies of objects go (Props, Objects): out of the world, the matrix, back in. Turned by
// SET_OBJECT_QUATERNION and moved with no new place in the world's lists, the balls were made and "shown" here but never
// seen at the owner's table (28.10, three tests).
void Place(CObject* o, const CVector& at, const float q[4]) {
    CMatrix* mx = o->Matrix();
    if (!mx) return;
    WorldRemove(o);
    Quat{q[0], q[1], q[2], q[3]}.ToMatrix(*mx);
    mx->pos = at;               // no offset to its base
    CallMethod<0x446F90>(o);    // CEntity::UpdateRW
    CallMethod<0x532B00>(o);    // CEntity::UpdateRwFrame
    WorldAdd(o);
}
bool Still(const Mirror& m) { return (m.to - m.from).Length() < 0.001f && !memcmp(m.qFrom, m.qTo, sizeof m.qTo); }

void MoveMirrors() {
    uint64_t now = NowMs();
    for (auto& [slot, m] : g_join.mirrors) {
        CObject* o = m.handle >= 0 ? GetObject(m.handle) : nullptr;
        if (!o || slot == g_join.cueSlot || Still(m) || now - m.ms > kGlideMs + 100) continue;  // placed already, or in our hand
        CVector at;
        float q[4];
        Shown(m, Glide(m, now), at, q);
        Place(o, at, q);
    }
}

void ReadObjects(Reader& r) {
    uint8_t n = r.U8();
    std::set<uint8_t> seen;
    for (int k = 0; k < n; ++k) {
        uint8_t slot = r.U8();
        uint16_t model = r.U16();
        Vec3 p = r.Vec();
        float q[4];
        for (float& f : q) f = r.F32();
        uint8_t look = r.U8();
        bool visible = look & 1, held = look & 2;  // held: the opponent's cue, in our hand (HoldCue)
        float scale = (look >> 2) ? (look >> 2) / 32.0f : 1.0f;  // an older owner's game sends none
        if (!r.Ok() || !std::isfinite(p.x) || !std::isfinite(q[0])) return;
        if (held) g_join.cueSlot = slot;
        seen.insert(slot);
        Mirror& m = g_join.mirrors[slot];
        if (m.handle >= 0 && (m.model != model || !GetObject(m.handle))) DeleteMirror(m);
        bool made = false;
        if (m.handle < 0) {
            // an object's model, and room for it: a ped's or a car's went to CREATE_OBJECT, and 255 slots took the pool
            if (!IsObjectModel(model) || slot >= 64 || !HasRoom(ObjectPool(), kKeepObjects, "object")) continue;
            if (!IsModelLoaded(model)) {
                // in the background, the next view makes it. With no flag the request lasted one streaming update
                // (CStreaming::PurgeRequestList): no balls for the first 20 s of a game (28.10)
                RequestModel(model, 0x10 /* PRIORITY_REQUEST */);
                continue;
            }
            Cmd(0x0107).I(model).F(p.x).F(p.y).F(p.z).Out(&m.handle).Run();  // CREATE_OBJECT
            if (m.handle < 0) continue;
            m.model = model;
            Cmd(0x0382).I(m.handle).I(0).Run();  // SET_OBJECT_COLLISION off: nothing here rolls it
            Cmd(0x0550).I(m.handle).I(1).Run();  // FREEZE_OBJECT_POSITION
            made = true;
        }
        CObject* o = GetObject(m.handle);
        if (!o) continue;
        if (!o->RwObject()) CallMethod<0x533D30>(o);  // CEntity::CreateRwObject: nothing is drawn of one with no model in place
        // in the area our player is in, at the owner's table: the opponent's area the view brings can be the street's (a
        // script's person keeps area 0), and the balls were made, shown and never seen in the bar (28.10, twice)
        if (int area = Ref<int32_t>(0xB72914); o->AreaCode() != area) Cmd(0x0566).I(m.handle).I(area).Run();  // CGame::currArea, SET_OBJECT_AREA_VISIBLE
        Field<float>(o, GAME_FIELD_OFFSET("CObject", "m_fScale", 0x15C)) = scale;  // CObject::m_fScale, applied by CObject::PreRender
        if (held) continue;  // our hand places and shows it
        uint64_t now = NowMs();
        CVector at, to{p.x, p.y, p.z};
        float shown[4];
        Shown(m, Glide(m, now), at, shown);
        bool jump = made || (to - at).Length() > 1.0f;  // new, or put back on the table: there at once
        m.from = jump ? to : at;
        memcpy(m.qFrom, jump ? q : shown, sizeof m.qFrom);
        m.to = to;
        memcpy(m.qTo, q, sizeof m.qTo);
        m.ms = now;
        if (jump) Place(o, to, q);
        if (o->IsVisible() != visible) Cmd(0x0750).I(m.handle).I(visible ? 1 : 0).Run();  // SET_OBJECT_VISIBLE
    }
    for (auto it = g_join.mirrors.begin(); it != g_join.mirrors.end();)
        if (!seen.count(it->first)) {
            DeleteMirror(it->second);
            it = g_join.mirrors.erase(it);
        } else {
            ++it;
        }
    // 28.10: no balls at all for the first seconds of a game for two, with nothing to tell why
    int shown = 0, hidden = 0;
    for (auto& [slot, m] : g_join.mirrors)
        if (CObject* o = m.handle >= 0 ? GetObject(m.handle) : nullptr) ++(o->IsVisible() ? shown : hidden);
    if ((shown << 8 | hidden) != g_join.told) {
        g_join.told = shown << 8 | hidden;
        LOGI("Pool for two: %d of the table's %d objects made here, %d shown", shown + hidden, (int)n, shown);
    }
    // the balls were made and shown here, and the second player saw none (28-29.10): one of them as it stands, once
    for (auto& [slot, m] : g_join.mirrors) {
        CObject* o = m.handle >= 0 && !g_join.ballTold && slot != g_join.cueSlot ? GetObject(m.handle) : nullptr;
        if (!o || !o->IsVisible()) continue;
        g_join.ballTold = true;
        CVector at = o->GetPosition(), table{0, 0, 0};
        if (CPoolHeader* pool = ObjectPool())  // the table here (k_pooltablesm, k_pooltableb), to compare the heights
            for (int i = 0; i < pool->size; ++i) {
                auto* t = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                if (pool->byteMap[i] >= 0 && TableModel(t->ModelIndex()) && (t->GetPosition() - at).Length() < 5.0f)
                    table = t->GetPosition();
            }
        LOGI("Pool for two: object %d (model %d) at %.2f,%.2f,%.2f, area %d (ours %d), model in place %d, on screen %d, "
             "%.1f m from the camera, the table here at %.2f,%.2f,%.2f", (int)slot, (int)o->ModelIndex(), at.x, at.y, at.z,
             (int)o->AreaCode(), Ref<int32_t>(0xB72914), o->RwObject() != nullptr, (int)CallMethod<0x534540, bool>(o),
             (at - cam::Source()).Length(), table.x, table.y, table.z);
        break;
    }
}

// our player in the opponent's place, playing its animation at its time
void Puppet() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!g_join.placed || !me || me->InVehicle()) return;
    me->CurrentRotation() = me->AimingRotation() = g_join.heading;
    // frozen, the player's matrix kept its old way while the angle turned: it struck across the table (28.10, "Карл не в
    // ту сторону бьет")
    game::SetEntityHeading(me, g_join.heading);
    SetEntityPosition(me, g_join.at);
    me->MoveSpeed() = CVector{};
    void* clump = me->RwObject();
    void* h = g_join.body.block >= 0 ? anim::Find(g_join.body.block, g_join.body.key) : nullptr;
    if (!clump || !h) return;
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (!mine) mine = anim::Blend(clump, h, g_join.flags, 8.0f);
    if (!mine) return;
    // held, exactly: put right only when 0.15 s off, the arms stood through most of the backswing (21.12)
    g_join.body.Put(mine, anim::TotalTime(h), (g_join.flags & anim::F_LOOPED) != 0, 0.15f);
    g_join.applied = h;
}

// The owner's copy at the table and the cue in its hand, by the view: Anims and Props started their animations, and from
// there each ran by itself. The owner's backswing stood still here, and its cue struck at once and stayed at its end.
void OwnerSwing() {
    auto follow = [](const Timed& t, void* clump) {
        void* h = t.block >= 0 ? anim::Find(t.block, t.key) : nullptr;
        for (void* a = h ? anim::First(clump) : nullptr; a; a = anim::Next(a))
            if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f && !(anim::Flags(a) & anim::F_LOOPED))
                t.Put(a, anim::TotalTime(h), false, 0.1f);
    };
    const RemotePlayer* rp = Players::Instance().Get(g_join.from);
    if (!rp || !rp->ped || rp->ped->InVehicle() || !rp->ped->RwObject()) return;
    follow(g_join.ownerBody, rp->ped->RwObject());
    auto* cue = (CObject*)HeldPropCopy(g_join.from);
    auto* clump = cue ? (uint8_t*)cue->RwObject() : nullptr;
    if (clump && clump[0] == 2 && Call<0x4D6760, bool>(clump)) follow(g_join.ownerCue, clump);  // RpAnimBlendClumpIsInitialized
}

// The opponent's cue in our player's hand, as the owner's game gives it to our copy there (HandCue), with its own
// animation: POOL2 sets that one's time from its holder's each frame, so here it goes on at our player's pace from the view.
// Not one of our props (Props): the owner's game has the cue itself.
void HoldCue() {
    CPlayerPed* me = FindPlayerPed(0);
    int cue = CueMirror();
    CObject* o = cue >= 0 ? GetObject(cue) : nullptr;
    if (!g_join.placed || !me || me->InVehicle() || !o) return;
    int ref = GetPedRef(me);
    // IS_CHAR_HOLDING_OBJECT; TASK_PICK_UP_OBJECT as POOL2 gives it: into the right hand, no animation. Whatever else is
    // in that hand is dropped first: a new hold task over it takes it out of the world (CTaskSimpleHoldEntity)
    if (!Cmd(0x0737).I(ref).I(cue).Run()) {
        CallMethod<0x5E0360>(me, false);  // CPed::DropEntityThatThisPedIsHolding
        Cmd(0x070A).I(ref).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    auto* clump = (uint8_t*)o->RwObject();
    if (!clump || clump[0] != 2) return;  // not built yet, or an atomic: nothing in it moves
    void* h = g_join.cue.block >= 0 ? anim::Find(g_join.cue.block, g_join.cue.key) : nullptr;
    if (!h && g_join.cue.block >= 0) return;  // its IFP is being loaded
    if (!Call<0x4D6760, bool>(clump)) Call<0x4D6720>(clump);  // RpAnimBlendClumpIsInitialized, RpAnimBlendClumpInit
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == g_join.cueApplied && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (mine && h != g_join.cueApplied) {  // another one there now: Blend takes the old one out, none there does it here
        if (!h) anim::FadeOut(mine);
        mine = nullptr;
    }
    if (h && !mine) mine = anim::Blend(clump, h, g_join.cueFlags, 1000.0f);  // at once, as PLAY_OBJECT_ANIM's
    g_join.cueApplied = h;
    if (!mine) return;
    Field<float>(mine, GAME_FIELD_OFFSET("CAnimBlendAssociation", "m_fSpeed", 0x24)) = 0.0f;  // CAnimBlendAssociation::m_fSpeed: its time is set here
    float t = g_join.cue.Now(), total = anim::TotalTime(h);
    anim::SetCurrentTime(mine, (g_join.cueFlags & anim::F_LOOPED) && total > 0.0f ? std::fmod(t, total) : std::clamp(t, 0.0f, total));
}

// our own bar's opponent waits where the owner's stood at the start: two people in one place
void HideOwnOpponent() {
    if (!g_join.placed || NowMs() - g_join.hideMs < 500) return;
    g_join.hideMs = NowMs();
    auto hide = [](CPed* ped) {
        ped->Flags() &= ~0x80u;
        g_join.hidden.push_back(ped);
    };
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        if (!ped->IsPlayer() && ped->IsVisible() && (ped->GetPosition() - g_join.start).Length() <= 2.0f) hide(ped);
    }
    // the one the table's attractor (POOL) keeps in its 1@ waits by the table farther off: it stood in the owner's camera
    // in the opponent's place, idle (28.10, the second player's pictures: BMYPOL2 in a green jacket)
    for (void* s = Ref<void*>(0xA8B42C); s; s = ScriptNext(s))  // CTheScripts::pActiveScripts
        if (!_strnicmp(ScriptLabel(s), "pool", 8))
            if (CPed* own = GetPed(ScriptLocals(s)[1]); own && !own->IsPlayer() && own->IsVisible())  // m_aLocalVars[1]
                hide(own);
}

void ApplyCamera() {
    uint64_t now = NowMs();
    float frame = std::min(0.1f, (now - g_join.shownMs) / 1000.0f);
    g_join.shownMs = now;
    if ((g_join.src - g_join.shownSrc).Length() > 3.0f) {  // a cut
        g_join.shownSrc = g_join.src, g_join.shownFront = g_join.front, g_join.shownFov = g_join.fov;
    } else {
        float k = 1.0f - std::exp(-12.0f * frame);
        g_join.shownSrc += (g_join.src - g_join.shownSrc) * k;
        g_join.shownFront += (g_join.front - g_join.shownFront) * k;
        g_join.shownFov += (g_join.fov - g_join.shownFov) * k;
    }
    g_join.shownFront = g_join.shownFront.Normalized();
    Ref<CVector>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_VectorMoveScript", 0xCE0)) = g_join.shownSrc;                              // m_vecMoveLinear
    Ref<CVector>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_VectorTrackScript", 0xC80)) = g_join.shownSrc + g_join.shownFront * 10.0f;  // m_vecTrackLinear
    Ref<float>(addr::TheCamera + GAME_FIELD_OFFSET("CCamera", "m_MyFOV", 0xCB8)) = std::clamp(g_join.shownFov, 5.0f, 170.0f);      // m_fFOVNew
}

void DrawSpin() {
    if (g_join.from == 0xFF || !g_join.spin || NowMs() - g_join.viewMs > 1000) return;
    g_join.spinShownX += (g_join.spinX - g_join.spinShownX) * 0.3f;
    g_join.spinShownY += (g_join.spinY - g_join.spinShownY) * 0.3f;
    SpinBall(g_join.spinShownX, g_join.spinShownY);
}

// our buttons and mouse to the owner's game, every frame: they are its second pad
void SendInput() {
    Writer w(proto::G_POOL);
    w.U8(OP_INPUT), w.U8(g_join.from);
    int16_t v[24];
    memcpy(v, &GetPad(0)->NewState, sizeof v);
    for (int i = 0; i < 20; ++i) w.I16(v[i]);
    w.U8(Cmd(0x0A4B).Run() ? 1 : 0);  // IS_PC_USING_JOYPAD: how we play
    w.F32(Ref<float>(game::ResolveKey(kMouse) + GAME_FIELD_OFFSET("CMouseControllerState", "m_AmountMoved", 0x0C))), w.F32(Ref<float>(game::ResolveKey(kMouse) + GAME_FIELD_OFFSET("CMouseControllerState", "m_AmountMoved", 0x0C) + 4));
    Net().Send(proto::CH_STATE, w);
}

void JoinUpdate() {
    if (g_join.from == 0xFF) return;
    if (!g_join.begun) {
        if (!Pool2()) return JoinBegin();
        if (!BetMade() && NowMs() - g_join.viewMs <= kQuietMs) return;
        uint8_t from = g_join.from;  // our own game stays after all
        g_join = {};
        return JoinBusy(from);
    }
    if (NowMs() - g_join.viewMs > kViewQuietMs) {  // the owner's game went quiet (its table gone with it)
        LOGI("Pool for two: no view of the table for %llu s", (unsigned long long)(kViewQuietMs / 1000));
        // the owner is told: back from a window minimized for those seconds, its POOL2 waited for our shot for good
        Send(OP_BUSY, g_join.from, 1);
        return JoinEnd();
    }
    Puppet();
    HoldCue();
    OwnerSwing();
    MoveMirrors();
    HideOwnOpponent();
    SendInput();
}

// ---------------------------------------------------------------- the table: POOL2 lowers it
// POOL2 lowers its table by 10 cm for a game and lays the balls on it there (SET_OBJECT_COORDINATES of its 163@, raised
// again at its end). The other game's table stood where the map has it, and the owner's balls there (a game for two's
// copies, or a game alone's, Props) lay inside it: the second player saw none (28-30.10). A game with a POOL2 of its own
// tells everyone its table's pose; the others move their own table there, and back once that stops.
struct Table {
    int ref = -1;     // our own table, standing as the other game's
    CVector pos;      // where it stood here before
    float q[4] = {0, 0, 0, 1};
    uint64_t ms = 0;  // the other game's last word of it
};
std::map<uint8_t, Table> g_tables;  // by the player whose game moved its table
CVector g_toldTable;                // our POOL2's table where it was told last, and when
uint64_t g_toldTableMs = 0;

void SendTable() {
    CObject* t = Pool2() ? GetObject(Local(kTable)) : nullptr;
    if (!t || !TableModel(t->ModelIndex()) || !t->Matrix()) return;
    CVector at = t->GetPosition();
    if ((at - g_toldTable).Length() < 0.01f && NowMs() - g_toldTableMs < kTableMs) return;
    g_toldTable = at, g_toldTableMs = NowMs();
    Quat r = Quat::FromMatrix(*t->Matrix());
    Writer w(proto::G_POOL);
    w.U8(OP_TABLE), w.U8(0xFF);  // everyone's
    w.U16((uint16_t)t->ModelIndex()), w.Vec({at.x, at.y, at.z});
    w.F32(r.x), w.F32(r.y), w.F32(r.z), w.F32(r.w);
    Net().Send(proto::CH_STATE, w);
}

void PutTableBack(Table& t) {
    if (CObject* o = t.ref >= 0 ? GetObject(t.ref) : nullptr) {
        Place(o, t.pos, t.q);
        LOGI("Pool table at %.2f,%.2f put back here", t.pos.x, t.pos.y);
    }
    t.ref = -1;
}

void ReadTable(uint8_t from, Reader& r) {
    uint16_t model = r.U16();
    Vec3 p = r.Vec();
    float q[4];
    for (float& f : q) f = r.F32();
    if (!r.Ok() || !TableModel(model) || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
        !std::all_of(q, q + 4, [](float f) { return std::isfinite(f); }))
        return;
    if (Pool2()) return;  // our own game has our table
    CVector at{p.x, p.y, p.z};
    Table& t = g_tables[from];
    CObject* o = t.ref >= 0 ? GetObject(t.ref) : nullptr;
    if (!o || o->ModelIndex() != model) {
        // the same table here: of its model, within a metre (the other game moved it by centimetres)
        o = nullptr;
        float best = 1.0f;
        if (CPoolHeader* pool = ObjectPool())
            for (int i = 0; i < pool->size; ++i) {
                auto* c = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                float d = pool->byteMap[i] >= 0 && c->ModelIndex() == model && c->Matrix() ? (c->GetPosition() - at).Length() : best;
                if (d < best) best = d, o = c;
            }
        if (!o) return;
        t.ref = GetObjectRef(o);
        t.pos = o->GetPosition();
        Quat was = Quat::FromMatrix(*o->Matrix());
        t.q[0] = was.x, t.q[1] = was.y, t.q[2] = was.z, t.q[3] = was.w;
    }
    t.ms = NowMs();
    if ((o->GetPosition() - at).Length() <= 0.005f) return;
    // Our own last game's balls: POOL2 leaves them on the table as temporary objects when it ends at the bet screen, and
    // only its own next game clears them. Our table moved under them, and a racked triangle hung above the other
    // game's balls until we left the bar (30.10). As POOL2's CLEAR_AREA at its start.
    Call<0x5A1980>(o->GetPosition(), 2.0f);  // CObject::DeleteAllTempObjectsInArea
    LOGI("Pool table at %.2f,%.2f: height %.2f here, as in %s's game (%.2f here before)", at.x, at.y, at.z, Name(from).c_str(),
         o->GetPosition().z);
    Place(o, at, q);
}

// The second player let go as POOL2 lets its own two go at its end: on the floor at its waiting place (225@, the table's
// 0,-1.8), and not before that floor is there. Let go where the opponent last stood, the partner fell through the bar's
// floor right after the game (29-30.10, twice).
struct Leave {
    CVector at;
    uint64_t untilMs = 0;
} g_leave;

void LetGo(CPlayerPed* me) {
    CObject* table = nullptr;
    if (auto it = g_tables.find(g_join.from); it != g_tables.end() && it->second.ref >= 0) table = GetObject(it->second.ref);
    if (CPoolHeader* pool = ObjectPool(); !table && pool)  // an owner's game that tells no table: the one by us
        for (int i = 0; i < pool->size; ++i) {
            auto* t = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (pool->byteMap[i] >= 0 && TableModel(t->ModelIndex()) && (t->GetPosition() - me->GetPosition()).Length() < 3.0f) table = t;
        }
    g_leave.at = table && table->Matrix() ? table->GetPosition() - table->Matrix()->forward * 1.8f : me->GetPosition();
    g_leave.untilMs = NowMs() + 5000;
    // the interior's collision comes with our player's own area (CColStore::LoadCollision): the visible one's
    if (int area = Ref<int32_t>(0xB72914); area && me->AreaCode() != area) {
        LOGI("Pool for two: our player's area was %d, the visible one %d", (int)me->AreaCode(), area);
        Cmd(0x0860).I(GetPedRef(me)).I(area).Run();  // SET_CHAR_AREA_VISIBLE
    }
}

void LeaveUpdate() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || g_join.begun) {  // no player, or at a table for two again (frozen by it)
        g_leave = {};
        return;
    }
    bool found = false;
    float z = Call<0x5696C0, float>(g_leave.at.x, g_leave.at.y, g_leave.at.z + 1.0f, &found, (CEntity**)nullptr);  // CWorld::FindGroundZFor3DCoord
    bool floor = found && z > g_leave.at.z - 2.5f;  // not the ground under the interior
    if (!floor && NowMs() < g_leave.untilMs) return;
    int h = GetPedRef(me);
    if (floor) Cmd(0x00A1).I(h).F(g_leave.at.x).F(g_leave.at.y).F(z).Run();  // SET_CHAR_COORDINATES: on it
    Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
    LOGI("Pool for two: let go at %.1f,%.1f,%.1f%s", g_leave.at.x, g_leave.at.y, floor ? z : g_leave.at.z, floor ? "" : ", no floor found there");
    g_leave = {};
}

void TablesUpdate() {
    SendTable();
    if (Pool2()) return;  // our own game has our table: the other game's waits
    for (auto it = g_tables.begin(); it != g_tables.end();)
        if (NowMs() - it->second.ms > kTableQuietMs) {
            PutTableBack(it->second);
            it = g_tables.erase(it);
        } else {
            ++it;
        }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    if (op == OP_TABLE) {  // to everyone
        if (r.Ok() && from != Net().MyId() && core::IsPlayerReady()) ReadTable(from, r);
        return;
    }
    if (!r.Ok() || to != Net().MyId() || from == Net().MyId() || !core::IsPlayerReady()) return;
    switch (op) {
        case OP_START:
            JoinStart(from);
            break;
        case OP_END:
            if (from == g_join.from) JoinEnd();
            break;
        case OP_BUSY:  // the second player's own game runs, or (1) its world went: its shots are ours
            if (from == g_own.with && AtOurTable()) OwnerAlone(r.U8() == 0);
            break;
        case OP_FAIL: {
            if (from == g_expectFrom) g_expectFrom = 0xFF;
            bool away = r.U8() != 0;
            ui::TheChat().AddSystem(Format(away ? TR("Игрок %s сейчас не за столом. Сыграйте свою партию на деньги. "
                                                     "Победит тот, кто выиграет больше.",
                                                     "%s is not at the table now. Play your own game for money. "
                                                     "Whoever wins more is the winner.")
                                                : TR("Игрок %s уже играет с соперником из бара. Сыграйте свою партию "
                                                     "за другим столом.",
                                                     "%s is already playing against someone from the bar. Play your "
                                                     "own game at another table."),
                                           Name(from).c_str()));
            break;
        }
        case OP_RESULT: {
            bool second = r.U8() != 0;
            if (!r.Ok() || from != g_join.from) return;
            ui::TheChat().AddSystem(second ? TR("Партия окончена. Вы победили.", "The game is over. You win.")
                                           : Format(TR("Партия окончена. Побеждает %s.",
                                                       "The game is over. %s wins."), Name(from).c_str()));
            Settle(g_join.stake, second);
            g_join.stake = 0;
            break;
        }
        case OP_STAKE: {
            int32_t stake = r.I32();
            // 0 only from the second player ("I have nothing"): dropped, the owner's stake stood, and the owner's win was
            // paid out of nothing
            if (!r.Ok() || stake < 0 || stake > 1000 || (stake == 0 && from == g_join.from)) return;
            if (from == g_join.from) {  // the owner's bet: ours is no more than we have, and the owner is told so
                g_join.stake = std::min(stake, std::max(Money(), 0));
                if (g_join.stake < stake) SendStake(from, g_join.stake);
                ui::TheChat().AddSystem(g_join.stake > 0 ? Format(TR("Ставка $%d. Проигравший отдаёт её победителю.",
                                                            "The stake is $%d. The loser pays it to the winner."),
                                                                  g_join.stake)
                                                         : TR("У вас нет денег. Партия будет без ставки.",
                                                            "You have no money. The game has no stake."));
                LOGI("Pool for two: the owner's stake $%d, ours $%d", stake, g_join.stake);
            } else if (from == g_own.with && g_own.on && stake < g_own.stake) {
                g_own.stake = stake;
                ui::TheChat().AddSystem(stake ? Format(TR("У игрока %s всего $%d. Ставка снижена до этой суммы.",
                                                          "%s only has $%d. The stake is now that much."),
                                                       Name(from).c_str(), stake)
                                              : Format(TR("У игрока %s нет денег. Партия будет без ставки.",
                                                          "%s has no money. The game has no stake."),
                                                       Name(from).c_str()));
                LOGI("Pool for two: the second player's stake is only $%d", stake);
            }
            break;
        }
        case OP_VIEW:
            if (from == g_join.from && g_join.begun) ReadView(r);
            break;
        case OP_OBJECTS:
            if (from == g_join.from && g_join.begun) ReadObjects(r);
            break;
        case OP_INPUT:
            if (from != g_own.with || !AtOurTable()) break;
            if (g_own.quiet) OwnerBack();
            ReadInput(r);
            break;
    }
}

class PoolModule : public Module {
public:
    const char* Name() const override { return "Pool"; }
    void OnInstallHooks() override { Net().SetHandler(proto::G_POOL, &Handle); }
    void OnPreProcess() override {
        if (g_join.camOn) ApplyCamera();  // the camera's processing takes the three values at its end
    }
    void OnPostProcess() override {
        if (g_leave.untilMs && core::IsPlayerReady()) LeaveUpdate();  // after a session's end too
        if (!Net().Online() || !core::IsPlayerReady()) return;
        OwnerUpdate();
        JoinUpdate();
        TablesUpdate();
    }
    void OnRender() override { DrawSpin(); }
    void OnPeerLeave(uint8_t id) override {
        if (id == g_own.with && AtOurTable()) OwnerAlone();
        else if (id == g_own.with && !g_own.on) g_own = {};
        if (id == g_join.from) JoinEnd();
        if (id == g_expectFrom) g_expectFrom = 0xFF;
        if (auto it = g_tables.find(id); it != g_tables.end()) it->second.ms = 0;  // put back by TablesUpdate
    }
    void OnSessionEnd() override {
        if (AtOurTable()) OwnerAlone();
        else if (!g_own.on) g_own = {};
        g_expectFrom = 0xFF;
        JoinEnd();
        if (!Pool2())
            for (auto& [id, t] : g_tables) PutTableBack(t);
        g_tables.clear();
    }
    void OnGameShutdown() override {  // the world goes: what was ours in it too
        // still in the session, so the owner never heard of it: its POOL2 waited for our pad for good, and the host could
        // only leave the game with what it had not saved (05.11)
        if (g_join.from != 0xFF) Send(OP_BUSY, g_join.from, 1);
        if (AtOurTable()) Send(OP_END, g_own.with);
        g_own = {};
        g_join = {};
        g_expectFrom = 0xFF;
        g_tables.clear();
        g_leave = {};
    }
};

PoolModule g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;
}  // namespace

void SpinBall(float x, float y) {
    auto& g = ui::Gfx();
    auto disc = [&g](float cx, float cy, float r, uint32_t colour) {
        for (float line = -r; line < r; line += 1.0f) {
            float half = std::sqrt(std::max(0.0f, r * r - (line + 0.5f) * (line + 0.5f)));
            g.Rect(cx - half, cy + line, 2.0f * half, 1.0f, colour);
        }
    };
    float h = g.Height(), r = h * 67.0f / 448.0f * 0.5f, cx = g.Width() - (640.0f - 565.0f) / 448.0f * h, cy = h * 386.0f / 448.0f;
    disc(cx, cy, r + 2.0f * g.Scale(), 0xFF000000);
    disc(cx, cy, r, 0xFFF2EFE4);
    disc(cx + x * r, cy + y * r, r * 0.22f, 0xFF2A5AA0);
}

bool Playing() { return g_own.on || g_join.from != 0xFF; }

bool Ask(uint8_t partner) {
    if (!Pool2() || Local(kTwoPlayers) == 1 || BetMade() || g_own.with != 0xFF) {
        Send(OP_FAIL, partner, Pool2() ? 0 : 1);  // it was told a game for two starts now
        return false;
    }
    g_own = {};
    g_own.with = partner;
    g_own.askUntil = NowMs() + kAskMs;
    LOGI("Pool for two asked of our table (%s)", Name(partner).c_str());
    return true;
}

// the contest that asked for this game for two is off before it began: neither side waits for it any more
void Forget() {
    if (g_own.with != 0xFF && !g_own.on) g_own = {};
    g_expectFrom = 0xFF;
}

bool Owning() { return g_own.with != 0xFF && g_own.on && !g_own.alone; }

bool Betting() { return g_own.with != 0xFF && !g_own.on && g_own.askUntil != 0; }

void Expect(uint8_t owner) {
    g_expectFrom = owner;
    g_expectMs = NowMs();
    LOGI("Pool for two: waiting for %s's bet, our own table offers no game meanwhile", Name(owner).c_str());
}

bool Expecting() { return Expected(); }

bool Leaves() { return Pool2() && (Local(kExit) == 1 || ((Expected() || Coming()) && !BetMade())); }

bool TextsFrom(uint8_t id) { return g_join.from != 0xFF && id == g_join.from; }

int Answer(void* script, uint16_t op) {
    // LOCATE_CHAR_ON_FOOT_CHAR_3D of the table's attractor (POOL, no mission): the second player stands at the owner's
    // table by its own bar's opponent, whose F started a game of its own over the owner's: a second POOL2 with its own
    // balls, camera and animations (28.10)
    bool waiting = Expected();  // the owner's bet still to come
    if (op == 0x0105 && (g_join.from != 0xFF || waiting) && !_strnicmp(ScriptLabel(script), "pool", 8)) return 0;
    const auto* p = (const int32_t*)ScriptParamsPtr();
    // Our own POOL2 stood at its bet screen as we said yes to the owner's game: each of the two then played the bar's
    // player at its own table (22.12). Its accept (0 16) does nothing meanwhile, and its exit (0 15) is pressed for our
    // player: POOL2 gives the bet back by itself
    if (op == 0x00E1 && p[0] == 0 && (waiting || Coming()) && script == Pool2() && BetScreen()) {
        if (p[1] == 16) return 0;
        if (p[1] == 15 && !Local(kExitHeld) && (Coming() || NowMs() - g_expectMs >= kLeaveAfterMs)) {
            LOGI("Pool for two: our own table is left for the other one");
            return 1;
        }
    }
    if (g_own.with == 0xFF || !ScriptMissionFlag(script) || script != Pool2()) return -1;
    // IS_CHAR_HOLDING_OBJECT of the opponent and its cue: our copy of the second player holds it (HandCue)
    if (op == 0x0737 && g_own.cue >= 0 && p[0] == g_own.opponent && p[1] == g_own.cue) return 1;
    // Our bet made on the bet screen (its accept, 0 16, would start a game with the bar's player): the second pad's START
    // comes right after it in POOL2's loop, and the game for two starts with that bet (0.3.3, pool for money)
    if (op == 0x00E1 && p[0] == 0 && p[1] == 16 && !g_own.on && g_own.askUntil && Local(kStage) == 3 &&
        Button(GetPad(0)->NewState, 16)) {
        g_own.accepted = true;
        return 0;
    }
    if (op == 0x00E1 && p[0] == 1) {  // IS_BUTTON_PRESSED on the second pad
        if (!g_own.on) return g_own.accepted && p[1] == 12 ? 1 : -1;  // START at the bet screen: the second player joins
        const CControllerState& pad = g_own.alone ? GetPad(0)->NewState : g_own.pad;
        return Local(kTurn) == 1 && Button(pad, p[1]) != 0 ? 1 : 0;
    }
    if (op == 0x0A4B && g_own.on && !g_own.alone && Local(kTurn) == 1) return g_own.joypad ? 1 : 0;  // IS_PC_USING_JOYPAD
    return -1;
}

void AfterCommand(void* script, uint16_t op, const uint8_t* ip) {
    if (g_own.with == 0xFF || !g_own.on || script != Pool2()) return;
    if (op == 0x038D) return void(g_own.spinMs = NowMs());  // DRAW_SPRITE: the corner's cue ball
    bool theirs = Local(kTurn) == 1;
    int32_t padNo = -1;  // in the code: ScriptParams hold the sticks by now
    if (op == 0x0494 && game::script::ArgValue(ip + 2, padNo) && padNo == 1 && theirs) {  // GET_POSITION_OF_ANALOGUE_STICKS of the second pad
        const CControllerState& pad = g_own.alone ? GetPad(0)->NewState : g_own.pad;
        int16_t v[4] = {pad.LeftStickX, pad.LeftStickY, pad.RightStickX, pad.RightStickY};
        const uint8_t* a = NextArg(ip + 2);  // past the pad
        for (int i = 0; i < 4 && a; ++i, a = NextArg(a))
            if (int32_t* out = OutVar(a)) *out = v[i];
    } else if (op == 0x0A4A && theirs && !g_own.alone) {  // GET_PC_MOUSE_MOVEMENT: the second player's mouse
        float m[2] = {g_own.mx, g_own.my};
        const uint8_t* a = ip + 2;
        for (int i = 0; i < 2 && a; ++i, a = NextArg(a))
            if (int32_t* out = OutVar(a)) memcpy(out, &m[i], 4);
        g_own.mx = g_own.my = 0.0f;
    } else if (op == 0x00BA && ip[2] == 0x09 && !g_own.alone &&
               (!memcmp(ip + 3, "PL_08", 6) || !memcmp(ip + 3, "PL_09", 6))) {  // PRINT_BIG: the first player won, or the second
        Won(ip[7] == '9' ? 1 : 0);
    }
}

}  // namespace coop::pool

namespace coop {

bool PoolTableCopy(void* object) {
    for (auto& [slot, m] : pool::g_join.mirrors)
        if (m.handle >= 0 && (void*)game::GetObject(m.handle) == object) return true;
    return false;
}

}  // namespace coop
