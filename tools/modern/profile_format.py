#!/usr/bin/env python3
"""C_PROFILE_SAVE/S_PROFILE blob decomposition and mutation generator.

The partner profile is transferred through the server's per-game profile save and applied by
Progress::ApplyProfile over the local player. Mirrors CaptureProfile()/ApplyProfile() in
src/client/features/progress/Progress.cpp.

Usage:
  python tools/modern/profile_format.py --base <profile.bin>
  python tools/modern/profile_format.py --base <profile.bin> --mutate-dir <dir>
"""
from __future__ import annotations
import argparse, json, math, struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAGIC = 0x46504353  # SCPF
VERSION = 6
STATS = 0x4C8
CLOTHES = 0x78
SLOTS = 13
SHOP_MAX = 560

def read_var(data, at):
    v = 0; shift = 0; start = at
    while at < len(data) and shift <= 28:
        b = data[at]; at += 1
        v |= (b & 0x7F) << shift
        if not (b & 0x80): return v, at
        shift += 7
    raise ValueError(f'bad varint at {start}')

def write_var(v):
    out = bytearray()
    while v >= 0x80:
        out.append((v & 0x7F) | 0x80); v >>= 7
    out.append(v)
    return bytes(out)

class Profile:
    def __init__(self, data: bytes):
        self.data = data
        self.fields = []
        self.muts = []
        self.at = 0

    def take(self, n):
        if self.at + n > len(self.data): raise ValueError(f'profile ends at {self.at}, need {n}')
        p = self.at; self.at += n; return p

    def get(self, fmt):
        n = struct.calcsize(fmt); p = self.take(n)
        return struct.unpack_from(fmt, self.data, p)[0]

    def fld(self, name, rel, fmt, value, values=None, expect='observe', desc=''):
        off = (self.at - struct.calcsize(fmt)) if rel is None else rel
        # rel is relative to self.at at call time; store absolute
        self.fields.append({'name': name, 'offset': off, 'format': fmt,
                            'value': value.hex() if isinstance(value, bytes) else value,
                            'description': desc})
        if values:
            for suffix, v in values:
                raw = v if isinstance(v, bytes) else struct.pack(fmt, v)
                self.muts.append({'field': name, 'offset': off, 'width': len(raw), 'suffix': suffix,
                                  'value': v if not isinstance(v, bytes) else v.hex(),
                                  'raw': raw, 'expect': expect, 'description': desc})

    def parse(self):
        st = self.at
        magic = self.get('<I'); self.fld('magic', None, '<I', magic, [('wrong', 0x12345678)], 'reject', 'SCPF')
        ver = self.get('<H'); self.fld('version', None, '<H', ver, [('past', VERSION + 1), ('zero', 0)], 'reject', 'profile version 1..6')
        money = self.get('<i'); self.fld('money', None, '<i', money, [('negative', -1), ('intmax', 0x7FFFFFFF)], 'observe', 'CPlayerInfo money')
        # stats Bytes: VarU32 length + raw
        slen_at = self.at; slen = self.get_var()
        self.fields.append({'name': 'stats_length', 'offset': slen_at, 'format': 'varu32', 'value': slen, 'description': 'kStatsSize 0x4c8'})
        stat_start = self.at; self.take(slen)
        if slen == STATS:
            # float stats begin at offset 0x380 (82 floats), ints 0..0x37c
            self.muts.append({'field': 'stats_length', 'offset': slen_at, 'width': len(write_var(STATS + 4)), 'suffix': 'wrong_length', 'value': STATS + 4, 'raw': write_var(STATS + 4), 'expect': 'reject', 'description': 'stats block length must be 0x4c8'})
            f0 = stat_start + 0x380
            self.fields.append({'name': 'statFloat[0]', 'offset': f0, 'format': '<f', 'value': struct.unpack_from('<f', self.data, f0)[0], 'description': 'CStats float stat (legacy offset 0x380)'})
            self.muts.append({'field': 'statFloat[0]', 'offset': f0, 'width': 4, 'suffix': 'nan', 'value': 'nan', 'raw': struct.pack('<f', float('nan')), 'expect': 'reject', 'description': 'non-finite stat float'})
            self.muts.append({'field': 'statFloat[0]', 'offset': f0, 'width': 4, 'suffix': 'inf', 'value': 'inf', 'raw': struct.pack('<f', float('inf')), 'expect': 'reject', 'description': 'non-finite stat float'})
            self.fields.append({'name': 'statInt[0]', 'offset': stat_start, 'format': '<i', 'value': struct.unpack_from('<i', self.data, stat_start)[0], 'description': 'CStats int stat'})
        # clothes Bytes
        clen_at = self.at; clen = self.get_var()
        self.fields.append({'name': 'clothes_length', 'offset': clen_at, 'format': 'varu32', 'value': clen, 'description': 'CPedClothesDesc 0x78'})
        cloth_start = self.at; self.take(clen)
        if clen == CLOTHES:
            self.muts.append({'field': 'clothes_length', 'offset': clen_at, 'width': len(write_var(CLOTHES + 4)), 'suffix': 'wrong_length', 'value': CLOTHES + 4, 'raw': write_var(CLOTHES + 4), 'expect': 'reject', 'description': 'clothes block length'})
            for name, rel, fmt, vals, exp, desc in [
                ('clothes_model[0]', 0, '<I', [('unknown', 0xDEADBEEF)], 'reject', 'body model key must be in player.img'),
                ('clothes_texture[0]', 0x28, '<I', [('unknown', 0xDEADBEEF)], 'reject', 'body texture key must be in player.img'),
                ('clothes_model[5]', 20, '<I', [('unknown', 0xDEADBEEF)], 'observe', 'accessory model key (stripped if unknown)'),
                ('clothes_texture[13]', 0x28 + 4 * 13, '<I', [('unknown', 0xDEADBEEF)], 'observe', 'accessory/tattoo texture key (stripped if unknown)'),
                ('clothes_fat', 0x70, '<f', [('nan', float('nan')), ('inf', float('inf'))], 'reject', 'fat stat float must be finite'),
                ('clothes_muscle', 0x74, '<f', [('nan', float('nan'))], 'reject', 'muscle stat float must be finite')]:
                off = cloth_start + rel
                val = struct.unpack_from(fmt, self.data, off)[0]
                self.fields.append({'name': name, 'offset': off, 'format': fmt, 'value': val, 'description': desc})
                for suffix, v in vals:
                    raw = struct.pack(fmt, v)
                    self.muts.append({'field': name, 'offset': off, 'width': len(raw), 'suffix': suffix, 'value': v, 'raw': raw, 'expect': exp, 'description': desc})
        n = self.get('<B'); n_off = self.at - 1
        self.fld('weapon_count', None, '<B', n, [('past_max', 14), ('max', 255)], 'reject', '<= NUM_WEAPON_SLOTS 13')
        n2 = min(n, SLOTS)
        for i in range(n2):
            rel = self.at
            typ = self.get('<B'); ammo = self.get('<i')
            if i < 2 or typ:
                self.fld(f'weapon[{i}].type', rel, '<B', typ, [('invalid', 0x7F)], 'observe', 'eWeaponType byte; unknown types skipped by GiveWeapons')
                self.fld(f'weapon[{i}].ammo', rel + 1, '<i', ammo, [('negative', -1), ('explode', 0x7FFFFFFF)], 'observe', 'ammo count (clamped on apply)')
        fight = self.get('<B'); self.fld('fight_style', None, '<B', fight, [('invalid', 200)], 'observe', 'GameFightStyle clamps 4..16')
        self.fld('max_health', None, '<B', self.get('<B'), [('zero', 0), ('max', 255)], 'observe', 'CPlayerInfo max health')
        self.fld('max_armour', None, '<B', self.get('<B'), [('max', 255)], 'observe', 'CPlayerInfo max armour')
        for i in range(5):
            self.fld(f'perk[{i}]', None, '<B', self.get('<B'), [('two', 2)], 'observe', 'perk bool byte')
        self.fld('look_is_own', None, '<B', self.get('<B'), [('two', 2)], 'observe', 'own look flag')
        self.fld('melee_moves', None, '<B', self.get('<B'), [('max', 255)], 'observe', 'CPed::m_nExtraMeleeComboFlags')
        # side progress (version >= 5)
        gcount = self.get('<H'); self.fld('side_globals_count', None, '<H', gcount, [('past_max', 4097), ('max', 65535)], 'reject', '<= 4096')
        # If count invalid, real parser loops guard; generate mutation only; for parsing valid base continue
        if gcount > 4096: raise ValueError('side count too large for base profile parse')
        for i in range(gcount):
            g = self.get('<H'); v = self.get('<i')
            if i < 2 or g == 0:
                self.fld(f'side_global[{i}].offset', self.at - 6, '<H', g, None, desc='script global number')
                self.fld(f'side_global[{i}].value', self.at - 4, '<i', v, [('intmax', 0x7FFFFFFF)], 'observe', 'value written only for listed side globals')
        genc = self.get('<B'); self.fld('side_generators_count', None, '<B', genc, [('max', 255)], 'observe', 'reward generators count')
        for i in range(genc):
            g = self.get('<H'); c = self.get('<H'); owned = self.get('<B')
            if i < 2:
                self.fld(f'side_generator[{i}].global', self.at - 5, '<H', g, [('not_reward', 999)], 'observe', 'reward generator global; unlisted ignored')
                self.fld(f'side_generator[{i}].count', self.at - 3, '<H', c, [('max', 65535)], 'observe', 'clamped to 101 on apply')
                self.fld(f'side_generator[{i}].owned', self.at - 1, '<B', owned, None, desc='owned bit')
        jcount = self.get('<H'); self.fld('side_jumps_count', None, '<H', jcount, [('past_max', 257), ('max', 65535)], 'reject', '<= 256')
        if jcount > 256: raise ValueError('jump count too large for base profile parse')
        for i in range(jcount):
            key = self.get('<I'); bits = self.get('<B')
            if i < 2:
                self.fld(f'side_jump[{i}].key', self.at - 5, '<I', key, None, desc='jump hash key')
                self.fld(f'side_jump[{i}].bits', self.at - 1, '<B', bits, [('max', 255)], 'observe', 'passed/found bits')
        bcount = self.get('<H'); self.fld('bought_count', None, '<H', bcount, [('past_max', SHOP_MAX + 1), ('max', 65535)], 'reject', '<= 560')
        if bcount > SHOP_MAX: raise ValueError('bought count too large for base profile parse')
        for i in range(bcount):
            k = self.get('<I')
            if i < 2:
                self.fld(f'bought[{i}]', self.at - 4, '<I', k, [('unknown', 0xDEADBEEF)], 'observe', 'shop key compared against table')
        self.end = self.at
        return self

    def get_var(self):
        v, self.at = read_var(self.data, self.at)
        return v


