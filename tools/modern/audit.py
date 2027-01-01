#!/usr/bin/env python3
"""Static audit of the SA:COOP x86-64 binding layer against a sa_modern build.

Run before launching the game. It checks that:
  * CatalogData.inc has no duplicate legacy keys and every symbol resolves in the shipped symbols
    (plus the optional supplemental symbols file);
  * catalog_manual.tsv entries agree with CatalogData.inc;
  * every GAME_FIELD_OFFSET / GAME_CLASS_SIZE / binding field lookup in code active for _WIN64
    exists in the layout file;
  * every symbol name passed to a named call-site/hook helper exists in the build;
  * reports residual raw field offsets, raw legacy addresses and unconverted legacy memory operations.

Exit code 0 means no structural errors; warnings list remaining manual/raw items.
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def strip_comments(text: str) -> str:
    """Remove // and /* */ comments while preserving strings and line numbers."""
    out = []
    i, n = 0, len(text)
    state = None  # None, 'line', 'block', '"', "'"
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ''
        if state is None:
            if c == '/' and nxt == '/':
                state = 'line'; out.append(' ')
                i += 2; continue
            if c == '/' and nxt == '*':
                state = 'block'; out.append(' ')
                i += 2; continue
            if c in ('"', "'"):
                state = c
            out.append(c); i += 1; continue
        if state == 'line':
            if c == '\n':
                state = None; out.append('\n')
            else:
                out.append(' ')
            i += 1; continue
        if state == 'block':
            if c == '*' and nxt == '/':
                state = None; out.append('  '); i += 2
            else:
                out.append('\n' if c == '\n' else ' '); i += 1
            continue
        # string/char literal
        out.append(c)
        if c == '\\' and i + 1 < n:
            out.append(text[i + 1]); i += 2; continue
        if c == state:
            state = None
        i += 1
    return ''.join(out)


def x64_active_lines(path: Path, text: str):
    """Yield (lineno, line, active_on_win64). Tracks only conditions that mention _WIN64; unknown conditions
    keep the enclosing state so false positives are avoided from other #if blocks."""
    stack = []  # list of (active_parent, branch_active, known)
    active = True
    for no, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        m = re.match(r'#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)', s)
        if m:
            kw, rest = m.group(1), m.group(2).strip()
            if kw in ('if', 'ifdef', 'ifndef'):
                if kw == 'ifdef' and rest.split()[0:1] == ['_WIN64']:
                    known, cond = True, active
                elif kw == 'ifndef' and rest.split()[0:1] == ['_WIN64']:
                    known, cond = True, (not active) if False else False
                elif kw == 'if' and re.match(r'^defined\s*\(\s*_WIN64\s*\)\s*$', rest):
                    known, cond = True, active
                elif kw == 'if' and re.match(r'^!defined\s*\(\s*_WIN64\s*\)\s*$', rest):
                    known, cond = True, False
                elif kw == 'if' and rest == '_WIN64':
                    known, cond = True, active
                elif kw == 'if' and rest == '!_WIN64':
                    known, cond = True, False
                else:
                    known, cond = False, active
                if kw == 'ifdef' and rest.split()[0:1] == ['_WIN64']:
                    new_active = active
                elif kw == 'ifndef' and rest.split()[0:1] == ['_WIN64']:
                    new_active = False
                elif known:
                    new_active = cond
                else:
                    new_active = active
                stack.append([active, known, kw, new_active])
                active = new_active
                yield no, line, active
                continue
            if kw == 'else' and stack:
                parent, known, _, prev_active = stack[-1]
                if known:
                    active = not prev_active
                else:
                    active = parent
                stack[-1][3] = active
                yield no, line, active
                continue
            if kw == 'elif' and stack:
                parent, known, _, prev_active = stack[-1]
                active = parent if not known else False
                yield no, line, active
                continue
            if kw == 'endif' and stack:
                parent, known, _, _ = stack.pop()
                active = parent
                yield no, line, active
                continue
        yield no, line, active


