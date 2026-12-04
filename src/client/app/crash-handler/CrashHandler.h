#pragma once
#include <string>

namespace coop {

// Writes coop\crash.log (exception, module+offset, registers, probable call stack) for fatal
// exceptions. First-chance access violations are logged too (limited), because mods and the game
// sometimes swallow them and the real crash happens later.
void InstallCrashHandler(const std::wstring& coopDir);
// Plugins loaded after coop (CrashInfo.SA, modloader, SilentPatch) put their own filter over it, and the process stayed
// after a crash (the server it started on the port) when theirs did not call coop's: coop's goes back on top, theirs
// after it. Called once the plugins are loaded, then every few seconds: a plugin started later (a CLEO plugin,
// MoonLoader) may put its own over it then, and a crash under theirs left no crash.log.
void ReclaimCrashFilter();
// While on, a first-chance fault in any module is reported, not only in the game's and coop's: for what the mod has the
// game do that its player did not ask for (the world's snapshot for the partners), where any plugin's hook takes part.
void WatchAllModules(bool on);

// Hang detector: the main thread calls Heartbeat() regularly (frame hooks, skeleton events);
// if no heartbeat arrives for `seconds`, the main thread stack is dumped into crash.log once.
void StartHangDetector(unsigned seconds);
void Heartbeat();

}  // namespace coop
