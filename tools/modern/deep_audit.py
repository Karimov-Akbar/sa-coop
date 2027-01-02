#!/usr/bin/env python3
"""Whole-program contract audit for the SA:COOP x86-64 integration.

Categories (generalized defect classes, not features):
  surface      every catalog key, hook install, game call and raw-memory site counted/inventoried
  abi_hooks    every active x64 hook detour checked against the target's MSVC-decorated signature:
               member vs static/free, arity, by-value aggregate/sret conventions, ShiftHook dummy arg,
               and return category (including void return discarding a real return value)
  abi_calls    every Call/CallMethod to a catalog key checked for member/static, arity, aggregate/sret
               and return type compatibility
  raw_memory   raw Field offsets, raw +0x offsets and fixed-size memory copies/zeroes in active x64
               code; reviewed entries need an explicit allowlist reason
  field_binding Field<T> type/name semantic mismatches against GAME_FIELD_OFFSET member names
               (e.g. pointer/float Field reading a boolean-named field resolves to a wrong x64 offset)
  memory_safe  unbounded string operations and suspicious allocation/copy forms
  script_vm    hardcoded ScriptSpace offsets and script command opcodes in active x64 code
  test_coverage required semantic regression checks and TestBot commands present in the tree

Exit 0 means there are no unreviewed errors. `--json` writes the machine-readable ledger.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(HERE))
import audit as base  # noqa: E402
from msvc_sig import parse_msvc  # noqa: E402


# ---------------------------------------------------------------------------------------
# Reviewed exceptions. Keep each reason concrete and tied to evidence/disassembly/tests.
# ---------------------------------------------------------------------------------------
REVIEWED_ABI = {
    # (key, detour) or (key, None)
    (0x6E3D10, 'HookDoorOffsets'): 'member CVector return raw ABI (this RCX, out RDX, door R8, returns out); tested by tipped_bike_pickup_entry',
    (0x456F20, 'HookGenerateNewOne'): 'x64 CVector by-value hidden pointer received as const CVector* intentionally; pickups tested',
}
# Hooks into OS DLL exports or Win32 shell APIs resolved at runtime; signatures checked against the
# corresponding Windows API declarations, not the game's PDB.  Keyed by (file suffix, detour).
REVIEWED_DYNAMIC_HOOKS = {
    'HookDirect3DCreate9': 'd3d9.dll export IDirect3D9* WINAPI Direct3DCreate9(UINT); Win32 ABI verified',
    'HookPsGrabScreen': 'resolved via binding::Symbol(?psGrabScreen@@YAPEAURwImage@@PEAURwCamera@@@Z); pointer/pointer ABI',
}
REVIEWED_NAMED_LABELS = {
    'InteriorGroup_c::Update -> SetupPeds (inside)': 'callee is loop variable over ?SetupHousePeds@InteriorGroup_c@@AEAAXXZ and ?SetupShopPeds@InteriorGroup_c@@AEAAXXZ (both member void())',
    'InteriorGroup_c::Update -> SetupPeds (house)': 'callee is loop variable over ?SetupHousePeds@InteriorGroup_c@@AEAAXXZ and ?SetupShopPeds@InteriorGroup_c@@AEAAXXZ (both member void())',
}
REVIEWED_DYNAMIC_SITES = {
    ('src/client/app/patches/Patches.cpp', 677): 'HookExport template: hooks OS DLL exports resolved by GetProcAddress (shell32); Win32 signatures are checked at each call site',
    ('src/client/app/patches/Patches.cpp', 377): 'IDirect3D9 COM vtable slot 8 (GetAdapterDisplayMode): WINAPI HRESULT(IDirect3D9*, UINT, D3DDISPLAYMODE*) matches COM x64 this-in-RCX ABI',
}
# Known legacy overload that sa_modern does not emit: 0x53CED0 is CKeyGen::GetKey(const char*, int),
# while the only emitted symbol is GetKey(const char*). Direct calls must use the local KeyGen helper.
FORBIDDEN_CALL_KEYS = {
    0x53CED0: 'legacy two-arg CKeyGen::GetKey(const char*, int) is not emitted in sa_modern; use the local length-bounded CRC helper (Cheats.cpp KeyGen)',
}
# Fixed-size memcpy/memset with a literal byte count in game-memory code: each entry was reviewed.
REVIEWED_FIXED_MEMORY = {
    ('src/client/features/anims/Emotes.cpp', '24'): 'zeros the 24-byte animation block name inside a 32-byte Emote pack record; fixed on-disk/plugin format, not a game class',
    ('src/client/features/cheats/Cheats.cpp', '30'): 'CCheat::m_CheatString is char[30]; zeroes the whole array (same size on x64)',
    ('src/client/features/story/cutscene-clips/SceneMocap.cpp', '28'): '28-byte bone name in .cut/.ifp file record; file format, bounds justified by caller size check',
    ('src/client/features/story/cutscene-clips/SceneMocap.cpp', '24'): '24-byte clip name in file entry; file format, caller bounds checked',
    ('src/client/features/story/missions/Missions.cpp', '18'): 'IplDef::name is an 18-byte char array at layout offset 0x10; destination is char[19]',
}
# ScriptSpace accesses: stock main.scm offsets or bounds-validated dynamic offsets (modded main.scm resize
# is explicitly unsupported in docs/MODERN_V0.5.md).
REVIEWED_SCRIPT_VM = {
    ('src/client/app/core/Core.cpp', 'return game::Ref<int32_t>(game::addr::ScriptSpace + (uintptr_t)off) != 0;'): 'generic script-global accessor; offset supplied and bounds-checked by callers',
    ('src/client/app/patches/Patches.cpp', 'if (ip < (uint8_t*)game::addr::ScriptSpace || ip >= (uint8_t*)game::addr::ScriptSpace + 200000 + 69000)'): 'bounds check limiting script IP to 200000+69000 bytes of ScriptSpace',
    ('src/client/entities/player/Players.cpp', '(!g_loadKept && (GetPedRef(self) == Ref<int32_t>(addr::ScriptSpace + 12) || g_loadSeen >= g_loadCount));'): 'stock main.scm $PLAYER_ACTOR variable at fixed offset 12; stock script layout assumption',
    ('src/client/features/anims/Anims.cpp', 'auto global = [](int at) { return Ref<int32_t>(addr::ScriptSpace + (uintptr_t)at); };'): 'generic script-global lambda; offset supplied by caller',
    ('src/client/features/host-vars/HostVars.cpp', 'int32_t& Var(uint16_t off) { return Ref<int32_t>(addr::ScriptSpace + off); }'): 'generic HostVars accessor; offset supplied by protocol/scripts',
    ('src/client/features/progress/Progress.cpp', 'int32_t& Global(uint16_t n) { return Ref<int32_t>(addr::ScriptSpace + (uintptr_t)n * 4); }'): 'generic script-global accessor by variable number',
    ('src/client/features/property/Property.cpp', 'float GlobalF(int offset) { return Ref<float>(addr::ScriptSpace + offset); }'): 'generic script-float accessor; offset supplied by caller',
    ('src/client/features/property/Property.cpp', 'int32_t& Global(int offset) { return Ref<int32_t>(addr::ScriptSpace + offset); }'): 'generic script-global accessor; offset supplied by caller',
    ('src/client/features/story/contest/Contest.cpp', 'int32_t Global(uint32_t off) { return Ref<int32_t>(addr::ScriptSpace + off); }'): 'generic script-global accessor; offset supplied by caller',
    ('src/client/features/story/courier/Courier.cpp', 'int h = Ref<int32_t>(addr::ScriptSpace + kBags + (uintptr_t)i * 4);'): 'stock main.scm courier bag globals; stock script layout assumption',
    ('src/client/features/story/exports/Exports.cpp', 'if (ip == (uint8_t*)(addr::ScriptSpace + kIdleIp) && !Local(s, kMode) && !Local(s, kStep)) ip = (uint8_t*)(addr::ScriptSpace + kRedrawIp);'): 'stock main.scm export mission idle/redraw IP comparison; stock script layout assumption',
    ('src/client/features/story/exports/Exports.cpp', 'int32_t& Global(uint16_t n) { return Ref<int32_t>(addr::ScriptSpace + (uintptr_t)n * 4); }'): 'generic script-global accessor by variable number',
    ('src/client/features/story/jobs/Jobs.cpp', 'int32_t& Global(uint32_t offset) { return Ref<int32_t>(addr::ScriptSpace + offset); }'): 'generic script-global accessor; offset supplied by caller',
    ('src/client/features/story/minigames/Minigames.cpp', 'for (int i = 0; i < kDanceCamFloats; ++i) w.F32(Ref<float>(addr::ScriptSpace + kDanceCams + i * 4));'): 'stock main.scm dance minigame camera globals; stock script layout assumption',
    ('src/client/features/story/minigames/Minigames.cpp', 'int32_t& Var(uint32_t off) { return Ref<int32_t>(addr::ScriptSpace + off); }'): 'generic script-global accessor; offset supplied by caller',
    ('src/client/features/story/mission-rules/MissionRules.cpp', 'int32_t& Actor() { return Ref<int32_t>(addr::ScriptSpace + 12); }'): 'stock main.scm $PLAYER_ACTOR variable at offset 12',
    ('src/client/features/story/mission-rules/MissionRules.cpp', 'uint16_t there = Ref<uint16_t>(addr::ScriptSpace + (kMissionBlock - 0xA49960) + s.at - s.start) & 0x7FFF;'): 'mission block offset relative to ScriptSpace; mission start/size from stock main.scm',
    ('src/client/features/story/missions/Missions.cpp', '!spaceTold && (ip < (uint8_t*)addr::ScriptSpace || ip >= (uint8_t*)addr::ScriptSpace + kScriptSpaceSize)) {'): 'script IP range check against kScriptSpaceSize (stock main.scm bound)',
    ('src/client/features/story/missions/Missions.cpp', 'AnnounceScmObject(Ref<int32_t>(addr::ScriptSpace + *(const uint16_t*)(ip + 3)));'): 'script parameter-derived offset for ANNOUNCE_SCM_OBJECT; checked by script bounds in caller',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + (uintptr_t)Ref<int32_t>(0xA476AC)) = 0;'): 'stock script variable offset read from main.scm; stock layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + 1636) = 0, Ref<int32_t>(addr::ScriptSpace + 104) = 1;'): 'stock main.scm script offsets 1636/104; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + 728) = 1;'): 'stock main.scm script variable 728; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + kAirportGateOpen) = 1, g_gateOpenSet = true;'): 'stock main.scm airport gate global; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + kNoiseVar) = 100;'): 'stock main.scm noise global offset; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'Ref<int32_t>(addr::ScriptSpace + kNoiseVar) = v;'): 'stock main.scm noise global offset; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'auto var = [&](uint32_t off) { w.I32(off && off + 4 <= (uint32_t)Ref<int32_t>(kMainScriptSize) ? Ref<int32_t>(addr::ScriptSpace + off) : 0); };'): 'script variable sync bounds-checked against kMainScriptSize (inVars)',
    ('src/client/features/story/missions/Missions.cpp', 'const uint8_t* ip = (const uint8_t*)addr::ScriptSpace + at;'): 'mission script pointer within chalked ScriptSpace; offset from script PC',
    ('src/client/features/story/missions/Missions.cpp', 'if (g_gateOpenSet) Ref<int32_t>(addr::ScriptSpace + kAirportGateOpen) = 0, g_gateOpenSet = false;'): 'stock main.scm airport gate global; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'if (inVars(off)) Ref<int32_t>(addr::ScriptSpace + off) = v;'): 'script variable write guarded by inVars(off) bounds check',
    ('src/client/features/story/missions/Missions.cpp', 'if (ip < (uint8_t*)addr::ScriptSpace || ip >= (uint8_t*)addr::ScriptSpace + 200000 + 69000) return;'): 'script IP range check limiting to 200000+69000 bytes of ScriptSpace',
    ('src/client/features/story/missions/Missions.cpp', 'if (ip == (uint8_t*)(addr::ScriptSpace + (0xA7A6A0 - 0xA49960))) {'): 'stock main.scm shared mission-block offset; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'if (op != 0x010F || (uintptr_t)ip != (uintptr_t)(addr::ScriptSpace + (0xA7A6A0 - 0xA49960) + kTorenoStars) || _strnicmp(ScriptLabel(script), "driv3", 8) ||'): 'stock main.scm shared mission-block offset; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'int32_t cj = Ref<int32_t>(addr::ScriptSpace + 12);'): 'stock main.scm $PLAYER_ACTOR variable at offset 12',
    ('src/client/features/story/missions/Missions.cpp', 'int32_t v = Ref<int32_t>(addr::ScriptSpace + f[0]);'): 'script global offset derived from script data; stock layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'int32_t& frames = Ref<int32_t>(addr::ScriptSpace + kGymMenuFrames);'): 'stock main.scm gym menu counter variable offset; stock script layout assumption',
    ('src/client/features/story/missions/Missions.cpp', 'return ip < (uint8_t*)addr::ScriptSpace || ip >= (uint8_t*)addr::ScriptSpace + Ref<int32_t>(kMainScriptSize);'): 'script IP range check against kMainScriptSize (loaded main.scm bounds)',
    ('src/client/shared/game/Script.cpp', 'if (a[0] == 0x02) return (int32_t*)(addr::ScriptSpace + n);'): 'generic script variable address resolution for type 0x02; caller bounds checked',
}
REVIEWED_CALLS = {
    0x64E740: 'static CVector return: raw out pointer in RCX (hidden return buffer), legacy-verified',
    0x6F7090: 'static CVehicle* return, CVector by value',
    0x556B40: 'static int, CVector by value',
    0x569E20: 'static CEntity* return, CVector by value',
    0x5A1980: 'static void, CVector by value',
    0x71BC40: 'static void, two CVector by value',
    0x539F00: 'member CFire* return, CVector by value',
    0x456F20: 'static int, CVector by value hidden pointer',
}
REVIEWED_RAW_FIELD = {
    ('src/client/app/patches/Patches.cpp', '14'): 'nested GAME_FIELD_OFFSET fallback false positive; runtime offset comes from layout field',
}
REVIEWED_POINTER_LITERALS = {
    ('src/client/features/story/contest/Contest.cpp', 711): 'script opcode parameter string layout (type byte + chars), script VM wire format',
    ('src/client/features/story/mission-rules/MissionRules.cpp', 558): 'script opcode parameter string layout (type byte + chars)',
    ('src/client/features/story/missions/Missions.cpp', 984): 'script opcode parameter string layout (8-byte static string +1)',
    ('src/client/features/story/missions/Missions.cpp', 985): 'script opcode parameter string layout (16-byte static string +1)',
    ('src/client/features/story/missions/Missions.cpp', 986): 'script opcode parameter string layout (length-prefixed string +2)',
    ('src/client/features/story/missions/Missions.cpp', 3859): 'ScriptSpace upper-bound check for script IP',
    ('src/client/features/story/missions/Missions.cpp', 7211): 'COOP_TESTBOT script array test layout offset',
    ('src/client/features/story/missions/Missions.cpp', 7226): 'COOP_TESTBOT script test pointer check (+4 global-param test constant)',
    ('src/client/entities/session/Flow.cpp', 1018): 'pointer arithmetic on string literal "BLOCK"+5, not game memory',
    ('src/client/app/crash-handler/CrashHandler.cpp', 141): 'OS stack pointer bounded by base/limit',
    ('src/client/app/patches/Patches.cpp', 932): 'ScriptSpace upper-bound check for script IP',
    ('src/client/features/anims/Ifp.h', 30): 'IFP animation file record name at file offset +8',
}
REVIEWED_RAW_PLUS = {
    ('src/client/features/story/cutscene-partner/ScenePartner.cpp', '30'): 'position field(+0x30) inside 64-byte RwMatrix (RenderWare C struct, fixed on both targets)',
    ('src/client/shared/game/Game.h', '0'): 'CPedFlags 16-byte bitfield sub-word +0x0',
    ('src/client/shared/game/Game.h', '4'): 'CVehicleFlags 8-byte bitfield sub-word +0x4 / CPedFlags sub-word',
    ('src/client/shared/game/Game.h', '8'): 'CPedFlags 16-byte bitfield sub-word +0x8',
    ('src/client/shared/game/Game.h', 'C'): 'CPedFlags 16-byte bitfield sub-word +0xC',
    ('src/client/shared/game/Game.h', '380'): 'legacy stats block/wire representation +0x380, not a game class',
    ('src/client/shared/lib/memory/Memory.cpp', '1000'): 'VirtualAlloc page granularity +0x1000',
}
AGGREGATE_NAMES = {
    'CVector', 'CVector2D', 'CMatrix', 'CQuaternion', 'CNodeAddress', 'CRGBA',
    'CSimpleTransform', 'RwMatrix', 'RwV3d', 'RwRGBA',
}
SCALAR_WORDS = {'bool', 'char', 'short', 'int', 'long', 'float', 'double', 'uint8_t', 'uint16_t',
                'uint32_t', 'uint64_t', 'int8_t', 'int16_t', 'int32_t', 'int64_t', 'size_t',
                'ptrdiff_t', 'DWORD', 'WORD', 'BYTE', 'uintptr_t', 'intptr_t', 'UINT', 'INT'}
VOID_WORDS = {'void'}
POINTER_INT = {'uintptr_t', 'intptr_t', 'uint64_t', 'int64_t', 'size_t', 'ptrdiff_t'}


def load_game_image(game_dir: Path):
    """Load PE sections and symbol maps for vtable slot resolution."""
    import struct
    exe_path = game_dir / 'gta_sa.exe'
    exe = exe_path.read_bytes()
    pe = struct.unpack_from('<I', exe, 0x3C)[0]
    nsec = struct.unpack_from('<H', exe, pe + 6)[0]
    optsz = struct.unpack_from('<H', exe, pe + 20)[0]
    opt = pe + 24
    base = struct.unpack_from('<Q', exe, opt + 24)[0]
    sects = []
    for i in range(nsec):
        off = opt + optsz + i * 40
        vs, va, rs, ro = struct.unpack_from('<IIII', exe, off + 8)
        sects.append((va, max(vs, rs), ro, rs))
    names, by_addr = {}, {}
    symbol_files = [game_dir / 'gta_sa.symbols.txt']
    extra = list((game_dir / 'coop' / 'symbols').glob('*.txt')) if (game_dir / 'coop' / 'symbols').exists() else []
    symbol_files += extra
    for sp in symbol_files:
        if not sp.exists():
            continue
        for line in sp.read_text(encoding='utf-8', errors='ignore').splitlines():
            if not line.strip() or line.startswith('#'):
                continue
            parts = line.split(' ', 1)
            try:
                addr = int(parts[0], 16)
            except ValueError:
                continue
            nm = parts[1].split('\t')[0].strip()
            if nm:
                names.setdefault(nm, addr)
                by_addr.setdefault(addr, []).append(nm)

    def read_va(addr: int, n: int):
        rva = addr - base
        for va, size, ro, rs in sects:
            if va <= rva and rva + n <= va + size:
                off = ro + (rva - va)
                if off + n <= len(exe):
                    return exe[off:off + n]
        return None

    return {'base': base, 'names': names, 'by_addr': by_addr, 'read_va': read_va}


def active_text(path: Path) -> str:
    raw = base.strip_comments(path.read_text(encoding='utf-8', errors='ignore'))
    return '\n'.join(line if active else '' for _, line, active in base.x64_active_lines(path, raw))


def balanced(s: str, i: int, op: str, cl: str) -> int:
    """Index of closing delimiter matching s[i] == op, or -1; handles C++ strings/chars."""
    depth = 0
    j = i
    quote = None
    while j < len(s):
        c = s[j]
        if quote:
            if c == '\\':
                j += 2
                continue
            if c == quote:
                quote = None
        elif c in ('"', "'"):
            quote = c
        elif c == op:
            depth += 1
        elif c == cl:
            depth -= 1
            if depth == 0:
                return j
        j += 1
    return -1


def skip_ws(s: str, i: int) -> int:
    while i < len(s) and s[i].isspace():
        i += 1
    return i


def split_args(s: str):
    """Split top-level C++ commas (strings, (), [], {} and simple template <> tracked)."""
    out, cur = [], []
    depth_paren = depth_brace = depth_bracket = depth_angle = 0
    quote = None
    i = 0
    while i < len(s):
        c = s[i]
        if quote:
            cur.append(c)
            if c == '\\' and i + 1 < len(s):
                cur.append(s[i + 1]); i += 2; continue
            if c == quote:
                quote = None
            i += 1; continue
        if c in ('"', "'"):
            quote = c; cur.append(c); i += 1; continue
        if c == '(':
            depth_paren += 1
        elif c == ')':
            depth_paren -= 1
        elif c == '{':
            depth_brace += 1
        elif c == '}':
            depth_brace -= 1
        elif c == '[':
            depth_bracket += 1
        elif c == ']':
            depth_bracket -= 1
        elif c == '<':
            prev = s[i - 1] if i else ''
            nxt = s[i + 1] if i + 1 < len(s) else ''
            if (prev.isalnum() or prev in '_:') and nxt not in ('<', '='):
                depth_angle += 1
        elif c == '>':
            prev = s[i - 1] if i else ''
            if depth_angle > 0 and prev != '-':
                depth_angle -= 1
        if c == ',' and not (depth_paren or depth_brace or depth_bracket or depth_angle):
            out.append(''.join(cur).strip()); cur = []
        else:
            cur.append(c)
        i += 1
    if ''.join(cur).strip() or s.strip():
        out.append(''.join(cur).strip())
    return out


def strip_cv(t: str) -> str:
    t = re.sub(r'\b(__fastcall|__cdecl|__stdcall|__thiscall|WINAPI)\b', ' ', t)
    t = re.sub(r'\b(const|volatile|struct|class|unsigned|signed|static|inline|extern|virtual)\b', ' ', t)
    t = re.sub(r'\s+', ' ', t).strip()
    return t


def classify_type(t: str) -> str:
    t = strip_cv(t)
    t = t.split('=', 1)[0].strip()
    if not t:
        return 'none'
    if t == 'void':
        return 'void'
    if '*' in t:
        return 'ptr'
    if '&' in t:
        return 'ref'
    base_name = t.split('::')[-1]
    if base_name in AGGREGATE_NAMES:
        return 'aggregate'
    if re.search(r'\be[A-Z]\w*\b', t) or base_name in ('AnimationId', 'eWeaponType', 'eCrimeType', 'RsEventStatus'):
        return 'enum'
    # scalar if any scalar type token appears, ignoring parameter names
    toks = re.findall(r'\b[A-Za-z_]\w*\b', t)
    if any(tok in SCALAR_WORDS for tok in toks):
        return 'scalar'
    return 'other'


def classify_return(t: str) -> str:
    t = strip_cv(t)
    if t == 'void':
        return 'void'
    if '*' in t:
        return 'ptr'
    if '&' in t:
        return 'ref'
    base_name = t.split('::')[-1]
    if base_name in AGGREGATE_NAMES:
        return 'aggregate'
    toks = re.findall(r'\b[A-Za-z_]\w*\b', t)
    if any(tok in VOID_WORDS for tok in toks):
        return 'void'
    if any(tok in SCALAR_WORDS for tok in toks):
        return 'scalar'
    if re.search(r'\be[A-Z]\w*\b', t) or base_name in ('AnimationId', 'RsEventStatus'):
        return 'enum'
    return 'other'


def compatible(a: str, b: str) -> bool:
    if a == b or 'other' in (a, b) or 'none' in (a, b):
        return True
    if {a, b} <= {'ptr', 'ref'}:
        return True
    if {a, b} <= {'scalar', 'enum'}:
        return True
    return False


def find_function_defs(text: str, file: str):
    """Definitions of Hook*/Coop* functions in the active x64 text; returns name -> list of (ret, [param strings])."""
    defs = {}
    for m in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', text):
        name = m.group(1)
        if name in ('if', 'for', 'while', 'switch', 'catch', 'return', 'sizeof', 'decltype', 'alignof', 'static_assert', 'operator'):
            continue
        op = text.find('(', m.start())
        cl = balanced(text, op, '(', ')')
        if cl < 0:
            continue
        j = skip_ws(text, cl + 1)
        # Strip trailing qualifiers.
        while True:
            mm = re.match(r'(const|noexcept|override|final)\b', text[j:])
            if not mm:
                break
            j = skip_ws(text, j + len(mm.group(1)))
        if j >= len(text) or text[j] != '{':
            continue
        params_txt = text[op + 1:cl]
        ls = max(text.rfind('\n', 0, m.start()), text.rfind(';', 0, m.start()),
                 text.rfind('}', 0, m.start()), text.rfind('{', 0, m.start())) + 1
        ret = text[ls:m.start()].strip()
        if not ret or any(x in ret for x in ('=', 'return', 'mem::', '.', '->')):
            continue
        params = [p for p in split_args(params_txt) if p and p != 'void']
        defs.setdefault(name, []).append((ret, params))
    return defs


def resolve_string_expr(text: str, expr: str, pos: int):
    """Resolve a string literal or a local const char* variable (including a range-for over literals)."""
    expr = expr.strip()
    if not expr:
        return []
    if expr.startswith('"') and expr.endswith('"'):
        lits = string_literals(expr)
        return lits
    if re.fullmatch(r'[A-Za-z_]\w*', expr):
        # range-for list of symbols: for (const char* setup : {"a", "b"})
        for m in re.finditer(r'for\s*\([^)]*\b' + re.escape(expr) + r'\s*:\s*\{([^}]*)\}', text[:pos]):
            lits = string_literals(m.group(1))
            if lits:
                return lits
        found = resolve_variable_symbol(text, expr, pos)
        if found:
            return found
    return []


def resolve_variable_symbol(text: str, var: str, pos: int):
    """Return the symbol assigned to `var` by the nearest preceding assignment, if it is a binding::Symbol."""
    pat = re.compile(r'\b' + re.escape(var) + r'\s*=\s*([^;\n]*)')
    last = None
    for m in pat.finditer(text, 0, pos):
        # Ignore comparisons (==, !=, <=, >=).
        if m.start() > 0 and text[m.start() - 1] in '=!<>':
            continue
        last = m
    if not last:
        return []
    rhs = last.group(1)
    sm = re.search(r'game::binding::Symbol\s*\(\s*"([^"]+)"\s*\)', rhs)
    if sm:
        return [sm.group(1)]
    lits = string_literals(rhs)
    if lits:
        return [lits[0]]
    return []


def string_literals(s: str):
    out = []
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', s):
        out.append(m.group(1).replace('\\"', '"').replace('\\\\', '\\'))
    return out


def parse_hook_sites(text: str, file: str, var_symbols):
    sites = []
    pat = re.compile(r'\bmem::(HookFnShift|HookFn|HookResolvedFnShift|HookResolvedFn|RedirectCallInShift|RedirectCallIn|Hook|RedirectCallFn|RedirectCall)\b')
    for m in pat.finditer(text):
        kind = m.group(1)
        i = skip_ws(text, m.end())
        tmpl = ''
        if i < len(text) and text[i] == '<':
            e = balanced(text, i, '<', '>')
            if e < 0:
                continue
            tmpl = text[i + 1:e]
            i = skip_ws(text, e + 1)
        if i >= len(text) or text[i] != '(':
            continue
        e = balanced(text, i, '(', ')')
        if e < 0:
            continue
        args = text[i + 1:e]
        line = text.count('\n', 0, m.start()) + 1
        # detour function reference
        det = None
        am = re.search(r'&\s*(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)', tmpl)
        if am:
            det = am.group(1)
        else:
            for am in re.finditer(r'&\s*(?:\([^)]*\)\s*)?(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)', args):
                nm = am.group(1)
                if nm.startswith('g_') or nm in ('orig', 'previous'):
                    continue
                det = nm
                break
        # target key / symbol
        key = None
        for km in re.finditer(r'\b0x([0-9A-Fa-f]{4,8})\b', args):
            v = int(km.group(1), 16)
            if 0x400000 <= v <= 0xCD0000:
                key = v
                break
        sym = None
        symbols = []
        if kind.startswith('RedirectCallIn'):
            parts = split_args(args)
            if len(parts) >= 2:
                symbols = resolve_string_expr(text, parts[1], m.start())
        if not symbols and key is not None:
            cs = CATALOG.get(key)
            if cs:
                symbols = [cs]
        if not symbols:
            # resolved variable: nearest assignment before this site (same var is reused by consecutive hooks)
            for tok in re.findall(r'\b[A-Za-z_]\w*\b', args):
                if tok in ('nullptr', 'true', 'false', 'if', 'void', 'uintptr_t', 'const'):
                    continue
                found_syms = resolve_variable_symbol(text, tok, m.start())
                if found_syms:
                    symbols = found_syms
                    break
        sym = symbols[0] if symbols else None
        sites.append({'file': file, 'line': line, 'kind': kind, 'detour': det, 'key': key,
                      'symbol': sym, 'symbols': symbols, 'args': args})
    return sites


def main() -> int:
    global CATALOG
    ap = argparse.ArgumentParser()
    ap.add_argument('--game-dir', default=str(ROOT.parent.parent / 'test_game_x64_v050'))
    ap.add_argument('--source-dir', default=str(ROOT / 'src/client'))
    ap.add_argument('--json', dest='json_out', default=None)
    args = ap.parse_args()

    cat_path = ROOT / 'src/client/shared/game/CatalogData.inc'
    CATALOG = {}
    for line in cat_path.read_text(encoding='utf-8', errors='ignore').splitlines():
        m = re.search(r'\{\s*0x([0-9A-Fa-f]+)u\s*,\s*"((?:[^"\\]|\\.)*)"', line)
        if m:
            CATALOG[int(m.group(1), 16)] = m.group(2).replace('\\"', '"')
    c_api_path = HERE / 'c_api_signatures.json'
    C_API = json.loads(c_api_path.read_text(encoding='utf-8')) if c_api_path.exists() else {}
    GAME = load_game_image(Path(args.game_dir)) if (Path(args.game_dir) / 'gta_sa.exe').exists() else None

    def target_signature(symbol: str):
        if not symbol:
            return None
        if symbol.startswith('?'):
            return parse_msvc(symbol)
        c = C_API.get(symbol)
        if c:
            return {'name': symbol, 'kind': 'free', 'ret': c.get('ret', 'other'),
                    'params': [(k, '') for k in c.get('params', [])], 'c_api': True}
        return None

    src = Path(args.source_dir)
    files = list(base.iter_source_files(src))
    texts = {str(f): active_text(f) for f in files}

    # Variable -> binding::Symbol assignments (for HookResolved* sites).
    var_symbols_per_file = {}
    for f, text in texts.items():
        vs = {}
        for m in re.finditer(r'\b([A-Za-z_]\w*)\s*=\s*[^;\n]*?game::binding::Symbol\s*\(\s*"([^"]+)"\s*\)', text):
            vs[m.group(1)] = m.group(2)
        var_symbols_per_file[str(f)] = vs

    defs_per_file = {}
    all_defs = {}
    for f, text in texts.items():
        d = find_function_defs(text, str(f))
        defs_per_file[str(f)] = d
        for name, lst in d.items():
            all_defs.setdefault(name, []).extend([(ret, params, str(f)) for ret, params in lst])

    findings = []
    inventory = {'files': len(files), 'catalog_entries': len(CATALOG), 'hooks': 0, 'calls': 0,
                 'script_commands': 0, 'set_handlers': 0, 'field_macros': 0, 'class_macros': 0}

    def add(cls, severity, file, line, message, **extra):
        f = {'class': cls, 'severity': severity, 'file': file.replace('\\', '/'), 'line': line,
             'message': message}
        f.update(extra)
        findings.append(f)

    # ------------------------------------------------------------------ hook ABI
    hook_sites = []
    for f, text in texts.items():
        vs = var_symbols_per_file[f]
        for site in parse_hook_sites(text, f, vs):
            hook_sites.append(site)
            inventory['hooks'] += 1
    hooks_ok = hooks_reviewed = hooks_missing = 0
    for site in hook_sites:
        f = site['file']; kind = site['kind']; det = site['detour']; sym = site['symbol']; key = site['key']
        loc = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        if not det:
            hooks_missing += 1
            if (loc, site['line']) in REVIEWED_DYNAMIC_SITES:
                add('abi_hooks', 'reviewed', loc, site['line'], 'dynamic API export hook site',
                    kind=kind, key=f'0x{key:08X}' if key else None, symbol=sym,
                    reason=REVIEWED_DYNAMIC_SITES[(loc, site['line'])])
            else:
                add('abi_hooks', 'review', loc, site['line'], 'hook site has no resolvable detour function',
                    kind=kind, key=f'0x{key:08X}' if key else None, symbol=sym)
            continue
        candidates = defs_per_file.get(f, {}).get(det) or []
        if not candidates:
            gl = all_defs.get(det, [])
            if len(gl) == 1:
                candidates = [(gl[0][0], gl[0][1])]
        if not candidates:
            hooks_missing += 1
            add('abi_hooks', 'review', loc, site['line'], f'no definition found for detour {det}',
                kind=kind, detour=det, key=f'0x{key:08X}' if key else None, symbol=sym)
            continue
        ret, params = candidates[0]
        if not sym:
            hooks_missing += 1
            if det in REVIEWED_DYNAMIC_HOOKS:
                add('abi_hooks', 'reviewed', loc, site['line'], f'dynamic hook {det}',
                    kind=kind, detour=det, reason=REVIEWED_DYNAMIC_HOOKS[det])
            else:
                add('abi_hooks', 'review', loc, site['line'], f'no target symbol for detour {det}',
                    kind=kind, detour=det, key=f'0x{key:08X}' if key else None)
            continue
        rc = classify_return(ret)
        cp = [classify_type(p) for p in params]
        cp = [x for x in cp if x != 'none']
        # ShiftHook contract: second detour parameter is the legacy dummy edx.
        shift_issues = []
        if 'Shift' in kind:
            if len(cp) < 2:
                shift_issues.append('ShiftHook detour has fewer than two parameters (missing dummy edx)')
                eff = cp[:]
            else:
                if cp[1] not in ('ptr', 'other'):
                    shift_issues.append(f'ShiftHook second parameter is {cp[1]}, expected dummy pointer')
                eff = cp[:1] + cp[2:]
        else:
            eff = cp[:]
        any_error = False
        parsed_any = False
        all_issues = []
        for tsym in site.get('symbols') or [sym]:
            ps = target_signature(tsym)
            if not ps:
                if tsym in REVIEWED_NAMED_LABELS:
                    continue
                add('abi_hooks', 'review', loc, site['line'], f'cannot parse target signature: {tsym}',
                    kind=kind, detour=det, key=f'0x{key:08X}' if key else None, symbol=tsym)
                parsed_any = True
                continue
            parsed_any = True
            issues = list(shift_issues)
            exp = [k for k, _ in ps['params']]
            if ps['kind'] == 'member':
                exp = ['ptr'] + exp
            if ps['ret'] == 'aggregate':
                issues.append('aggregate-return target requires raw sret/member ABI review')
            else:
                if len(eff) != len(exp):
                    issues.append(f'arity mismatch: detour effective {len(eff)} vs target {len(exp)}')
                else:
                    for idx, (a, b) in enumerate(zip(eff, exp)):
                        if not compatible(a, b):
                            issues.append(f'param {idx} kind {a} vs target {b}')
                            break
                raw_ret = strip_cv(ret)
                scalar_ptr_ok = (ps['ret'] == 'ptr' and rc in ('scalar', 'enum') and
                                 any(w in raw_ret for w in ('uintptr_t', 'intptr_t', 'uint64_t', 'int64_t', 'size_t')))
                if not compatible(rc, ps['ret']) and not scalar_ptr_ok:
                    issues.append(f'return kind {rc} ({raw_ret}) vs target {ps["ret"]}')
            if issues:
                all_issues.extend(issues)
                rev = REVIEWED_ABI.get((key, det)) if key is not None else None
                if rev:
                    hooks_reviewed += 1
                    add('abi_hooks', 'reviewed', loc, site['line'], '; '.join(issues), detour=det,
                        key=f'0x{key:08X}' if key else None, symbol=tsym, reason=rev)
                else:
                    any_error = True
                    add('abi_hooks', 'error', loc, site['line'], '; '.join(issues), detour=det,
                        key=f'0x{key:08X}' if key else None, symbol=tsym, target_kind=ps['kind'],
                        target_ret=ps['ret'], target_params=exp, detour_params=cp, detour_ret=rc)
        if not any_error and all_issues == []:
            hooks_ok += 1

    # ------------------------------------------------------------------ vtable hooks
    vtable_sites = 0
    vtable_ok = vtable_reviewed = vtable_missing = 0
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for m in re.finditer(r'mem::SwapVTableKey\s*\(', text):
            vtable_sites += 1
            op = text.find('(', m.start())
            cl = balanced(text, op, '(', ')')
            if cl < 0:
                continue
            cargs = split_args(text[op + 1:cl])
            line = text.count('\n', 0, m.start()) + 1
            key = None
            if cargs:
                km = re.fullmatch(r'0x([0-9A-Fa-f]+)', cargs[0].strip())
                if km:
                    key = int(km.group(1), 16)
            index = None
            if len(cargs) > 1:
                im = re.fullmatch(r'[0-9]+', cargs[1].strip())
                if im:
                    index = int(im.group())
            det = None
            for a in cargs[2:]:
                dm = re.search(r'&\s*(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)', a)
                if dm and not dm.group(1).startswith('g_'):
                    det = dm.group(1)
                    break
            targetsym = CATALOG.get(key) if key is not None else None
            if not (GAME and targetsym and index is not None and det):
                vtable_missing += 1
                add('abi_vtable', 'review', rel, line, 'vtable hook could not be resolved',
                    key=f'0x{key:08X}' if key else None, symbol=targetsym, detour=det, index=index)
                continue
            vt_addr = GAME['names'].get(targetsym)
            slot_raw = GAME['read_va'](vt_addr + index * 8, 8) if vt_addr else None
            import struct as _struct
            target_fn = _struct.unpack('<Q', slot_raw)[0] if slot_raw else 0
            fn_names = GAME['by_addr'].get(target_fn, [])
            ps = None
            fn_sym = None
            for nm in fn_names:
                ps = target_signature(nm)
                if ps:
                    fn_sym = nm
                    break
            if not ps:
                vtable_missing += 1
                add('abi_vtable', 'review', rel, line, 'vtable target function not resolved/parsed',
                    key=f'0x{key:08X}' if key else None, symbol=targetsym, detour=det, index=index)
                continue
            candidates = defs_per_file.get(f, {}).get(det) or []
            if not candidates:
                gl = all_defs.get(det, [])
                if len(gl) == 1:
                    candidates = [(gl[0][0], gl[0][1])]
            if not candidates:
                vtable_missing += 1
                add('abi_vtable', 'review', rel, line, f'no definition found for vtable detour {det}',
                    key=f'0x{key:08X}' if key else None, symbol=fn_sym, detour=det, index=index)
                continue
            ret_t, params_t = candidates[0]
            rc = classify_return(ret_t)
            cp = [classify_type(p) for p in params_t]
            cp = [x for x in cp if x != 'none']
            exp = [k for k, _ in ps['params']]
            if ps['kind'] == 'member' or True:
                # vtable calls pass the object as the first raw argument regardless of MSVC naming.
                exp = ['ptr'] + exp
            issues = []
            if len(cp) != len(exp):
                issues.append(f'detour arity {len(cp)} vs vtable target {len(exp)} (raw member ABI must include this, no dummy edx on x64)')
            else:
                for k, (a, b) in enumerate(zip(cp, exp)):
                    if not compatible(a, b):
                        issues.append(f'param {k} kind {a} vs target {b}')
                        break
            scalar_ptr_ok = ps['ret'] == 'ptr' and rc in ('scalar', 'enum')
            if not compatible(rc, ps['ret']) and not scalar_ptr_ok:
                issues.append(f'return kind {rc} vs target {ps["ret"]}')
            if issues:
                rev = REVIEWED_ABI.get((key, det)) if key is not None else None
                if rev:
                    vtable_reviewed += 1
                    add('abi_vtable', 'reviewed', rel, line, '; '.join(issues), key=f'0x{key:08X}',
                        symbol=fn_sym, detour=det, reason=rev)
                else:
                    add('abi_vtable', 'error', rel, line, '; '.join(issues), key=f'0x{key:08X}',
                        symbol=fn_sym, detour=det, target_kind=ps['kind'], target_ret=ps['ret'],
                        target_params=exp, detour_params=cp, detour_ret=rc)
            else:
                vtable_ok += 1
    inventory['vtable_hooks'] = vtable_sites

    # ------------------------------------------------------------------ call ABI
    calls = []
    call_pat = re.compile(r'\b(Call(?:Method|Std)?)\s*<')
    for f, text in texts.items():
        for m in call_pat.finditer(text):
            helper = m.group(1)
            lt = m.end() - 1
            gt = balanced(text, lt, '<', '>')
            if gt < 0:
                continue
            tmpl = text[lt + 1:gt]
            parts = split_args(tmpl)
            if not parts:
                continue
            km = re.fullmatch(r'0x([0-9A-Fa-f]{4,8})', parts[0].strip())
            if not km:
                continue
            key = int(km.group(1), 16)
            i = skip_ws(text, gt + 1)
            if i >= len(text) or text[i] != '(':
                continue
            pe = balanced(text, i, '(', ')')
            if pe < 0:
                continue
            call_args = [x for x in split_args(text[i + 1:pe]) if x != '']
            line = text.count('\n', 0, m.start()) + 1
            calls.append((f, line, helper, key, parts[1].strip() if len(parts) > 1 else 'void', call_args))
    calls_ok = calls_reviewed = 0
    for f, line, helper, key, ret_txt, call_args in calls:
        inventory['calls'] += 1
        loc = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        sym = CATALOG.get(key)
        if not sym:
            add('abi_calls', 'error', loc, line, f'call key 0x{key:X} missing from catalog', key=f'0x{key:08X}')
            continue
        if key in FORBIDDEN_CALL_KEYS:
            add('abi_calls', 'error', loc, line, FORBIDDEN_CALL_KEYS[key], key=f'0x{key:08X}', symbol=sym)
            continue
        ps = target_signature(sym)
        if not ps:
            add('abi_calls', 'review', loc, line, f'call target is not a parsed function: {sym}', key=f'0x{key:08X}', symbol=sym)
            continue
        special = ps.get('special', False)
        issues = []
        rc = classify_return(ret_txt)
        if helper in ('CallMethod',):
            if ps['kind'] != 'member':
                issues.append(f'CallMethod used on {ps["kind"]} function')
        else:
            if ps['kind'] == 'member':
                issues.append('Call/CallStd used on member function')
        if ps['ret'] == 'aggregate':
            if rc != 'aggregate' and key not in REVIEWED_CALLS:
                issues.append(f'aggregate return called with template return {rc} ({ret_txt})')
        elif not special:
            scalar_ptr_ok = (ps['ret'] == 'ptr' and rc in ('scalar', 'enum') and
                             any(w in strip_cv(ret_txt) for w in ('uintptr_t', 'intptr_t', 'uint64_t', 'int64_t', 'size_t')))
            if rc == 'void':
                # Ignoring a scalar/pointer return on x64 is harmless unless a hidden sret is involved
                # (aggregate returns handled above). Keep it out of errors; collect as info if needed.
                pass
            elif not compatible(rc, ps['ret']) and not scalar_ptr_ok:
                # Pointer returned into a narrower scalar can truncate; other scalar/enum differences are benign.
                raw_ret = strip_cv(ret_txt)
                if ps['ret'] == 'ptr' and rc != 'ptr' and rc != 'ref':
                    issues.append(f'pointer return read as {rc} ({raw_ret})')
        exp = len(ps['params']) + (1 if ps['kind'] == 'member' else 0)
        if len(call_args) != exp:
            issues.append(f'arg count {len(call_args)} vs target {exp}')
        if issues:
            if key in REVIEWED_CALLS:
                calls_reviewed += 1
                add('abi_calls', 'reviewed', loc, line, '; '.join(issues), helper=helper, key=f'0x{key:08X}',
                    symbol=sym, reason=REVIEWED_CALLS[key])
            else:
                add('abi_calls', 'error', loc, line, '; '.join(issues), helper=helper, key=f'0x{key:08X}',
                    symbol=sym, target_kind=ps['kind'], target_ret=ps['ret'], target_params=len(ps['params']),
                    call_arg_count=len(call_args))
        else:
            calls_ok += 1

    # ------------------------------------------------------------------ raw memory / reviewed offsets
    raw_field_pat = re.compile(r'\bField\s*<[^;()]+>\s*\([^,]+,\s*0x([0-9A-Fa-f]+)')
    plus_pat = re.compile(r'\+\s*0x([0-9A-Fa-f]+)')
    raw_fields = raw_plus = 0
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for no, line in enumerate(text.splitlines(), 1):
            for m in raw_field_pat.finditer(line):
                raw_fields += 1
                if (rel, m.group(1)) in REVIEWED_RAW_FIELD:
                    add('raw_memory', 'reviewed', rel, no, f'raw Field offset 0x{m.group(1)}',
                        reason=REVIEWED_RAW_FIELD[(rel, m.group(1))])
                else:
                    add('raw_memory', 'error', rel, no, f'raw Field offset 0x{m.group(1)}: {line.strip()[:180]}')
            for m in plus_pat.finditer(line):
                raw_plus += 1
                if (rel, m.group(1)) in REVIEWED_RAW_PLUS:
                    add('raw_memory', 'reviewed', rel, no, f'raw +0x{m.group(1)}', reason=REVIEWED_RAW_PLUS[(rel, m.group(1))])
                else:
                    add('raw_memory', 'error', rel, no, f'raw +0x{m.group(1)}: {line.strip()[:180]}')
            if re.search(r'\(\s*(?:const\s+)?(?:uint8_t|char|void|unsigned char)\s*\*\s*\)\s*[^;\n]*?\+\s*(?:0x[0-9A-Fa-f]+|\d+)\b', line):
                if (rel, no) in REVIEWED_POINTER_LITERALS:
                    add('raw_memory', 'reviewed', rel, no, 'raw cast-pointer literal offset',
                        reason=REVIEWED_POINTER_LITERALS[(rel, no)])
                else:
                    add('raw_memory', 'error', rel, no, f'raw cast-pointer literal offset: {line.strip()[:180]}')
    inventory['field_macros'] = len(re.findall(r'\bGAME_FIELD_OFFSET\s*\(', '\n'.join(texts.values())))
    inventory['class_macros'] = len(re.findall(r'\bGAME_CLASS_SIZE\s*\(', '\n'.join(texts.values())))

    # ------------------------------------------------------------------ memory safety / script inventory
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for no, line in enumerate(text.splitlines(), 1):
            for m in re.finditer(r'\b(strcpy|strcat|sprintf|vsprintf|gets|scanf)\s*\(', line):
                add('memory_safe', 'warning', rel, no, f'unbounded string call {m.group(1)}: {line.strip()[:180]}')
            for m in re.finditer(r'\bCmd\s*\(\s*0x([0-9A-Fa-f]+)', line):
                inventory['script_commands'] += 1

    # ------------------------------------------------------------------ direct binding::Symbol casts
    symbol_checks = 0
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        if 'binding::Symbol' not in text:
            continue
        tds = {}
        for m in re.finditer(r'using\s+(\w+)\s*=\s*([^;]+);', text):
            body = m.group(2).strip()
            mm = re.search(r'(.+?)\(\s*__(?:fastcall|cdecl|stdcall|thiscall)\s*\*\s*\)\s*\((.*)\)', body)
            if mm:
                plist = split_args(mm.group(2)) if mm.group(2).strip() not in ('', 'void') else []
                tds[m.group(1)] = (classify_return(mm.group(1).strip()), [classify_type(p) for p in plist])
        lines = text.splitlines()
        for i, line in enumerate(lines, 1):
            if 'binding::Symbol("' not in line:
                continue
            sym = re.search(r'binding::Symbol\("([^"]+)"\)', line).group(1)
            ps = target_signature(sym)
            if not ps:
                continue
            names = [nm for nm in tds if re.search(r'\b' + re.escape(nm) + r'\b', line)]
            inline_sig = None
            if not names:
                # inline cast type on this line or the declaration line immediately above
                ctx = line + '\n' + (lines[i - 2] if i >= 2 else '')
                mm = re.search(r'reinterpret_cast<([^>]+)>', ctx)
                if mm:
                    mi = re.search(r'(.+?)\(\s*__(?:fastcall|cdecl|stdcall|thiscall)\s*\*\s*\)\s*\((.*)\)', mm.group(1))
                    if mi:
                        plist = split_args(mi.group(2)) if mi.group(2).strip() not in ('', 'void') else []
                        inline_sig = (classify_return(mi.group(1).strip()), [classify_type(p) for p in plist])
            if not names and inline_sig is None:
                continue
            tdname = names[0] if names else 'inline'
            rc, cp = tds[tdname] if names else inline_sig
            exp = [k for k, _ in ps['params']]
            if ps['kind'] == 'member':
                exp = ['ptr'] + exp
            issues = []
            if len(cp) != len(exp):
                issues.append(f'arity {len(cp)} vs {len(exp)}')
            else:
                for a, b in zip(cp, exp):
                    if not compatible(a, b):
                        issues.append(f'param kind {cp} vs {exp}')
                        break
            scalar_ptr_ok = ps['ret'] == 'ptr' and rc in ('scalar', 'enum')
            if not compatible(rc, ps['ret']) and not scalar_ptr_ok:
                issues.append(f'return kind {rc} vs {ps["ret"]}')
            symbol_checks += 1
            if issues:
                add('abi_symbols', 'error', rel, i, '; '.join(issues), typedef=tdname,
                    symbol=sym, target_kind=ps['kind'], target_ret=ps['ret'], target_params=exp)
            else:
                add('abi_symbols', 'reviewed', rel, i, 'direct binding::Symbol cast signature matches',
                    typedef=tdname, symbol=sym)

    # ------------------------------------------------------------------ fixed literal memory operations
    fixed_mem = 0
    mem_pat = re.compile(r'\b(memcpy|memset|memmove)\s*\(')
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for m in mem_pat.finditer(text):
            op = text.find('(', m.start())
            cl = balanced(text, op, '(', ')')
            if cl < 0:
                continue
            margs = split_args(text[op + 1:cl])
            if len(margs) < 3:
                continue
            size = margs[2].strip()
            if not re.fullmatch(r'(?:0x[0-9A-Fa-f]+|[0-9]+)', size):
                continue
            try:
                size_val = int(size, 0)
            except ValueError:
                continue
            # Only class-sized fixed literal copies (>=18 bytes) are reviewed; scalar/small wire
            # copies (<=16 bytes) cannot under-size a game class and are visible in the source.
            if size_val < 18:
                continue
            line = text.count('\n', 0, m.start()) + 1
            fixed_mem += 1
            key = (rel, size)
            if key in REVIEWED_FIXED_MEMORY:
                add('raw_memory', 'reviewed', rel, line, f'fixed literal {m.group(1)} size {size}',
                    reason=REVIEWED_FIXED_MEMORY[key])
            else:
                add('raw_memory', 'review', rel, line,
                    f'fixed literal {m.group(1)} size {size}: {text[op:cl+1].strip()[:140]}')

    # ------------------------------------------------------------------ legacy pool/class size literals
    # Derive legacy!=x64 sizes from GAME_CLASS_SIZE fallbacks, plus CDummy/CEntity whose legacy size is 0x38
    # (the actual bug fixed in WorldObjects.cpp) even if a future edit removes the macro.
    layout_path = Path(args.game_dir) / 'coop' / 'layouts'
    layout_file = next(layout_path.glob('*.txt'), None) if layout_path.exists() else None
    layout_classes = {}
    layout_fields = {}
    layout_bases = {}
    if layout_file:
        for line in layout_file.read_text(encoding='utf-8', errors='ignore').splitlines():
            pp = line.split('\t')
            if len(pp) >= 3 and pp[0] == 'class':
                try:
                    layout_classes[pp[1]] = int(pp[2])
                except ValueError:
                    pass
            elif len(pp) == 4 and pp[0] == 'field':
                layout_fields.setdefault(pp[1], {})[pp[2]] = int(pp[3])
            elif len(pp) == 4 and pp[0] == 'base':
                layout_bases.setdefault(pp[1], []).append((pp[2], int(pp[3])))
    def find_layout_field(cls, member, depth=0):
        if depth > 32 or cls not in layout_classes:
            return None
        if member in layout_fields.get(cls, {}):
            return layout_fields[cls][member]
        for b, bo in layout_bases.get(cls, []):
            r = find_layout_field(b, member, depth + 1)
            if r is not None:
                return bo + r
        return None
    # Field type/name semantic guard: a pointer Field<> reading a boolean-named field means the wrong
    # member name (resolved to a valid but wrong x64 offset) - the 2027-01-02 04:22 smoking-emote crash.
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for no, line in enumerate(text.splitlines(), 1):
            for m in re.finditer(r'GAME_FIELD_OFFSET\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,', line):
                cls, member = m.group(1), m.group(2)
                pre = line[:m.start()]
                tms = list(re.finditer(r'\bField\s*<([^>]+)>\s*\(', pre))
                if not tms:
                    continue
                typ = tms[-1].group(1).strip()
                is_bool_name = bool(re.match(r'^(?:m_b[A-Z]|b[A-Z]|b_|m_bool$)', member))
                if not is_bool_name:
                    continue
                if '*' in typ or typ in ('float', 'double'):
                    add('field_binding', 'error', rel, no,
                        f'Field<{typ}> reads boolean-named field {cls}::{member} (x64 offset {find_layout_field(cls, member)}); likely wrong member name for the intended field: {line.strip()[:160]}')
    legacy_sizes = {0x38: ['CDummy/CEntity']}
    for f, text in texts.items():
        for m in re.finditer(r'GAME_CLASS_SIZE\s*\(\s*"([^"]+)"\s*,\s*(0x[0-9A-Fa-f]+|\d+)', text):
            cls, leg = m.group(1), int(m.group(2), 0)
            x64 = layout_classes.get(cls)
            if x64 is not None and x64 != leg:
                legacy_sizes.setdefault(leg, []).append(cls)
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for no, line in enumerate(text.splitlines(), 1):
            if 'GAME_CLASS_SIZE' in line or 'GAME_FIELD_OFFSET' in line:
                continue
            if not re.search(r'(?i)pool|dummy|stride', line):
                continue
            for m in re.finditer(r'(?:%|/|\*)\s*(0x[0-9A-Fa-f]+|\d+)\b', line):
                val = int(m.group(1), 0)
                if val >= 16 and val in legacy_sizes:
                    add('raw_memory', 'error', rel, no,
                        f'legacy class/pool size 0x{val:X} in stride arithmetic ({legacy_sizes[val][:2]}): {line.strip()[:160]}')
                    break

    # ------------------------------------------------------------------ regression-test coverage gate
    testrun_path = ROOT / 'tools/modern/testrun.py'
    testbot_path = ROOT / 'test/testbot/TestBot.cpp'
    testrun_txt = testrun_path.read_text(encoding='utf-8', errors='ignore') if testrun_path.exists() else ''
    testbot_txt = testbot_path.read_text(encoding='utf-8', errors='ignore') if testbot_path.exists() else ''
    required_checks = [
        'gps_route_geometry', 'bike_anim_group_probe', 'tipped_bike_pickup_entry',
        'bike_anim_group_preserved', 'cheat_key_length_semantics', 'tag_state_sync_layout',
        'remote_rocket_explosion_fire_abi', 'emote_smoke_intro_to_main',
        'emote_menu_started', 'emote_smoke_stop_cleanup',
        'partner_arrow_heading_sync', 'partner_arrow_map_formula',
        'save_check_script_space_base', 'save_check_rejects_hostile_fields', 'save_semantic_valid_load',
        'save_transfer_partner_tag_layout',
        'profile_accepts_valid_variant', 'profile_rejects_malformed', 'profile_state_preserved',
    ]
    required_commands = ['anim_probe', 'tip_vehicle', 'enter_driver', 'cheat_match', 'gps_route', 'tag_set', 'tag_send_state',
                         'anims_menu', 'anims_play', 'arrow_angle', 'save_check', 'profile_capture', 'profile_apply']
    for cname in required_checks:
        if not re.search(r"check\(\s*['\"]" + re.escape(cname) + r"['\"]", testrun_txt):
            add('test_coverage', 'error', 'tools/modern/testrun.py', 1, f'required semantic regression check missing: {cname}')
    for cmdname in required_commands:
        if not re.search(r'cmd\s*==\s*"' + re.escape(cmdname) + r'"', testbot_txt):
            add('test_coverage', 'error', 'test/testbot/TestBot.cpp', 1, f'required TestBot command missing: {cmdname}')
    inventory['test_checks_required'] = len(required_checks)
    inventory['test_commands_required'] = len(required_commands)

    # ------------------------------------------------------------------ network handler inventory
    network_handlers = 0
    for f, text in texts.items():
        for m in re.finditer(r'\.SetHandler\s*\(\s*proto::(\w+)', text):
            network_handlers += 1
    inventory['network_handlers'] = network_handlers
    inventory['symbol_checks'] = symbol_checks
    inventory['fixed_literal_memops'] = fixed_mem

    # ------------------------------------------------------------------ reviewed ScriptSpace accesses
    for f, text in texts.items():
        rel = f'{Path(f).relative_to(ROOT).as_posix()}' if Path(f).is_relative_to(ROOT) else f
        for no, line in enumerate(text.splitlines(), 1):
            if not re.search(r'\bScriptSpace\s*\+', line):
                continue
            key = (rel, line.strip())
            if key in REVIEWED_SCRIPT_VM:
                add('script_vm', 'reviewed', rel, no, 'ScriptSpace access reviewed',
                    reason=REVIEWED_SCRIPT_VM[key])
            else:
                add('script_vm', 'review', rel, no, f'raw ScriptSpace offset: {line.strip()[:180]}')

    # ------------------------------------------------------------------ full surface inventory (machine-readable)
    def relpath(f):
        return Path(f).relative_to(ROOT).as_posix() if Path(f).is_relative_to(ROOT) else f
    surface = {
        'hooks': [{k: (relpath(v) if k == 'file' else v) for k, v in site.items() if k != 'args'}
                  for site in hook_sites],
        'vtable_hooks': [],
        'calls': [{'file': relpath(f), 'line': line, 'helper': helper, 'key': f'0x{key:08X}',
                   'symbol': CATALOG.get(key), 'return_type': ret_txt, 'arg_count': len(call_args)}
                  for f, line, helper, key, ret_txt, call_args in calls],
        'symbol_references': [],
        'network_handlers': [],
        'script_command_ids': sorted({int(m.group(1), 16) for f, text in texts.items()
                                      for m in re.finditer(r'\bCmd\s*\(\s*0x([0-9A-Fa-f]+)', text)}),
    }
    for f, text in texts.items():
        rel = relpath(f)
        for no, line in enumerate(text.splitlines(), 1):
            for m in re.finditer(r'binding::Symbol\s*\(\s*"([^"]+)"\s*\)', line):
                surface['symbol_references'].append({'file': rel, 'line': no, 'symbol': m.group(1)})
            for m in re.finditer(r'\.SetHandler\s*\(\s*proto::(\w+)', line):
                surface['network_handlers'].append({'file': rel, 'line': no, 'message': m.group(1)})
        # vtable sites were parsed without storing all; re-scan cheaply for the inventory
    for f, text in texts.items():
        rel = relpath(f)
        for m in re.finditer(r'mem::SwapVTableKey\s*\(', text):
            op = text.find('(', m.start()); cl = balanced(text, op, '(', ')')
            if cl < 0:
                continue
            cargs = split_args(text[op + 1:cl])
            key = int(re.fullmatch(r'0x([0-9A-Fa-f]+)', cargs[0].strip()).group(1), 16) if cargs and re.fullmatch(r'0x([0-9A-Fa-f]+)', cargs[0].strip()) else None
            idx = int(cargs[1].strip()) if len(cargs) > 1 and re.fullmatch(r'[0-9]+', cargs[1].strip()) else None
            det = next((dm.group(1) for a in cargs[2:] for dm in [re.search(r'&\s*(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)', a)] if dm and not dm.group(1).startswith('g_')), None)
            surface['vtable_hooks'].append({'file': rel, 'line': text.count('\n', 0, m.start()) + 1,
                                            'key': f'0x{key:08X}' if key else None, 'index': idx,
                                            'symbol': CATALOG.get(key) if key else None, 'detour': det})

    # ------------------------------------------------------------------ whole-tree unbounded string check
    all_src_files = []
    for d in ('client', 'common', 'server', 'launcher', 'injector64', 'loader'):
        base_dir = ROOT / 'src' / d
        if base_dir.exists():
            all_src_files += list(base_dir.rglob('*.cpp')) + list(base_dir.rglob('*.h')) + list(base_dir.rglob('*.hpp'))
    all_unbounded = 0
    for f in all_src_files:
        txt = base.strip_comments(f.read_text(encoding='utf-8', errors='ignore'))
        rel = f.relative_to(ROOT).as_posix()
        for no, line in enumerate(txt.splitlines(), 1):
            for m in re.finditer(r'\b(strcpy|strcat|sprintf|vsprintf|gets|scanf)\s*\(', line):
                all_unbounded += 1
                add('memory_safe', 'error', rel, no, f'unbounded string call {m.group(1)}: {line.strip()[:180]}')
    inventory['all_src_unbounded_string_calls'] = all_unbounded

    # Summary
    by_class = {}
    for x in findings:
        c = by_class.setdefault(x['class'], {'error': 0, 'warning': 0, 'review': 0, 'reviewed': 0})
        c[x['severity']] = c.get(x['severity'], 0) + 1
    errors = [x for x in findings if x['severity'] == 'error']
    report = {
        'tool': 'deep_audit.py',
        'source_dir': str(src),
        'inventory': inventory,
        'hooks': {'total': len(hook_sites), 'ok': hooks_ok, 'reviewed': hooks_reviewed, 'unresolved': hooks_missing},
        'vtable_hooks': {'total': vtable_sites, 'ok': vtable_ok, 'reviewed': vtable_reviewed, 'unresolved': vtable_missing},
        'calls': {'total': len(calls), 'ok': calls_ok, 'reviewed': calls_reviewed},
        'raw_field_count': raw_fields,
        'raw_plus_count': raw_plus,
        'by_class': by_class,
        'finding_count': len(findings),
        'error_count': len(errors),
        'findings': findings,
        'surface_inventory': surface,
    }
    if args.json_out:
        Path(args.json_out).parent.mkdir(parents=True, exist_ok=True)
        Path(args.json_out).write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding='utf-8')
    print(f"deep audit: files {inventory['files']}, catalog {inventory['catalog_entries']}, hooks {len(hook_sites)} "
          f"(ok {hooks_ok}, reviewed {hooks_reviewed}, unresolved {hooks_missing}), vtable hooks {vtable_sites} "
          f"(ok {vtable_ok}, reviewed {vtable_reviewed}, unresolved {vtable_missing}), calls {len(calls)} "
          f"(ok {calls_ok}, reviewed {calls_reviewed}), raw Field {raw_fields}, raw +0x {raw_plus}")
    for cls, c in sorted(by_class.items()):
        print(f"  {cls}: errors {c.get('error',0)}, warnings {c.get('warning',0)}, review {c.get('review',0)}, reviewed {c.get('reviewed',0)}")
    for x in errors[:80]:
        print(f"ERROR [{x['class']}] {x['file']}:{x['line']}: {x['message']}"
              + (f" [{x.get('detour')} -> {x.get('symbol')}]" if x.get('detour') or x.get('symbol') else ''))
    if len(errors) > 80:
        print(f"ERROR ... and {len(errors)-80} more")
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