def parse_symbols(path: Path):
    header, names, addresses = '', {}, defaultdict(int)
    for line in path.read_text(encoding='utf-8', errors='ignore').splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith('#'):
            if not header:
                header = line
            continue
        parts = line.split()
        if len(parts) < 2 or not re.fullmatch(r'[0-9A-Fa-f]{8,16}', parts[0]):
            continue
        addr = int(parts[0], 16)
        name = parts[1]
        names[name] = addr
        addresses[addr] += 1
    return header, names, addresses


def parse_layouts(path: Path):
    header, classes, fields, bases = '', {}, set(), []
    for line in path.read_text(encoding='utf-8', errors='ignore').splitlines():
        if line.startswith('#'):
            if not header:
                header = line
            continue
        parts = line.split('\t')
        if not parts:
            continue
        if parts[0] == 'class' and len(parts) >= 3:
            classes[parts[1]] = int(parts[2])
        elif parts[0] == 'field' and len(parts) >= 4:
            fields.add((parts[1], parts[2]))
        elif parts[0] == 'base' and len(parts) >= 4:
            bases.append((parts[1], parts[2], int(parts[3])))
    return header, classes, fields, bases


def layout_has_field(cls, mem, fields, by_derived):
    """Resolve inherited fields the way Layouts::Find does (base offsets are already in PDB field offsets)."""
    seen = set()
    todo = [cls]
    while todo:
        cur = todo.pop()
        if cur in seen:
            continue
        seen.add(cur)
        if (cur, mem) in fields:
            return True
        for d, b, off in by_derived.get(cur, []):
            todo.append(b)
    return False


def parse_catalog(path: Path):
    ent = []
    pat = re.compile(r'\{\s*0x([0-9A-Fa-f]+)u\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}')
    for no, line in enumerate(path.read_text(encoding='utf-8', errors='ignore').splitlines(), 1):
        m = pat.search(line)
        if m:
            ent.append((int(m.group(1), 16), m.group(2), no))
    return ent


def parse_manual(path: Path):
    out = {}
    for no, line in enumerate(path.read_text(encoding='utf-8', errors='ignore').splitlines(), 1):
        s = line.strip()
        if not s or s.startswith('#'):
            continue
        parts = line.split('\t')
        if len(parts) < 2:
            continue
        m = re.fullmatch(r'0x([0-9A-Fa-f]+)', parts[0].strip())
        if m:
            out[int(m.group(1), 16)] = (parts[1].strip(), no)
    return out


