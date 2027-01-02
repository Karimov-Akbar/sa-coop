#!/usr/bin/env python3
"""Code-first causal map for SA:COOP (mind-map of the live code, not feature guesses).

Parses the network protocol, every hand-written handler/writer, module classes and their override
chains, hook/call sites, TestBot commands, semantic checks and save block/field metadata. Writes
docs/CODE_MAP.json and docs/CODE_MAP.md and fails on structural gaps (unhandled messages, handlers
for unknown ids, duplicate protocol ids, missing coverage entries).

Usage: python tools/modern/causal_map.py [--json PATH] [--md PATH] [--check]
"""
from __future__ import annotations
import argparse, json, re, sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC_DIRS = ('src/client', 'src/common', 'src/server', 'src/launcher')
# Protocol ids that are intentionally declared but retired (never written or handled in current code).

# TestBot helper commands not directly named in testrun.py: reviewed as test-only probes/helpers,
# not separate gameplay operations; the underlying game/network path is checked by the scenario suite
# or the named manual campaign helper (kept explicit so none becomes a silent shadow).
REVIEWED_HELPER_COMMANDS = {
    'anims_close': 'test-only animation menu close (menu Play path tested by anims_menu/anims_play)',
    'connect_open_games': 'test-only connect menu page probe (open/close covered)',
    'connect_tab': 'test-only connect menu tab probe (open/close covered)',
    'contacts': 'host contact-marker probe used by mission campaigns',
    'enter_passenger': 'script passenger-entry test helper (tip-bike/driver path in feature-host)',
    'help': 'TestBot command listing',
    'launch_mission': 'mission test helper (probe script path covered by mission-playthrough)',
    'mission_wait': 'mission marker-wait helper used by mission campaigns',
    'new_game': 'TestBot new-game helper (smoke-host starts a new game)',
    'occupants': 'TestBot vehicle occupant probe',
    'quit': 'terminates the test client',
    'radio_probe': 'radio state probe (audio_probe covered in feature-host)',
    'radio_type': 'radio retune test helper',
    'save_check_dir': 'bulk save_format mutation validator (save_check covered in save-load; sweep run manually)',
    'script_global': 'script VM global test helper used by campaigns',
    'side_call': 'side-activity call UI helper used by side-activity campaigns',
    'side_call_withdraw': 'side-activity withdraw UI helper used by side-activity campaigns',
    'skins_menu': 'test-only skin menu selection probe',
    'skins_toggle': 'test-only skin menu toggle probe',
    'skins_wear': 'test-only skin wear probe (set_skin/cutscene-skin covers model apply)',
    'spawn_pickup': 'test helper for generic pickup spawn (spawn_pickup_health covered in feature-host)',
    'try_passenger': 'vehicle passenger attempt helper',
    'warp_passenger': 'teleport shortcut for passenger setup only; passenger entry path covered by enter_passenger/try_passenger campaign',
}

RETIRED_MESSAGES = {
    'G_PLAYER_SPAWN', 'G_PLAYER_WEAPONS', 'G_PED_STATUS', 'G_WANTED', 'G_SCRIPT_VARS', 'G_GAME_EVENT',
    'G_FIRST', 'G_LAST',
}

def rel(f: Path) -> str:
    return f.relative_to(ROOT).as_posix()

def read_sources():
    out = {}
    for d in SRC_DIRS:
        base = ROOT / d
        if not base.exists():
            continue
        for f in sorted(base.rglob('*')):
            if f.suffix in ('.cpp', '.h', '.hpp'):
                out[f] = f.read_text(encoding='utf-8', errors='ignore')
    return out

def parse_protocol(text: str):
    # MsgId enum entries: name = number, // comment (comments may continue on following lines)
    block = re.search(r'enum\s+MsgId\s*:\s*uint8_t\s*\{(.*?)\n\};', text, re.S)
    if not block:
        raise SystemExit('Protocol.h: MsgId enum not found')
    body = block.group(1)
    lines = body.splitlines()
    msgs = []
    pending = None
    for raw in lines:
        line = raw.split('//')[0].strip()
        m = re.match(r'([A-Z][A-Z0-9_]*)\s*=\s*(\d+)\s*,?', line)
        if m:
            name, num = m.group(1), int(m.group(2))
            comment = raw.split('//', 1)[1].strip() if '//' in raw else ''
            msgs.append({'name': name, 'id': num, 'comment': comment})
    return msgs

