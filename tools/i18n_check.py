#!/usr/bin/env python3
"""
Checks that the game client and the launcher show no Russian text without its English one, and that every other language
has each text (python tools/i18n_check.py, exit code 1 when something is found).

A Russian string literal in src/client and src/launcher must stand inside TR("...", "...") (the client's
shared/config/Config.h, the launcher's shared/lib/i18n/Lang.h) or inside a log call (LOGI, LOGW, LOGE, LOGD: the log is
for us). The comments of the default coop.ini are in src/common (common/config/coop-ini), which no player reads in
English. The server needs no check of this kind: it sends its texts in both languages and the compiler sees each pair
together.

The other languages are the tables src/common/config/texts/*.inc, rows of {"English", "translation"}: a text of TR(...)
with no row is shown in English, a row whose English text is gone from the code is never found, and a translation whose
%s and %d are not those of the English one in the same order reads the wrong argument.
"""
import re
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "src"
CHECKED = [SRC / "client", SRC / "launcher"]
ALLOWED = {"TR", "LOGI", "LOGW", "LOGE", "LOGD"}
RUSSIAN = re.compile("[А-Яа-яЁё]")
TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|L?"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|[(){}]|[A-Za-z_]\w*', re.S)


def check(text):
    """(line, literal) of every Russian literal of text outside the allowed calls."""
    errors, stack, last_word = [], [], None
    for m in TOKEN.finditer(text):
        tok = m.group()
        if tok.startswith("//") or tok.startswith("/*"):
            continue
        if tok == "(":
            stack.append(last_word)
        elif tok == ")":
            if stack:
                stack.pop()
        elif tok.startswith('"') or tok.startswith('L"'):
            if RUSSIAN.search(tok) and not ALLOWED & set(stack):
                errors.append((text.count("\n", 0, m.start()) + 1, tok))
        last_word = tok if (tok[0].isalpha() or tok[0] == "_") else None
    return errors


LITERAL = r'L?"((?:[^"\\\n]|\\.)*)"'
LITERALS = r'((?:\s*L?"(?:[^"\\\n]|\\.)*")+)'
PAIR = re.compile(r"\bTR\(" + LITERALS + r"\s*," + LITERALS + r"\s*\)")
ROW = re.compile(r'^\{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\},$')
ARGUMENT = re.compile(r"%(?:%|[0-9.]*l*[a-z])")


def join(literals):
    return "".join(re.findall(LITERAL, literals))


def arguments(text):
    """The printf arguments a text takes, "%%" aside; the path %LOCALAPPDATA% is none."""
    return [a for a in ARGUMENT.findall(text) if a != "%%"]


def server_lines():
    """The server's own English lines the client translates: kServerForms of I18n.cpp and the plain ones of Server.cpp."""
    code = (SRC / "common/lib/i18n/I18n.cpp").read_text(encoding="utf-8")
    forms = re.findall(LITERAL, code[code.index("kServerForms[]"):code.index("};", code.index("kServerForms[]"))])
    server = "".join((SRC / "server/app/server" / f).read_text(encoding="utf-8") for f in ("Server.cpp", "Server.h"))
    return set(forms) | {join(m) for m in re.findall(LITERALS, server)}


def tables(texts, lines):
    """What is wrong with the languages' tables, by the English texts of the code and the server's lines."""
    problems = []
    for f in sorted((SRC / "common/config/texts").glob("*.inc")):
        rows = {}
        for n, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
            if line.startswith("//"):
                continue
            m = ROW.match(line)
            if not m:
                problems.append(f"{f.name}:{n}: not a row of a table")
                continue
            if m[1] in rows:
                problems.append(f"{f.name}:{n}: a second row of \"{m[1]}\"")
            rows[m[1]] = m[2]
            if arguments(m[1]) != arguments(m[2]):
                problems.append(f"{f.name}:{n}: takes other arguments than \"{m[1]}\"")
            if m[1] not in texts and m[1] not in lines:
                problems.append(f"{f.name}:{n}: no text \"{m[1]}\" in the code")
        problems += [f"{f.name}: no \"{t}\"" for t in sorted(texts - rows.keys())]
    return problems


def self_test():
    ok = 'a(TR("Да",\n "Yes")); LOGI("Готово %d", 1); Format(TR("%s ушёл", "%s left"), n); b(TR(L"Нет", L"No"));'
    assert check(ok) == [], check(ok)
    bad = 'chat.Add("Привет"); x = TR("a", "b") + "Ещё"; const wchar_t* t[] = {L"Да", L"Yes"};'
    assert [line for line, _ in check(bad)] == [1, 1, 1], check(bad)
    m = PAIR.search('TR("Да, " "нет", "a \\"b\\" "\n  "c")')
    assert join(m[2]) == 'a \\"b\\" c', m
    assert arguments("%d%% of %s, %02d:%lu, %LOCALAPPDATA%") == ["%d", "%s", "%02d", "%lu"]


if __name__ == "__main__":
    self_test()
    found = 0
    for root in CHECKED:
        for f in sorted(root.rglob("*.cpp")):
            for line, lit in check(f.read_text(encoding="utf-8")):
                print(f"{f.relative_to(SRC).as_posix()}:{line}: {lit} has no English text (TR)")
                found += 1
    texts = set()
    for root in CHECKED:
        for f in root.rglob("*.cpp"):
            texts |= {join(m[2]) for m in PAIR.finditer(f.read_text(encoding="utf-8"))}
    for problem in tables(texts - {""}, server_lines()):
        print(problem)
        found += 1
    sys.exit(1 if found else 0)
