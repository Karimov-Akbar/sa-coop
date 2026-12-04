#pragma once
// Our own world under a phone host's for the session. Beside a host that plays on a phone (flow::PhoneHost) the partner
// plays its own save, and what the host's world shows over it (the territories, the entrances, the gang wars' word, the
// cities it opened, the parts of the map and the buildings its missions swap or hide) must not stay in this player's own
// game. A place of ours is kept as it was at its first change: CGenericGameStorage::GenericSave (the save's blocks are
// all written from it) writes the kept values, and the session's end puts them back (features/story/missions calls
// PutBackAll after its own undoing). A game shut down for a load or a new game makes what is there its own again. Beside
// a PC host the partner plays the host's world and loads its own after it: nothing is kept then (Active). Game thread.
#include <cstddef>
#include <cstdint>

namespace coop::overlay {

bool Active();                                     // a phone host's world over ours: the features keep ours then
void Keep(void* at, size_t n);                     // before another game's value goes there; once per place
void KeepAs(void* at, const void* own, size_t n);  // ours is not what is there now (it was before a command changed it)
const uint8_t* Own(const void* at);                // the kept value, null when not kept
void PutBack(void* at);                            // one place ours again
void Drop(const void* at);                         // forgotten as it is (its owner put ours back its own way)
void PutBackAll();                                 // the session's end
uint32_t Restarts();                               // games started: one more, the host's values go over the new one

}  // namespace coop::overlay
