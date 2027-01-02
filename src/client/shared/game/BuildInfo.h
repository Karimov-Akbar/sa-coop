#pragma once
// What identifies one build of the game: the first line of the files sa_modern writes for mods.
//
// Both gta_sa.symbols.txt and gta_sa.layouts.txt start with the same header line:
//   # gta_sa.exe x86-64 PE, base 0x140000000, relocatable, sha256 <64 hex digits>
// It names the executable, its architecture and image kind, the base the file's addresses belong to, whether the
// image may be loaded at another base (relocatable, or PIE on Linux) or only at that one (fixed), and the
// executable's SHA-256. A mod compares that SHA-256 with its own hash of the running executable, so a file from
// another build is never applied to this one.
#include <cstdint>
#include <string>
#include <string_view>

namespace game {

struct BuildHeader {
    std::string image;   // "gta_sa.exe"
    std::string kind;    // "i386 PE", "x86-64 PE", "i386 ELF"...
    uintptr_t base = 0;  // the address the file's numbers belong to
    bool movable = false;
    std::string sha256;  // 64 hex digits of the executable
};

// Parses a build header line (with or without the leading '#'). Returns false and sets error when it is not one.
bool ParseBuildHeader(std::string_view line, BuildHeader& out, std::string& error);

// SHA-256 of a file as 64 lowercase hex digits. Returns false and sets error on an I/O or crypto failure.
bool Sha256File(const std::wstring& path, std::string& hex, std::string& error);

}  // namespace game
