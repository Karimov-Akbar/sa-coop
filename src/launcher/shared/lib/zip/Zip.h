#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace coop::launcher::zip {

struct Entry {
    std::string name;        // UTF-8, '/' between folders
    uint32_t crc = 0;
    uint64_t packed = 0, size = 0;
    uint64_t offset = 0;     // of its local header
    uint16_t method = 0;     // 0 stored, 8 deflated
    uint16_t dosTime = 0, dosDate = 0;
};

// Where the central directory is, from the archive's last bytes (`tail` ends where the archive of `total` bytes ends).
// The launcher reads a release's archive by parts (HTTP ranges): its directory first, then only the files it needs.
bool Locate(std::string_view tail, uint64_t total, uint64_t& cdOffset, uint64_t& cdSize);
bool Directory(std::string_view cd, std::vector<Entry>& out);
// The size of a local header (30 bytes, its name and extra field) from its first 30 bytes; 0 when they are not one.
size_t LocalHeaderSize(std::string_view first30);

// Raw DEFLATE (RFC 1951) of a ZIP entry; the bytes go to `out` in pieces as they come. False on broken data or when
// out returns false.
bool Inflate(std::string_view packed, const std::function<bool(const uint8_t*, size_t)>& out);

// A ZIP of stored files (the logs a player sends: they are small, and any program opens them).
class Writer {
public:
    ~Writer();
    bool Open(const std::wstring& path);
    bool Add(const std::string& name, std::string_view data);  // name in UTF-8
    bool Close();

private:
    FILE* m_file = nullptr;
    std::string m_central;
    uint32_t m_count = 0;
    uint64_t m_offset = 0;
};

}  // namespace coop::launcher::zip
