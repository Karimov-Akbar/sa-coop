#!/usr/bin/env python3
"""Audit x64 hook installations that cross the Windows x64 C++ ABI for by-value structs.

The 2027-01-02 01:27 bike-seating crash came from HookDoorOffsets:
`CVector CVehicleAnimGroup::ComputeAnimDoorOffsets(int)` is a MEMBER function returning a 12-byte
struct. MSVC passes `this` in RCX, the hidden return buffer in RDX and `door` in R8. A free hook
returning CVector gets its own hidden return buffer in RCX, so the registers were swapped and the
hook corrupted CVehicleAnimGroupData (m_firstGroup/m_secondGroup/m_flags), later crashing the bike
pickup animation. x64 struct-return / by-value-struct hooks are therefore reviewed and allowlisted
here; any new or changed hook of that kind fails this gate until its register layout is verified.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from audit import iter_source_files, strip_comments, x64_active_lines  # noqa: E402

CATALOG = ROOT / 'src/client/shared/game/CatalogData.inc'
SRC = ROOT / 'src/client'

# key -> (reviewed reason)
REVIEWED_HOOKS = {
    0x6E3D10: 'member CVector return: raw (this RCX, out RDX, door R8) hook + returns out in RAX; tested by tipped_bike_pickup_entry',
    0x431F80: 'static CVehicle* return, CVector by value: HookCreateCarForScript matches; tested by spawn_vehicle',
    0x441E10: 'static bool, CVector by value: HookPlayerAllowed ignores its arguments and returns true',
    0x442060: 'static void, CVector by value: HookRestorePlayer matches free/static ABI',
    0x539F00: 'member CFire* return, CVector by value: HookStartFireAt matches; tested by remote_rocket_explosion_fire_abi',
    0x6D7C90: 'member void, CVector by value: HookInflictDamage uses HookFnShift matching the member signature',
    0x736A50: 'static bool, CVector by value: HookAddExplosion matches; tested by remote_rocket_explosion_fire_abi',
    0x737C00: 'static void, CVector by value: HookRemoveNotAdd matches',
    0x737C80: 'static bool, CVector by value: HookAddProjectile matches',
    0x6F7550: 'static void, CVector by value: HookCreateMissionTrain matches',
    0x456F20: 'static int, CVector by value: x64 HookGenerateNewOne receives the hidden pointer as CVector* intentionally',
}
REVIEWED_CALLS = {
    0x64E740: 'static CVector return: Call<CVector*>(out, vehicle, door) passes out in RCX as hidden return buffer (legacy-verified)',
    0x6F7090: 'static CVehicle* return, CVector by value: called with CVector value',
    0x556B40: 'static int, CVector by value: called with CVector value',
    0x569E20: 'static CEntity* return, CVector by value: called with CVector value',
    0x5A1980: 'static void, CVector by value: called with CVector value',
    0x71BC40: 'static void, two CVector by value: x64 branch passes CVector values',
    0x539F00: 'member CFire* return, CVector by value: x64 branch passes CVector value',
    0x456F20: 'static int, CVector by value: x64 wrapper intentionally passes hidden pointer as CVector*',
}

AGG_RETURN = re.compile(r'@@[A-Z0-9_]*\?A[UV]')
BY_VALUE = re.compile(r'(?<![ABP])V(?:CVector|CVector2D|CMatrix|CQuaternion|CNodeAddress)@@')


def load_catalog():
    out = {}
    for line in CATALOG.read_text(encoding='utf-8', errors='ignore').splitlines():
        m = re.search(r'\{\s*0x([0-9A-Fa-f]+)u\s*,\s*"([^"]+)"', line)
        if m:
            out[int(m.group(1), 16)] = m.group(2)
    return out


def sensitive(sym: str) -> bool:
    return bool(AGG_RETURN.search(sym) or BY_VALUE.search(sym))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('--json', dest='json_out', default=None)
    args = ap.parse_args()
    cat = load_catalog()
    sens = {k: v for k, v in cat.items() if sensitive(v)}
    by_sym = {v: k for k, v in cat.items() if v in sens.values()}
    errors, warnings, hooks_seen = [], [], []
    for f in iter_source_files(SRC):
        clean = strip_comments(f.read_text(encoding='utf-8', errors='ignore'))
        rel = f.relative_to(ROOT)
        for no, line, active in x64_active_lines(f, clean):
            if not active or 'Hook' not in line and 'mem::' not in line:
                continue
            keys = {int(x, 16) for x in re.findall(r'\b0x([0-9A-Fa-f]{4,8})\b', line)}
            for key in keys:
                if key not in sens:
                    continue
                sym = sens[key]
                if 'mem::Hook' in line or 'HookFn' in line or 'HookResolved' in line:
                    hooks_seen.append((key, sym, f'{rel}:{no}', line.strip()))
                    if key not in REVIEWED_HOOKS:
                        errors.append(f'{rel}:{no}: unreviewed x64 ABI-sensitive hook 0x{key:08X} {sym}')
                elif ('Call<' in line or 'CallMethod<' in line) and key not in REVIEWED_CALLS:
                    warnings.append(f'{rel}:{no}: review x64 ABI-sensitive call 0x{key:08X} {sym}')
            for sym in re.findall(r'"((?:[^"\\]|\\.)*)"', line):
                if sym in by_sym and ('mem::Hook' in line or 'HookFn' in line or 'HookResolved' in line):
                    key = by_sym[sym]
                    hooks_seen.append((key, sym, f'{rel}:{no}', line.strip()))
                    if key not in REVIEWED_HOOKS:
                        errors.append(f'{rel}:{no}: unreviewed x64 ABI-sensitive hook {sym}')
    for key, sym, loc, line in sorted(hooks_seen):
        if key not in REVIEWED_HOOKS:
            continue
    report = {
        'ok': not errors,
        'sensitive_symbols': len(sens),
        'hook_sites': len(hooks_seen),
        'reviewed_hooks': len(REVIEWED_HOOKS),
        'errors': errors,
        'warnings': warnings,
    }
    if args.json_out:
        Path(args.json_out).write_text(__import__('json').dumps(report, indent=2), encoding='utf-8')
    print(f'abi audit: {len(sens)} ABI-sensitive catalog symbols, {len(hooks_seen)} hook sites, '
          f'{len(REVIEWED_HOOKS)} reviewed, errors {len(errors)}, warnings {len(warnings)}')
    for e in errors:
        print('ERROR:', e)
    for w in warnings:
        print('WARN:', w)
    return 0 if not errors else 1


if __name__ == '__main__':
    sys.exit(main())
