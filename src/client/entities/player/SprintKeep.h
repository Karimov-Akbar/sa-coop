#pragma once
// A copy's sprint kept to its owner's. The same file in both mods (the PC's src/client/entities/player).
//
// A copy runs by the game's own player code and spends its own sprint energy (the PC's CPlayerPedData::m_fTimeCanRun;
// CPlayerPed::ControlButtonSprint and HandleSprintEnergy): the ground sprint takes 1 a time step off it, at -150 the
// sprint is over and cannot start again under 0, and at a run the energy comes back by 0.15 a step (the end of
// CPlayerPed::ProcessControl): three seconds of sprint for twenty of running. That energy is not its owner's. It starts
// as the player's of the game the copy is made in (150 to 3150 by the stamina, CStats::GetFatAndMuscleModifier's 7),
// and an owner who never tires (the burglar's reward) spends none. So a copy with less than its owner was spent first
// and ran, pulled after its sprinting owner, and one with more sprinted on, ahead and pulled back, after its owner was
// out of breath (29.11, by the code of both games).
//
// The owner's move state says whether it sprints (7; the game sets no 7 in the water, where this does nothing).
// - While it does, the copy's energy is kept above zero. What was added is remembered and taken back the moment the
//   owner does not, so off its owner's sprint the copy has what it had without this.
// - While the copy sprints on the ground and its owner, on the button, has not for 0.4 s, the copy is spent as its owner
//   is, and stays so till the button is let go or the owner sprints: with its energy coming back by itself it broke
//   into a sprint of its own every twenty seconds. An owner out of breath is one such case; a mission that takes its
//   player's sprint away is the other (DISABLE_PLAYER_SPRINT sets the flag in the owner's game alone: HEIST9, CRASH1,
//   DESERT9, CASINO6). Not on the button's release (the copy's own run-down from a sprint), not through the moment the
//   owner is in the water and the copy still on the shore, and not held once the owner stands or the copy swims.
#include <algorithm>
#include <cstdint>

namespace coop::sprint {

struct Keep {
    float lent = 0.0f;     // energy added over its owner's sprint, taken back after it
    uint64_t keyMs = 0;    // its owner's sprint button was last down then
    uint64_t aloneMs = 0;  // since when the copy sprints on while its owner, on the button, does not
    bool spent = false;    // spent with its owner: held so while the owner is on the button and does not sprint
};

constexpr float kSpent = -150.0f;       // the game's own: no sprint at or under it
constexpr int kSprint = 7, kWalk = 4;   // eMoveState: 4 walk, 5 jog, 6 run, 7 sprint
constexpr uint64_t kKeyHeldMs = 250;    // a tapped button counts as held between its taps
constexpr uint64_t kAloneMs = 400;

// energy: the copy's own; ownerMove: its owner's move state while the copy is on its feet (0 in a vehicle, in the water,
// with a jetpack: the button is another thing there); copyMove: the copy's own; key: its owner's sprint button
inline void Follow(Keep& k, float& energy, int ownerMove, int copyMove, bool key, uint64_t nowMs) {
    if (key) k.keyMs = nowMs;
    if (ownerMove == kSprint) {
        k.aloneMs = 0, k.spent = false;
        if (!(energy >= 1.0f)) k.lent += 1.0f - energy, energy = 1.0f;
        return;
    }
    if (k.lent > 0.0f) energy = std::max(kSpent, energy - k.lent), k.lent = 0.0f;
    bool onKey = k.keyMs && nowMs - k.keyMs < kKeyHeldMs;
    if (copyMove == kSprint && ownerMove >= kWalk && onKey) {
        if (!k.aloneMs) k.aloneMs = nowMs;
        else if (nowMs - k.aloneMs > kAloneMs) k.spent = true;
    } else {
        k.aloneMs = 0;
    }
    if (!onKey || ownerMove < kWalk) k.spent = false;
    if (k.spent) energy = kSpent;
}

}  // namespace coop::sprint
