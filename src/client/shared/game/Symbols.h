#pragma once
// Names of the game's functions and data, for builds that carry a symbols file next to their executable.
//
// sa_modern writes gta_sa.symbols.txt next to every executable it links (tools/linksymbols.py; README, "Modding:
// the symbols file"). The file holds one "address name" line per linker symbol, with the readable demangled name
// after a tab where the build could produce one, and a first line describing the image:
//
//   # gta_sa.exe i386 PE, base 0x400000, relocatable, sha256 <sha256 of the exe>
//
// Addresses are virtual addresses at the header's base. A relocatable image (relocatable, PIE) can be loaded at
// another base at run time, so the address in this process is moduleBase + (address - base), where moduleBase is
// where the described executable actually is (GetModuleHandleW(nullptr) for the game's own module).
//
// The point of reading names instead of holding numbers is that a rebuild of the game moves every address but
// keeps the names: the same code then works on every build without a new table of hex values.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "shared/game/BuildInfo.h"

namespace game {

class Symbols {
public:
    // Reads the symbols file at path for an executable loaded at moduleBase. Returns false when the file cannot
    // be read or its header or a line does not parse; Error() then says why.
    bool Load(const std::wstring& path, uintptr_t moduleBase);
    // Adds supplemental "address name" entries (no header) in the same address space as the loaded file, e.g. PDB
    // public symbols omitted from the shipped symbol map. Failure leaves the loaded symbols unchanged.
    bool LoadExtra(const std::wstring& path, uintptr_t moduleBase);

    // Address in this process of the function or datum named name, matched against either the linker's
    // decorated name or the readable demangled name where the file has one. Returns 0 when the file names neither.
    uintptr_t Find(std::string_view name) const;
    // The half-open range [begin, end) a named symbol's bytes occupy: begin is Find(name) and end is the next
    // distinct symbol address in the file. False when the name is missing or nothing follows it.
    bool Extent(std::string_view name, uintptr_t& begin, uintptr_t& end) const;
    // How many of the file's linker symbols sit at address: more than one means the linker folded several
    // functions into one body (ICF), so bytes alone cannot tell which of them a call leads to.
    size_t NamesAt(uintptr_t address) const;

    const BuildHeader& Header() const { return m_header; }
    const std::string& Image() const { return m_header.image; }      // "gta_sa.exe"
    const std::string& Kind() const { return m_header.kind; }        // "i386 PE", "x86-64 PE", "i386 ELF"...
    uintptr_t Base() const { return m_header.base; }                 // base the file's addresses are given at
    bool Movable() const { return m_header.movable; }                // relocatable or PIE: the image may load at another base
    const std::string& Sha256() const { return m_header.sha256; }    // of the executable the file describes
    size_t Count() const { return m_names.size(); }           // distinct names in the file
    const std::string& Error() const { return m_error; }

private:
    struct Entry {
        std::string name;
        uintptr_t address;
        bool readableAlias = false;  // the tab-separated readable name, not a linker symbol of its own
    };

    std::vector<Entry> m_names;         // sorted by name, one line per name and alias
    std::vector<uintptr_t> m_addresses; // every distinct address, sorted ascending
    BuildHeader m_header;
    std::string m_error;
};

}  // namespace game
