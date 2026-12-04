#pragma once
// How old a vehicle's state is, by its sender's clock. The same file in both mods (the PC's src/client/entities/vehicle).
//
// A copy is driven to where its owner's vehicle is now: the state's place plus its speed times the state's age. The age
// was counted from the state's arrival, and states do not arrive evenly: one 15 ms late put the target back by its
// speed times 15 ms, 0.3 m at 20 m/s, and the copy was pulled back and forth 30 times a second. Seen from outside that
// is nothing; a player riding in the copy has its camera on it, and the camera shook (the PC's #84, a passenger in
// another player's car).
//
// The state carries its sender's clock (ms). The clocks' difference plus the shortest way here is the least
// "our clock at the arrival less the sender's clock" seen: a state that came later than that is older by as much, and
// its age starts there, not at 0. The least creeps up by 2 ms a second, for a way that got longer and clocks that
// drift; one more than a second off is another clock (a new owner of the vehicle, a game started anew).
#include <algorithm>
#include <cstdint>

namespace coop::stateage {

struct Clock {
    int32_t offset = 0;  // our clock less the sender's at the fastest arrival
    bool known = false;
    uint64_t roseMs = 0;
};

// a state arrives: sent is its sender's clock (32 bits of its ms), nowMs ours
inline void Arrived(Clock& c, uint32_t sent, uint64_t nowMs) {
    int32_t d = (int32_t)((uint32_t)nowMs - sent);
    if (!c.known || d < c.offset || d - c.offset > 1000) {
        c.offset = d, c.known = true, c.roseMs = nowMs;
    } else if (nowMs - c.roseMs >= 500) {
        c.roseMs = nowMs;
        if (d > c.offset) ++c.offset;
    }
}

// the age in seconds of the state sent then, at most cap
inline float Age(const Clock& c, uint32_t sent, uint64_t nowMs, float cap) {
    if (!c.known) return 0.0f;
    int32_t ms = (int32_t)((uint32_t)nowMs - sent) - c.offset;
    return std::clamp((float)ms / 1000.0f, 0.0f, cap);
}

}  // namespace coop::stateage
