#pragma once
// Object layouts by name, read from a build's gta_sa.layouts.txt (tools/modern/layouts.py): class sizes, base
// classes and the byte offset of every data member. The file's first line is the build header shared with the
// symbols file (BuildInfo.h), so a layout file always says which executable it describes.
//
// A derived class lists only its own members; members declared in a base are found by walking the base links.
// Offsets in a derived object are the base subobject's offset plus the member's offset in the base.
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "shared/game/BuildInfo.h"

namespace game {

class Layouts {
public:
    // Reads a layout file. Returns false and sets Error() on a read or parse failure.
    bool Load(const std::wstring& path);

    // Byte offset of cls::member (own member or one inherited through base classes), or -1 when not described.
    int Find(std::string_view cls, std::string_view member) const;
    // sizeof the class in bytes, or -1 when not described.
    int SizeOf(std::string_view cls) const;
    bool Has(std::string_view cls) const { return m_classes.find(std::string(cls)) != m_classes.end(); }

    const BuildHeader& Header() const { return m_header; }
    const std::string& Error() const { return m_error; }
    size_t Classes() const { return m_classes.size(); }
    size_t Fields() const { return m_fields; }
    size_t Bases() const { return m_bases; }

private:
    struct Base {
        std::string name;
        int offset = 0;
    };
    struct Field {
        std::string name;
        int offset = 0;
    };
    struct Class {
        int size = -1;
        std::vector<Base> bases;
        std::vector<Field> fields;
    };

    int FindIn(const Class& c, std::string_view member, int depth) const;

    std::unordered_map<std::string, Class> m_classes;
    BuildHeader m_header;
    std::string m_error;
    size_t m_fields = 0, m_bases = 0;
};

}  // namespace game
