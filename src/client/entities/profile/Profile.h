#pragma once
// The partner's profile on the host's server: money, skills and look of its own. The progress feature
// (features/progress) keeps it and answers this.

namespace coop {

// partner: send the profile (money, skills, look) now and keep it for the next world load
void SaveProfileNow();

// The profile is on in the world played now (the host has none: always). Until then what the player has is the world's,
// and the profile will be put over it: money and weapons that come before that would be gone with it.
bool ProfileApplied();

}  // namespace coop
