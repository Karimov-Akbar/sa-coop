#include "features/update/Update.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <set>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/game/Game.h"
#include "entities/release/Releases.h"
#include "entities/settings/Settings.h"
#include "shared/lib/http/Http.h"
#include "shared/lib/i18n/Lang.h"
#include "shared/lib/paths/Paths.h"
#include "shared/lib/task/Task.h"
#include "shared/lib/zip/Zip.h"

namespace coop::launcher::update {

namespace {

constexpr uint64_t kGroupBytes = 32ull << 20;  // files next to each other in the archive come in one request up to this
constexpr const wchar_t* kManifest = L"coop\\launcher-files.txt";  // the files the launcher put: obsolete ones go

std::mutex g_lock;
Status g_status;
std::atomic<bool> g_cancel{false}, g_working{false};
std::wstring g_comparedDir;
std::string g_compared;  // the newest version the mod was compared with

void Change(const std::function<void(Status&)>& f) {
    std::lock_guard<std::mutex> lock(g_lock);
    f(g_status);
}

// A device's name in any folder and with any extension on Windows 10 and older (CON, AUX.txt, COM1...): writing there
// talks to the device (the security check of 09.12)
bool DeviceName(std::wstring part) {
    part = part.substr(0, part.find(L'.'));
    while (!part.empty() && part.back() == L' ') part.pop_back();
    for (auto& c : part) c = (wchar_t)towupper(c);
    if (part == L"CON" || part == L"PRN" || part == L"AUX" || part == L"NUL" || part == L"CONIN$" || part == L"CONOUT$") return true;
    if (part.size() != 4 || (part.compare(0, 3, L"COM") != 0 && part.compare(0, 3, L"LPT") != 0)) return false;
    return (part[3] >= L'0' && part[3] <= L'9') || part[3] == 0xB9 || part[3] == 0xB2 || part[3] == 0xB3;  // and superscript 1, 2, 3
}

// A name in the archive as a path in the game folder, empty when it would lead out of it or is no plain file name
std::wstring Target(const std::wstring& dir, const std::string& name) {
    std::wstring w = Utf8ToWide(name);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    if (w.empty() || w[0] == L'\\') return L"";
    for (wchar_t c : w)
        if (c < 32 || wcschr(L":*?\"<>|", c)) return L"";
    size_t start = 0;
    while (start <= w.size()) {
        size_t end = w.find(L'\\', start);
        if (end == std::wstring::npos) end = w.size();
        std::wstring part = w.substr(start, end - start);
        // Windows drops a part's trailing dots and spaces: "coop." would be "coop", and ". ." would be "."
        if (part.empty() || part.back() == L'.' || part.back() == L' ' || DeviceName(part)) return L"";
        start = end + 1;
    }
    return dir + w;
}

FILETIME EntryTime(const zip::Entry& e) {
    FILETIME local{}, utc{};
    DosDateTimeToFileTime(e.dosDate, e.dosTime, &local);
    LocalFileTimeToFileTime(&local, &utc);
    return utc;
}

uint64_t AsNumber(const FILETIME& t) { return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }

uint32_t CrcOfFile(const std::wstring& path, bool& ok) {
    ok = false;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return 0;
    std::vector<char> buf(1 << 20);
    uint32_t crc = 0;
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) crc = Crc32(buf.data(), n, crc);
    ok = !ferror(f);
    fclose(f);
    return crc;
}

// The same file as in the archive: by size and time (the launcher gives each file the archive's time), else by checksum
bool Same(const std::wstring& path, const zip::Entry& e, bool verify) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    if ((((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow) != e.size) return false;
    uint64_t have = AsNumber(a.ftLastWriteTime), want = AsNumber(EntryTime(e));
    uint64_t diff = have > want ? have - want : want - have;
    if (!verify && diff <= 20000000ull) return true;  // DOS time has 2 s steps
    bool ok;
    uint32_t crc = CrcOfFile(path, ok);
    return ok && crc == e.crc;
}

// A running exe or a loaded DLL cannot be replaced, but it can be renamed: it then goes when nothing holds it
bool PutInPlace(const std::wstring& from, const std::wstring& to) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::wstring old = to + L".sacoop-old";
    DeleteFileW(old.c_str());
    if (MoveFileExW(to.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        MoveFileExW(old.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    return false;
}

bool WriteEntry(const zip::Entry& e, std::string_view packed, const std::wstring& target, DWORD& error) {
    size_t slash = target.find_last_of(L'\\');
    if (slash != std::wstring::npos) EnsureDirectory(target.substr(0, slash));
    std::wstring tmp = target + L".sacoop-new";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) {
        error = GetLastError();
        return false;
    }
    uint32_t crc = 0;
    uint64_t size = 0;
    auto sink = [&](const uint8_t* p, size_t n) {
        // no byte past the entry's own size: 65 KB of deflate wrote 64 MB before the size was compared (09.12)
        if (n > e.size - size) return false;
        crc = Crc32(p, n, crc);
        size += n;
        return fwrite(p, 1, n, f) == n && !g_cancel;
    };
    bool ok = e.method == 8 ? zip::Inflate(packed, sink) : e.method == 0 ? sink((const uint8_t*)packed.data(), packed.size()) : false;
    ok = fclose(f) == 0 && ok;
    if (!ok || crc != e.crc || size != e.size) {
        LOGW("Update: %s came broken (crc %08X/%08X, size %llu/%llu)", e.name.c_str(), crc, e.crc, (unsigned long long)size,
             (unsigned long long)e.size);
        DeleteFileW(tmp.c_str());
        error = ERROR_INVALID_DATA;
        return false;
    }
    FILETIME t = EntryTime(e);
    HANDLE h = CreateFileW(tmp.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        SetFileTime(h, nullptr, nullptr, &t);
        CloseHandle(h);
    }
    if (!PutInPlace(tmp, target)) {
        error = GetLastError();
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// install.bat's work: the ASI loader goes in when the game has none, and a loader the old install.bat hid comes back
void FixLoader(const std::wstring& dir) {
    game::Check c = game::Inspect(dir);
    if (c.modern64) return;  // sa_modern: SA-COOP-x64.exe injects coop64.dll, no ASI loader
    if (c.oldOursOverOther) {
        if (DeleteFileW((dir + L"vorbisFile.dll").c_str())) MoveFileW((dir + L"vorbisHooked.dll").c_str(), (dir + L"vorbisFile.dll").c_str());
        LOGI("Update: the player's own ASI loader is back in place");
    } else if (c.loader == game::Loader::Original && FileExists(dir + L"coop\\loader\\vorbisFile.dll")) {
        if (MoveFileW((dir + L"vorbisFile.dll").c_str(), (dir + L"vorbisHooked.dll").c_str()) &&
            !CopyFileW((dir + L"coop\\loader\\vorbisFile.dll").c_str(), (dir + L"vorbisFile.dll").c_str(), FALSE))
            MoveFileW((dir + L"vorbisHooked.dll").c_str(), (dir + L"vorbisFile.dll").c_str());
        LOGI("Update: the ASI loader is installed");
    }
}


// Every file of the sorted list starts before the directory: one past it made its span wrap, and the launcher closed in
// its allocation (the security check of 09.12)
bool BeforeDirectory(const std::vector<zip::Entry>& sorted, uint64_t cdOffset) {
    return !sorted.empty() && sorted.back().offset < cdOffset;
}

void Fail(const std::wstring& error, bool admin = false) {
    LOGW("Update failed: %s", WideToUtf8(error).c_str());
    Change([&](Status& s) {
        s.phase = Phase::Failed;
        s.error = error;
        s.needsAdmin = admin;
    });
    g_working = false;
    task::Post([] {});
}

void Work(std::wstring dir, release::Release rel, bool verify) {
    if (rel.zipUrl.empty() || rel.zipSize < 22) return Fail(TR(L"В релизе нет архива SA-COOP.zip.",
                                                            L"The release has no SA-COOP.zip file."));
    uint64_t tailLen = std::min<uint64_t>(rel.zipSize, 1 << 16), tailStart = rel.zipSize - tailLen;
    http::Result tail = http::Get(rel.zipUrl, tailStart, tailLen);
    if (tail.status != 206 || tail.body.size() != tailLen)
        return Fail(tail.status ? TR(L"Не удалось скачать архив с GitHub. Попробуйте позже.",
                                     L"Could not download the archive from GitHub. Try again later.")
                                : TR(L"Нет связи с GitHub.", L"No connection to GitHub."));
    uint64_t cdOffset = 0, cdSize = 0;
    std::string cd;
    if (!zip::Locate(tail.body, rel.zipSize, cdOffset, cdSize)) return Fail(TR(L"Архив релиза повреждён.",
                                                            L"The release archive is damaged."));
    if (cdOffset >= tailStart) cd = tail.body.substr((size_t)(cdOffset - tailStart), (size_t)cdSize);
    else cd = http::Get(rel.zipUrl, cdOffset, cdSize).body;
    std::vector<zip::Entry> entries;
    if (cd.size() != cdSize || !zip::Directory(cd, entries)) return Fail(TR(L"Архив релиза повреждён.",
                                                            L"The release archive is damaged."));
    std::sort(entries.begin(), entries.end(), [](const zip::Entry& a, const zip::Entry& b) { return a.offset < b.offset; });
    if (!BeforeDirectory(entries, cdOffset)) return Fail(TR(L"Архив релиза повреждён.", L"The release archive is damaged."));

    // what to fetch: whole spans of the archive, from a local header to the next one
    std::vector<size_t> need;
    std::vector<uint64_t> spanEnd(entries.size());
    std::set<std::wstring> names;
    uint64_t total = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        spanEnd[i] = i + 1 < entries.size() ? entries[i + 1].offset : cdOffset;
        std::wstring target = Target(dir, entries[i].name);
        if (target.empty()) {
            LOGW("Update: %s is skipped (its path leads out of the game folder)", entries[i].name.c_str());
            continue;
        }
        names.insert(target);
        if (Same(target, entries[i], verify)) continue;
        need.push_back(i);
        total += spanEnd[i] - entries[i].offset;
        if (g_cancel) return Fail(TR(L"Отменено.", L"Cancelled."));
    }
    LOGI("Update to %s: %u of %u files differ, %llu bytes", rel.version.c_str(), (unsigned)need.size(), (unsigned)entries.size(),
         (unsigned long long)total);
    Change([&](Status& s) { s.total = total, s.done = 0, s.files = 0; });
    EnsureDirectory(dir + L"coop");
    WriteFileBytes(dir + game::kUnfinished, rel.version.data(), rel.version.size());

    for (size_t gi = 0; gi < need.size();) {
        size_t first = need[gi], last = first;
        size_t gj = gi + 1;
        while (gj < need.size() && need[gj] == last + 1 && spanEnd[need[gj]] - entries[first].offset <= kGroupBytes) last = need[gj++];
        uint64_t from = entries[first].offset, len = spanEnd[last] - from;
        std::string data;
        data.reserve((size_t)len);
        http::Result r = http::Get(rel.zipUrl, from, len, [&](const char* p, size_t n) {
            data.append(p, n);
            Change([&](Status& s) { s.done += n; });
            return !g_cancel.load();
        });
        if (g_cancel) return Fail(TR(L"Отменено.", L"Cancelled."));
        if (r.status != 206 || data.size() != len) return Fail(TR(L"Загрузка прервалась. Попробуйте ещё раз.",
                                                            L"The download was interrupted. Try again."));
        for (size_t i = first; i <= last; ++i) {
            const zip::Entry& e = entries[i];
            std::string_view at = std::string_view(data).substr((size_t)(e.offset - from));
            size_t head = zip::LocalHeaderSize(at.substr(0, 30));
            if (!head || head + e.packed > at.size()) return Fail(TR(L"Архив релиза повреждён.",
                                                            L"The release archive is damaged."));
            DWORD error = 0;
            if (!WriteEntry(e, at.substr(head, (size_t)e.packed), Target(dir, e.name), error)) {
                if (error == ERROR_ACCESS_DENIED)
                    return Fail(TR(L"Нет прав на запись в папку игры.",
                                   L"There is no permission to write to the game folder."), true);
                if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
                    return Fail(TR(L"Файл занят. Закройте игру и сервер.", L"A file is in use. Close the game and the server."));
                return Fail(std::wstring(TR(L"Не удалось записать файл ", L"Could not write the file ")) + Utf8ToWide(e.name));
            }
            Change([&](Status& s) { s.files++; });
        }
        gi = gj;
    }

    FixLoader(dir);
    // files of the last version that this one has no more (only those the launcher put there)
    std::vector<uint8_t> old;
    if (ReadFileBytes(dir + kManifest, old))
        for (const std::string& line : Split(std::string(old.begin(), old.end()), '\n')) {
            std::wstring path = Target(dir, Trim(line));
            if (!path.empty() && !names.count(path) && DeleteFileW(path.c_str())) LOGI("Update: %s is gone from the release, removed", line.c_str());
        }
    std::string list;
    for (const auto& e : entries) list += e.name + "\n";
    WriteFileBytes(dir + kManifest, list.data(), list.size(), false);
    DeleteFileW((dir + game::kUnfinished).c_str());

    g_working = false;
    task::Post([] {
        game::Recheck();
        Change([](Status& s) {
            s.phase = Phase::Done;
            s.have = game::Current().mod;
        });
    });
}

}  // namespace

Status Get() {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_status;
}

bool Working() { return g_working; }

namespace {
bool g_autoHeld = false;  // HoldAuto
}  // namespace

void Tick() {
    const std::wstring& dir = game::CurrentDir();
    if (dir != g_comparedDir) g_compared.clear(), g_comparedDir = dir;
    if (g_working || release::Status() != release::State::Ready || !release::Latest()) return;
    // the list kept on disk comes first and GitHub's after it: compared once, a new version was offered only at the
    // launcher's next start (16.12)
    std::string have = game::Current().mod, latest = release::Latest()->version;
    if (g_compared == latest) return;
    g_compared = latest;
    bool older = have.empty() || have == "?" || release::Compare(have, latest) < 0;
    Change([&](Status& s) {
        s.have = have, s.latest = latest;
        if (s.phase != Phase::Done) s.phase = older ? Phase::Available : Phase::Ready;
    });
    // an update by itself, never a first install (that is the player's choice on the install page) or with the game on
    if (older && !have.empty() && settings::Get().autoUpdate && !g_autoHeld && !dir.empty() && !game::Running(dir)) Run(false);
}

void Run(bool verify) {
    const std::wstring& dir = game::CurrentDir();
    const release::Release* latest = release::Latest();
    if (g_working || dir.empty()) return;
    if (!latest) return Fail(TR(L"Нет связи с GitHub.", L"No connection to GitHub."));
    if (game::Running(dir)) return Fail(TR(L"Закройте игру и сервер, потом обновите мод.",
                                           L"Close the game and the server, then update the mod."));
    // a test build newer than the release is the player's choice: its files would go back to the release's
    if (const std::string& have = game::Current().mod; !have.empty() && have != "?" && release::Compare(have, latest->version) > 0) {
        LOGI("Update: the mod %s is newer than the release %s: left alone", have.c_str(), latest->version.c_str());
        return;
    }
    g_cancel = false;
    g_working = true;
    bool install = game::Current().mod.empty();
    Change([&](Status& s) {
        s.phase = Phase::Working;
        s.done = s.total = 0;
        s.files = 0;
        s.error.clear();
        s.needsAdmin = false;
        s.install = install;
        s.latest = latest->version;
    });
    task::Async([dir, rel = *latest, verify] { Work(dir, rel, verify); });
}

void Cancel() { g_cancel = true; }

void HoldAuto() { g_autoHeld = true; }

bool ApplyForTest(const std::wstring& dir, const std::string& url, uint64_t zipSize, const std::string& version,
                  std::string& error) {
    std::wstring target = dir;
    if (!target.empty() && target.back() != L'\\' && target.back() != L'/') target += L'\\';
    release::Release rel;
    rel.version = version;
    rel.zipUrl = url;
    rel.zipSize = zipSize;
    g_cancel = false;
    g_working = false;
    Change([version](Status& s) { s = Status{}; s.phase = Phase::Working; s.latest = version; });
    Work(target, rel, true);
    task::RunPosted();
    Status s = Get();
    if (s.phase == Phase::Done) return true;
    error = WideToUtf8(s.error);
    return false;
}

void Tidy() {
    std::vector<std::wstring> dirs{paths::Exe()};
    if (const std::wstring& dir = game::CurrentDir(); !dir.empty()) dirs.push_back(dir), dirs.push_back(game::CoopDir(dir));
    for (const std::wstring& dir : dirs)
        for (const wchar_t* mask : {L"*.sacoop-old", L"*.sacoop-new"}) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((dir + mask).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + fd.cFileName).c_str());  // a held one stays
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
}

}  // namespace coop::launcher::update
