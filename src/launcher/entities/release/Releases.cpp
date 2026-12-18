#include "entities/release/Releases.h"

#include <windows.h>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lib/http/Http.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/task/Task.h"

namespace coop::launcher::release {

namespace {
const std::string kApi = std::string("https://api.github.com/repos/") + kRepo + "/releases?per_page=15";
const std::string kFeed = std::string("https://github.com/") + kRepo + "/releases.atom";
State g_state = State::Loading;
std::vector<Release> g_all;
bool g_fetching = false;
uint64_t g_answered = 0;  // GetTickCount64() of GitHub's last answer in this run, 0: none yet

std::wstring CachePath() { return paths::Data() + L"releases.json"; }

// GitHub's API answers 60 times an hour to one address, and a provider's or a VPN's address is one for many players: it
// said 403 (16.12.2026), and then neither the news nor a new version came. The feed of the same releases has no such
// limit. It names no size of the archives: the newest one's comes with its download, let go at once.
bool FromFeed(const std::vector<Release>& known, std::vector<Release>& list) {
    http::Result r = http::Get(kFeed);
    if (r.status != 200 || !ParseFeed(r.body, known, list)) {
        LOGW("Releases: the feed answered %d", r.status);
        return false;
    }
    Release& newest = list.front();
    http::Result zip = http::Get(newest.zipUrl, 0, 0, [](const char*, size_t) { return false; });
    if (zip.status == 200) newest.zipSize = zip.length;
    LOGI("Releases: %u from the feed, the newest is %s", (unsigned)list.size(), newest.version.c_str());
    return true;
}
}  // namespace

void Fetch() {
    if (g_fetching || (g_answered && GetTickCount64() - g_answered < 600000)) return;
    g_fetching = true;
    if (g_all.empty()) {
        std::vector<uint8_t> cached;
        bool known = ReadFileBytes(CachePath(), cached) && Parse(std::string(cached.begin(), cached.end()), g_all);
        g_state = known ? State::Ready : State::Loading;
    }
    task::Async([known = g_all] {
        http::Result r = http::Get(kApi, 0, 0, {}, 2 << 20, "Accept: application/vnd.github+json\r\n");
        std::vector<Release> list;
        bool ok = r.status == 200 && Parse(r.body, list);
        if (ok) {
            WriteFileBytes(CachePath(), r.body.data(), r.body.size(), false);
        } else {
            LOGW("Releases: GitHub answered %d", r.status);
            ok = FromFeed(known, list);
        }
        task::Post([ok, list = std::move(list)]() mutable {
            g_fetching = false;
            if (ok) {
                g_all = std::move(list);
                g_state = State::Ready;
                g_answered = GetTickCount64();
            } else if (g_all.empty()) {
                g_state = State::Failed;
            }
        });
    });
}

State Status() { return g_state; }
const std::vector<Release>& All() { return g_all; }
const Release* Latest() { return g_all.empty() ? nullptr : &g_all.front(); }

}  // namespace coop::launcher::release
