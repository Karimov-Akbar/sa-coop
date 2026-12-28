#include "shared/game/BuildInfo.h"

#include <windows.h>

#include <bcrypt.h>

#include <cctype>
#include <cstdio>
#include <vector>

namespace game {

namespace {

std::string_view TrimView(std::string_view s) {
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

bool HexValue(std::string_view s, uint64_t& out) {
    if (s.empty() || s.size() > 16) return false;
    out = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        out = (out << 4) | (uint64_t)d;
    }
    return true;
}

bool NtOk(NTSTATUS s) { return s >= 0; }

std::string NtError(const char* what, NTSTATUS s) {
    char buf[160];
    snprintf(buf, sizeof buf, "%s (status 0x%08lX)", what, (unsigned long)s);
    return buf;
}

}  // namespace

bool ParseBuildHeader(std::string_view line, BuildHeader& out, std::string& error) {
    out = BuildHeader{};
    line = TrimView(line);
    if (!line.empty() && line.front() == '#') line = TrimView(line.substr(1));
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        size_t comma = line.find(',', start);
        parts.push_back(TrimView(line.substr(start, comma == std::string_view::npos ? comma : comma - start)));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    if (parts.size() != 4) {
        error = "malformed build header";
        return false;
    }
    {
        size_t space = parts[0].find(' ');
        if (space == std::string_view::npos) {
            error = "build header has no image and kind";
            return false;
        }
        out.image = std::string(parts[0].substr(0, space));
        out.kind = std::string(TrimView(parts[0].substr(space + 1)));
    }
    if (parts[1].substr(0, 5) != "base ") {
        error = "build header has no base";
        return false;
    }
    std::string_view basePart = TrimView(parts[1].substr(5));
    if (basePart.substr(0, 2) == "0x" || basePart.substr(0, 2) == "0X") basePart.remove_prefix(2);
    uint64_t base = 0;
    if (!HexValue(basePart, base) || base > (uint64_t)UINTPTR_MAX) {
        error = "build header base is not an address of this process";
        return false;
    }
    out.base = (uintptr_t)base;
    if (parts[2] == "relocatable" || parts[2] == "PIE") {
        out.movable = true;
    } else if (parts[2] != "fixed") {
        error = "build header has an unknown placement, " + std::string(parts[2]);
        return false;
    }
    if (parts[3].substr(0, 7) != "sha256 ") {
        error = "build header has no sha256";
        return false;
    }
    std::string_view shaPart = TrimView(parts[3].substr(7));
    if (shaPart.size() != 64) {
        error = "build header sha256 is not 64 hex digits";
        return false;
    }
    for (char c : shaPart)
        if (!std::isxdigit((unsigned char)c)) {
            error = "build header sha256 is not hex";
            return false;
        }
    out.sha256 = std::string(shaPart);
    return true;
}

bool Sha256File(const std::wstring& path, std::string& hex, std::string& error) {
    hex.clear();
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    HANDLE file = INVALID_HANDLE_VALUE;
    std::vector<uint8_t> object;
    bool ok = false;
    do {
        NTSTATUS s = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (!NtOk(s)) {
            error = NtError("cannot open the SHA-256 provider", s);
            break;
        }
        DWORD objectLength = 0, got = 0;
        s = BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objectLength, sizeof(objectLength), &got, 0);
        if (!NtOk(s)) {
            error = NtError("cannot read the SHA-256 state size", s);
            break;
        }
        object.resize(objectLength);
        s = BCryptCreateHash(alg, &hash, object.data(), (ULONG)object.size(), nullptr, 0, 0);
        if (!NtOk(s)) {
            error = NtError("cannot start a SHA-256 hash", s);
            break;
        }
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            error = "cannot open the file to hash";
            break;
        }
        std::vector<uint8_t> buffer(64 * 1024);
        bool failed = false;
        for (;;) {
            DWORD read = 0;
            if (!ReadFile(file, buffer.data(), (DWORD)buffer.size(), &read, nullptr)) {
                error = "cannot read the file to hash";
                failed = true;
                break;
            }
            if (read == 0) break;
            s = BCryptHashData(hash, buffer.data(), read, 0);
            if (!NtOk(s)) {
                error = NtError("SHA-256 update failed", s);
                failed = true;
                break;
            }
        }
        if (failed) break;
        uint8_t digest[32];
        s = BCryptFinishHash(hash, digest, sizeof digest, 0);
        if (!NtOk(s)) {
            error = NtError("SHA-256 finish failed", s);
            break;
        }
        static const char* digits = "0123456789abcdef";
        hex.reserve(64);
        for (uint8_t b : digest) {
            hex.push_back(digits[b >> 4]);
            hex.push_back(digits[b & 15]);
        }
        ok = true;
    } while (false);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

}  // namespace game
