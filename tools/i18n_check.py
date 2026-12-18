#!/usr/bin/env python3
"""
Checks that the game client and the launcher show no Russian text without its English one (python tools/i18n_check.py,
exit code 1 when one is found).

A Russian string literal in src/client and src/launcher must stand inside TR("...", "...") (the client's
shared/config/Config.h, the launcher's shared/lib/i18n/Lang.h) or inside a log call (LOGI, LOGW, LOGE, LOGD: the log is
for us). The comments of the default coop.ini are in src/common (common/config/coop-ini), which no player reads in
English. The server needs no check of this kind: it sends its texts in both languages and the compiler sees each pair
together.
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


def self_test():
    ok = 'a(TR("Да",\n "Yes")); LOGI("Готово %d", 1); Format(TR("%s ушёл", "%s left"), n); b(TR(L"Нет", L"No"));'
    assert check(ok) == [], check(ok)
    bad = 'chat.Add("Привет"); x = TR("a", "b") + "Ещё"; const wchar_t* t[] = {L"Да", L"Yes"};'
    assert [line for line, _ in check(bad)] == [1, 1, 1], check(bad)


if __name__ == "__main__":
    self_test()
    found = 0
    for root in CHECKED:
        for f in sorted(root.rglob("*.cpp")):
            for line, lit in check(f.read_text(encoding="utf-8")):
                print(f"{f.relative_to(SRC).as_posix()}:{line}: {lit} has no English text (TR)")
                found += 1
    sys.exit(1 if found else 0)
