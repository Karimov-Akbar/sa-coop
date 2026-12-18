#include "app/boot/Boot.h"

#include "common/api/lobby/Lobby.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "entities/settings/Settings.h"
#include "features/launch/Launch.h"
#include "features/update/Update.h"

namespace coop::launcher::boot {

void Start() {
    settings::Load();
    if (!settings::Current()) {
        std::vector<std::wstring> found = game::Find();
        for (auto& dir : found) LOGI("Game found: %s", WideToUtf8(dir).c_str());
        // a copy with the mod first: the player had it before the launcher
        for (auto& dir : found)
            if (FileExists(dir + L"coop.asi")) {
                settings::Use(dir);
                break;
            }
        if (!settings::Current() && !found.empty()) settings::Use(found.front());
    }
    launch::Recover();
    game::Recheck();
    update::Tidy();
    // a game of ours that fell while it stood in the list of open games leaves it now
    if (const std::wstring& dir = game::CurrentDir(); !dir.empty() && !game::Running(dir)) lobby::SendEnd(dir + L"coop\\" + lobby::kEndFile);
    const auto& s = settings::Get();
    ui::SetSoundOn(s.sounds);
    ui::SetVolume(s.volume);
    LOGI("Game: %s, mod %s", WideToUtf8(game::CurrentDir()).c_str(), game::Current().mod.c_str());
    release::Fetch();
}

void Stop() { update::Cancel(); }

ui::PageId FirstPage() {
    const game::Check& c = game::Current();
    return game::CurrentDir().empty() || !c.files || c.mod.empty() ? ui::PageId::Install : ui::PageId::Main;
}

}  // namespace coop::launcher::boot