def scan(sources, protocol_names):
    handlers = defaultdict(list)
    writers = defaultdict(list)
    mentions = defaultdict(list)
    modules = []
    hooks = []
    commands = []
    checks = []
    testbot_text = (ROOT / 'test/testbot/TestBot.cpp').read_text(encoding='utf-8', errors='ignore') if (ROOT / 'test/testbot/TestBot.cpp').exists() else ''
    testrun_text = (ROOT / 'tools/modern/testrun.py').read_text(encoding='utf-8', errors='ignore') if (ROOT / 'tools/modern/testrun.py').exists() else ''
    for f, text in sources.items():
        r = rel(f)
        lines = text.splitlines()
        cur_class = None
        cur_module = None
        for i, line in enumerate(lines, 1):
            # module class header (often multi-line after ": public Module")
            cm = re.search(r'\bclass\s+(\w+)\s*(?::[^\{]*)?\bModule\b', line)
            if cm:
                cur_class = cm.group(1)
                cur_module = {'class': cm.group(1), 'file': r, 'line': i, 'name': None, 'overrides': [],
                              'handlers': 0, 'writes': 0}
                modules.append(cur_module)
            if cur_module is not None:
                nm = re.search(r'const\s+char\s*\*\s*Name\s*\(\s*\)\s*const\s+override\s*\{\s*return\s+"([^"]+)"', line)
                if nm:
                    cur_module['name'] = nm.group(1)
                om = re.search(r'\b(On\w+)\s*\([^)]*\)\s*override', line)
                if om and om.group(1) not in cur_module['overrides']:
                    cur_module['overrides'].append(om.group(1))
            for m in re.finditer(r'\.SetHandler\s*\(\s*(?:proto::)?(G_[A-Z0-9_]+|C_[A-Z0-9_]+|S_[A-Z0-9_]+)', line):
                handlers[m.group(1)].append({'file': r, 'line': i})
                if cur_module is not None:
                    cur_module['handlers'] += 1
            if re.search(r'\bWriter\s+\w+\s*\(|\bSend\s*\(', line):
                names_on_line = re.findall(r'\b(?:proto::)?([CSG]_[A-Z0-9_]+)\b', line)
                for nm in names_on_line:
                    if nm in protocol_names:
                        writers[nm].append({'file': r, 'line': i})
                        if cur_module is not None:
                            cur_module['writes'] += 1
            for m in re.finditer(r'\b(?:proto::)?(G_[A-Z0-9_]+)\b', line):
                mentions[m.group(1)].append({'file': r, 'line': i})
            # hooks: named detours installed through common helpers; deduplicate by (file, symbol, detour)
            for m in re.finditer(r'mem::(HookFn|HookFnShift)\s*(?:<[^>]*>)?\s*\(\s*(0x[0-9A-Fa-f]+|[A-Za-z_]\w*)\s*,\s*&?([A-Za-z_]\w*)', line):
                hooks.append({'kind': m.group(1), 'target': m.group(2), 'detour': m.group(3), 'file': r, 'line': i})
            for m in re.finditer(r'mem::SwapVTableKey\s*\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\d+)\s*,\s*&([A-Za-z_]\w*)', line):
                hooks.append({'kind': 'SwapVTableKey', 'target': m.group(1), 'slot': int(m.group(2)), 'detour': m.group(3), 'file': r, 'line': i})
            for m in re.finditer(r'mem::RedirectCall(?:In|Fn|InShift|Shift)?\s*(?:<[^>]*>)?\s*\(\s*"([^"]+)"\s*,\s*"([^"]+)"', line):
                hooks.append({'kind': 'RedirectCall', 'caller': m.group(1), 'callee': m.group(2), 'file': r, 'line': i})
            for m in re.finditer(r'\.SetHandler\s*\(\s*proto::', line):
                pass
    commands = sorted(set(re.findall(r'cmd\s*==\s*"([^"]+)"', testbot_text)))
    # semantic checks in testrun
    checks = []
    for m in re.finditer(r"check\(\s*['\"]([^'\"]+)['\"]", testrun_text):
        if m.group(1) not in checks:
            checks.append(m.group(1))
    return handlers, writers, mentions, modules, hooks, commands, checks

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--json', default=str(ROOT / 'docs/CODE_MAP.json'))
    ap.add_argument('--md', default=str(ROOT / 'docs/CODE_MAP.md'))
    args = ap.parse_args()
    sources = read_sources()
    proto_path = ROOT / 'src/common/api/protocol/Protocol.h'
    msgs = parse_protocol(proto_path.read_text(encoding='utf-8'))
    by_name = {m['name']: m for m in msgs}
    if len(by_name) != len(msgs):
        raise SystemExit('duplicate protocol message names')
    id_count = defaultdict(list)
    for m in msgs:
        id_count[m['id']].append(m['name'])
    for num, names in id_count.items():
        if len(names) == 1:
            continue
        if all(n in ('G_FIRST', 'G_LAST') or n.startswith(('G_', 'C_', 'S_')) for n in names) and            any(n in ('G_FIRST', 'G_LAST') for n in names):
            continue  # G_FIRST/G_LAST are range markers aliasing the first/last message id
        raise SystemExit(f'duplicate protocol message ids: {num}: {names}')
    handlers, writers, mentions, modules, hooks, commands, checks = scan(sources, set(by_name))
    errors = []
    for name in sorted(set(handlers) | set(writers) | set(mentions)):
        if name not in by_name:
            if name not in ('G_LAST',):
                errors.append(f'unknown protocol message name referenced in source: {name}')
    # every written game message must have a handler unless retired; every handler must have a writer
    gaps = []
    for m in msgs:
        n = m['name']
        hs, ws = handlers.get(n, []), writers.get(n, [])
        if n in RETIRED_MESSAGES:
            continue
        if n.startswith('G_'):
            if ws and not hs:
                gaps.append(f'{n} is written but has no handler')
            if hs and not ws:
                gaps.append(f'{n} has a handler but no writer found')
        elif n.startswith('C_'):
            if ws and not hs:
                # client->server messages are handled in Server.cpp (switch case or if id == NAME, or kex helper)
                srv = sources.get(ROOT / 'src/server/app/server/Server.cpp', '')
                if not re.search(r'(?:case\s+|==\s*(?:proto::)?)' + re.escape(n) + r'\b', srv):
                    gaps.append(f'{n} is written but has no Server.cpp handler')
        elif n.startswith('S_'):
            if ws and not hs:
                handled = False
                for relp in ('src/client/shared/api/net-session/Session.cpp', 'src/client/shared/api/net-client/NetClient.cpp'):
                    if re.search(r'(?:case\s+|==\s*(?:proto::)?)' + re.escape(n) + r'\b', sources.get(ROOT / relp, '')):
                        handled = True
                        break
                if not handled:
                    gaps.append(f'{n} is written but has no client handler')
    # any non-retired message that is neither written nor handled is a shadow
    for m in msgs:
        n = m['name']
        if n in RETIRED_MESSAGES or n in ('G_FIRST', 'G_LAST'):
            continue
        if not handlers.get(n) and not writers.get(n):
            gaps.append(f'{n} is declared but has neither handler nor writer (unused or missing wiring)')
    # SaveCheck blocks -> save survey
    savecheck = (ROOT / 'src/common/lib/save/SaveCheck.cpp').read_text(encoding='utf-8', errors='ignore') if (ROOT / 'src/common/lib/save/SaveCheck.cpp').exists() else ''
    blocks = []
    bm = re.search(r'kBlocks\[(\d+)\]\s*=\s*\{(.*?)\};', savecheck, re.S)
    if bm:
        names = re.findall(r'"([^"]+)"', bm.group(2))
        blocks = [{'index': i, 'name': n} for i, n in enumerate(names)]
    # server/client switch handlers (C_ handled in Server.cpp, S_ handled in Session.cpp/NetClient.cpp)
    srv_text = sources.get(ROOT / 'src/server/app/server/Server.cpp', '')
    sess_sources = {k: v for k, v in sources.items() if k.name in ('Session.cpp', 'NetClient.cpp')}
    switch_handlers = defaultdict(list)
    for f, text in [(ROOT / 'src/server/app/server/Server.cpp', srv_text)] + list(sess_sources.items()):
        r = rel(f)
        for i, line in enumerate(text.splitlines(), 1):
            for m in re.finditer(r'(?:case\s+|==\s*(?:proto::)?)([CS]_[A-Z0-9_]+)\b', line):
                switch_handlers[m.group(1)].append({'file': r, 'line': i, 'kind': 'switch'})
    for n, v in switch_handlers.items():
        if n in by_name and not handlers.get(n):
            handlers[n] = v
    # protocol records
    protocol = []
    for m in msgs:
        n = m['name']
        rec = dict(m)
        rec['handlers'] = handlers.get(n, [])
        rec['writers'] = writers.get(n, [])
        rec['retired'] = n in RETIRED_MESSAGES
        protocol.append(rec)
    # module output with overrides and hooks tied by file
    hooks_by_file = defaultdict(list)
    for h in hooks:
        hooks_by_file[h['file']].append(h)
    mod_out = []
    for mo in modules:
        mo = dict(mo)
        mo['hooks'] = hooks_by_file.get(mo['file'], [])
        mod_out.append(mo)
    # test coverage heuristic: checks mentioning token, commands used in testrun
    check_terms = set(checks)
    cmd_used = sorted(c for c in commands if re.search(r'["\']\s*' + re.escape(c) + r'\b|\b' + re.escape(c) + r'\s', '\n'.join(sources.get(ROOT / ('tools/modern/testrun.py'), Path())) if False else ''))
    testrun_txt = (ROOT / 'tools/modern/testrun.py').read_text(encoding='utf-8', errors='ignore') if (ROOT / 'tools/modern/testrun.py').exists() else ''
    commands_without_test = [c for c in commands if not re.search(r"['\"]\s*" + re.escape(c) + r"[\s'\"]", testrun_txt)]
    commands_without_test = [c for c in commands_without_test if c not in REVIEWED_HELPER_COMMANDS]
    # messages without any protocol name mention in testrun
    messages_in_tests = [m['name'] for m in msgs if re.search(r'\b' + re.escape(m['name']) + r'\b', testrun_txt)]
    report = {
        'tool': 'causal_map.py',
        'source_files': len(sources),
        'protocol_messages': len(msgs),
        'protocol': protocol,
        'handlers_count': sum(len(v) for v in handlers.values()),
        'writers_count': sum(len(v) for v in writers.values()),
        'modules': mod_out,
        'hooks': hooks,
        'testbot_commands': commands,
        'semantic_checks': checks,
        'save_blocks': blocks,
        'coverage': {
            'testbot_commands_without_test_mention': commands_without_test,
            'reviewed_helper_commands': {c: REVIEWED_HELPER_COMMANDS[c] for c in sorted(set(REVIEWED_HELPER_COMMANDS))},
            'protocol_messages_named_in_testrun': sorted(set(messages_in_tests)),
            'structural_gaps': gaps,
            'errors': errors,
        },
    }
    Path(args.json).parent.mkdir(parents=True, exist_ok=True)
    Path(args.json).write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    md = []
    md.append('# SA:COOP code map (generated from source)\n')
    md.append('Generated by `tools/modern/causal_map.py`. This is the live causal inventory: protocol messages and their handlers/writers, module override chains, hooks, save blocks, TestBot commands and semantic checks. Do not edit by hand.\n')
    md.append(f'- Source files scanned: {len(sources)}')
    md.append(f'- Protocol messages: {len(msgs)}; handler registrations: {report["handlers_count"]}; writers: {report["writers_count"]}')
    md.append(f'- Modules: {len(mod_out)}; hooks/redirects: {len(hooks)}; TestBot commands: {len(commands)}; semantic checks: {len(checks)}; save blocks: {len(blocks)}')
    if gaps or errors:
        md.append('\n## Structural gaps\n')
        for g in errors + gaps:
            md.append(f'- {g}')
    md.append('\n## Protocol messages\n\n| id | name | handlers | writers | comment |\n|---:|---|---:|---:|---|\n')
    for m in protocol:
        c = m['comment'].replace('|', '\\|')
        if len(c) > 160: c = c[:157] + '...'
        md.append(f"| {m['id']} | {m['name']} | {len(m['handlers'])} | {len(m['writers'])} | {c} |")
    md.append('\n## Modules and hook/callback chains\n\n| module | file | overrides | handler calls | writes | hooks/redirects |\n|---|---|---|---:|---:|---|\n')
    for mo in sorted(mod_out, key=lambda x: (x['name'] or x['class'])):
        hk = ', '.join(sorted({h['kind'] + ':' + (h.get('detour') or h.get('callee') or h.get('target') or '') for h in mo['hooks']}))
        md.append(f"| {mo['name'] or mo['class']} | `{mo['file']}` | {', '.join(mo['overrides'])} | {mo['handlers']} | {mo['writes']} | {hk} |")
    md.append('\n## Save blocks\n\n| # | block |\n|---:|---|\n')
    for b in blocks:
        md.append(f"| {b['index']} | {b['name']} |")
    md.append('\n## Coverage gaps (needs review)\n\n')
    md.append('TestBot commands not mentioned in `testrun.py`:\n')
    md.append(', '.join('`' + c + '`' for c in commands_without_test) or '(none)')
    md.append('\n')
    Path(args.md).write_text('\n'.join(md) + '\n', encoding='utf-8')
    if errors or gaps:
        print('causal map gaps:')
        for g in errors + gaps:
            print('  -', g)
        return 1
    print(f"causal map: {len(sources)} files, {len(msgs)} protocol messages, {len(handlers)} handled, "
          f"{sum(len(v) for v in writers.values())} writers, {len(mod_out)} modules, {len(hooks)} hooks, "
          f"{len(commands)} testbot commands, {len(checks)} checks, {len(blocks)} save blocks; 0 structural gaps")
    print(f"  testbot commands not mentioned in testrun.py: {len(commands_without_test)}: {', '.join(commands_without_test)}")
    return 0

if __name__ == '__main__':
    sys.exit(main())