def iter_source_files(src: Path):
    for ext in ('*.cpp', '*.h', '*.hpp', '*.cc'):
        yield from sorted(src.rglob(ext))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--symbols', default=None)
    ap.add_argument('--extra-symbols', default=None)
    ap.add_argument('--layouts', default=None)
    ap.add_argument('--game-dir', default=None)
    ap.add_argument('--catalog', default=str(ROOT / 'src/client/shared/game/CatalogData.inc'))
    ap.add_argument('--manual', default=str(ROOT / 'tools/modern/catalog_manual.tsv'))
    ap.add_argument('--source-dir', default=str(ROOT / 'src/client'))
    ap.add_argument('--json', dest='json_out', default=None)
    args = ap.parse_args()

    repo = ROOT
    game_dir = Path(args.game_dir) if args.game_dir else (repo.parent.parent / 'test_game_x64_v050')
    symbols_path = Path(args.symbols) if args.symbols else game_dir / 'gta_sa.symbols.txt'
    layouts_path = Path(args.layouts) if args.layouts else (repo.parent.parent / 'docs/reports/gta_sa.layouts.x64-v0.5.0.txt')
    if not layouts_path.exists():
        cand = list((repo.parent.parent / 'docs/reports').glob('gta_sa.layouts*.txt'))
        if cand:
            layouts_path = cand[0]
    sym_header, symbols, addresses = parse_symbols(symbols_path)
    sha = ''
    m = re.search(r'sha256\s+([0-9a-fA-F]{64})', sym_header)
    if m:
        sha = m.group(1).lower()
    extra_path = Path(args.extra_symbols) if args.extra_symbols else (game_dir / f'coop/symbols/{sha}.txt')
    extra_count = 0
    extra_header = ''
    if extra_path.exists():
        extra_header, extra_names, _ = parse_symbols(extra_path)
        extra_count = len(extra_names)
        symbols.update(extra_names)
    layout_header, classes, fields, bases = parse_layouts(layouts_path)
    by_derived = defaultdict(list)
    for d, b, off in bases:
        by_derived[d].append((d, b, off))
    catalog = parse_catalog(Path(args.catalog))
    manual = parse_manual(Path(args.manual))

    report = {
        'symbols_file': str(symbols_path), 'layouts_file': str(layouts_path),
        'extra_symbols_file': str(extra_path) if extra_path.exists() else None,
        'sha256': sha, 'symbols': len(symbols), 'extra_symbols': extra_count,
        'classes': len(classes), 'fields': len(fields), 'bases': len(bases),
        'catalog_entries': len(catalog),
    }
    errors, warnings = [], []

    # --- catalog ---
    by_key = {}
    for key, sym, no in catalog:
        if key in by_key:
            errors.append(f'catalog duplicate key 0x{key:08X}: {by_key[key][0]} (line {by_key[key][1]}) and {sym} (line {no})')
        else:
            by_key[key] = (sym, no)
        if sym not in symbols:
            errors.append(f'catalog line {no}: symbol not in symbols file: {sym}')

    report['catalog_missing_symbols'] = sum(1 for k, s, n in catalog if s not in symbols)
    report['catalog_automatic_count'] = sum(1 for line in Path(args.catalog).read_text(encoding='utf-8', errors='ignore').splitlines() if '// auto' in line)
    report['catalog_manual_count'] = sum(1 for line in Path(args.catalog).read_text(encoding='utf-8', errors='ignore').splitlines() if '// catalog_manual.tsv' in line)

    # manual entries must match CatalogData.inc
    cat_by_key = {k: (s, n) for k, s, n in catalog}
    for key, (sym, no) in manual.items():
        if key not in cat_by_key:
            errors.append(f'manual entry line {no}: 0x{key:08X} missing from CatalogData.inc')
        elif cat_by_key[key][0] != sym:
            errors.append(f'manual entry line {no}: 0x{key:08X} symbol {sym} differs from CatalogData.inc {cat_by_key[key][0]}')
        if sym not in symbols:
            errors.append(f'manual entry line {no}: symbol not in symbols file: {sym}')
    for key, (sym, no) in cat_by_key.items():
        if '// catalog_manual.tsv' in Path(args.catalog).read_text(encoding='utf-8', errors='ignore').splitlines()[no - 1]:
            if key not in manual:
                warnings.append(f'catalog line {no}: manual comment but no catalog_manual.tsv line for 0x{key:08X}')

    # --- source audit ---
    src = Path(args.source_dir)
    field_errors, class_errors, macro_refs = [], [], 0
    symbol_names = set(symbols)
    named_refs = []
    call_keys = defaultdict(list)
    raw_fields, raw_plus = [], []
    raw_patches = []
    raw_ptrs = []
    legacy_markers = Counter()
    files = list(iter_source_files(src))
    macro_field_re = re.compile(r'GAME_FIELD_OFFSET\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"')
    macro_class_re = re.compile(r'GAME_CLASS_SIZE\s*\(\s*"([^"]+)"')
    req_field_re = re.compile(r'RequiredFieldOffset\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"')
    req_size_re = re.compile(r'RequiredSize\s*\(\s*"([^"]+)"')
    str_lit = r'"((?:[^"\\]|\\.)*)"'
    named_hook_re = re.compile(r'(?:RedirectCallInShift|RedirectCallIn|FindCallSite)\s*(?:<[^>]*>)?\s*\(\s*' + str_lit + r'\s*,\s*' + str_lit)
    sym_lookup_re = re.compile(r'(?:binding::Symbol|Symbol)\s*\(\s*' + str_lit + r'\s*\)')
    direct_binding_re = re.compile(r'(?:binding::(?:Required)?(?:FieldOffset|SizeOf|RequiredSize))\s*\(\s*' + str_lit + r'(?:\s*,\s*' + str_lit + r')?')
    numeric_call_re = re.compile(r'\b(?:Call|CallMethod|CallStd|ResolveKey|Ref|Field)\b[^\n]*?\b0x([0-9A-Fa-f]{4,8})\b')
    field_call_re = re.compile(r'\bField\s*<[^;()]+>\s*\([^,]+,\s*0x([0-9A-Fa-f]+)')
    plus_hex_re = re.compile(r'\+\s*0x([0-9A-Fa-f]+)')
    patch_re = re.compile(r'\bmem::(?:Write|Nop|Jump|Ret|Check|SwapVTable|RedirectCall|RedirectCallFn)\s*\(')
    raw_ptr_re = re.compile(r'(?:\(\s*(?:const\s+)?[A-Za-z_]\w*(?:::\w+)*\s*\*+\s*\)\s*0x[0-9A-Fa-f]{4,8}|reinterpret_cast\s*<[^>]*\*[^>]*>\s*\(\s*0x[0-9A-Fa-f]{4,8})')
    legacy_field_fallbacks = defaultdict(set)
    legacy_size_fallbacks = defaultdict(set)
    for f in files:
        raw = f.read_text(encoding='utf-8', errors='ignore')
        for m in re.finditer(r'GAME_FIELD_OFFSET\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(0x[0-9A-Fa-f]+)', raw):
            legacy_field_fallbacks[(m.group(1), m.group(2))].add(int(m.group(3), 16))
        for m in re.finditer(r'GAME_CLASS_SIZE\s*\(\s*"([^"]+)"\s*,\s*(0x[0-9A-Fa-f]+)', raw):
            legacy_size_fallbacks[m.group(1)].add(int(m.group(2), 16))
        clean = strip_comments(raw)
        rel = f.relative_to(repo) if f.is_relative_to(repo) else f
        for no, line, active in x64_active_lines(f, clean):
            if not active:
                continue
            for cls, mem in macro_field_re.findall(line) + req_field_re.findall(line):
                macro_refs += 1
                if cls not in classes:
                    field_errors.append(f'{rel}:{no}: class {cls} missing from layouts (field {mem})')
                elif not layout_has_field(cls, mem, fields, by_derived):
                    field_errors.append(f'{rel}:{no}: field {cls}::{mem} missing from layouts')
            for cls in macro_class_re.findall(line) + req_size_re.findall(line):
                macro_refs += 1
                if cls not in classes:
                    class_errors.append(f'{rel}:{no}: class {cls} missing from layouts')
            for caller, callee in named_hook_re.findall(line):
                named_refs.append((str(rel), no, caller, callee))
                for nm in (caller, callee):
                    if nm not in symbol_names:
                        errors.append(f'{rel}:{no}: named call-site symbol not in symbols file: {nm}')
            for nm in sym_lookup_re.findall(line):
                named_refs.append((str(rel), no, 'binding::Symbol', nm))
                if nm not in symbol_names:
                    errors.append(f'{rel}:{no}: binding::Symbol name not in symbols file: {nm}')
            for m in direct_binding_re.finditer(line):
                cls = m.group(1)
                mem = m.group(2) if m.lastindex and m.lastindex >= 2 else None
                macro_refs += 1
                if mem is None:
                    if cls not in classes:
                        class_errors.append(f'{rel}:{no}: class {cls} missing from layouts')
                elif cls not in classes or not layout_has_field(cls, mem, fields, by_derived):
                    field_errors.append(f'{rel}:{no}: field {cls}::{mem} missing from layouts')
            for m in field_call_re.finditer(line):
                raw_fields.append(f'{rel}:{no}: Field<...>(..., 0x{m.group(1)})')
            for m in raw_ptr_re.finditer(line):
                raw_ptrs.append(f'{rel}:{no}: {m.group(0)}')
            for m in plus_hex_re.finditer(line):
                # ignore addresses/offsets that are part of macro args or obvious address expressions? report all code uses.
                raw_plus.append(f'{rel}:{no}: +0x{m.group(1)}')
            if not str(rel).replace('\\', '/').endswith('shared/lib/memory/Memory.cpp'):
                for m in patch_re.finditer(line):
                    raw_patches.append(f'{rel}:{no}: {line.strip()[:160]}')
            if 'mem::RedirectCallFn' in line or re.search(r'\bmem::RedirectCall\s*\(', line):
                legacy_markers['legacy_redirect'] += 1
            if re.search(r'\bmem::(?:Write|Nop|Jump|Ret|Check)\s*\(', line):
                legacy_markers['legacy_patch'] += 1
            # Every 1.0 US-range hex literal in active code must have a catalog binding: a missing key becomes 0 at
            # runtime through ResolveKey/Call/CallMethod/Ref. (The inventory range is 0x400000..0xCD0000.)
            for m in re.finditer(r'\b0x([0-9A-Fa-f]{4,8})\b', line):
                key = int(m.group(1), 16)
                if 0x400000 <= key <= 0xCD0000 and key not in by_key:
                    call_keys['unresolved'].append((key, f'{rel}:{no}'))

    errors.extend(field_errors)
    errors.extend(class_errors)
    for (cls, member), values in sorted(legacy_field_fallbacks.items()):
        if len(values) > 1:
            errors.append(f'inconsistent legacy fallback offset for {cls}::{member}: ' +
                          ', '.join(f'0x{v:X}' for v in sorted(values)))
    for cls, values in sorted(legacy_size_fallbacks.items()):
        if len(values) > 1:
            errors.append(f'inconsistent legacy fallback size for {cls}: ' +
                          ', '.join(f'0x{v:X}' for v in sorted(values)))
    # dedupe errors while keeping order
    errors = list(dict.fromkeys(errors))
    warnings.extend(sorted(set(raw_fields)))
    warnings.extend(sorted(set(raw_plus)))
    warnings.extend(sorted(set(raw_ptrs)))
    report.update({
        'macro_refs': macro_refs, 'named_refs': len(named_refs),
        'layout_field_errors': len(field_errors), 'layout_class_errors': len(class_errors),
        'unresolved_numeric_keys': len(call_keys['unresolved']),
        'raw_field_count': len(raw_fields), 'raw_plus_count': len(raw_plus),
        'raw_patch_sites': len(raw_patches), 'raw_pointer_casts': len(raw_ptrs), 'legacy_markers': dict(legacy_markers),
        'errors': len(errors), 'warnings': len(warnings),
    })
    if args.json_out:
        Path(args.json_out).parent.mkdir(parents=True, exist_ok=True)
        Path(args.json_out).write_text(json.dumps({
            **report, 'error_list': errors, 'warning_list': warnings,
            'raw_patches': raw_patches,
            'unresolved_numeric_keys': sorted(set((f'0x{k:08X}', loc.split(':')[0]) for k, loc in call_keys['unresolved'])),
        }, indent=2), encoding='utf-8')
    print(f"audit: catalog {len(catalog)} entries, symbols {len(symbols)} (+{extra_count} extra), "
          f"layouts {len(classes)} classes / {len(fields)} fields, macros {macro_refs}, named refs {named_refs.__len__()}")
    print(f"audit: errors {len(errors)}, raw Field {len(raw_fields)}, raw +0x {len(raw_plus)}, "
          f"raw patch sites {len(raw_patches)}, raw pointer casts {len(raw_ptrs)}, unresolved numeric keys {len(call_keys['unresolved'])}")
    for e in errors[:80]:
        print('ERROR', e)
    if len(errors) > 80:
        print(f'ERROR ... and {len(errors) - 80} more')
    if args.json_out:
        print(f"audit: JSON written to {args.json_out}")
    return 0 if not errors else 1


if __name__ == '__main__':
    sys.exit(main())
