#!/usr/bin/env python3
"""Build a UTF-8 Russian american.gxt for sa_modern from a 1.0 Russian GXT and the added key table.

The original GTA San Andreas Russian CD localisation stores its text in a PC GXT (header 4,8) using the
Russian font mapping in models/fonts.txd.  sa_modern releases ship stock English text/*.gxt files; their
installer/overlay replaces the game's Russian GXT and leaves the Russian fonts.txd paired with English text.
sa_modern v0.5.0 adds native vector Cyrillic fonts (SA Gothic Cyrillic, SA Title Cyrillic, JostCyrillic), so
UTF-8 Cyrillic works in every CFont face, but the game still needs Russian text for the added keys.  This tool
keeps the original Russian text, adds/updates the keys from russian_gxt_keys.tsv as UTF-8 Cyrillic, writes the
UTF-8 GXT header, and optionally sets MenuStyle=0 in sa.ini (the PS2 menu style still mixes hard-coded English
key labels with a Russian font).  Keys in the TSV may be names or @HASH for a GXT CRC32 key hash.

Usage:
  python tools/russian_gxt.py --base <original-american.gxt> --out <game/text/american.gxt>
      [--keys tools/russian_gxt_keys.tsv] [--sa-ini <user/GTA San Andreas User Files/sa.ini>]

The original base GXT is read from the caller's own game installation; no game text is stored in this
repository.
"""
import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

HEADER_PC = struct.pack("<HH", 4, 8)
HEADER_UTF8 = struct.pack("<HH", 4, 0x5538)
MAIN = "MAIN"
NAME_LEN = 8


def key_hash(name: str) -> int:
    """CKeyGen::GetUppercaseKey: CRC-32 of the upper-case ASCII key without the final inversion."""
    return ~zlib.crc32(name.upper().encode("ascii")) & 0xFFFFFFFF


def read_chunk(data: bytes, pos: int, tag: bytes):
    if data[pos:pos + 4] != tag:
        raise ValueError(f"expected {tag!r} at 0x{pos:x}, found {data[pos:pos + 4]!r}")
    size = struct.unpack_from("<I", data, pos + 4)[0]
    start = pos + 8
    end = start + size
    if end > len(data):
        raise ValueError(f"chunk {tag!r} at 0x{pos:x} runs past EOF")
    return data[start:end], end


