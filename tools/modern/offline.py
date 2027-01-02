#!/usr/bin/env python3
"""Offline validation of the x86-64 target without running the game loop.

Maps the PE image, checks its SHA-256 against the symbols/layouts headers, verifies every catalog entry exists in the
symbol map and falls inside a PE section, and verifies every named call-site redirect in the source (caller symbol ->
callee symbol at the given occurrence) finds that many direct call instructions in the real executable.

Usage: python tools/modern/offline.py [--game-dir DIR] [--source-dir DIR] [--json OUT]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT.parent.parent
DEFAULT_GAME = WORKSPACE / 'test_game_x64_v050'


def read_symbols(path: Path):
    names = {}
    addrnames = {}
    header = None
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        if line.startswith('#'):
            if header is None and 'sha256' in line:
                header = line
            continue
        p = line.split(' ', 1)
        if len(p) < 2:
            continue
        try:
            addr = int(p[0], 16)
        except ValueError:
            continue
        rest = p[1]
        tab = rest.find('\t')
        name = (rest if tab < 0 else rest[:tab]).strip()
        if name:
            names.setdefault(name, addr)
            addrnames.setdefault(addr, []).append(name)
        if tab >= 0:
            alias = rest[tab + 1:].strip()
            if alias and alias != name:
                names.setdefault(alias, addr)
    return names, addrnames, header


def pe_sections(exe: bytes):
    pe = struct.unpack_from('<I', exe, 0x3C)[0]
    machine, nsec, _, _, _, optsz, _ = struct.unpack_from('<HHIIIHH', exe, pe + 4)
    opt = pe + 24
    image_base = struct.unpack_from('<Q', exe, opt + 24)[0]
    sects = []
    for i in range(nsec):
        off = opt + optsz + i * 40
        name = exe[off:off + 8].rstrip(b'\0').decode('latin1')
        vs, va, rs, ro = struct.unpack_from('<IIII', exe, off + 8)
        sects.append({'name': name, 'va': va, 'vsize': vs, 'raw': ro, 'rsize': rs,
                      'exec': bool(struct.unpack_from('<I', exe, off + 36)[0] & 0x20000000)})
    return machine, image_base, sects


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--game-dir', default=str(DEFAULT_GAME))
    ap.add_argument('--source-dir', default=str(ROOT / 'src'))
    ap.add_argument('--json')
    args = ap.parse_args()
    gd = Path(args.game_dir)
    exe_path = gd / 'gta_sa.exe'
    exe = exe_path.read_bytes()
    sha = hashlib.sha256(exe).hexdigest()
    machine, base, sects = pe_sections(exe)
    errors, warnings = [], []

    sym_file = gd / 'gta_sa.symbols.txt'
    names, addrnames, header = read_symbols(sym_file)
    if not header or sha not in header:
        errors.append(f'symbols header sha256 does not match exe ({sha})')
    if machine != 0x8664:
        errors.append(f'exe machine is 0x{machine:X}, not x86-64')
    if header:
        hm = re.search(r'base\s+0x([0-9A-Fa-f]+)', header)
        if not hm or int(hm.group(1), 16) != base:
            errors.append(f'symbols header base does not match PE image base {hex(base)}')
        if 'x86-64' not in header:
            errors.append('symbols header kind is not x86-64')
    layout_path = gd / 'coop' / 'layouts' / f'{sha}.txt'
    if not layout_path.exists() and (gd / 'gta_sa.layouts.txt').exists():
        layout_path = gd / 'gta_sa.layouts.txt'
    layout_classes = {}
    layout_bases = {}
    layout_fields = {}
    if not layout_path.exists():
        errors.append(f'layout file missing for {sha}: {layout_path}')
    else:
        lines = layout_path.read_text(encoding='utf-8', errors='ignore').splitlines()
        lh = lines[0] if lines else ''
        if sha not in lh:
            errors.append('layout header sha256 does not match exe')
        for line in lines:
            parts = line.split('\t')
            if parts[0] == 'class' and len(parts) >= 3:
                try:
                    layout_classes[parts[1]] = int(parts[2])
                except ValueError:
                    errors.append(f'bad layout class line: {line}')
            elif parts[0] == 'base' and len(parts) >= 3:
                layout_bases.setdefault(parts[1], []).append(parts[2])
            elif parts[0] == 'field' and len(parts) >= 4:
                try:
                    layout_fields[(parts[1], parts[2])] = int(parts[3])
                except ValueError:
                    errors.append(f'bad layout field line: {line}')
        if not layout_classes:
            errors.append('layout file has no classes')

    # every field/size macro in the source must resolve in the layout file
    src_dir = Path(args.source_dir)
    src_text = ''
    for f in src_dir.rglob('*.cpp'):
        src_text += f.read_text(encoding='utf-8', errors='ignore') + '\n'
    macro_fields = re.findall(r'GAME_FIELD_OFFSET\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"', src_text)
    macro_fields += re.findall(r'RequiredFieldOffset\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"', src_text)
    macro_sizes = re.findall(r'GAME_CLASS_SIZE\s*\(\s*"([^"]+)"', src_text)
    macro_sizes += re.findall(r'RequiredSize\s*\(\s*"([^"]+)"', src_text)
    layout_errors = []
    def has_field(cls, mem, seen=None):
        seen = seen or set()
        if cls in seen:
            return False
        seen.add(cls)
        if (cls, mem) in layout_fields:
            return True
        return any(has_field(b, mem, seen) for b in layout_bases.get(cls, []))
    for cls, mem in macro_fields:
        if not has_field(cls, mem):
            layout_errors.append(f'layout missing field {cls}::{mem}')
    for cls in macro_sizes:
        if cls not in layout_classes:
            layout_errors.append(f'layout missing class {cls}')
    if layout_errors:
        errors.append(f'{len(layout_errors)} source layout references missing from layout file (e.g. {layout_errors[0]})')
    extra_file = gd / 'coop' / 'symbols' / f'{sha}.txt'
    if not extra_file.exists():
        extra_file = next((gd / 'coop' / 'symbols').glob('*.txt'), None)
    extra_count = 0
    if extra_file:
        less_names, less_addrs, _ = read_symbols(extra_file)
        extra_count = len(less_names)
        for k, v in less_names.items():
            names.setdefault(k, v)
        for a, ns in less_addrs.items():
            addrnames.setdefault(a, []).extend(ns)

    # every catalog symbol must exist and lie in a PE section
    cat_path = ROOT / 'src/client/shared/game/CatalogData.inc'
    cat = {}
    for m in re.finditer(r'\{0x([0-9A-Fa-f]+)u,\s*"((?:[^"\\]|\\.)*)"\}', cat_path.read_text(encoding='utf-8')):
        cat[int(m.group(1), 16)] = m.group(2).replace('\\"', '"')
    missing = [s for s in cat.values() if s not in names]
    if missing:
        errors.append(f'{len(missing)} catalog symbols missing from symbol map (e.g. {missing[0]})')
    bad_sections = []
    text_checked = 0
    exec_symbols = []
    for s in set(cat.values()):
        a = names.get(s)
        if a is None:
            continue
        rva = a - base
        if not any(sec['va'] <= rva < sec['va'] + max(sec['vsize'], sec['rsize']) for sec in sects):
            bad_sections.append((s, a))
        else:
            for sec in sects:
                if sec['va'] <= rva < sec['va'] + max(sec['vsize'], sec['rsize']):
                    if sec['exec'] and rva - sec['va'] < sec['rsize']:
                        fo = sec['raw'] + (rva - sec['va'])
                        if fo + 8 <= len(exe) and exe[fo:fo + 8] == b'\0' * 8:
                            warnings.append(f'executable symbol starts with 8 zero bytes: {s} ({hex(a)})')
                        text_checked += 1
                        exec_symbols.append((s, a, rva, fo))
                    break
    if bad_sections:
        errors.append(f'{len(bad_sections)} catalog symbols outside PE sections (e.g. {bad_sections[0]})')

    # function prologues: decoded first instruction for every executable catalog symbol
    objdump = ROOT / 'toolchain' / 'llvm-mingw' / 'bin' / 'llvm-objdump.exe'
    if not objdump.exists():
        objdump = Path('llvm-objdump')
    prologue_checked = 0
    prologue_failures = 0
    have_objdump = bool(subprocess.run([str(objdump), '--version'], capture_output=True).returncode == 0) if objdump.exists() else False
    if not have_objdump:
        warnings.append('llvm-objdump not found; prologue checks limited to non-padding bytes')
    for sym, addr, rva, fo in sorted(exec_symbols, key=lambda x: x[1]):
        raw = exe[fo:fo + 16]
        if not raw or raw[0] in (0x00, 0xCC):
            prologue_failures += 1
            errors.append(f'bad prologue bytes for {sym} at {hex(addr)}: {raw.hex()}')
            continue
        if have_objdump:
            r = subprocess.run([str(objdump), '-d', '--no-show-raw-insn',
                                f'--start-address=0x{addr:X}', f'--stop-address=0x{addr + 16:X}', str(exe_path)],
                               capture_output=True, text=True)
            ins = [ln for ln in r.stdout.splitlines() if re.match(r'^\s*[0-9a-f]+:\s', ln)]
            if r.returncode != 0 or not ins or '(bad)' in ins[0]:
                prologue_failures += 1
                errors.append(f'prologue does not decode for {sym} at {hex(addr)}: {ins[0] if ins else r.stderr.strip()[:80]}')
        prologue_checked += 1

    # named call-site redirects: caller -> callee at occurrence N must exist in executable bytes
    addrs = sorted(addrnames)
    src = Path(args.source_dir)
    pair_re = re.compile(r'RedirectCallIn(?:Shift)?(?:\s*<[^>]*>)?\s*\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*(\d+)', re.S)

    def read(va, n):
        rva = va - base
        for sec in sects:
            if sec['va'] <= rva and rva + n <= sec['va'] + sec['rsize']:
                off = sec['raw'] + (rva - sec['va'])
                return exe[off:off + n]
        return None

    import bisect
    def extent(name):
        b = names[name]
        i = bisect.bisect_right(addrs, b)
        return b, addrs[i] if i < len(addrs) else b

    def call_sites(caller, callee):
        b, e = extent(caller)
        c = names[callee]
        code = read(b, e - b) or b''
        hits = []
        for i in range(len(code) - 4):
            if code[i] == 0xE8:
                rel = struct.unpack_from('<i', code, i + 1)[0]
                if b + i + 5 + rel == c:
                    hits.append(b + i)
        return hits

    pairs = []
    for f in src.rglob('*.cpp'):
        raw = f.read_text(encoding='utf-8', errors='ignore')
        for m in pair_re.finditer(raw):
            pairs.append((m.group(1), m.group(2), int(m.group(3)), str(f.relative_to(src))))
    failures = 0
    for caller, callee, occ, where in pairs:
        if caller not in names or callee not in names:
            errors.append(f'{where}: named call-site symbol missing: {caller} -> {callee}')
            failures += 1
            continue
        hits = call_sites(caller, callee)
        if len(hits) <= occ:
            errors.append(f'{where}: no call site {occ} for {caller} -> {callee} ({len(hits)} found)')
            failures += 1

    report = {'exe': str(exe_path), 'sha256': sha, 'machine': hex(machine), 'base': hex(base), 'sections': len(sects),
              'symbols': len(names), 'extra_symbols': extra_count, 'catalog': len(cat), 'catalog_in_text': text_checked,
              'layout_present': layout_path.exists(), 'layout_classes': len(layout_classes), 'layout_fields': len(layout_fields),
              'layout_source_refs': len(macro_fields) + len(macro_sizes), 'layout_errors': len(layout_errors),
              'prologues_checked': prologue_checked, 'prologue_failures': prologue_failures,
              'named_call_pairs': len(pairs), 'call_pair_failures': failures, 'warnings': warnings, 'errors': errors}
    print(f"offline: exe sha {sha[:16]}... machine 0x{machine:X}, {len(sects)} sections, {len(names)} symbols (+{extra_count} extra)")
    print(f"offline: catalog {len(cat)} symbols in PE sections ({text_checked} in executable), {len(pairs)} named call pairs, failures {failures}")
    print(f"offline: layouts {len(layout_classes)} classes / {len(layout_fields)} fields, source refs {len(macro_fields) + len(macro_sizes)}, missing {len(layout_errors)}; prologues {prologue_checked} decoded, failures {prologue_failures}")
    print(f"offline: errors {len(errors)}, warnings {len(warnings)}")
    for e in errors[:30]:
        print('ERROR', e)
    if args.json:
        Path(args.json).write_text(json.dumps(report, indent=2), encoding='utf-8')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
