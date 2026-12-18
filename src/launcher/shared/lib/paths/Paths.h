#pragma once
#include <string>

namespace coop::launcher::paths {

// All with a trailing backslash.
std::wstring Data();       // %LOCALAPPDATA%\SA-COOP\: the launcher's settings, log, backups and caches (made on demand)
std::wstring Documents();  // the user's Documents
std::wstring Desktop();
std::wstring Exe();        // the folder of SA-COOP.exe

}  // namespace coop::launcher::paths
