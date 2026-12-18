#pragma once
#include <string>

namespace coop::launcher::logs {

// What a bug report needs in one archive on the desktop: coop.log and its last runs, crash.log, the host's server.log,
// the launcher's log, what Windows noted of the game's crashes and a note of the versions. Blocking (a few files).
// Returns the archive's path, empty on failure.
std::wstring Collect();

}  // namespace coop::launcher::logs
