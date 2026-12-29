#pragma once
#include <cstdint>
#include <string>

namespace coop::launcher::update {

enum class Phase { Idle, Ready, Available, Working, Done, Failed };

struct Status {
    Phase phase = Phase::Idle;
    std::string have;              // the mod in the game folder, empty when there is none
    std::string latest;            // the newest release
    uint64_t done = 0, total = 0;  // bytes of this run
    int files = 0;                 // files written by the last run
    std::wstring error;
    bool install = false;          // the run puts the mod into a game without it
    bool needsAdmin = false;       // the folder is closed to an ordinary program (Program Files)
};

// Called by the pages on every pass: once the releases are there it compares the mod with the newest one and, when the
// settings let it, updates by itself (never while the game runs).
void Tick();
// Installs, updates or repairs the mod in the current game folder from the newest release's SA-COOP.zip: only the files
// that differ are downloaded (verify: every file is checked by its checksum, not by its size and time).
void Run(bool verify);
void Cancel();
// Pictures of the pages (--shot): no update by itself, whatever the settings say (they stay as the player set them)
void HoldAuto();
// At start: what an earlier run left in the game folder and beside the launcher (a busy file's .sacoop-old, a broken
// run's .sacoop-new) goes
void Tidy();
Status Get();
bool Working();
// Test hook (--update-test): applies one archive URL synchronously through the same install/update path.
bool ApplyForTest(const std::wstring& dir, const std::string& url, uint64_t zipSize, const std::string& version,
                  std::string& error);

}  // namespace coop::launcher::update
