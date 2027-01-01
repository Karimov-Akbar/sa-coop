#!/usr/bin/env python3
"""Writes a supplemental PDB symbol map for sa_modern's x64 release.

usage:
    python tools/modern/symbols.py <gta_sa.pdb> <gta_sa.exe> [-o symbols.txt]
                                   [--pdbutil <llvm-pdbutil>]

gta_sa.symbols.txt omits many PDB public symbols and data globals (including
the human-readable S_GDATA32/S_LDATA32 names used by the catalog).  This tool
dumps the PDB publics and globals, maps their section:offset addresses through
the executable's PE section table, and writes lines "<hex image VA> <name>".
The first line is a comment naming the executable's SHA-256 header.
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_PDBUTIL = os.path.join(ROOT, "toolchain", "llvm-mingw", "bin", "llvm-pdbutil.exe")
RECORD = re.compile(r"^\s*\d+ \| (S_PUB32|S_GDATA32|S_LDATA32) \[size = \d+\] `(.*)`\s*$")
ADDR = re.compile(r"addr = ([0-9]+):([0-9]+)")


def pe_sections(exe):
    pe = struct.unpack_from("<I", exe, 0x3C)[0]
    nsec = struct.unpack_from("<H", exe, pe + 6)[0]
    optsz = struct.unpack_from("<H", exe, pe + 20)[0]
    opt = pe + 24
    base = struct.unpack_from("<Q", exe, opt + 24)[0]
    out = []
    for i in range(nsec):
        off = opt + optsz + i * 40
        vs, va, rs, ro = struct.unpack_from("<IIII", exe, off + 8)
        out.append((base + va, vs, rs, ro))
    return base, out


def parse_dump(text, sections):
    entries = {}
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        m = RECORD.match(lines[i])
        if not m:
            i += 1
            continue
        name = m.group(2)
        j = i + 1
        while j < len(lines) and not RECORD.match(lines[j]):
            ma = ADDR.search(lines[j])
            if ma:
                seg = int(ma.group(1), 10)
                off = int(ma.group(2), 10)
                if 1 <= seg <= len(sections):
                    addr = sections[seg - 1][0] + off
                    entries.setdefault(name, addr)
                break
            j += 1
        i = j + 1
    return entries


def dump(pdbutil, pdb, flag):
    r = subprocess.run([pdbutil, "dump", flag, pdb], capture_output=True, text=True, errors="replace")
    if r.returncode != 0:
        sys.exit(f"llvm-pdbutil {flag} failed: {r.stderr.strip()}")
    return r.stdout


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("pdb")
    ap.add_argument("exe")
    ap.add_argument("--pdbutil", default=None)
    ap.add_argument("--symbols", help="main gta_sa.symbols.txt: skip names already defined there")
    ap.add_argument("-o", "--output", default="symbols.txt")
    args = ap.parse_args()
    pdbutil = args.pdbutil or (DEFAULT_PDBUTIL if os.path.exists(DEFAULT_PDBUTIL) else shutil.which("llvm-pdbutil"))
    if not pdbutil:
        sys.exit("no llvm-pdbutil: pass --pdbutil or put it on PATH")
    exe = open(args.exe, "rb").read()
    base, sections = pe_sections(exe)
    vals = {}
    for flag in ("--publics", "--globals"):
        vals.update({k: v for k, v in parse_dump(dump(pdbutil, args.pdb, flag), sections).items() if k not in vals})
    if args.symbols:
        known = set()
        with open(args.symbols, encoding="utf-8", errors="ignore") as f:
            for line in f:
                if line.startswith("#") or not line.strip():
                    continue
                parts = line.strip().split(None, 1)
                if len(parts) == 2:
                    known.add(parts[1])
        vals = {k: v for k, v in vals.items() if k not in known}
    sha = hashlib.sha256(exe).hexdigest()
    with open(args.output, "w", encoding="utf-8", newline="\n") as out:
        out.write(f"# supplemental PDB public symbols for gta_sa.exe sha256 {sha}\n")
        for name, addr in sorted(((n, a) for n, a in vals.items()), key=lambda x: (x[1], x[0])):
            out.write(f"{addr:016X} {name}\n")
    print(f"{len(vals)} symbols written to {args.output}")


if __name__ == "__main__":
    main()