def parse(data):
    return Profile(data).parse()


def write_mutations(base: bytes, p: Profile, outdir: Path):
    outdir.mkdir(parents=True, exist_ok=True)
    manifest = []
    # combined mutations: keep length fields consistent if a length test isn't target
    for idx, m in enumerate(p.muts):
        off = m['offset']; raw = m['raw']
        if off + len(raw) > len(base):
            # appending/truncating length mutation: generate a deliberately corrupted blob
            mut = bytearray(base)
            mut[off:off + len(raw)] = raw
        else:
            mut = bytearray(base); mut[off:off + len(raw)] = raw
        # For side_globals_count/jumps/bought count past-max: the body keeps following data then fails validation early.
        slug = f"{idx:04d}_{m['field']}_{m['suffix']}".replace('/', '_').replace('.', '_')
        fn = slug + '.bin'
        (outdir / fn).write_bytes(mut)
        rec = dict(m); rec.pop('raw', None); rec['file'] = fn
        manifest.append(rec)
    return manifest


def write_docs(p: Profile, manifest, base_path):
    doc = {'schema': 1, 'magic': 'SCPF', 'version': p.fields[1]['value'], 'base_size': len(p.data),
           'fields': p.fields, 'mutation_count': len(p.muts),
           'mutations': manifest}
    Path('docs/PROFILE_FORMAT.json').write_text(json.dumps(doc, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    md = ['# Partner profile (C_PROFILE_SAVE / S_PROFILE) decomposition', '',
          'Generated by `tools/modern/profile_format.py` from `CaptureProfile` / `ApplyProfile` in',
          '`src/client/features/progress/Progress.cpp`. The server stores it under `server-data/profiles/<game>/`,',
          'returns it on join (`S_PROFILE`) and the client applies it over the local player.','',
          f"- Base profile: `{Path(base_path).name}` ({len(p.data)} bytes), magic SCPF, version {doc['version']}, fields {len(p.fields)}.",
          '- `Writer::Bytes` length-prefixes the stats (0x4c8) and clothes (0x78) blocks with VarU32; counts are little-endian.',
          '', '| offset | format | field | current | notes |', '|---:|---|---|---:|---|']
    for f in p.fields:
        v = f['value']; v = str(round(v, 4) if isinstance(v, float) else v)
        if len(v) > 26: v = v[:23] + '...'
        md.append(f"| 0x{f['offset']:X} | `{f['format']}` | {f['name']} | {v} | {f['description']} |")
    md += ['', '## Validation boundary', '',
           '- magic must be SCPF; version 1..6 (newer versions are preserved by the server and not applied).',
           '- stats block exactly 0x4c8 bytes; float stats (0x380 onward) must be finite; clothes block exactly 0x78 bytes;',
           '  body model/texture keys must exist in player.img (accessories/tattoos are stripped if unknown);',
           '  fat/muscle floats must be finite.',
           '- weapon slot count <= 13; ammo values are clamped when applied; unknown weapon types are skipped by GiveWeapons.',
           '- side-progress counts bounded (globals <= 4096, jumps <= 256, bought items <= 560); only listed globals and',
           '  reward generators are touched.', '']
    Path('docs/PROFILE_FORMAT.md').write_text('\n'.join(md) + '\n', encoding='utf-8')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', required=True)
    ap.add_argument('--mutate-dir')
    args = ap.parse_args()
    base = Path(args.base).read_bytes()
    p = parse(base)
    manifest = None
    if args.mutate_dir:
        manifest = write_mutations(base, p, Path(args.mutate_dir))
    write_docs(p, manifest or [], args.base)
    print(f'profile format: {len(p.fields)} fields, {len(p.muts)} mutations, parsed {p.end}/{len(base)} bytes; wrote docs/PROFILE_FORMAT.{{json,md}}')
    if manifest is not None:
        print('wrote', len(manifest), 'profile mutations to', args.mutate_dir)

if __name__ == '__main__':
    main()
