#pragma once
// Which game this DLL is running inside, and the handles to ask it for names and field offsets.
//
// SA:COOP supports two targets from the same code:
//  - the original GTA San Andreas 1.0 US executable (32-bit only), addressed by its fixed addresses and offsets;
//  - a sa_modern build (first the x86-64 Windows build), where functions and data are resolved by name from
//    gta_sa.symbols.txt next to the game's executable and structure fields from a layout file the mod ships for
//    that build (gta_sa.layouts.txt, generated from the build's PDB by tools/modern/layouts.py).
//
// On the modern target a build is accepted only when all three agree: the running executable's SHA-256 equals
// the sha256 in the symbols file header, equals the one in the layout file header, and the image kind fits this
// process (x86-64 in a 64-bit process). Anything else is refused with a reason instead of running into wrong
// addresses.
#include <cstdint>
#include <string>
#include <string_view>

#include "shared/game/BuildInfo.h"
#include "shared/game/Layouts.h"
#include "shared/game/Symbols.h"

namespace game {

enum class TargetKind { Unknown, Legacy10Us, Modern };

struct GameTarget {
    TargetKind kind = TargetKind::Unknown;
    uintptr_t moduleBase = 0;  // load address of the game executable in this process
    BuildHeader header;        // modern: the build header the symbols and layout files carry
    Symbols symbols;           // modern: names to addresses
    Layouts layouts;           // modern: class and field layouts
    std::string error;         // why detection failed, human readable

    bool Modern() const { return kind == TargetKind::Modern; }
    bool Legacy() const { return kind == TargetKind::Legacy10Us; }

    // Address in this process of the named function or datum on the modern target; 0 when missing (or legacy).
    uintptr_t Sym(std::string_view name) const { return kind == TargetKind::Modern ? symbols.Find(name) : 0; }
    // Byte offset of cls::member on the modern target; -1 when missing (or legacy).
    int FieldOffset(std::string_view cls, std::string_view member) const {
        return kind == TargetKind::Modern ? layouts.Find(cls, member) : -1;
    }
};

// Loads the modern target description for the executable at exePath (the file on disk), loaded at moduleBase.
// symbolsPath is its gta_sa.symbols.txt and layoutsPath the layout file for that build. Returns false and fills
// out.error when any of the files is missing, malformed or does not describe that executable.
bool LoadModern(const std::wstring& exePath, uintptr_t moduleBase, const std::wstring& symbolsPath,
                const std::wstring& layoutsPath, GameTarget& out);

// Identifies the game this DLL is loaded into. For the modern target it reads the symbols file next to the
// executable, hashes the executable, and loads layoutsDir + "<sha256>.txt" (the layout file shipped for that build) or
// <exe>.layouts.txt beside the executable (written by a build that ships its own layout metadata);
// on a 32-bit build it falls back to the original 1.0 US signature.
bool DetectTarget(GameTarget& out, const std::wstring& layoutsDir);

}  // namespace game
