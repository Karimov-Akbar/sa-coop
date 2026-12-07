#include "common/lib/util/Util.h"
#include "common/lib/log/Log.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "FAIL: %s\n", #condition); \
            return 1; \
        } \
    } while (false)

int main() {
    const std::string unicode = "São Paulo — Привет — 🎮";

    CHECK(
        coop::WideToUtf8(coop::Utf8ToWide(unicode)) == unicode
    );

    CHECK(coop::ToLower("HELLO") == "hello");
    CHECK(coop::ToLower("ПРИВЕТ") == "привет");

    CHECK(
        coop::SanitizeNickname(" Player_01! ") == "Player_01"
    );

    CHECK(coop::ReservedFileName("CON.txt"));

    CHECK(
        coop::Crc32("123456789", 9) == 0xCBF43926u
    );

    CHECK(
        coop::NativePath(L"server-data\\profiles") ==
        "server-data/profiles"
    );

    CHECK(!coop::ModuleDir().empty());
    CHECK(coop::ModuleDir().back() == L'/');

    const auto before = coop::NowMs();

    std::this_thread::sleep_for(
        std::chrono::milliseconds(20)
    );

    CHECK(coop::NowMs() >= before + 10);

    char temporary[] = "/tmp/sa-coop-common-XXXXXX";

    CHECK(mkdtemp(temporary) != nullptr);

    struct Cleanup {
        std::filesystem::path path;

        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{temporary};

    const auto root = coop::Utf8ToWide(temporary);

    const auto directory = root + L"/profiles";

    coop::EnsureDirectory(directory);

    CHECK(
        std::filesystem::is_directory(
            coop::NativePath(directory)
        )
    );

    const auto file = directory + L"\\perfil-тест.dat";

    const std::string data = "SA:COOP native Linux";

    CHECK(
        coop::WriteFileBytes(
            file, data.data(), data.size()
        )
    );

    CHECK(coop::FileExists(file));

    std::vector<uint8_t> loaded;

    CHECK(coop::ReadFileBytes(file, loaded));

    CHECK(
        std::string(loaded.begin(), loaded.end()) == data
    );

    const std::string updated = "Updated profile";

    CHECK(
        coop::WriteFileBytes(
            file, updated.data(), updated.size()
        )
    );

    CHECK(coop::ReadFileBytes(file, loaded));

    CHECK(
        std::string(loaded.begin(), loaded.end()) == updated
    );

    const auto log = root + L"/server.log";

    coop::log::Open(log, true);
    LOGI("First native Linux log");

    coop::log::Open(log, true);
    LOGI("Second native Linux log");

    CHECK(coop::FileExists(log));
    CHECK(coop::FileExists(root + L"/server.old.log"));

    std::puts("COMMON NATIVE SMOKE: PASS");

    return 0;
}