def read_gxt(data: bytes):
    if data[:4] == HEADER_PC:
        utf8 = False
    elif data[:4] == HEADER_UTF8:
        utf8 = True
    else:
        raise ValueError(f"not a GTA SA PC GXT (header {data[:4].hex()})")
    tabl, _ = read_chunk(data, 4, b"TABL")
    if len(tabl) % 12:
        raise ValueError("TABL size is not a multiple of 12")
    tables = {}
    for i in range(len(tabl) // 12):
        raw, offset = struct.unpack_from("<8sI", tabl, i * 12)
        name = raw.split(b"\0", 1)[0].decode("ascii")
        pos = offset
        if name != MAIN:
            if data[pos:pos + 8] != raw:
                raise ValueError(f"table {name} at 0x{offset:x} does not start with its name")
            pos += 8
        tkey, pos = read_chunk(data, pos, b"TKEY")
        tdat, pos = read_chunk(data, pos, b"TDAT")
        if len(tkey) % 8:
            raise ValueError(f"table {name}: TKEY size is not a multiple of 8")
        entries = []
        seen = set()
        for j in range(len(tkey) // 8):
            text_off, h = struct.unpack_from("<II", tkey, j * 8)
            if h in seen:
                raise ValueError(f"table {name}: duplicate key hash 0x{h:08X}")
            seen.add(h)
            end = tdat.find(b"\0", text_off)
            if end < 0:
                raise ValueError(f"table {name}: key 0x{h:08X} text is not NUL terminated")
            entries.append((text_off, h, tdat[text_off:end]))
        entries.sort(key=lambda x: x[0])
        tables[name] = [(h, text) for _, h, text in entries]
    return utf8, tables


def write_gxt(tables, utf8=True) -> bytes:
    if MAIN not in tables:
        raise ValueError("no MAIN table")
    names = [MAIN] + sorted(n for n in tables if n != MAIN)
    blocks = []
    for name in names:
        if not (1 <= len(name) <= 7) or not re.fullmatch(r"[A-Za-z0-9_]+", name):
            raise ValueError(f"invalid table name {name!r}")
        tdat = bytearray()
        keys = []
        for h, text in tables[name]:
            if b"\0" in text:
                raise ValueError(f"table {name}: NUL in text for key 0x{h:08X}")
            keys.append((h, len(tdat)))
            tdat += text + b"\0"
        keys.sort(key=lambda x: x[0])
        tkey = b"".join(struct.pack("<II", off, h) for h, off in keys)
        block = b"" if name == MAIN else name.encode("ascii").ljust(NAME_LEN, b"\0")
        block += b"TKEY" + struct.pack("<I", len(tkey)) + tkey
        block += b"TDAT" + struct.pack("<I", len(tdat)) + bytes(tdat)
        blocks.append(block)
    out = bytearray(HEADER_UTF8 if utf8 else HEADER_PC)
    out += b"TABL" + struct.pack("<I", 12 * len(names))
    start = len(out) + 12 * len(names)
    offsets = []
    for block in blocks:
        start += (-start) % 4
        offsets.append(start)
        start += len(block)
    for name, off in zip(names, offsets):
        out += name.encode("ascii").ljust(NAME_LEN, b"\0") + struct.pack("<I", off)
    for block, off in zip(blocks, offsets):
        out += bytes(off - len(out))
        out += block
    return bytes(out)


def key_id(token: str) -> int:
    if re.fullmatch(r"@[0-9A-Fa-f]{8}", token):
        return int(token[1:], 16)
    return key_hash(token)


def load_keys(path: Path):
    keys = []
    for no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        parts = line.split("\t", 1)
        if len(parts) != 2 or not parts[0].strip() or not parts[1]:
            raise ValueError(f"{path}:{no}: expected KEY<TAB>Russian text (or @HASH<TAB>text)")
        keys.append((parts[0].strip(), parts[1]))
    return keys


def patch_sa_ini(path: Path):
    text = path.read_text(encoding="utf-8")
    new, n = re.subn(r"(?m)^MenuStyle\s*=.*$", "MenuStyle=0", text)
    if n == 0:
        if "[Display]" not in new:
            new = new.rstrip() + "\n\n[Display]\nMenuStyle=0\n"
        else:
            new = new.replace("[Display]", "[Display]\nMenuStyle=0", 1)
    if new != text:
        path.write_text(new, encoding="utf-8")
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base", required=True, help="original Russian text/american.gxt from the 1.0 installation")
    ap.add_argument("--out", required=True, help="output UTF-8 text/american.gxt for the game folder")
    ap.add_argument("--keys", default=str(Path(__file__).with_name("russian_gxt_keys.tsv")))
    ap.add_argument("--sa-ini", default=None, help="optional user sa.ini; sets MenuStyle=0")
    args = ap.parse_args()

    base_data = Path(args.base).read_bytes()
    _, tables = read_gxt(base_data)
    main = tables[MAIN]
    existing = {h for h, _ in main}
    added = 0
    for name, text in load_keys(Path(args.keys)):
        h = key_id(name)
        if h not in existing:
            main.append((h, text.encode("utf-8")))
            existing.add(h)
            added += 1
        else:
            main = [(eh, text.encode("utf-8") if eh == h else et) for eh, et in main]

    out_data = write_gxt(tables, utf8=True)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(out_data)

    # Verify the written file parses and every requested key is present and unchanged.
    utf8, check = read_gxt(out.read_bytes())
    check_main = dict(check[MAIN])
    if not utf8:
        raise SystemExit("output is not marked UTF-8")
    for name, text in load_keys(Path(args.keys)):
        got = check_main.get(key_id(name))
        if got != text.encode("utf-8"):
            raise SystemExit(f"verification failed for {name}")
    print(f"wrote {out} ({len(out_data)} bytes): {len(check)} tables, {len(check[MAIN])} MAIN keys, {added} added")
    if args.sa_ini:
        p = Path(args.sa_ini)
        if not p.exists():
            raise SystemExit(f"sa.ini not found: {p}")
        n = patch_sa_ini(p)
        print(f"{p}: MenuStyle=0 ({'updated' if n else 'inserted/checked'})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
