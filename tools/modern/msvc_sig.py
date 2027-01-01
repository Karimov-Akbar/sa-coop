#!/usr/bin/env python3
"""Minimal MSVC decorated-name parser for the function signatures in CatalogData.inc.

It extracts only what the contract scanners need: function kind (member/static/free), whether the
return type is void/scalar/pointer/aggregate, and the coarse parameter categories. It is not a
complete demangler; unknown constructs become 'other' without changing the parameter count where
the encoding is understood (including class/type back-references such as V1@/U1@ and bare digits).
"""
from __future__ import annotations


def _skip_name(s: str, i: int) -> tuple[str, int]:
    """Consume a class/enum name after its V/U/T/W prefix; supports @@ and class backrefs like 1@."""
    start = i
    # Class/enum name backreference: V1@ / U2@ / W41@ etc.
    j = i
    while j < len(s) and s[j].isdigit():
        j += 1
    if j > i and j < len(s) and s[j] == '@':
        return s[start:j + 1], j + 1
    while j < len(s):
        if s[j:j + 2] == '@@':
            return s[start:j], j + 2
        if s[j] == '@':
            j += 1
            continue
        j += 1
    return s[start:], len(s)


def parse_type(s: str, i: int):
    """Return (category, text, next_index). Categories: ptr, ref, aggregate, enum, scalar, void, other."""
    start = i
    if i >= len(s):
        return 'other', '', i
    # By-value class/struct/enum: ?AVName@@, ?AUName@@, ?AW4Enum@@
    if s.startswith('?A', i):
        k = s[i + 2] if i + 2 < len(s) else ''
        if k == 'W':
            j = i + 3
            while j < len(s) and s[j].isdigit():
                j += 1
            name, j2 = _skip_name(s, j)
            return 'enum', s[i:j2], j2
        if k in 'VUT':
            name, j2 = _skip_name(s, i + 3)
            return 'aggregate', s[i:j2], j2
        return 'other', s[i:i + 3], i + 3
    # Pointer/reference modifiers: P/Q/R/S + optional E (__ptr64) and cv A-D, then pointee.
    # A at the start is a reference modifier only when followed by E (AEBV...); otherwise plain pointer-ish.
    if s[i] in 'PQRSA':
        j = i
        # Reference (A) or pointer (P/Q/R/S) prefix; there is at most one prefix in practice.
        while j < len(s) and s[j] in 'PQRSA':
            j += 1
            if j < len(s) and s[j] not in 'EABCD6' and s[j - 1] == 'A':
                break
        if j < len(s) and s[j] == 'E':
            j += 1  # __ptr64
        if j < len(s) and s[j] in 'ABCD':
            j += 1  # cv qualifier: A none, B const, C volatile, D const volatile
        if j < len(s) and s[j] in '68':
            # Pointer to function/member function: consume the nested calling convention and signature to @Z.
            j += 1
            end = s.find('@Z', j)
            j2 = end + 2 if end >= 0 else len(s)
            return 'ptr', s[start:j2], j2
        if j < len(s):
            k, txt, j2 = parse_type(s, j)
        else:
            k, txt, j2 = 'other', '', j
        cls = 'ref' if s[i] == 'A' else 'ptr'
        return cls, s[start:j2], j2
    c = s[i]
    if c in 'VUT':
        name, j2 = _skip_name(s, i + 1)
        return 'aggregate', s[start:j2], j2
    if c == 'W':
        j = i + 1
        while j < len(s) and s[j].isdigit():
            j += 1
        name, j2 = _skip_name(s, j)
        return 'enum', s[start:j2], j2
    if c == '_' and i + 1 < len(s) and s[i + 1] in 'NDJKW':
        return 'scalar', s[i:i + 2], i + 2
    if c == 'X':
        return 'void', 'X', i + 1
    if c == 'Y':
        # MSVC array type (e.g. PEAY0CA@$$CBD = pointer to const char[32]): consume this type to the
        # end of the parameter encoding; array parameters are uncommon and normally last.
        return 'other', s[i:], len(s)
    if c in 'CDEFGHIJKMNOP':
        return 'scalar', c, i + 1
    if c.isdigit():
        j = i + 1
        if j < len(s) and s[j] == '@':
            j += 1
        return 'other', s[i:j], j
    if c == '?':
        # Nested function pointer/template encoding: consume to the next top-level @Z / Z terminator crudely.
        j = i + 1
        depth = 0
        while j < len(s):
            if s[j] == '@' and j + 1 < len(s) and s[j + 1] in '@Z':
                break
            if s[j] == 'Z' and j + 1 >= len(s):
                break
            j += 1
        return 'other', s[i:j], j
    return 'other', s[i:i + 1], i + 1


def parse_params(s: str):
    params = []
    i = 0
    if s.startswith('XZ') or s.startswith('X@Z'):
        return params
    while i < len(s):
        if s[i] == 'Z':
            break
        if s[i] == '@' and i + 1 < len(s) and s[i + 1] == 'Z':
            break
        if s[i] == '@':
            i += 1
            continue
        k, t, i2 = parse_type(s, i)
        if i2 == i:
            break
        params.append((k, t))
        i = i2
    return params


def parse_msvc(sym: str):
    """Parse ?Name@Class@@...; returns None for data symbols/non-functions."""
    if not sym.startswith('?'):
        return None
    # C++ runtime operators: ??2@YAPEAX_K@Z (operator new(size_t) -> void*),
    # ??3@YAXPEAX@Z (operator delete(void*) -> void). They use @ instead of @@ after the name.
    if sym.startswith(('??2@', '??3@')):
        rest = sym[4:]
        body = rest[2:] if rest.startswith('YA') else rest
        ret, ret_txt, idx = parse_type(body, 0)
        return {'name': sym[1:sym.find('@', 1)], 'kind': 'free', 'ret': ret, 'ret_text': ret_txt,
                'params': parse_params(body[idx:]), 'rest': rest}
    pos = sym.find('@@')
    if pos < 0:
        return None
    namepart = sym[1:pos]
    rest = sym[pos + 2:]
    # Function encodings seen in the catalog: member QEAA/UEAA/AEAA/IEAA..., static SA..., free YA..., stdcall SA? handled as static-like.
    kinds = [
        ('QEAA', 'member'), ('UEAA', 'member'), ('AEAA', 'member'), ('IEAA', 'member'),
        ('QEBA', 'member'), ('UEBA', 'member'), ('SA', 'static'), ('CA', 'static'), ('YA', 'free'),
        ('QA', 'member'), ('UA', 'member'), ('AA', 'member'), ('IA', 'member'),
    ]
    kind = None
    body = None
    for pre, kd in kinds:
        if rest.startswith(pre):
            kind = kd
            body = rest[len(pre):]
            break
    if kind is None:
        return None
    # Constructor/deleting destructor names start with ??0/??1; their encoding has a leading @ before
    # the parameter list and no C++ return type.
    if namepart.startswith('?0') or namepart.startswith('?1') or namepart.startswith('?4'):
        b = body[1:] if body.startswith('@') else body
        return {'name': namepart, 'kind': kind, 'ret': 'other', 'ret_text': '', 'params': parse_params(b),
                'rest': rest, 'special': True}
    ret, ret_txt, idx = parse_type(body, 0)
    params = parse_params(body[idx:])
    return {'name': namepart, 'kind': kind, 'ret': ret, 'ret_text': ret_txt, 'params': params, 'rest': rest}
