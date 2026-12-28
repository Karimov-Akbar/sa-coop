#!/usr/bin/env python3
"""Lists the executable addresses SA:COOP still hardcodes and tries to name them in a sa_modern symbols file.

usage:
    python tools/modern/inventory.py <gta_sa.symbols.txt> [-o report.tsv]

SA:COOP was written against GTA San Andreas 1.0 US, whose image sits at 0x400000 and runs to about 0xCCFFFF
(the image and its uninitialised data). The client source still carries numbers in that range, and most of them
have a comment naming the class and member they belong to ("// CRadar::ClearActualBlip"). This script collects
every such literal, reads the Class::Member names from the end-of-line comments, and looks those names up in a
sa_modern symbols file (the decorated linker names: ?ClearActualBlip@CRadar@@...).

The report is a tab-separated file, one line per distinct address:
    address  occurrences  places  comment names  status  matched symbols

status is one of:
    unique       exactly one sa_modern symbol matches the name in the comment
    ambiguous    several symbols match (overloads); choose the one the call site needs
    no symbol    a name is written in the comment but no symbol starts with it
    no name      the line carries no Class::Member comment; identify it by hand

The point is to measure how much of the address surface maps onto sa_modern names before writing the catalog.
"""
import argparse
import collections
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# Where the original 1.0 US image is: the executable itself starts at 0x400000 and the image with its zero-filled
# data ends before 0xCD0000 (the largest constants in the tree, 0xFFFF00 and 0xFFFFFF, are colours, not addresses).
LOW, HIGH = 0x400000, 0xCD0000

LITERAL = re.compile(r"\b0x([0-9A-Fa-f]{4,8})\b")
NAME = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)::(~?[A-Za-z_][A-Za-z0-9_]*)")
SOURCES = ("src/client", "src/common")


def source_files():
    out = []
    for base in SOURCES:
        for dirpath, _, names in os.walk(os.path.join(ROOT, base)):
            for name in sorted(names):
                if name.endswith((".cpp", ".h")):
                    out.append(os.path.join(dirpath, name))
    return out


def read_symbols(path):
    """[(name, address)] from a symbols file: the name is the linker's, after the hex address."""
    symbols = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            parts = line.rstrip("\r\n").split(" ")
            if len(parts) < 2:
                continue
            try:
                address = int(parts[0], 16)
            except ValueError:
                continue
            name = parts[1].split("\t")[0]
            symbols.append((name, address))
    return symbols


def lookup(symbols, cls, member):
    """Symbols that belong to Class::Member, by the decorated-name convention (?Member@Class@@...)."""
    prefix = "?" + member + "@" + cls + "@"
    return [(n, a) for n, a in symbols if n.startswith(prefix)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("symbols", help="sa_modern symbols file (gta_sa.symbols.txt)")
    ap.add_argument("-o", "--output", help="write the TSV here instead of standard output")
    args = ap.parse_args()

    symbols = read_symbols(args.symbols)
    hits = collections.defaultdict(lambda: {"places": [], "names": [], "comments": []})
    total_occurrences = 0
    for path in source_files():
        rel = os.path.relpath(path, ROOT).replace("\\", "/")
        with open(path, encoding="utf-8", errors="replace") as f:
            for number, line in enumerate(f, 1):
                literals = [m.group(1) for m in LITERAL.finditer(line)]
                addresses = []
                for digits in literals:
                    value = int(digits, 16)
                    if LOW <= value < HIGH:
                        addresses.append(value)
                if not addresses:
                    continue
                comment = line.split("//", 1)[1].strip() if "//" in line else ""
                names = ["%s::%s" % (c, m) for c, m in NAME.findall(comment)]
                for value in addresses:
                    total_occurrences += 1
                    entry = hits[value]
                    entry["places"].append("%s:%d" % (rel, number))
                    if comment:
                        entry["comments"].append(comment)
                    for name in names:
                        if name not in entry["names"]:
                            entry["names"].append(name)

    rows = []
    counts = collections.Counter()
    for address in sorted(hits):
        entry = hits[address]
        names = entry["names"]
        matches = []
        status = "no name"
        if names:
            status = "no symbol"
            candidates = []
            for name in names:
                cls, member = name.split("::", 1)
                found = lookup(symbols, cls, member)
                if found:
                    candidates.extend(found)
            # one candidate reached through several written names is still one candidate
            seen, unique = set(), []
            for name, addr in candidates:
                if name not in seen:
                    seen.add(name)
                    unique.append((name, addr))
            if len(unique) == 1:
                status = "unique"
                matches = unique
            elif len(unique) > 1:
                status = "ambiguous"
                matches = unique
        counts[status] += 1
        rows.append((address, len(entry["places"]), names, status, matches, entry))

    out = sys.stdout if not args.output else open(args.output, "w", encoding="utf-8", newline="\n")
    out.write("address\toccurrences\tplaces\tcomment names\tstatus\tmatched symbols\n")
    for address, occurrences, names, status, matches, entry in rows:
        places = ",".join(entry["places"])
        symbols_text = " ; ".join("%s=%X" % (n, a) for n, a in matches[:6])
        if len(matches) > 6:
            symbols_text += " ; ... (%d)" % len(matches)
        out.write("%08X\t%d\t%s\t%s\t%s\t%s\n" % (address, occurrences, places, "; ".join(names), status, symbols_text))
    if args.output:
        out.close()

    report = sys.stderr
    print("distinct addresses: %d, occurrences: %d, symbols in file: %d" % (len(rows), total_occurrences, len(symbols)),
          file=report)
    for status in sorted(counts):
        print("  %-10s %4d addresses" % (status, counts[status]), file=report)
    if args.output:
        print("report: %s" % args.output, file=report)


if __name__ == "__main__":
    main()
