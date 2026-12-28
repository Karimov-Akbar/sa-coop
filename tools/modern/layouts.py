#!/usr/bin/env python3
"""Writes a build's object layouts by name, from its PDB: class sizes, base classes and field offsets.

usage:
    python tools/modern/layouts.py <gta_sa.pdb> [--symbols gta_sa.symbols.txt] [-o gta_sa.layouts.txt]
                                   [--pdbutil <llvm-pdbutil>]

The PDB that sa_modern's Windows releases ship carries every structure's layout. The mod needs the offset of a
field inside a game object by name, because a rebuilt executable moves fields just as it moves functions. This
tool dumps the PDB type records with LLVM's llvm-pdbutil (the copy inside the project's LLVM-MinGW toolchain
works) and writes a small tab-separated file:

    # <the first line of the symbols file if one is given, else the PDB path>
    # fields are offsets in bytes from the object pointer; a derived class's fields already include its bases
    class<TAB>CPed<TAB>2432
    base<TAB>CPed<TAB>CPhysical<TAB>0
    field<TAB>CPed<TAB>m_PedAudioEntity<TAB>400

Members declared in a base class are listed under that base class; the reader walks `base` lines to find them.
Members whose names PDB gives as anonymous or compiler-generated are left out, as are static members and methods.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_PDBUTIL = os.path.join(ROOT, "toolchain", "llvm-mingw", "bin", "llvm-pdbutil.exe")

RECORD = re.compile(r"^    0x([0-9A-Fa-f]+) \| (\w+)(?: \[size = \d+\])?(.*)$")
CLASS_NAMES = {"LF_CLASS", "LF_STRUCTURE", "LF_UNION"}
MEMBER = re.compile(r"^             - LF_MEMBER \[name = `(.*?)`, Type = 0x[0-9A-Fa-f]+(?: \(.*?\))?, offset = (-?\d+)")
BASE_TYPE = re.compile(r"^\s+type = 0x([0-9A-Fa-f]+), offset = (-?\d+)")
CONTINUATION = re.compile(r"^             - LF_INDEX continuation = 0x([0-9A-Fa-f]+)")
FORWARD = re.compile(r"forward ref \(-> 0x([0-9A-Fa-f]+)\)")
FIELDLIST = re.compile(r"field list: (?:0x([0-9A-Fa-f]+)|<no type>)")
SIZEOF = re.compile(r"sizeof (\d+)")
UNIQUE = re.compile(r"unique name: `(.*?)`")


def dump_types(pdbutil, pdb):
    result = subprocess.run([pdbutil, "dump", "--types", pdb], capture_output=True, text=True, errors="replace")
    if result.returncode != 0:
        sys.exit("llvm-pdbutil failed: %s" % result.stderr.strip())
    return result.stdout


def blocks(text):
    """Yields (index, kind, rest of header, [following indented lines]) for each type record."""
    current = None
    for line in text.splitlines():
        m = RECORD.match(line)
        if m:
            if current:
                yield current
            current = [int(m.group(1), 16), m.group(2), m.group(3).strip(), []]
        elif current is not None:
            current[3].append(line)
    if current:
        yield current


def parse(text):
    classes = {}  # index -> {name, unique, size, field_list, forward}
    fields = {}  # field list index -> {"members": [(name, offset)], "bases": [(type_index, offset)], "more": [list]}
    for index, kind, rest, body in blocks(text):
        if kind in CLASS_NAMES:
            name = rest.strip()
            if name.startswith("`") and name.endswith("`"):
                name = name[1:-1]
            rec = {"name": name, "kind": kind, "unique": "", "size": 0, "field_list": None, "forward": None}
            for line in body:
                if line.lstrip().startswith("unique name:"):
                    m = UNIQUE.search(line)
                    if m:
                        rec["unique"] = m.group(1)
                elif "field list:" in line:
                    m = FIELDLIST.search(line)
                    if m and m.group(1):
                        rec["field_list"] = int(m.group(1), 16)
                elif line.lstrip().startswith("options:"):
                    m = FORWARD.search(line)
                    if m:
                        rec["forward"] = int(m.group(1), 16)
                    m = SIZEOF.search(line)
                    if m:
                        rec["size"] = int(m.group(1))
            classes[index] = rec
        elif kind == "LF_FIELDLIST":
            entry = {"members": [], "bases": [], "more": []}
            member_name = None
            for line in body:
                m = MEMBER.match(line)
                if m:
                    entry["members"].append((m.group(1), int(m.group(2))))
                    continue
                if line.strip() == "- LF_BCLASS":
                    member_name = "base"
                    continue
                m = CONTINUATION.match(line)
                if m:
                    entry["more"].append(int(m.group(1), 16))
                    continue
                if member_name == "base":
                    m = BASE_TYPE.match(line)
                    if m:
                        entry["bases"].append((int(m.group(1), 16), int(m.group(2))))
                    member_name = None
            fields[index] = entry
    return classes, fields


def complete(classes, index, seen=None):
    """Follows forward declarations to the complete class record, or None."""
    seen = seen or set()
    rec = classes.get(index)
    if rec is None or index in seen:
        return None
    if rec["forward"] is not None:
        return complete(classes, rec["forward"], seen | {index})
    if rec["field_list"] is None:
        return None
    return rec


def collect(fields, index, seen=None):
    """All members and bases of a field list, following LF_INDEX continuations."""
    seen = seen or set()
    entry = fields.get(index)
    if entry is None or index in seen:
        return [], []
    seen = seen | {index}
    members, bases = list(entry["members"]), list(entry["bases"])
    for more in entry["more"]:
        m, b = collect(fields, more, seen)
        members += m
        bases += b
    return members, bases


def anonymous(name):
    return name.startswith("__unnamed") or name.startswith("`<") or name.startswith("<anonymous")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("pdb")
    ap.add_argument("--symbols", help="symbols file of the same build: its first line becomes the header")
    ap.add_argument("--pdbutil", default=None, help="llvm-pdbutil executable (default: the toolchain's)")
    ap.add_argument("--types-text", help="reuse a previous `llvm-pdbutil dump --types` output instead of running it")
    ap.add_argument("-o", "--output", help="write the layout file here instead of standard output")
    args = ap.parse_args()

    pdbutil = args.pdbutil or (DEFAULT_PDBUTIL if os.path.exists(DEFAULT_PDBUTIL) else shutil.which("llvm-pdbutil"))
    if not args.types_text and not pdbutil:
        sys.exit("no llvm-pdbutil: put it on PATH, pass --pdbutil, or pass --types-text")
    text = open(args.types_text, encoding="utf-8", errors="replace").read() if args.types_text else dump_types(pdbutil, args.pdb)
    classes, fields = parse(text)

    header = None
    if args.symbols:
        with open(args.symbols, encoding="utf-8", errors="replace") as f:
            header = f.readline().rstrip("\r\n")

    by_name = {}
    conflicts = []
    for index in sorted(classes):
        rec = complete(classes, index)
        if rec is None or rec["size"] <= 0:
            continue
        if header is None and rec["name"] in by_name:
            continue
        # two complete records of one name (a class and a same-named struct in another namespace): keep the first
        if rec["name"] in by_name and by_name[rec["name"]]["unique"] != rec["unique"]:
            conflicts.append(rec["name"])
            continue
        by_name[rec["name"]] = rec

    out = sys.stdout if not args.output else open(args.output, "w", encoding="utf-8", newline="\n")
    if header:
        out.write(header + "\n")
    else:
        out.write("# %s\n" % os.path.basename(args.pdb))
    out.write("# Generated from %s by tools/modern/layouts.py: fields are byte offsets from the object pointer;\n" % os.path.basename(args.pdb))
    out.write("# a derived class's fields already include its bases; static members and methods are not listed.\n")

    n_fields = n_bases = 0
    for name in sorted(by_name):
        rec = by_name[name]
        out.write("class\t%s\t%d\n" % (name, rec["size"]))
        members, bases = collect(fields, rec["field_list"])
        seen = set()
        for member, offset in members:
            if member in seen or anonymous(member) or member.startswith("~"):
                continue
            seen.add(member)
            out.write("field\t%s\t%s\t%d\n" % (name, member, offset))
            n_fields += 1
        for base_index, offset in bases:
            base = complete(classes, base_index)
            base_name = base["name"] if base else "0x%X" % base_index
            out.write("base\t%s\t%s\t%d\n" % (name, base_name, offset))
            n_bases += 1
    if args.output:
        out.close()
    print("%d classes, %d fields, %d bases, %d skipped name conflicts" % (len(by_name), n_fields, n_bases, len(conflicts)),
          file=sys.stderr)
    if conflicts:
        print("conflicting names kept once: %s" % ", ".join(sorted(set(conflicts))[:10]), file=sys.stderr)


if __name__ == "__main__":
    main()
