#include "shared/game/GameTarget.h"

#include <windows.h>

#include <cctype>
#include <vector>

#include "common/lib/util/Util.h"

namespace game {

namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// The symbols file sits next to the executable: gta_sa.exe -> gta_sa.symbols.txt (and gta_sa -> gta_sa.symbols.txt).
std::wstring SymbolsPathFor(const std::wstring& exePath) {
    size_t slash = exePath.find_last_of(L"\\/");
    std::wstring dir = slash == std::wstring::npos ? L"" : exePath.substr(0, slash + 1);
    std::wstring name = slash == std::wstring::npos ? exePath : exePath.substr(slash + 1);
    if (name.size() > 4 && Lower(coop::WideToUtf8(name.substr(name.size() - 4))) == ".exe") name.resize(name.size() - 4);
    return dir + name + L".symbols.txt";
}

// A build's own layout file can sit next to its executable (sa_modern's tools/windows.py writes gta_sa.layouts.txt), so
// a new build of the game works without adding a copy under coop\layouts first.
std::wstring LayoutsBesideExe(const std::wstring& exePath) {
    size_t slash = exePath.find_last_of(L"\\/");
    std::wstring dir = slash == std::wstring::npos ? L"" : exePath.substr(0, slash + 1);
    std::wstring name = slash == std::wstring::npos ? exePath : exePath.substr(slash + 1);
    if (name.size() > 4 && Lower(coop::WideToUtf8(name.substr(name.size() - 4))) == ".exe") name.resize(name.size() - 4);
    return dir + name + L".layouts.txt";
}

bool FitsProcess(const std::string& kind) {
    if (sizeof(void*) == 8) return kind.find("x86-64") != std::string::npos || kind.find("arm64") != std::string::npos;
    return kind.find("i386") != std::string::npos;
}

}  // namespace

namespace {

bool LoadModernWithHash(const std::string& hash, uintptr_t moduleBase, const std::wstring& symbolsPath,
                        const std::wstring& layoutsPath, GameTarget& out) {
    out = GameTarget{};
    if (!out.symbols.Load(symbolsPath, moduleBase)) {
        out.error = "cannot use " + coop::WideToUtf8(symbolsPath) + ": " + out.symbols.Error();
        return false;
    }
    if (!FitsProcess(out.symbols.Kind())) {
        out.error = "the symbols file describes " + out.symbols.Kind() + ", which this process cannot run";
        return false;
    }
    // A supplemental symbols file sits beside the layout file: coop\layouts\<sha>.txt -> coop\symbols\<sha>.txt.
    {
        size_t slash = layoutsPath.find_last_of(L"\\/");
        size_t slash2 = slash == std::wstring::npos ? std::wstring::npos : layoutsPath.find_last_of(L"\\/", slash - 1);
        if (slash != std::wstring::npos && slash2 != std::wstring::npos) {
            std::wstring extra = layoutsPath.substr(0, slash2 + 1) + L"symbols\\" + layoutsPath.substr(slash + 1);
            if (GetFileAttributesW(extra.c_str()) != INVALID_FILE_ATTRIBUTES) out.symbols.LoadExtra(extra, moduleBase);
        }
    }
    if (Lower(out.symbols.Sha256()) != Lower(hash)) {
        out.error = coop::WideToUtf8(symbolsPath) + " belongs to another build of the game (sha256 " + hash + " != " +
                    out.symbols.Sha256() + ")";
        return false;
    }
    if (!out.layouts.Load(layoutsPath)) {
        out.error = "cannot use " + coop::WideToUtf8(layoutsPath) + ": " + out.layouts.Error();
        return false;
    }
    const BuildHeader& lh = out.layouts.Header();
    if (Lower(lh.sha256) != Lower(hash) || lh.kind != out.symbols.Kind() || lh.base != out.symbols.Base()) {
        out.error = coop::WideToUtf8(layoutsPath) + " belongs to another build of the game";
        return false;
    }
    out.kind = TargetKind::Modern;
    out.moduleBase = moduleBase;
    out.header = out.symbols.Header();
    return true;
}

}  // namespace

bool LoadModern(const std::wstring& exePath, uintptr_t moduleBase, const std::wstring& symbolsPath,
                const std::wstring& layoutsPath, GameTarget& out) {
    out = GameTarget{};
    std::string hash, error;
    if (!Sha256File(exePath, hash, error)) {
        out.error = "cannot hash the game executable: " + error;
        return false;
    }
    return LoadModernWithHash(hash, moduleBase, symbolsPath, layoutsPath, out);
}

bool DetectTarget(GameTarget& out, const std::wstring& layoutsDir) {
    out = GameTarget{};
    wchar_t exePath[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, exePath, (DWORD)(sizeof(exePath) / sizeof(exePath[0])));
    if (length == 0 || length >= sizeof(exePath) / sizeof(exePath[0])) {
        out.error = "cannot find the game executable's path";
        return false;
    }
    uintptr_t moduleBase = (uintptr_t)GetModuleHandleW(nullptr);
    GameTarget modern;
    std::string hash, hashError;
    bool hashed = Sha256File(exePath, hash, hashError);
    if (!hashed) {
        modern.error = "cannot hash the game executable: " + hashError;
    } else {
        std::wstring packaged = layoutsDir;
        if (!packaged.empty() && packaged.back() != L'\\' && packaged.back() != L'/') packaged += L'\\';
        packaged += coop::Utf8ToWide(Lower(hash)) + L".txt";
        std::vector<std::wstring> candidates = {packaged, LayoutsBesideExe(exePath)};
        std::string firstError;
        for (const auto& layoutsPath : candidates) {
            GameTarget candidate;
            if (LoadModernWithHash(Lower(hash), moduleBase, SymbolsPathFor(exePath), layoutsPath, candidate)) {
                out = std::move(candidate);
                return true;
            }
            if (firstError.empty()) firstError = candidate.error;
        }
        modern.error = firstError.empty() ? modern.error : firstError;
    }
    std::string modernError = modern.error;
#ifndef _WIN64
    // The original 1.0 US executable (HOODLUM and the compact executables share all addresses). Read only in a
    // 32-bit process: that image and its data live at these addresses, which mean nothing in a 64-bit one.
    if (*(uint32_t*)0x82457C == 0x94BF) {
        out.kind = TargetKind::Legacy10Us;
        out.moduleBase = moduleBase;
        out.header.image = "gta_sa.exe";
        out.header.kind = "i386 PE";
        out.header.base = 0x400000;
        out.header.movable = false;
        return true;
    }
    out.error = "not GTA SA 1.0 US and not a supported sa_modern build: " + modernError;
#else
    out.error = "not a supported sa_modern build: " + modernError;
#endif
    return false;
}

}  // namespace game
