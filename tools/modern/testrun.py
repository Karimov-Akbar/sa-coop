#!/usr/bin/env python3
"""Automated runtime scenarios for the SA:COOP x86-64 test client.

Starts the game with the test-only client (coop64_test.dll, built with `python tools/build.py client64_test`),
accepts sa_modern's Device Selection dialog, talks to the in-process test driver through coop/test/cmd.txt and
coop/test/res.txt, runs assertions and saves logs/screenshots under D:\\Temp\\GTA_SA_Experiments\\scratch\\testruns.

Usage:
  python tools/modern/testrun.py smoke-host
  python tools/modern/testrun.py smoke-partner
  python tools/modern/testrun.py two-client
"""
from __future__ import annotations

import argparse
import bisect
import contextlib
import ctypes
import ctypes.wintypes as wt
import json
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT.parent.parent
DEFAULT_HOST = WORKSPACE / 'test_game_x64_v050'
DEFAULT_PARTNER = WORKSPACE / 'test_game_x64_v050_b'
DEFAULT_INJECTOR = ROOT / 'build/release/bin/SA-COOP-x64.exe'
DEFAULT_TEST_DLL = ROOT / 'build/release/bin/coop64_test.dll'
RUNS_DIR = WORKSPACE / 'scratch/testruns'
sys.path.insert(0, str(Path(__file__).resolve().parent))
import save_format as savefmt
import profile_format as profilefmt
USER32 = ctypes.windll.user32
KERNEL32 = ctypes.windll.kernel32

WM_COMMAND = 0x0111
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
VK_RETURN = 0x0D
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def log(msg: str, path: Path | None = None):
    line = f'[{datetime.now().strftime("%H:%M:%S.%f")[:-3]}] {msg}'
    print(line, flush=True)
    if path:
        try:
            with path.open('a', encoding='utf-8') as f:
                f.write(line + '\n')
        except OSError:
            pass


def windows_with_title(needle: str):
    found = []

    def cb(hwnd, lparam):
        if not USER32.IsWindowVisible(hwnd):
            return True
        n = USER32.GetWindowTextLengthW(hwnd)
        if n <= 0:
            return True
        buf = ctypes.create_unicode_buffer(n + 1)
        USER32.GetWindowTextW(hwnd, buf, n + 1)
        if needle.lower() in buf.value.lower():
            found.append((hwnd, buf.value))
        return True

    USER32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def accept_device_selection():
    wins = windows_with_title('Device Selection')
    if not wins:
        return False
    for hwnd, _ in wins:
        USER32.PostMessageW(hwnd, WM_COMMAND, 1, 0)
        USER32.PostMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0)
        USER32.PostMessageW(hwnd, WM_KEYUP, VK_RETURN, 0)
    return True


def kill_workspace_games():
    if os.environ.get('COOP_TEST_PARALLEL') == '1':
        return
    cmd = (
        "Get-Process gta_sa,coop-server -ErrorAction SilentlyContinue | "
        "Where-Object { $_.Path -like 'D:\\Temp\\GTA_SA_Experiments\\*' } | Stop-Process -Force"
    )
    subprocess.run(['powershell.exe', '-NoProfile', '-Command', cmd], capture_output=True, text=True)


def kill_game_processes(game_dir: Path):
    pattern = str(game_dir).replace("'", "''") + '\\*'
    cmd = (
        "Get-Process gta_sa,coop-server -ErrorAction SilentlyContinue | "
        f"Where-Object {{ $_.Path -like '{pattern}' }} | Stop-Process -Force"
    )
    subprocess.run(['powershell.exe', '-NoProfile', '-Command', cmd], capture_output=True, text=True)


def crash_file(game_dir: Path) -> Path:
    return game_dir / 'coop' / 'crash.log'


def read_json_file(path: Path):
    try:
        return json.loads(path.read_text(encoding='utf-8', errors='replace'))
    except Exception:
        return None


_NM_CACHE = {}
_EXE_SYM_CACHE = {}


def _load_nm_symbols(dll: Path):
    key = str(dll)
    if key in _NM_CACHE:
        return _NM_CACHE[key]
    try:
        out = subprocess.run([str(ROOT / 'toolchain/llvm-mingw/bin/llvm-nm.exe'), '-n', str(dll)],
                             capture_output=True, text=True, timeout=30).stdout
    except Exception:
        out = ''
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            try:
                syms.append((int(parts[0], 16), parts[2]))
            except ValueError:
                pass
    syms.sort()
    _NM_CACHE[key] = syms
    return syms


def _load_exe_symbols(game_dir: Path):
    key = str(game_dir)
    if key in _EXE_SYM_CACHE:
        return _EXE_SYM_CACHE[key]
    syms = []
    p = game_dir / 'gta_sa.symbols.txt'
    if p.exists():
        for line in p.read_text(encoding='utf-8', errors='ignore').splitlines():
            if line.startswith('#') or not line.strip():
                continue
            parts = line.split()
            if len(parts) >= 2:
                try:
                    syms.append((int(parts[0], 16), parts[1]))
                except ValueError:
                    pass
    syms.sort()
    _EXE_SYM_CACHE[key] = syms
    return syms


def _nearest_symbol(syms, addr):
    if not syms:
        return None
    addrs = [a for a, _ in syms]
    i = bisect.bisect_right(addrs, addr) - 1
    if i < 0:
        return None
    return syms[i][1], addr - syms[i][0]


def symbolize_crash(text: str, dll: Path, game_dir: Path):
    """Map module+offset addresses in a crash report to nearest symbols."""
    lines = []
    seen = set()
    for m in re.finditer(r'([A-Za-z0-9_.-]+\.(?:dll|exe))\+([0-9A-Fa-f]+)', text):
        mod, off_s = m.group(1), m.group(2)
        key = (mod.lower(), off_s.lower())
        if key in seen:
            continue
        seen.add(key)
        off = int(off_s, 16)
        if mod.lower() == dll.name.lower():
            sym = _nearest_symbol(_load_nm_symbols(dll), 0x180000000 + off)
            lines.append(f'{mod}+{off_s} -> {sym[0]}+0x{sym[1]:X}' if sym else f'{mod}+{off_s} -> ?')
        elif mod.lower().startswith('gta_sa'):
            sym = _nearest_symbol(_load_exe_symbols(game_dir), 0x140000000 + off)
            lines.append(f'{mod}+{off_s} -> {sym[0]}+0x{sym[1]:X}' if sym else f'{mod}+{off_s} -> ?')
        else:
            lines.append(f'{mod}+{off_s}')
    return lines


def bmp_stats(path: Path):
    data = path.read_bytes()
    if len(data) < 54 or data[:2] != b'BM':
        raise ValueError('not a BMP')
    off = struct.unpack_from('<I', data, 10)[0]
    w, h = struct.unpack_from('<ii', data, 18)
    bpp = struct.unpack_from('<H', data, 28)[0]
    channels = bpp // 8
    if channels < 3 or w <= 0 or abs(h) <= 0 or off >= len(data):
        raise ValueError(f'unsupported BMP {w}x{h} {bpp}bpp')
    stride = ((abs(w) * channels + 3) & ~3)
    pixels = data[off:]
    vals = []
    total = 0
    step = max(1, len(pixels) // 20000)
    for i in range(step // 2, len(pixels) - channels, step):
        b, g, r = pixels[i], pixels[i + 1], pixels[i + 2]
        lum = 0.114 * b + 0.587 * g + 0.299 * r
        vals.append(lum)
        total += 1
    mean = sum(vals) / max(1, len(vals))
    var = sum((v - mean) ** 2 for v in vals) / max(1, len(vals))
    nonblack = sum(1 for v in vals if v > 8) / max(1, len(vals))
    distinct = len({round(v / 8) for v in vals})
    return {'width': w, 'height': abs(h), 'bpp': bpp, 'mean': round(mean, 2),
            'stdev': round(math.sqrt(var), 2), 'nonblack': round(nonblack, 3), 'distinct': distinct}


def crash_report_for(client: 'TestClient'):
    if not client.crash_new():
        return None
    p = crash_file(client.game_dir)
    try:
        text = p.read_text(encoding='utf-8', errors='replace')
    except Exception:
        return None
    return {'text': text[:6000],
            'symbols': symbolize_crash(text, client.dll_in_game, client.game_dir)}


class TestClient:
    def __init__(self, name: str, game_dir: Path, dll: Path, injector: Path, run_dir: Path, legacy: bool = False):
        self.name = name
        self.game_dir = game_dir
        self.dll = dll
        self.injector = injector
        self.run_dir = run_dir
        self.legacy = legacy
        self.test_dir = game_dir / 'coop' / 'test'
        self.cmd = self.test_dir / 'cmd.txt'
        self.res = self.test_dir / 'res.txt'
        self.proc = None
        self.started_at = 0.0
        self.accepts = 0
        self.log_path = run_dir / f'{name}_orchestrator.log'

    def log(self, msg: str):
        log(f'[{self.name}] {msg}', self.log_path)

    def user_files_dir(self):
        ini = self.game_dir / 'coop' / 'coop.ini'
        if ini.exists():
            for line in ini.read_text(encoding='utf-8', errors='ignore').splitlines():
                if line.strip().startswith('user_dir') and '=' in line:
                    v = line.split('=', 1)[1].strip()
                    if v:
                        return Path(v) / 'GTA San Andreas User Files'
        return self.game_dir / 'GTA San Andreas User Files'

    def setup(self):
        self.game_dir.mkdir(parents=True, exist_ok=True)
        self.test_dir.mkdir(parents=True, exist_ok=True)
        self.run_dir.mkdir(parents=True, exist_ok=True)
        for p in (self.cmd, self.res, self.test_dir / 'res.tmp', self.test_dir / 'testbot.log'):
            try:
                p.unlink()
            except FileNotFoundError:
                pass
        # Stale logs from an older run must not be mistaken for this run's crash/screenshot state.
        for p in (self.game_dir / 'coop' / 'crash.log',):
            try:
                p.unlink()
            except FileNotFoundError:
                pass
        for d in (self.game_dir / 'coop' / 'test',):
            for old in d.glob('*.bmp'):
                try:
                    old.unlink()
                except OSError:
                    pass
        # sa_modern pops a crash-report dialog when previous crash-*.txt reports exist, blocking startup.
        ufd = self.user_files_dir()
        moved = self.run_dir / f'{self.name}_old_reports'
        if ufd.exists():
            reports = list(ufd.glob('crash-*.txt')) + list(ufd.glob('crash-*.dmp'))
            if reports:
                moved.mkdir(parents=True, exist_ok=True)
                for rp in reports:
                    try:
                        shutil.move(str(rp), str(moved / rp.name))
                    except OSError:
                        pass
        probe = ROOT / 'test' / 'testbot' / 'vorbis_probe.ogg'
        if probe.exists():
            shutil.copy2(probe, self.test_dir / 'vorbis_probe.ogg')
        target_dll = self.game_dir / ('coop.asi' if self.legacy else self.dll.name)
        if self.dll.resolve() != target_dll.resolve():
            shutil.copy2(self.dll, target_dll)
        self.dll_in_game = target_dll

    def start(self):
        self.setup()
        if self.legacy:
            args = [str(self.game_dir / 'gta_sa.exe')]
        else:
            args = [str(self.injector), '--dll', str(self.dll_in_game), str(self.game_dir / 'gta_sa.exe')]
        self.log('launch: ' + ' '.join(args))
        self.started_at = time.time()
        env = None
        cov_dir = os.environ.get('COOP_COVERAGE_DIR')
        if cov_dir:
            env = dict(os.environ)
            env['LLVM_PROFILE_FILE'] = os.path.join(cov_dir, f'{self.name}-{int(time.time() * 1000)}-{os.getpid()}.profraw')
        self.proc = subprocess.Popen(args, cwd=str(self.game_dir), env=env)

    @property
    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def crash_new(self) -> bool:
        p = crash_file(self.game_dir)
        return p.exists() and p.stat().st_mtime >= self.started_at - 1.0

    def tick_dialog(self):
        if accept_device_selection():
            self.accepts += 1
            return True
        return False

    def send(self, command: str, timeout: float = 30.0):
        if self.proc is not None and self.proc.poll() is not None:
            raise RuntimeError(f'{self.name}: game process exited with {self.proc.returncode}')
        if self.crash_new():
            raise RuntimeError(f'{self.name}: crash.log written during {command!r}')
        try:
            self.res.unlink()
        except FileNotFoundError:
            pass
        tmp = self.test_dir / 'cmd.tmp'
        tmp.write_text(command + '\n', encoding='utf-8')
        os.replace(tmp, self.cmd)
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.res.exists():
                data = read_json_file(self.res)
                if data is not None:
                    return data
            if self.proc is not None and self.proc.poll() is not None:
                raise RuntimeError(f'{self.name}: game process exited with {self.proc.returncode} during {command!r}')
            if self.crash_new():
                raise RuntimeError(f'{self.name}: crash.log written during {command!r}')
            self.tick_dialog()
            time.sleep(0.05)
        raise TimeoutError(f'{self.name}: no response to {command!r} in {timeout}s')

    def try_ping(self, timeout: float = 1.0):
        try:
            r = self.send('ping', timeout=timeout)
            return bool(r.get('ok'))
        except Exception:
            return False

    def wait_ping(self, timeout: float = 90.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if not self.alive:
                raise RuntimeError(f'{self.name}: game exited before test driver answered (code {self.proc.returncode})')
            if self.crash_new():
                raise RuntimeError(f'{self.name}: crash.log written during startup')
            self.tick_dialog()
            if self.try_ping(0.4):
                return True
            time.sleep(0.2)
        raise TimeoutError(f'{self.name}: test driver did not answer in {timeout}s')

    def state(self) -> dict:
        r = self.send('state', timeout=30.0)
        if not r.get('ok'):
            raise RuntimeError(f'{self.name}: state error {r}')
        return r.get('data', {})

    def coverage(self) -> dict:
        try:
            return self.send('coverage', timeout=5.0)
        except Exception as e:
            return {'ok': False, 'error': repr(e)}

    def wait_for(self, pred, desc: str, timeout: float = 90.0, interval: float = 0.25):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            self.tick_dialog()
            try:
                last = self.state()
                if pred(last):
                    return last
            except TimeoutError:
                pass  # a transient block (loading/cutscene/save) is retried until the outer deadline
            except Exception:
                if self.crash_new() or not self.alive:
                    raise
                raise
            time.sleep(interval)
        raise TimeoutError(f'{self.name}: timed out waiting for {desc}; last state={json.dumps(last)}')

    def screenshot(self, name: str, overlay: bool = False, scale: int = 1, timeout: float = 8.0):
        r = self.send(f'screenshot {name} overlay={1 if overlay else 0} scale={scale}', timeout=5.0)
        if not r.get('ok'):
            raise RuntimeError(f'{self.name}: screenshot error {r}')
        p = self.test_dir / name
        deadline = time.time() + timeout
        while time.time() < deadline:
            if p.exists() and p.stat().st_size > 100:
                return p
            time.sleep(0.1)
        raise TimeoutError(f'{self.name}: screenshot {p} not written')

    def collect(self):
        out = self.run_dir
        for src, dst in [
            (self.game_dir / 'coop' / 'coop.log', out / f'{self.name}_coop.log'),
            (self.game_dir / 'coop' / 'crash.log', out / f'{self.name}_crash.log'),
            (self.game_dir / 'coop' / 'test' / 'testbot.log', out / f'{self.name}_testbot.log'),
            (self.game_dir / 'coop' / 'server-data' / 'server.log', out / f'{self.name}_server.log'),
        ]:
            if src.exists():
                try:
                    shutil.copy2(src, dst)
                except OSError:
                    pass
        for p in self.test_dir.glob('*.bmp'):
            try:
                shutil.copy2(p, out / p.name)
            except OSError:
                pass

    def stop(self):
        if self.proc is not None:
            if os.environ.get('COOP_COVERAGE_DIR') and self.proc.poll() is None:
                try:
                    self.send('flush_coverage', timeout=10.0)
                    time.sleep(0.5)
                except Exception:
                    pass
            try:
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(self.proc.pid)], capture_output=True, timeout=15)
            except Exception:
                pass
            try:
                self.proc.wait(timeout=5)
            except Exception:
                try:
                    self.proc.kill()
                except Exception:
                    pass
            kill_game_processes(self.game_dir)
            time.sleep(0.4)
        self.collect()


def write_report(run_dir: Path, name: str, report: dict) -> Path:
    p = run_dir / f'{name}_report.json'
    p.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding='utf-8')
    return p


def run_smoke_host(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_smoke_host'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'smoke_host', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start()
        c.wait_ping()
        check('driver_answers', True)
        st = c.wait_for(lambda s: s.get('player_ready'), 'new game player ready', timeout=120)
        clear_prologue(c)
        st = c.state()
        report['initial_state'] = st
        check('player_ready', st.get('player_ready'), st.get('ped_handle'))
        check('game_state_idle', st.get('game_state') == 9, st.get('game_state'))
        check('overlay_renderer_ready', st.get('renderer_ready'), {'w': st.get('screen_w'), 'h': st.get('screen_h')})

        before_ov = st.get('overlay_draws', 0)
        time.sleep(1.0)
        st2 = c.state()
        check('overlay_drawing', st2.get('overlay_draws', 0) > before_ov, (before_ov, st2.get('overlay_draws')))

        # Teleport to a known open spot and check position changed.
        start_pos = [st2['x'], st2['y'], st2['z']]
        target = [2495.0, -1665.0, 13.5]
        r = c.send(f'teleport {target[0]} {target[1]} {target[2]}')
        check('teleport_command', r.get('ok'))
        time.sleep(0.8)
        st3 = c.state()
        moved = ((st3['x'] - target[0]) ** 2 + (st3['y'] - target[1]) ** 2) ** 0.5
        check('teleported_near_target', moved < 15.0, {'pos': [st3['x'], st3['y'], st3['z']], 'dist': moved})

        # Spawn a vehicle next to the player, warp in, verify state.
        x, y, z = st3['x'] + 3.0, st3['y'], st3['z']
        v = c.send(f'spawn_vehicle 411 {x} {y} {z} 0')
        check('spawn_vehicle', v.get('ok') and v.get('handle', -1) >= 0, v)
        veh = v.get('handle', -1)
        time.sleep(0.5)
        w = c.send(f'warp_vehicle {veh}')
        check('warp_vehicle_command', w.get('ok'))
        st4 = c.wait_for(lambda s: s.get('in_vehicle') and s.get('veh_handle') == veh, 'player in spawned vehicle', timeout=15)
        report['in_vehicle_state'] = st4
        check('in_vehicle', st4.get('in_vehicle') and st4.get('veh_handle') == veh, st4.get('veh_handle'))

        # Weapon commands and pad input do not crash.
        g = c.send('give_weapon 24 999')
        check('give_weapon', g.get('ok'))
        s = c.send('select_weapon 24')
        check('select_weapon', s.get('ok'))

        shot = c.screenshot(f'{stamp}_game.bmp', overlay=False, scale=2)
        stats = bmp_stats(shot)
        report['screenshot_stats'] = stats
        check('screenshot_written', shot.exists() and shot.stat().st_size > 1000, {'path': str(shot), 'size': shot.stat().st_size})
        check('screenshot_has_rendered_world', stats['width'] >= 320 and stats['height'] >= 240 and stats['stdev'] > 4 and stats['distinct'] > 6, stats)
        shot_ov = c.screenshot(f'{stamp}_overlay.bmp', overlay=True, scale=2)
        stats_ov = bmp_stats(shot_ov)
        report['overlay_screenshot_stats'] = stats_ov
        check('overlay_screenshot_written', shot_ov.exists() and shot_ov.stat().st_size > 1000, shot_ov.stat().st_size)
        check('overlay_screenshot_has_rendered_world', stats_ov['width'] >= 320 and stats_ov['height'] >= 240 and stats_ov['stdev'] > 4, stats_ov)

        final = c.state()
        report['final_state'] = final
        check('no_crash_log', not c.crash_new())
        report['ok'] = True
        report['crash'] = None
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        if report.get('crash'):
            c.log('CRASH SYMBOLS: ' + '; '.join(report['crash'].get('symbols', [])))
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'smoke_host', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_two_client(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_two_client'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    host = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    partner = TestClient('partner', Path(args.partner), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'two_client', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        log(f'[two] CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''), run_dir / 'run.log')
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        host.start()
        host.wait_ping(timeout=90)
        host_state = host.wait_for(lambda st: st.get('player_ready') and st.get('in_coop'), 'host in game and online', timeout=120)
        check('host_ready_and_online', True, {k: host_state.get(k) for k in ('in_coop', 'is_host', 'my_id', 'peers')})
        partner.start()
        partner.wait_ping(timeout=90)
        pst = partner.wait_for(lambda st: st.get('online') and st.get('in_coop'), 'partner online', timeout=90)
        check('partner_online', True, {k: pst.get(k) for k in ('in_coop', 'online', 'is_host', 'my_id', 'peers')})
        time.sleep(1.0)

        host.wait_for(lambda st: st.get('peers', 0) >= 1, 'host sees partner peer', timeout=60)
        partner.wait_for(lambda st: st.get('peers', 0) >= 1, 'partner sees host peer', timeout=60)
        check('peers_connected', True, {'host': host.state().get('peers'), 'partner': partner.state().get('peers')})

        # The new-game prologue holds the partner in the menu; clear the intro mission flag in the test build so the
        # host uploads its world and the partner can load it.
        report['skip_prologue'] = clear_prologue(host)
        host_state = host.wait_for(lambda st: st.get('in_host_world'), 'host in shared flow', timeout=30)
        check('host_world_flow', host_state.get('in_host_world'), {k: host_state.get(k) for k in ('flow_phase', 'on_mission', 'in_prologue')})

        # Host uploads a snapshot after a few seconds; partner loads the host's world and reports shared world.
        # The test's skip_prologue leaves the intro script running on the host, so the save check may refuse the world;
        # use the game's own "load anyway" path (F9) and rejoin trusted. Wait for the partner's state to stay stable
        # (the save check may reject a delayed snapshot after a first successful load).
        deadline = time.time() + 120
        stable_since = None
        pst = None
        while time.time() < deadline:
            pst = partner.state()
            if pst.get('can_load_anyway'):
                r = partner.send('load_anyway', timeout=10.0)
                check('partner_load_anyway', r.get('ok') and r.get('started'), r)
                stable_since = None
                time.sleep(1.0)
                continue
            if (pst.get('in_shared_world') and pst.get('in_host_world') and pst.get('player_ready') and pst.get('online')
                    and pst.get('peers', 0) >= 1):
                if stable_since is None:
                    stable_since = time.time()
                elif time.time() - stable_since >= 3.0:
                    break
            else:
                stable_since = None
            time.sleep(0.5)
        else:
            raise TimeoutError(f'partner did not stay in host world; last={pst}')
        pst = partner.state()
        check('partner_in_host_world', pst.get('in_shared_world') and pst.get('online'),
              {k: pst.get(k) for k in ('flow_phase', 'in_host_world', 'player_ready', 'online', 'peers')})
        host.wait_for(lambda st: st.get('peers', 0) >= 1 and st.get('online'), 'host sees partner after world load', timeout=60)

        # Deterministic position + entity operations on both clients, while paired.
        hpos = [2495.0, -1665.0, 13.5]
        ppos = [2497.5, -1665.0, 13.5]
        host.send(f'teleport {hpos[0]} {hpos[1]} {hpos[2]}')
        partner.send(f'teleport {ppos[0]} {ppos[1]} {ppos[2]}')
        time.sleep(1.0)
        hs = host.state(); ps = partner.state()
        check('both_players_ready_after_teleport', hs.get('player_ready') and ps.get('player_ready') and hs.get('online') and ps.get('online'))
        check('no_server_disconnect', hs.get('in_coop') and ps.get('in_coop') and hs.get('peers', 0) >= 1 and ps.get('peers', 0) >= 1)
        # let the paired state settle briefly
        time.sleep(1.5)
        if partner.state().get('can_load_anyway'):
            r = partner.send('load_anyway', timeout=10.0)
            check('partner_load_anyway_after_teleport', r.get('ok') and r.get('started'), r)
            partner.wait_for(lambda st: st.get('in_shared_world') and st.get('online') and st.get('player_ready'), 'partner rejoin', timeout=90)
            time.sleep(1.0)

        v = host.send(f'spawn_vehicle 411 {hpos[0]+4} {hpos[1]} {hpos[2]} 0', timeout=10.0)
        check('host_spawns_vehicle', v.get('ok') and v.get('handle', -1) >= 0, v)
        time.sleep(1.5)
        hs = host.state(); ps = partner.state()
        check('clients_alive_after_vehicle', hs.get('player_ready') and ps.get('player_ready'))

        # Chat from partner to host (goes through the server while paired)
        hp = host.state(); pp = partner.state()
        partner.send('chat hello from partner', timeout=5.0)
        time.sleep(0.5)

        try:
            shot_p = partner.screenshot(f'{stamp}_partner.bmp', overlay=True, scale=2, timeout=6.0)
            report['screenshot_partner'] = str(shot_p)
        except Exception as e:
            report['screenshot_partner_error'] = repr(e)
        try:
            shot_h = host.screenshot(f'{stamp}_host.bmp', overlay=True, scale=2, timeout=6.0)
            report['screenshot_host'] = str(shot_h)
        except Exception as e:
            report['screenshot_host_error'] = repr(e)

        final_h = host.state(); final_p = partner.state()
        report['final_host'] = final_h
        report['final_partner'] = final_p
        check('final_peers', final_h.get('peers', 0) >= 1 and final_p.get('peers', 0) >= 1)
        check('no_crash_logs', not host.crash_new() and not partner.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        for cl in (host, partner):
            cr = crash_report_for(cl)
            if cr:
                report[f'{cl.name}_crash'] = cr
                log(f'[two] {cl.name} CRASH SYMBOLS: ' + '; '.join(cr.get('symbols', [])), run_dir / 'run.log')
        log(f'[two] SCENARIO FAILED: {e!r}', run_dir / 'run.log')
        raise
    finally:
        report['coverage_host'] = host.coverage()
        report['coverage_partner'] = partner.coverage()
        host.stop()
        partner.stop()
        rp = write_report(run_dir, 'two_client', report)
        log(f'report: {rp}', run_dir / 'run.log')



def clear_prologue(client: 'TestClient'):
    """Wait for the auto-started prologue mission to appear, then clear its mission flag (test-only)."""
    time.sleep(3.0)
    r = client.send('skip_prologue', timeout=10.0)
    client.wait_for(lambda s: not s.get('in_prologue'), 'prologue cleared', timeout=30)
    return r

def _wait_partner_shared(host: TestClient, partner: TestClient, report: dict, check, prefix: str = 'pair'):
    """Wait until the partner is stably in the host's shared world (using load_anyway if the test's prologue skip
    makes the save check refuse the host snapshot)."""
    deadline = time.time() + 120
    stable_since = None
    pst = None
    used_anyway = False
    while time.time() < deadline:
        pst = partner.state()
        if pst.get('can_load_anyway'):
            r = partner.send('load_anyway', timeout=10.0)
            check(f'{prefix}_partner_load_anyway', r.get('ok') and r.get('started'), r)
            used_anyway = True
            stable_since = None
            time.sleep(1.0)
            continue
        if (pst.get('in_shared_world') and pst.get('in_host_world') and pst.get('player_ready') and pst.get('online')
                and pst.get('peers', 0) >= 1):
            if stable_since is None:
                stable_since = time.time()
            elif time.time() - stable_since >= 3.0:
                break
        else:
            stable_since = None
        time.sleep(0.5)
    else:
        raise TimeoutError(f'partner did not stay in host world; last={pst}')
    pst = partner.state()
    check(f'{prefix}_partner_in_host_world', pst.get('in_shared_world') and pst.get('online'),
          {k: pst.get(k) for k in ('flow_phase', 'in_host_world', 'player_ready', 'online', 'peers')})
    host.wait_for(lambda st: st.get('peers', 0) >= 1 and st.get('online'), 'host sees partner after world load', timeout=60)
    return pst, used_anyway


def _start_pair(args, run_dir: Path, report: dict, check, prefix: str = 'pair'):
    host = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    partner = TestClient('partner', Path(args.partner), Path(args.dll), Path(args.injector), run_dir)
    host.start()
    host.wait_ping(timeout=90)
    hs = host.wait_for(lambda st: st.get('player_ready') and st.get('in_coop'), 'host in game and online', timeout=120)
    check(f'{prefix}_host_ready_and_online', True, {k: hs.get(k) for k in ('in_coop', 'is_host', 'my_id', 'peers')})
    partner.start()
    partner.wait_ping(timeout=90)
    ps = partner.wait_for(lambda st: st.get('online') and st.get('in_coop'), 'partner online', timeout=90)
    check(f'{prefix}_partner_online', True, {k: ps.get(k) for k in ('in_coop', 'online', 'is_host', 'my_id', 'peers')})
    time.sleep(1.0)
    host.wait_for(lambda st: st.get('peers', 0) >= 1, 'host sees partner peer', timeout=60)
    partner.wait_for(lambda st: st.get('peers', 0) >= 1, 'partner sees host peer', timeout=60)
    check(f'{prefix}_peers_connected', True, {'host': host.state().get('peers'), 'partner': partner.state().get('peers')})
    report['skip_prologue'] = clear_prologue(host)
    hs = host.wait_for(lambda st: st.get('in_host_world'), 'host in shared flow', timeout=30)
    check(f'{prefix}_host_world_flow', hs.get('in_host_world'), {k: hs.get(k) for k in ('flow_phase', 'on_mission', 'in_prologue')})
    _wait_partner_shared(host, partner, report, check, prefix)
    return host, partner


def run_feature_host(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_feature_host'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'feature_host', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start()
        c.wait_ping(timeout=90)
        st = c.wait_for(lambda s: s.get('player_ready'), 'player ready', timeout=120)
        clear_prologue(c)
        st = c.state()
        check('host_ready', st.get('player_ready') and st.get('game_state') == 9, {k: st.get(k) for k in ('game_state', 'player_ready', 'ped_handle')})
        check('renderer_ready', st.get('renderer_ready'), {'w': st.get('screen_w'), 'h': st.get('screen_h')})
        ov0 = st.get('overlay_draws', 0)
        time.sleep(1.0)
        st = c.state()
        check('overlay_draws_frames', st.get('overlay_draws', 0) > ov0, (ov0, st.get('overlay_draws')))
        check('state_has_world_counts', st.get('ped_pool_count', 0) > 0 and st.get('vehicle_pool_count', 0) >= 0, {k: st.get(k) for k in ('ped_pool_count', 'vehicle_pool_count', 'pickup_count', 'blip_count')})

        home = [2495.0, -1665.0, 13.5]
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        st = c.wait_for(lambda s: math.hypot(s['x'] - home[0], s['y'] - home[1]) < 12, 'teleported home', timeout=15)
        check('teleported_home', True, [round(st['x'], 2), round(st['y'], 2), round(st['z'], 2)])

        snap = c.send('save_snapshot', timeout=90.0)
        check('world_snapshot_save', snap.get('ok') and snap.get('saved') and snap.get('bytes', 0) > 1024, snap)

        sag = c.send('script_array_guard')
        report['script_array_guard'] = sag
        check('script_array_bounds_guard', sag.get('ok') and sag.get('clamped'), sag)

        ta = c.send('true_area_probe')
        report['true_area_probe'] = ta
        check('visible_area_guard', ta.get('ok') and ta.get('area') == 42, ta)

        ap = c.send('audio_probe')
        report['audio_probe'] = ap
        check('audio_and_vorbis_calls',
              ap.get('ok') and ap.get('engine') and ap.get('vorbis_symbols') and ap.get('open_result') == 0
              and ap.get('channels', 0) >= 1 and ap.get('rate', 0) > 0 and ap.get('time_total', 0.0) > 0.1
              and ap.get('decoded_bytes', 0) > 0, ap)

        # Movement via the pad state: this goes through the game's own control and physics code.
        c.send('pad_reset'); time.sleep(0.3)
        p0 = c.state()
        c.send('pad_set LeftStickY=255'); time.sleep(1.3); c.send('pad_clear'); time.sleep(0.3)
        p1 = c.state()
        dist = math.hypot(p1['x'] - p0['x'], p1['y'] - p0['y'])
        report['pad_move'] = {'from': [p0['x'], p0['y']], 'to': [p1['x'], p1['y']], 'dist': dist}
        check('pad_walk_moves_player', dist > 0.5, round(dist, 2))
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        c.wait_for(lambda s: math.hypot(s['x'] - home[0], s['y'] - home[1]) < 12, 'back home', timeout=15)

        h0 = c.state().get('heading', 0.0)
        c.send('set_heading 90'); time.sleep(0.4)
        h1 = c.state().get('heading', 0.0)
        check('set_heading_changes_heading', abs(h1 - h0) > 0.05, {'before': h0, 'after': h1})

        c.send('set_health 75')
        st = c.wait_for(lambda s: 60 <= s.get('health', 0) <= 90, 'health set to 75', timeout=10)
        check('set_health_command', 60 <= st.get('health', 0) <= 90, st.get('health'))
        c.send('set_health 100')

        c.send('give_weapon 24 999'); c.send('select_weapon 24')
        st = c.wait_for(lambda s: s.get('weapon_type') == 24 and s.get('weapon_ammo', 0) > 0, 'weapon equipped', timeout=10)
        check('weapon_equipped', st.get('weapon_type') == 24 and st.get('weapon_ammo', 0) > 0,
              {'weapon': st.get('weapon_type'), 'ammo': st.get('weapon_ammo')})

        # Health pickup: create it, collect it by walking onto its spot, count and health must change.
        c.send('set_health 50'); time.sleep(0.3)
        before_pick = c.state().get('pickup_count', 0)
        pk = c.send(f'spawn_pickup_health {home[0] + 2.0} {home[1]} {home[2]}', timeout=15.0)
        check('spawn_pickup_command', pk.get('ok') and pk.get('handle', -1) >= 0, pk)
        c.wait_for(lambda s: s.get('pickup_count', 0) >= before_pick + 1, 'pickup appears', timeout=10)
        c.send(f'teleport {home[0] + 2.0} {home[1]} {home[2]}')
        st = c.wait_for(lambda s: s.get('health', 0) > 55, 'health pickup collected', timeout=12)
        check('pickup_collected_heals', st.get('health', 0) > 55, st.get('health'))
        c.send(f'teleport {home[0]} {home[1]} {home[2]}'); time.sleep(0.3)

        # Vtable ABI regression: script DELETE_OBJECT reaches CObject's deleting destructor hook
        # (this RCX, flags RDX on x64); spawn a live object and delete it.
        obj = c.send(f'spawn_object 1484 {home[0] + 3.0:.2f} {home[1]:.2f} 13.5', timeout=15.0)
        oh = obj.get('handle', -1)
        check('object_spawned_for_delete', obj.get('ok') and oh >= 0, obj)
        c.send(f'delete_object {oh}')
        time.sleep(0.6)
        check('object_delete_vtable_abi', c.alive and not c.crash_new(), {'handle': oh})

        # Vehicle creation, entry, and driving via the pad.
        v = c.send(f'spawn_vehicle 411 {home[0] + 4.0} {home[1]} {home[2]} 0', timeout=15.0)
        veh = v.get('handle', -1)
        check('spawn_vehicle', v.get('ok') and veh >= 0, v)
        found = c.wait_for(lambda s: s.get('vehicle_pool_count', 0) > 0, 'vehicle pool populated', timeout=5)
        fv = c.send(f'find_vehicle 411 {home[0] + 4.0} {home[1]} 20')
        check('find_vehicle_command', fv.get('count', 0) >= 1, fv)
        c.send(f'warp_vehicle {veh}')
        st = c.wait_for(lambda s: s.get('in_vehicle') and s.get('veh_handle') == veh, 'player in vehicle', timeout=20)
        check('warp_into_vehicle', st.get('in_vehicle') and st.get('veh_handle') == veh, st.get('veh_handle'))
        vi = c.send(f'vehicle_info {veh}')
        check('vehicle_info', vi.get('ok') and vi.get('data', {}).get('model') == 411, vi.get('data'))
        c.send('pad_reset'); time.sleep(0.3)
        v0 = c.state()
        c.send('pad_set ButtonCross=255'); time.sleep(1.4); c.send('pad_clear'); time.sleep(0.2)
        v1 = c.state()
        vmove = math.hypot(v1.get('vx', 0) - v0.get('vx', 0), v1.get('vy', 0) - v0.get('vy', 0))
        vmaxspeed = max(v0.get('vspeed', 0), v1.get('vspeed', 0))
        report['pad_drive'] = {'move': vmove, 'speed0': v0.get('vspeed'), 'speed1': v1.get('vspeed')}
        check('pad_drive_moves_vehicle', vmove > 0.3 or vmaxspeed > 0.5, report['pad_drive'])
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        c.wait_for(lambda s: not s.get('in_vehicle'), 'out of vehicle', timeout=15)
        check('left_vehicle', True)

        # x64 ABI/layout regression: entering a tipped bike exercises CCarEnterExit door offsets
        # (CVehicleAnimGroup::ComputeAnimDoorOffsets with this/out/door registers) and CTaskSimplePickUpBike.
        bx, by, bz = home[0] + 8.0, home[1], 13.5
        bike = c.send(f'spawn_vehicle 463 {bx} {by} {bz} 0', timeout=15.0)
        bh = bike.get('handle', -1)
        probe = c.send(f'anim_probe {bh}', timeout=10.0) if bh >= 0 else {}
        check('bike_anim_group_probe',
              bike.get('ok') and bh >= 0 and probe.get('ok') and probe.get('handling')
              and all(e.get('assoc') and e.get('hier') for e in probe.get('entries', [])), probe)
        tip = c.send(f'tip_vehicle {bh}', timeout=10.0) if bh >= 0 else {}
        ent = c.send(f'enter_driver {bh}', timeout=10.0) if bh >= 0 else {}
        st = c.wait_for(lambda s: s.get('in_vehicle') and s.get('veh_handle') == bh, 'player entered tipped bike', timeout=25)
        check('tipped_bike_pickup_entry', tip.get('ok') and ent.get('ok') and st.get('in_vehicle') and c.alive and not c.crash_new(),
              {'tip': tip, 'enter': ent, 'veh': st.get('veh_handle')})
        probe2 = c.send(f'anim_probe {bh}', timeout=10.0)
        same = lambda a, b: {k: a.get(k) for k in ('first', 'second', 'flags', 'anim_group')} == {k: b.get(k) for k in ('first', 'second', 'flags', 'anim_group')}
        preserved = probe2.get('ok') and same(probe, probe2) and all(e.get('assoc') and e.get('hier') for e in probe2.get('entries', []))
        check('bike_anim_group_preserved', preserved, {'before': probe, 'after': probe2})
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        c.wait_for(lambda s: not s.get('in_vehicle'), 'out of bike', timeout=15)

        # Regression: the legacy 0x53CED0 is CKeyGen::GetKey(const char*, int); sa_modern emits only
        # the strlen-bounded overload, so Matched() must hash every prefix length itself. MAYOSEH is
        # "HESOYAM" newest-first and hashes to cheat slot 3; a longer typed buffer must still match
        # by truncating to the 7-byte suffix prefix, never by hashing the whole string (old bug).
        cm1 = c.send('cheat_match MAYOSEH', timeout=10.0)
        cm2 = c.send('cheat_match MAYOSEHX', timeout=10.0)
        cm3 = c.send('cheat_match ZZZZZZ', timeout=10.0)
        check('cheat_key_length_semantics',
              cm1.get('ok') and cm1.get('id') == 3 and cm2.get('ok') and cm2.get('id') == 3
              and cm3.get('ok') and cm3.get('id') == -1,
              {'exact': cm1, 'with_older_suffix': cm2, 'none': cm3})

        # Animation menu Play regression: Smoke (201) has an intro (M_smk_in) -> main loop (M_smk_loop)
        # -> out. The INTRO wait reads CTaskSimpleAnim::m_pAnim; a wrong member name (m_bIsFinished) resolved
        # to the x64 bool offset 24 and crashed in anim::CurrentTime (read 0x38 / non-canonical).
        c.send('pad_reset'); c.send('anims_menu emote=201', timeout=10.0)
        c.wait_for(lambda s: s.get('anims_menu'), 'anims menu open for emote', timeout=7)
        pre_emote = c.state()
        ap = {}
        for attempt in range(12):
            ap = c.send('anims_play emote=201', timeout=10.0)
            if ap.get('ok'):
                break
            time.sleep(0.35)
        st_em = c.wait_for(lambda s: s.get('emote_id') == 201 and not s.get('anims_menu'), 'emote smoke started', timeout=10)
        check('emote_menu_started', ap.get('ok') and st_em.get('emote_id') == 201 and not st_em.get('anims_menu')
              and c.alive and not c.crash_new(), {'play': ap, 'emote': st_em.get('emote_id'), 'menu': st_em.get('anims_menu')})
        st_em2 = c.wait_for(lambda s: s.get('emote_id') == 201 and s.get('emote_stage') == 3 and s.get('emote_total', 0) > 0.0,
                            'emote smoke main loop', timeout=20)
        move = math.hypot(st_em2.get('x', 0) - pre_emote.get('x', 0), st_em2.get('y', 0) - pre_emote.get('y', 0))
        check('emote_smoke_intro_to_main',
              st_em2.get('emote_id') == 201 and st_em2.get('emote_stage') == 3 and st_em2.get('emote_total', 0) > 0.0
              and st_em2.get('emote_at', 0) > 0.0 and st_em2.get('health', 0) > 0.0 and move < 1.0
              and c.alive and not c.crash_new(),
              {'stage': st_em2.get('emote_stage'), 'at': st_em2.get('emote_at'), 'total': st_em2.get('emote_total'), 'move': round(move, 3)})
        c.send('pad_set ButtonTriangle=255'); time.sleep(0.35); c.send('pad_clear')
        st_em3 = c.wait_for(lambda s: s.get('emote_id') == 0, 'emote smoke stopped', timeout=12)
        check('emote_smoke_stop_cleanup', st_em3.get('emote_id') == 0 and c.alive and not c.crash_new(),
              {'emote': st_em3.get('emote_id'), 'health': st_em3.get('health')})

        gp = c.send('gps_route 2495 -1665 13.5 2400 -1620', timeout=15.0)
        check('gps_route_found', gp.get('ok') and gp.get('nodes', 0) >= 2, gp)
        first = gp.get('first') or [1e9, 1e9]
        last = gp.get('last') or [-1e9, -1e9]
        d_start = math.hypot(first[0] - 2495.0, first[1] + 1665.0)
        d_target = math.hypot(last[0] - 2400.0, last[1] + 1620.0)
        route_detail = {'nodes': gp.get('nodes'), 'd_start': round(d_start, 1), 'd_target': round(d_target, 1),
                        'max_step': round(gp.get('max_step', 0), 1), 'length': round(gp.get('length', 0), 1)}
        report['gps_route'] = route_detail
        check('gps_route_geometry',
              gp.get('ok') and gp.get('nodes', 0) >= 2 and d_start < 80 and d_target < 80
              and 0 < gp.get('max_step', 0) < 150 and 20 < gp.get('length', 0) < 3000, route_detail)

        cm = c.send('connect_menu 1')
        st = c.wait_for(lambda s: s.get('connect_menu'), 'connect menu shown', timeout=5)
        check('connect_menu_open', st.get('connect_menu'), cm)
        c.send('connect_menu 0')
        st = c.wait_for(lambda s: not s.get('connect_menu'), 'connect menu hidden', timeout=5)
        check('connect_menu_close', not st.get('connect_menu'))

        c.send('chat_open'); time.sleep(0.2)
        check('chat_open', c.state().get('chat_open'))
        c.send('chat_close'); time.sleep(0.2)
        check('chat_close', not c.state().get('chat_open'))

        shot = c.screenshot(f'{stamp}_game.bmp', overlay=False, scale=2)
        stats = bmp_stats(shot)
        check('screenshot_has_rendered_world', stats['width'] >= 320 and stats['height'] >= 240 and stats['stdev'] > 4 and stats['distinct'] > 6, stats)
        shot_ov = c.screenshot(f'{stamp}_overlay.bmp', overlay=True, scale=2)
        sov = bmp_stats(shot_ov)
        check('overlay_screenshot_has_rendered_world', sov['width'] >= 320 and sov['height'] >= 240 and sov['stdev'] > 4, sov)

        final = c.state()
        report['final_state'] = final
        check('alive_and_ready_final', c.alive and final.get('player_ready') and not c.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        if report.get('crash'):
            c.log('CRASH SYMBOLS: ' + '; '.join(report['crash'].get('symbols', [])))
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'feature_host', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_feature_paired(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_feature_paired'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    report = {'scenario': 'feature_paired', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        log(f'[pair] CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''), run_dir / 'run.log')
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    host = partner = None
    try:
        host, partner = _start_pair(args, run_dir, report, check, 'pair')
        hpos = [2495.0, -1665.0, 13.5]
        ppos = [2497.5, -1665.0, 13.5]
        host.send(f'teleport {hpos[0]} {hpos[1]} {hpos[2]}')
        partner.send(f'teleport {ppos[0]} {ppos[1]} {ppos[2]}')
        time.sleep(1.0)

        def remote_of(st, rid):
            for r in st.get('remote', []):
                if r.get('id') == rid:
                    return r
            return None

        def near_remote(rid, pos, radius=12.0):
            def pred(s):
                r = remote_of(s, rid)
                return r is not None and math.hypot(r.get('x', 1e9) - pos[0], r.get('y', 1e9) - pos[1]) < radius
            return pred

        ps = partner.wait_for(near_remote(0, hpos), 'partner sees host copy near position', timeout=30)
        rc = remote_of(ps, 0)
        d = math.hypot(rc['x'] - hpos[0], rc['y'] - hpos[1]) if rc else 1e9
        check('partner_sees_host_position', rc is not None and d < 12, {'dist': round(d, 2), 'copy': rc})
        hs = host.wait_for(near_remote(1, ppos), 'host sees partner copy near position', timeout=30)
        rc1 = remote_of(hs, 1)
        d1 = math.hypot(rc1['x'] - ppos[0], rc1['y'] - ppos[1]) if rc1 else 1e9
        check('host_sees_partner_position', rc1 is not None and d1 < 12, {'dist': round(d1, 2), 'copy': rc1})

        # Pad walk on the host: the partner's copy must follow.
        host.send('pad_reset'); time.sleep(0.2)
        h0 = host.state()
        host.send('pad_set LeftStickY=255'); time.sleep(1.3); host.send('pad_clear'); time.sleep(0.7)
        h1 = host.state()
        hmove = math.hypot(h1['x'] - h0['x'], h1['y'] - h0['y'])
        ps = partner.wait_for(lambda s: (lambda r: r is not None and math.hypot(r['x'] - h1['x'], r['y'] - h1['y']) < 10)(remote_of(s, 0)),
                              'partner follows host walk', timeout=20)
        rc = remote_of(ps, 0)
        follow = math.hypot(rc['x'] - h1['x'], rc['y'] - h1['y']) if rc else 1e9
        check('movement_sync', hmove > 0.4 and follow < 10, {'host_move': round(hmove, 2), 'copy_dist': round(follow, 2)})

        # Remote radar/map arrow geometry: heading from the remote copy's matrix must track its owner's
        # rotation and the game's own arrow formula, including the north-up pause map where the radar
        # transform heading is stale (2027-01-02 arrow-direction bug).
        partner.send('set_heading 90'); time.sleep(0.5)
        ps = partner.state()
        hs = host.wait_for(lambda s: (lambda r: r is not None and abs(r.get('matrix_heading', 99) - 1.5708) < 0.25
                                      and abs(r.get('matrix_heading', 99) - r.get('rotation', -99)) < 0.35)(remote_of(s, 1)),
                           'host remote heading synced', timeout=10)
        rc = remote_of(hs, 1)
        plain = host.send('arrow_angle 1.5708 0 0 0.75', timeout=5)
        topdown = host.send('arrow_angle 1.5708 1 0 0.75', timeout=5)
        mp = host.send('arrow_angle 1.5708 0 1 0.75', timeout=5)
        # blind map: rotation must be heading + PI, independent of the stale transform heading 0.75;
        # top-down radar also heading + PI; rotating gameplay radar subtracts transform+PI.
        check('partner_arrow_heading_sync',
              rc is not None and abs(rc.get('matrix_heading', 99) - 1.5708) < 0.25
              and abs(rc.get('matrix_heading', 99) - rc.get('rotation', 0)) < 0.35
              and abs(plain.get('angle', 0) - (1.5708 - (0.75 + math.pi))) < 0.01
              and abs(topdown.get('angle', 0) - (1.5708 + math.pi)) < 0.01,
              {'remote': rc, 'plain': plain, 'topdown': topdown})
        check('partner_arrow_map_formula',
              mp.get('ok') and abs(mp.get('angle', 0) - (1.5708 + math.pi)) < 0.01,
              {'map': mp, 'stale_transform': 0.75})

        # F2 Players window operations: money sync + gift, weapon gift + occupied-slot return, voice strip,
        # and the success note wording (money used to say it gave a weapon).
        host.send('add_money 1000'); time.sleep(0.8)
        h_money0 = host.state().get('money', 0); p_money0 = partner.state().get('money', 0)
        ps = partner.wait_for(lambda s: (lambda r: r is not None and r.get('money_known') and r.get('money') == h_money0)(remote_of(s, 0)),
                              'partner sees host money', timeout=12)
        r0 = remote_of(ps, 0)
        check('money_sync_to_partner', h_money0 >= 1000 and r0 is not None and r0.get('money') == h_money0,
              {'host': h_money0, 'partner_sees': r0.get('money') if r0 else None})
        host.send('players_menu 1'); host.wait_for(lambda s: s.get('players_menu'), 'players menu open', timeout=5)
        gift = host.send('players_give_money to=1 amount=250', timeout=8)
        host.wait_for(lambda s: not s.get('players_menu') or s.get('players_note') != '', 'money gift handled', timeout=5)
        h_note = host.state().get('players_note', '')
        hs2 = host.state(); ps2 = partner.state()
        check('money_gift_transfer',
              gift.get('ok') and hs2.get('money') == h_money0 - 250 and ps2.get('money') == p_money0 + 250
              and ('$250' in h_note or '250' in h_note) and ('weapon' not in h_note.lower()) and ('оружи' not in h_note.lower()),
              {'gift': gift, 'host_money': hs2.get('money'), 'partner_money': ps2.get('money'), 'note': h_note})
        # gift modal selection and voice strip state through the menu commands
        host.send('players_gift to=1 amount=10'); host.wait_for(lambda s: s.get('players_gift_to') == 1, 'players gift modal', timeout=5)
        host.send('players_voice to=1 pct=37'); time.sleep(0.2)
        vst = host.state()
        check('players_menu_gift_voice',
              vst.get('players_voice_for') == 1 and vst.get('players_voice_pct') == 37,
              {k: vst.get(k) for k in ('players_gift_to', 'players_voice_for', 'players_voice_pct')})
        host.send('players_voice to=1 pct=100'); host.send('players_menu 0')

        # Weapon gift: slot 5 Micro SMG, then slot 2 Desert Eagle; then pistol 22 into occupied slot 2 must
        # come back to the giver while partner keeps its 24.
        def give_wep(peer, w, ammo):
            peer.send(f'give_weapon {w} {ammo}'); time.sleep(0.4)
        give_wep(host, 28, 100)
        host.send('select_weapon 28'); time.sleep(0.5); h_pre = host.state()
        host.send('select_weapon 0')
        wg1 = host.send('players_give_weapon to=1 gun=28 amount=60', timeout=8)
        partner.send('select_weapon 28'); time.sleep(0.5)
        pw1 = partner.state()
        host.send('select_weapon 28'); time.sleep(0.5); hw1 = host.state()
        check('weapon_gift_transfer',
              wg1.get('ok') and pw1.get('weapon_type') == 28 and pw1.get('weapon_ammo', 0) > 0
              and hw1.get('weapon_type') == 28 and hw1.get('weapon_ammo', 0) < h_pre.get('weapon_ammo', 0),
              {'gift': wg1, 'pre_host_ammo': h_pre.get('weapon_ammo'),
               'partner': {k: pw1.get(k) for k in ('weapon_type', 'weapon_ammo')},
               'host': {k: hw1.get(k) for k in ('weapon_type', 'weapon_ammo')}})
        host.send('select_weapon 0')
        give_wep(host, 24, 100)
        host.send('select_weapon 24'); time.sleep(0.4); h_pre2 = host.state(); host.send('select_weapon 0')
        wg2 = host.send('players_give_weapon to=1 gun=24 amount=30', timeout=8)
        partner.send('select_weapon 24'); time.sleep(0.5); pw2 = partner.state()
        host.send('select_weapon 24'); time.sleep(0.5); hw2 = host.state()
        check('weapon_gift_second_slot',
              wg2.get('ok') and pw2.get('weapon_type') == 24 and pw2.get('weapon_ammo', 0) > 0
              and hw2.get('weapon_type') == 24 and hw2.get('weapon_ammo', 0) < h_pre2.get('weapon_ammo', 0),
              {'gift': wg2, 'pre_host_ammo': h_pre2.get('weapon_ammo'),
               'partner': {k: pw2.get(k) for k in ('weapon_type', 'weapon_ammo')},
               'host': {k: hw2.get(k) for k in ('weapon_type', 'weapon_ammo')}})
        host.send('select_weapon 0')
        # partner slot 2 now holds 24; host holds 22 in its own slot 2: the gift must come back to the host
        give_wep(host, 22, 80)
        host.send('select_weapon 22'); time.sleep(0.4); h_pre3 = host.state(); host.send('select_weapon 0')
        wg3 = host.send('players_give_weapon to=1 gun=22 amount=40', timeout=8)
        time.sleep(1.2)
        partner.send('select_weapon 24'); time.sleep(0.4); pw3 = partner.state()
        host.send('select_weapon 22'); time.sleep(0.4); hw3 = host.state()
        check('weapon_gift_occupied_slot_return',
              wg3.get('ok') and pw3.get('weapon_type') == 24 and pw3.get('weapon_ammo', 0) >= pw2.get('weapon_ammo', 0)
              and hw3.get('weapon_type') == 22 and hw3.get('weapon_ammo', 0) >= h_pre3.get('weapon_ammo', 0),
              {'gift': wg3, 'pre_host_ammo': h_pre3.get('weapon_ammo'),
               'partner': {k: pw3.get(k) for k in ('weapon_type', 'weapon_ammo')},
               'host': {k: hw3.get(k) for k in ('weapon_type', 'weapon_ammo')}})
        host.send('select_weapon 0'); partner.send('select_weapon 0'); host.send('players_menu 0')

        # Health state on the host replica.
        host.send('set_health 77')
        ps = partner.wait_for(lambda s: (lambda r: r is not None and 60 <= r.get('health', 0) <= 95)(remote_of(s, 0)),
                              'partner sees host health', timeout=15)
        rc = remote_of(ps, 0)
        check('health_sync', rc is not None and 60 <= rc.get('health', 0) <= 95, rc.get('health') if rc else None)

        # A remote weapon draws the weapon icon from its model's TXD (TxdDef.pTxd at the x64 stride): joining a server
        # with a host holding a weapon used to crash in RwTexDictionaryFindHashNamedTexture.
        host.send('give_weapon 22 100'); host.send('select_weapon 22')
        time.sleep(2.0)
        check('host_weapon_icon_no_crash', host.alive and partner.alive and not host.crash_new() and not partner.crash_new())
        host.send('select_weapon 0')

        # Vehicle spawned on the host appears as a copy on the partner near the same spot.
        hx, hy, hz = h1['x'] + 4.0, h1['y'], 13.5
        v = host.send(f'spawn_vehicle 411 {hx} {hy} {hz} 0', timeout=15.0)
        check('host_spawn_vehicle_pair', v.get('ok') and v.get('handle', -1) >= 0, v)
        partner.wait_for(lambda s: True, 'settle', timeout=1)
        deadline = time.time() + 30
        fv = {'count': 0}
        while time.time() < deadline:
            fv = partner.send(f'find_vehicle 411 {hx} {hy} 15', timeout=10.0)
            if fv.get('count', 0) >= 1:
                break
            time.sleep(0.4)
        check('vehicle_sync_copy', fv.get('count', 0) >= 1, fv)

        # Pickup created on the host reaches the partner.
        before = partner.state().get('pickup_count', 0)
        pk = host.send(f'spawn_pickup_health {h1["x"] + 2.0} {h1["y"] + 2.0} {hz}', timeout=15.0)
        check('host_spawn_pickup_pair', pk.get('ok') and pk.get('handle', -1) >= 0, pk)
        try:
            partner.wait_for(lambda s: s.get('pickup_count', 0) > before, 'partner gains pickup copy', timeout=15)
            check('pickup_sync', True, {'before': before, 'after': partner.state().get('pickup_count')})
        except Exception as e:
            check('pickup_sync', False, repr(e))

        # Chat in both directions is delivered through the server.
        tag = stamp[-6:]
        partner.send(f'chat pair-ping-{tag}')
        deadline = time.time() + 10
        host_seen = False
        while time.time() < deadline:
            txt = (host.game_dir / 'coop' / 'coop.log').read_text(encoding='utf-8', errors='ignore')
            if f'pair-ping-{tag}' in txt:
                host_seen = True
                break
            time.sleep(0.3)
        check('chat_partner_to_host', host_seen)
        host.send(f'chat pair-pong-{tag}')
        deadline = time.time() + 10
        part_seen = False
        while time.time() < deadline:
            txt = (partner.game_dir / 'coop' / 'coop.log').read_text(encoding='utf-8', errors='ignore')
            if f'pair-pong-{tag}' in txt:
                part_seen = True
                break
            time.sleep(0.3)
        check('chat_host_to_partner', part_seen)

        # UI overlays in the paired world.
        host.send('connect_menu 1'); host.wait_for(lambda s: s.get('connect_menu'), 'connect menu', timeout=5)
        host.send('connect_menu 0'); host.wait_for(lambda s: not s.get('connect_menu'), 'connect menu off', timeout=5)
        check('overlay_menu_pair', True)

        try:
            shot_p = partner.screenshot(f'{stamp}_partner.bmp', overlay=True, scale=2, timeout=6.0)
            report['screenshot_partner_stats'] = bmp_stats(shot_p)
            check('partner_screenshot_nonblank', report['screenshot_partner_stats']['stdev'] > 4, report['screenshot_partner_stats'])
        except Exception as e:
            report['screenshot_partner_error'] = repr(e)

        # Layout/ABI regression: TagDesc is 16 bytes on x64 (pointer 0, alpha 8), not the legacy 8-byte stride.
        # Two tag descriptors per side exercise both the first and second slot (the old stride crashed on slot 1).
        hst = host.state()
        tpts = [(hst.get('x', 2495.0) + 8.0, hst.get('y', -1665.0) + 2.0, 13.5),
                (hst.get('x', 2495.0) + 10.0, hst.get('y', -1665.0) + 2.0, 13.5)]
        ho, po = [], []
        for tx, ty, tz in tpts:
            r = host.send(f'spawn_object 1484 {tx:.2f} {ty:.2f} {tz:.2f}', timeout=15.0)
            ho.append(r.get('handle', -1))
            r = partner.send(f'spawn_object 1484 {tx:.2f} {ty:.2f} {tz:.2f}', timeout=15.0)
            po.append(r.get('handle', -1))
        check('tag_objects_spawned', all(h >= 0 for h in ho) and all(p >= 0 for p in po), {'host': ho, 'partner': po})
        for i in range(2):
            host.send(f'tag_set {i} {ho[i]} 255')
            partner.send(f'tag_set {i} {po[i]} 0')
        htags = [host.send(f'tag_get {i}') for i in range(2)]
        ptags0 = [partner.send(f'tag_get {i}') for i in range(2)]
        check('tag_layout_preconditions',
              all(t.get('bound') and t.get('alpha') == 255 for t in htags)
              and all(t.get('bound') and t.get('alpha') == 0 for t in ptags0), {'host': htags, 'partner': ptags0})
        sent = host.send('tag_send_state')
        ptags = []
        deadline = time.time() + 15
        while time.time() < deadline:
            ptags = [partner.send(f'tag_get {i}') for i in range(2)]
            if all(t.get('alpha') == 255 for t in ptags):
                break
            time.sleep(0.25)
        check('tag_state_sync_layout',
              sent.get('ok') and all(t.get('alpha') == 255 for t in ptags)
              and host.alive and partner.alive and not host.crash_new() and not partner.crash_new(),
              {'sent': sent, 'host_after': [host.send(f'tag_get {i}') for i in range(2)],
               'partner_after': ptags})

        # ABI regression: remote rocket explosions create ground fires through CFireManager::StartFire(CVector,...),
        # which passes CVector by value on Windows x64. Repeat enough times to hit the remote fire path.
        hst = host.state()
        ex, ey, ez = hst.get('x', 2495.0) + 3.0, hst.get('y', -1665.0), hst.get('z', 13.4) + 0.5
        ex_results = []
        for i in range(8):
            ex_results.append(host.send(f'explosion {ex + i * 0.7:.2f} {ey:.2f} {ez:.2f} 2', timeout=10.0))
            time.sleep(0.3)
        time.sleep(2.0)
        hs_after = host.state(); ps_after = partner.state()
        check('remote_rocket_explosion_fire_abi',
              all(r.get('ok') for r in ex_results) and host.alive and partner.alive
              and not host.crash_new() and not partner.crash_new()
              and hs_after.get('player_ready') and ps_after.get('player_ready')
              and hs_after.get('online') and ps_after.get('online'),
              {'explosions': len(ex_results), 'host_alive': host.alive, 'partner_alive': partner.alive,
               'host_ready': hs_after.get('player_ready'), 'partner_ready': ps_after.get('player_ready')})

        # Host save transfer regression (tags from the host's world save to the partner): set a
        # real host tag alpha, let the server ask the host for a fresh snapshot and have the partner
        # leave/rejoin so it loads that save through C_WORLD_*/S_WORLD_* -> LoadHostWorld ->
        # save::Check -> GenericLoad. The old TagDesc stride bug crashed the partner on this path.
        host.send(f'tag_set 0 {ho[0]} 55')
        htag = host.send('tag_get 0', timeout=5.0)
        check('host_tag_state_for_save_transfer', htag.get('bound') and htag.get('alpha') == 55, htag)
        partner.send('leave')
        partner.wait_for(lambda s: not s.get('online') and not s.get('in_coop'), 'partner left before world reload', timeout=15)
        time.sleep(0.8)
        partner.send('join 127.0.0.1 7788')
        partner.wait_for(lambda s: s.get('online') and s.get('in_coop'), 'partner rejoined for world transfer', timeout=60)
        loaded_tag = None; pworld = None
        deadline = time.time() + 90
        while time.time() < deadline:
            if partner.crash_new() or not partner.alive:
                break
            pworld = partner.state()
            if pworld.get('in_host_world') and pworld.get('in_shared_world'):
                t0 = partner.send('tag_get 0', timeout=5.0)
                if t0.get('bound') and t0.get('alpha') == 55:
                    loaded_tag = t0
                    break
            time.sleep(0.5)
        check('save_transfer_partner_tag_layout',
              loaded_tag is not None and loaded_tag.get('alpha') == 55 and partner.alive and not partner.crash_new()
              and host.alive and not host.crash_new(),
              {'tag0': loaded_tag, 'host_tag': htag, 'phase': pworld.get('flow_phase') if pworld else None,
               'partner_online': pworld.get('online') if pworld else None})

        final_h = host.state(); final_p = partner.state()
        report['final_host'] = final_h; report['final_partner'] = final_p
        check('pair_still_connected', final_h.get('peers', 0) >= 1 and final_p.get('peers', 0) >= 1 and final_h.get('online') and final_p.get('online'))
        check('no_crash_logs', not host.crash_new() and not partner.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        for cl in (host, partner):
            if cl is not None:
                cr = crash_report_for(cl)
                if cr:
                    report[f'{cl.name}_crash'] = cr
                    log(f'[pair] {cl.name} CRASH SYMBOLS: ' + '; '.join(cr.get('symbols', [])), run_dir / 'run.log')
        log(f'[pair] SCENARIO FAILED: {e!r}', run_dir / 'run.log')
        raise
    finally:
        if host is not None: report['coverage_host'] = host.coverage()
        if partner is not None: report['coverage_partner'] = partner.coverage()
        if host is not None: host.stop()
        if partner is not None: partner.stop()
        rp = write_report(run_dir, 'feature_paired', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_reconnect(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_reconnect'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    host = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    partner = TestClient('partner', Path(args.partner), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'reconnect', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        log(f'[reconnect] CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''), run_dir / 'run.log')
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        host.start(); host.wait_ping(timeout=90)
        hs = host.wait_for(lambda st: st.get('player_ready') and st.get('in_coop'), 'host online', timeout=120)
        partner.start(); partner.wait_ping(timeout=90)
        ps = partner.wait_for(lambda st: st.get('online') and st.get('in_coop'), 'partner online', timeout=90)
        host.wait_for(lambda st: st.get('peers', 0) >= 1, 'host sees partner', timeout=60)
        partner.wait_for(lambda st: st.get('peers', 0) >= 1, 'partner sees host', timeout=60)
        check('initial_join', hs.get('in_coop') and ps.get('online') and partner.state().get('peers', 0) >= 1,
              {'host_peers': host.state().get('peers'), 'partner_peers': partner.state().get('peers')})

        leave = partner.send('leave')
        check('leave_command', leave.get('ok'), leave)
        partner.wait_for(lambda st: not st.get('online') and not st.get('in_coop'), 'partner offline after leave', timeout=15)
        host.wait_for(lambda st: st.get('peers', 0) == 0, 'host sees partner leave', timeout=30)
        check('partner_left_cleanly', host.state().get('in_coop') and not partner.state().get('online'),
              {'host_peers': host.state().get('peers'), 'partner_online': partner.state().get('online')})

        rejoin = partner.send('join 127.0.0.1 7788')
        check('join_command', rejoin.get('ok'), rejoin)
        ps = partner.wait_for(lambda st: st.get('online') and st.get('in_coop') and st.get('peers', 0) >= 1,
                              'partner reconnected', timeout=60)
        hs = host.wait_for(lambda st: st.get('online') and st.get('in_coop') and st.get('peers', 0) >= 1,
                           'host sees reconnected partner', timeout=30)
        check('partner_reconnected', ps.get('online') and hs.get('peers', 0) >= 1,
              {'host_peers': hs.get('peers'), 'partner_peers': ps.get('peers'), 'partner_id': ps.get('my_id')})
        check('no_crash_logs', not host.crash_new() and not partner.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        for cl in (host, partner):
            cr = crash_report_for(cl)
            if cr:
                report[f'{cl.name}_crash'] = cr
                log(f'[reconnect] {cl.name} CRASH SYMBOLS: ' + '; '.join(cr.get('symbols', [])), run_dir / 'run.log')
        log(f'[reconnect] SCENARIO FAILED: {e!r}', run_dir / 'run.log')
        raise
    finally:
        report['coverage_host'] = host.coverage()
        report['coverage_partner'] = partner.coverage()
        host.stop(); partner.stop()
        rp = write_report(run_dir, 'reconnect', report)
        log(f'report: {rp}', run_dir / 'run.log')


@contextlib.contextmanager
def ini_overrides(path: Path, updates: dict):
    """Temporarily changes simple key = value lines in a coop.ini, restoring the exact file afterwards."""
    original = path.read_text(encoding='utf-8') if path.exists() else None
    try:
        if original is not None:
            text = original
            for key, value in updates.items():
                pat = re.compile(rf'(?m)^(\s*{re.escape(key)}\s*=\s*)[^\r\n]*')
                text = pat.sub(lambda m: m.group(1) + str(value), text, count=1)
            path.write_text(text, encoding='utf-8')
        yield
    finally:
        if original is not None:
            path.write_text(original, encoding='utf-8')


def _cross_pair(args, run_dir, report, check, label, host_dir, host_legacy, partner_dir, partner_legacy,
                host_port, patch_partner):
    host = TestClient(f'{label}_host', host_dir, build := Path(args.dll if not host_legacy else args.legacy_dll),
                      Path(args.injector), run_dir, legacy=host_legacy)
    partner = TestClient(f'{label}_partner', partner_dir,
                         Path(args.legacy_dll if partner_legacy else args.dll), Path(args.injector), run_dir,
                         legacy=partner_legacy)
    try:
        partner_ini = partner_dir / 'coop' / 'coop.ini'
        with ini_overrides(partner_ini, patch_partner):
            host.start(); host.wait_ping(timeout=120)
            hs = host.wait_for(lambda st: st.get('player_ready') and st.get('in_coop'), f'{label} host online', timeout=180)
            check(f'{label}_host_online', hs.get('in_coop'), {k: hs.get(k) for k in ('my_id', 'peers', 'online')})
            clear_prologue(host)
            host.wait_for(lambda st: st.get('in_host_world'), f'{label} host world flow', timeout=30)
            partner.start(); partner.wait_ping(timeout=120)
            ps = partner.wait_for(lambda st: st.get('online') and st.get('in_coop'), f'{label} partner online', timeout=90)
            check(f'{label}_partner_online', ps.get('online') and ps.get('in_coop'),
                  {k: ps.get(k) for k in ('my_id', 'peers', 'online')})
            deadline = time.time() + 90
            last = None
            while time.time() < deadline:
                last = partner.state()
                if last.get('in_shared_world') and last.get('in_host_world') and last.get('player_ready'):
                    break
                if last.get('can_load_anyway'):
                    partner.send('load_anyway', timeout=10.0)
                time.sleep(1.0)
            else:
                raise TimeoutError(f'{label} partner did not reach shared world: {last}')
            check(f'{label}_shared_world', True, {k: last.get(k) for k in ('flow_phase', 'in_shared_world', 'x', 'y')})
            hp = [2495.0, -1665.0, 13.5]
            pp = [2497.0, -1665.0, 13.5]
            host.send(f'teleport {hp[0]} {hp[1]} {hp[2]}')
            partner.send(f'teleport {pp[0]} {pp[1]} {pp[2]}')
            hs = host.wait_for(lambda st: len(st.get('remote', [])) >= 1, f'{label} host remote copy', timeout=20)
            ps = partner.wait_for(lambda st: len(st.get('remote', [])) >= 1, f'{label} partner remote copy', timeout=20)
            check(f'{label}_remote_copies', len(hs.get('remote', [])) >= 1 and len(ps.get('remote', [])) >= 1,
                  {'host_remote': hs.get('remote'), 'partner_remote': ps.get('remote')})
            tag = f'{label}-{run_dir.name[-6:]}'
            partner.send(f'chat {tag}')
            deadline = time.time() + 12
            host_seen = False
            while time.time() < deadline:
                if tag in (host_dir / 'coop' / 'coop.log').read_text(encoding='utf-8', errors='ignore'):
                    host_seen = True; break
                time.sleep(0.3)
            check(f'{label}_chat_partner_to_host', host_seen, tag)
            host.send(f'chat {tag}-reply')
            deadline = time.time() + 12
            partner_seen = False
            while time.time() < deadline:
                if f'{tag}-reply' in (partner_dir / 'coop' / 'coop.log').read_text(encoding='utf-8', errors='ignore'):
                    partner_seen = True; break
                time.sleep(0.3)
            check(f'{label}_chat_host_to_partner', partner_seen, tag)
            check(f'{label}_no_crash_logs', not host.crash_new() and not partner.crash_new())
            report[f'{label}_coverage_host'] = host.coverage()
            report[f'{label}_coverage_partner'] = partner.coverage()
    finally:
        partner.stop(); host.stop()
        kill_workspace_games()


def run_cross_target(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_cross_target'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    report = {'scenario': 'cross_target', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        log(f'[cross] CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''), run_dir / 'run.log')
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        # sa_modern host + legacy 1.0 US partner
        _cross_pair(args, run_dir, report, check, 'modern_host_legacy_partner',
                    Path(args.host), False, Path(args.legacy_dir), True, 7788,
                    {'mode': 'join', 'host': '127.0.0.1', 'port': 7788, 'load_slot': 0})
        # legacy 1.0 US host + sa_modern partner
        _cross_pair(args, run_dir, report, check, 'legacy_host_modern_partner',
                    Path(args.legacy_dir), True, Path(args.partner), False, 7790,
                    {'mode': 'join', 'host': '127.0.0.1', 'port': 7790, 'load_slot': 0})
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        log(f'[cross] SCENARIO FAILED: {e!r}', run_dir / 'run.log')
        raise
    finally:
        rp = write_report(run_dir, 'cross_target', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_mission_playthrough(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_mission_playthrough'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'mission_playthrough', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start(); c.wait_ping(timeout=90)
        c.wait_for(lambda s: s.get('player_ready'), 'player ready', timeout=120)
        clear_prologue(c)
        home = [2495.0, -1665.0, 13.5]
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        r = c.send('start_script_probe')
        check('mission_script_started', r.get('ok') and r.get('started'), r)
        st = c.wait_for(lambda s: s.get('probe_script_active'), 'probe script active', timeout=5)
        check('mission_script_in_active_list', st.get('probe_script_active'))
        deadline = time.time() + 8
        spawned = {'count': 0}
        while time.time() < deadline:
            spawned = c.send('find_vehicle 541 2505 -1660 15')
            if spawned.get('count', 0) >= 1:
                break
            time.sleep(0.25)
        check('mission_script_spawned_car', spawned.get('count', 0) >= 1, spawned)
        deadline = time.time() + 8
        gone = None
        while time.time() < deadline:
            st = c.state()
            if not st.get('probe_script_active'):
                gone = st
                break
            time.sleep(0.25)
        check('mission_script_terminated', gone is not None and not gone.get('probe_script_active'))
        time.sleep(0.3)
        after = c.send('find_vehicle 541 2505 -1660 15')
        check('mission_script_deleted_car', after.get('count', 0) == 0, after)
        check('mission_playthrough_no_crash', c.alive and not c.crash_new())
        report['final_state'] = c.state()
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'mission_playthrough', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_cutscene_skin(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_cutscene_skin'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'cutscene_skin', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start(); c.wait_ping(timeout=90)
        c.wait_for(lambda st: st.get('player_ready'), 'player ready', timeout=120)
        clear_prologue(c)
        skin = c.send('set_skin 12')
        check('skin_applied', skin.get('ok') and skin.get('set'), skin)
        log_path = c.game_dir / 'coop' / 'coop.log'
        before = log_path.stat().st_size if log_path.exists() else 0
        load = c.send('load_cutscene bcesar2')
        check('cutscene_load_requested', load.get('ok'), load)
        deadline = time.time() + 25
        bound = False
        while time.time() < deadline:
            if c.crash_new():
                break
            if log_path.exists():
                with log_path.open('rb') as f:
                    f.seek(before)
                    text = f.read().decode('utf-8', errors='ignore')
                if 'animation bound to the skin' in text or 'its CJ made of the skin' in text:
                    bound = True
                    break
            time.sleep(0.4)
        check('cutscene_cj_uses_skin', bound, 'see host_coop.log for cutscene binding lines')
        check('cutscene_no_crash', c.alive and not c.crash_new())
        start = c.send('start_cutscene')
        check('cutscene_start_requested', start.get('ok'), start)
        time.sleep(1.5)
        st = c.state()
        check('cutscene_running_no_crash', c.alive and st.get('player_ready') and not c.crash_new(),
              {k: st.get(k) for k in ('player_ready', 'in_coop', 'game_state')})
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'cutscene_skin', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_legacy_features(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_legacy_features'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('legacy', Path(args.legacy_dir), Path(args.legacy_dll), Path(args.injector), run_dir, legacy=True)
    report = {'scenario': 'legacy_features', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'[legacy-feat] CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start(); c.wait_ping(timeout=120)
        st = c.wait_for(lambda s: s.get('player_ready') and s.get('in_coop'), 'legacy ready', timeout=180)
        check('legacy_ready', st.get('player_ready') and st.get('game_state') == 9, {k: st.get(k) for k in ('game_state', 'player_ready', 'in_coop')})
        clear_prologue(c)
        st = c.state()
        check('legacy_clean_state', not st.get('in_prologue') and not st.get('on_mission'), {k: st.get(k) for k in ('in_prologue', 'on_mission')})
        home = [2495.0, -1665.0, 13.5]
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        c.wait_for(lambda s: math.hypot(s['x'] - home[0], s['y'] - home[1]) < 12, 'legacy teleport', timeout=15)
        c.send('set_heading 90'); time.sleep(0.4)
        check('legacy_heading', abs(c.state().get('heading', 0) - 1.571) < 0.2, c.state().get('heading'))
        c.send('give_weapon 24 900'); c.send('select_weapon 24')
        st = c.wait_for(lambda s: s.get('weapon_type') == 24, 'legacy weapon', timeout=10)
        check('legacy_weapon', st.get('weapon_type') == 24 and st.get('weapon_ammo', 0) >= 900, {k: st.get(k) for k in ('weapon_type', 'weapon_ammo')})
        ped = c.send('spawn_ped 4 12 2500 -1665 13.5', timeout=15.0)
        ph = ped.get('handle', -1)
        check('legacy_spawn_ped', ped.get('ok') and ph >= 0, ped)
        pi = c.send(f'ped_info {ph}')
        check('legacy_ped_info', pi.get('ok') and pi.get('data', {}).get('health', 0) > 0, pi.get('data'))
        c.send(f'delete_ped {ph}')
        obj = c.send('spawn_object 1484 2498 -1665 13.5', timeout=15.0)
        oh = obj.get('handle', -1)
        check('legacy_spawn_object', obj.get('ok') and oh >= 0, obj)
        c.send(f'delete_object {oh}')
        c.send('chat_open'); time.sleep(0.2); check('legacy_chat_open', c.state().get('chat_open'))
        c.send('chat_close'); time.sleep(0.2); check('legacy_chat_close', not c.state().get('chat_open'))
        c.send('connect_menu 1'); c.wait_for(lambda s: s.get('connect_menu'), 'legacy connect menu', timeout=5)
        c.send('connect_menu 0'); c.wait_for(lambda s: not s.get('connect_menu'), 'legacy connect menu off', timeout=5)
        check('legacy_connect_menu', True)
        snap = c.send('save_snapshot', timeout=90.0)
        check('legacy_save_snapshot', snap.get('ok') and snap.get('saved') and snap.get('bytes', 0) > 1024, snap)
        sl = c.send('save_slot slot=6', timeout=90.0)
        check('legacy_save_slot', sl.get('saved') and sl.get('wrote') and sl.get('bytes', 0) > 1024, sl)
        ld = c.send('load_save slot=6', timeout=15.0)
        check('legacy_load_save_accepted', ld.get('ok') and ld.get('result'), ld)
        st = c.wait_for(lambda s: s.get('player_ready') and not s.get('in_prologue'), 'legacy loaded world', timeout=90)
        time.sleep(1.0)
        st = c.state()
        check('legacy_loaded_playable', st.get('player_ready') and st.get('game_state') == 9 and abs(st.get('x', 0) - home[0]) < 30,
              {k: st.get(k) for k in ('game_state', 'player_ready', 'x', 'y', 'z')})
        c.send('pad_reset'); time.sleep(0.2); p0 = c.state()
        c.send('pad_set LeftStickY=255'); time.sleep(1.1); c.send('pad_clear'); time.sleep(0.3)
        p1 = c.state()
        moved = math.hypot(p1['x'] - p0['x'], p1['y'] - p0['y'])
        check('legacy_pad_after_load', moved > 0.4, round(moved, 2))
        shot = c.screenshot(f'{stamp}_legacy_features.bmp', overlay=True, scale=2, timeout=8)
        stats = bmp_stats(shot)
        check('legacy_overlay_screenshot', stats['width'] >= 320 and stats['height'] >= 240 and stats['stdev'] > 4, stats)
        check('legacy_no_crash_logs', c.alive and not c.crash_new())
        report['final_state'] = c.state()
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'legacy_features', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_save_load(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_save_load'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'save_load', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start(); c.wait_ping(timeout=90)
        c.wait_for(lambda s: s.get('player_ready'), 'player ready', timeout=120)
        clear_prologue(c)
        home = [2495.0, -1665.0, 13.5]
        c.send(f'teleport {home[0]} {home[1]} {home[2]}'); time.sleep(1.0)
        c.send('set_health 100')
        saved = c.send('save_slot slot=6', timeout=90.0)
        check('save_world_to_slot', saved.get('saved') and saved.get('wrote') and saved.get('bytes', 0) > 1024, saved)
        loaded = c.send('load_save slot=6', timeout=15.0)
        check('load_save_accepted', loaded.get('ok') and loaded.get('result'), loaded)
        st = c.wait_for(lambda s: s.get('player_ready') and not s.get('in_prologue'), 'loaded world ready', timeout=90)
        time.sleep(1.5)
        st = c.state()
        check('loaded_world_playable', st.get('player_ready') and st.get('game_state') == 9,
              {k: st.get(k) for k in ('game_state', 'player_ready', 'health', 'x', 'y', 'z', 'fade_status')})
        check('loaded_near_saved_position', abs(st.get('x', 0) - home[0]) < 30 and abs(st.get('y', 0) - home[1]) < 30,
              [round(st.get('x', 0), 2), round(st.get('y', 0), 2), round(st.get('z', 0), 2)])
        c.send('pad_reset'); time.sleep(0.2)
        p0 = c.state()
        c.send('pad_set LeftStickY=255'); time.sleep(1.1); c.send('pad_clear'); time.sleep(0.3)
        p1 = c.state()
        moved = math.hypot(p1['x'] - p0['x'], p1['y'] - p0['y'])
        check('pad_moves_after_load', moved > 0.4, round(moved, 2))
        snap = c.send('save_snapshot', timeout=90.0)
        check('world_snapshots_after_load', snap.get('ok') and snap.get('saved') and snap.get('bytes', 0) > 1024, snap)

        # Save format boundary: decompose the PC save, validate a semantic variant with the real
        # save::Check and load it (money, tag alpha, clock, radio news banter, script base), then
        # prove hostile out-of-bounds values are rejected before the game reads them.
        slot_path = Path(saved['path'])
        base_save = slot_path.read_bytes()
        w = savefmt.parse_walk(base_save)
        def sf_off(bi, name):
            return next(f['offset'] for b in w.blocks if b['index'] == bi for f in b['fields'] if f['name'] == name)
        valid = bytearray(base_save)
        struct.pack_into('<i', valid, sf_off(15, 'score'), 123456)
        struct.pack_into('<B', valid, sf_off(20, 'tag[0].alpha'), 55)
        struct.pack_into('<B', valid, sf_off(0, 'GameClockHours'), 12)
        struct.pack_into('<B', valid, sf_off(26, 'radio.specialDJBanterPending'), 2)
        struct.pack_into('<B', valid, sf_off(26, 'radio.specialDJBanterIndex'), 0)
        struct.pack_into('<I', valid, sf_off(1, 'script[0].base'), 0xA49960 + 60055)
        savefmt.fix_checksum(valid)
        vpath = run_dir / 'save_valid_semantic.b'
        vpath.write_bytes(valid)
        chk = c.send(f'save_check {vpath.as_posix()}', timeout=10.0)
        check('save_check_script_space_base',
              chk.get('ok') and chk.get('accepted') and chk.get('script_space_at') == 0xA49960,
              {k: chk.get(k) for k in ('accepted', 'why', 'script_space_at', 'var_space')})
        slot_path.write_bytes(valid)
        ld2 = c.send('load_save slot=6', timeout=15.0)
        check('save_semantic_variant_load_accepted', ld2.get('ok') and ld2.get('result'), ld2)
        c.wait_for(lambda s: s.get('player_ready') and not s.get('in_prologue'), 'semantic save loaded', timeout=90)
        time.sleep(0.8)
        st_sem = c.state()
        tag0 = c.send('tag_get 0')
        check('save_semantic_valid_load',
              st_sem.get('money') == 123456 and tag0.get('alpha') == 55 and c.alive and not c.crash_new(),
              {'money': st_sem.get('money'), 'tag0': tag0})
        # hostile save mutations: each must be refused by coop::save::Check (checksum fixed so only
        # the semantic validator can reject them)
        hostile = []
        def hostile_case(name, changes):
            m = bytearray(base_save)
            for off, raw in changes: m[off:off + len(raw)] = raw
            savefmt.fix_checksum(m)
            q = run_dir / f'save_hostile_{name}.b'
            q.write_bytes(m)
            r = c.send(f'save_check {q.as_posix()}', timeout=10.0)
            hostile.append({'name': name, 'accepted': r.get('accepted'), 'why': r.get('why')})
            return r
        rad_display = sf_off(9, 'radar[0].display_type')
        rad_pool = sf_off(9, 'radar[0].poolIndex')
        hostile_cases = [
            ('waypoint_blip', [(sf_off(0, 'waypoint_blip'), struct.pack('<i', 999))]),
            ('script_base', [(sf_off(1, 'script[0].base'), struct.pack('<I', 0x1234))]),
            ('collected_pickup_index', [(sf_off(6, 'collected_pickup_index'), struct.pack('<H', 20))]),
            ('radar_sprite', [(sf_off(9, 'radar[0].sprite'), struct.pack('<b', 64))]),
            ('radar_tracking_car', [(rad_display, bytes([(1 << 2) | 1])), (rad_display - 1, bytes([0x07]))]),
            ('radar_pickup_pool', [(rad_pool, struct.pack('<i', 0xFFFF)), (rad_display, bytes([(7 << 2)]))]),
            ('tag_count', [(sf_off(20, 'tag_count'), struct.pack('<I', 99))]),
            ('radio_news_index', [(sf_off(26, 'radio.specialDJBanterPending'), bytes([2])),
                                  (sf_off(26, 'radio.specialDJBanterIndex'), bytes([100]))]),
        ]
        for nm, changes in hostile_cases:
            hostile_case(nm, changes)
        check('save_check_rejects_hostile_fields',
              c.alive and not c.crash_new() and all(h['accepted'] is False and h['why'] for h in hostile),
              hostile)

        # Partner profile boundary (C_PROFILE_SAVE/S_PROFILE): capture the real profile, apply a valid
        # money variant, then malformed variants must be rejected without changing state.
        prof_path = run_dir / 'profile_captured.bin'
        cap = c.send(f'profile_capture {prof_path.as_posix()}', timeout=10.0)
        pbase = prof_path.read_bytes() if cap.get('ok') else b''
        pp = profilefmt.parse(pbase) if pbase else None
        check('profile_capture_valid', cap.get('ok') and pp is not None and len(pbase) > 100, cap)
        def pf_off(name):
            return next(f['offset'] for f in pp.fields if f['name'] == name)
        pm = bytearray(pbase); struct.pack_into('<i', pm, pf_off('money'), 777)
        pfile = run_dir / 'profile_valid_money.bin'; pfile.write_bytes(pm)
        pa = c.send(f'profile_apply {pfile.as_posix()}', timeout=15.0)
        stp = c.state()
        check('profile_accepts_valid_variant', pa.get('ok') and stp.get('money') == 777 and c.alive and not c.crash_new(),
              {'apply': pa, 'money': stp.get('money')})
        prof_hostile = []
        p_cases = [
            ('magic', [(0, struct.pack('<I', 0x12345678))]),
            ('version', [(4, struct.pack('<H', 7))]),
            ('weapon_count', [(pf_off('weapon_count'), bytes([14]))]),
            ('stat_nan', [(pf_off('statFloat[0]'), struct.pack('<f', float('nan')))]),
            ('body_clothes', [(pf_off('clothes_model[0]'), struct.pack('<I', 0xDEADBEEF))]),
            ('fat_inf', [(pf_off('clothes_fat'), struct.pack('<f', float('inf')))]),
            ('side_count', [(pf_off('side_globals_count'), struct.pack('<H', 4097))]),
        ]
        for nm, changes in p_cases:
            m = bytearray(pbase)
            for off, raw in changes: m[off:off + len(raw)] = raw
            q = run_dir / f'profile_hostile_{nm}.bin'; q.write_bytes(m)
            r = c.send(f'profile_apply {q.as_posix()}', timeout=15.0)
            prof_hostile.append({'name': nm, 'ok': r.get('ok')})
        stp2 = c.state()
        check('profile_rejects_malformed',
              c.alive and not c.crash_new() and all(h['ok'] is False for h in prof_hostile), prof_hostile)
        check('profile_state_preserved', stp2.get('money') == 777 and c.alive and not c.crash_new(),
              {'money': stp2.get('money')})
        check('no_crash_logs', not c.crash_new())
        report['final_state'] = c.state()
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'save_load', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_fuzz_host(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_fuzz_host_s{args.seed}'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('host', Path(args.host), Path(args.dll), Path(args.injector), run_dir)
    report = {'scenario': 'fuzz_host', 'seed': args.seed, 'steps': args.steps, 'checks': [], 'actions': []}
    rng = random.Random(args.seed)

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    vehicles = []
    peds = []
    try:
        c.start(); c.wait_ping(timeout=90)
        st = c.wait_for(lambda s: s.get('player_ready'), 'player ready', timeout=120)
        clear_prologue(c)
        cx, cy, cz = 2495.0, -1665.0, 13.5
        c.send(f'teleport {cx} {cy} {cz}'); time.sleep(0.5)
        actions = ['teleport', 'spawn_vehicle', 'spawn_ped', 'give_weapon', 'pad', 'health', 'pickup', 'object', 'chat', 'menu', 'snapshot', 'gps']
        for step in range(args.steps):
            act = rng.choice(actions)
            detail = {}
            try:
                if act == 'teleport':
                    x = rng.uniform(2350, 2550); y = rng.uniform(-1800, -1600)
                    r = c.send(f'teleport {x:.1f} {y:.1f} 13.5', timeout=10.0)
                    detail = {'x': round(x, 1), 'y': round(y, 1), 'ok': r.get('ok')}
                elif act == 'spawn_vehicle':
                    model = rng.choice([400, 404, 411, 481, 492, 522, 567])
                    x = rng.uniform(2450, 2520); y = rng.uniform(-1750, -1650)
                    r = c.send(f'spawn_vehicle {model} {x:.1f} {y:.1f} 13.5 {rng.uniform(0, 359):.0f}', timeout=15.0)
                    if r.get('handle', -1) >= 0:
                        vehicles.append(r['handle'])
                        if rng.random() < 0.5:
                            c.send(f'set_vehicle_health {r["handle"]} {rng.choice([300, 800, 1000])}')
                    detail = r
                elif act == 'spawn_ped':
                    model = rng.choice([7, 9, 10, 12, 20, 23, 28, 29])
                    x = rng.uniform(2450, 2520); y = rng.uniform(-1750, -1650)
                    r = c.send(f'spawn_ped 4 {model} {x:.1f} {y:.1f} 13.5', timeout=15.0)
                    if r.get('handle', -1) >= 0:
                        peds.append(r['handle'])
                    detail = r
                elif act == 'give_weapon':
                    w = rng.choice([22, 24, 25, 29, 30, 31])
                    c.send(f'give_weapon {w} {rng.choice([100, 999])}'); c.send(f'select_weapon {w}')
                    detail = {'weapon': w}
                elif act == 'pad':
                    c.send('pad_reset')
                    vals = {k: rng.choice([-128, 128, 255]) for k in rng.sample(['LeftStickX', 'LeftStickY', 'RightStickX', 'RightStickY', 'ButtonCross', 'ButtonCircle', 'LeftShoulder1'], 2)}
                    r = c.send('pad_set ' + ' '.join(f'{k}={v}' for k, v in vals.items()))
                    time.sleep(rng.uniform(0.2, 0.6))
                    c.send('pad_clear')
                    detail = {'pad': vals, 'ok': r.get('ok')}
                elif act == 'health':
                    v = rng.randint(40, 100); r = c.send(f'set_health {v}'); detail = {'health': v, 'ok': r.get('ok')}
                elif act == 'pickup':
                    r = c.send(f'spawn_pickup_health {cx + rng.uniform(-5, 5):.1f} {cy + rng.uniform(-5, 5):.1f} 13.5', timeout=15.0)
                    detail = r
                elif act == 'object':
                    model = rng.choice([1484, 1485, 1297, 1315])
                    r = c.send(f'spawn_object {model} {cx + rng.uniform(-5, 5):.1f} {cy + rng.uniform(-5, 5):.1f} 13.5', timeout=15.0)
                    detail = r
                elif act == 'chat':
                    c.send(f'chat fuzz-{args.seed}-{step}')
                    if rng.random() < 0.5:
                        c.send('chat_open'); c.send('chat_close')
                    detail = {'ok': True}
                elif act == 'menu':
                    v = rng.choice([0, 1]); c.send(f'connect_menu {v}'); time.sleep(0.2); c.send('connect_menu 0')
                    detail = {'menu': v}
                elif act == 'snapshot':
                    r = c.send('save_snapshot', timeout=60.0); detail = r
                elif act == 'gps':
                    r = c.send(f'gps_route {cx} {cy} 13.5 {cx + rng.uniform(-300, 300):.0f} {cy + rng.uniform(-300, 300):.0f}', timeout=15.0)
                    detail = r
                if len(vehicles) > 8:
                    h = vehicles.pop(0); c.send(f'delete_vehicle {h}')
                if len(peds) > 8:
                    h = peds.pop(0); c.send(f'delete_ped {h}')
            except Exception:
                raise
            report['actions'].append({'step': step, 'action': act, 'detail': detail})
            st = c.state()
            if not st.get('player_ready') and args.strict:
                raise AssertionError(f'not player-ready after step {step} {act}')
            time.sleep(0.15)
        final = c.state()
        report['final_state'] = final
        check('fuzz_kept_running', c.alive and final.get('player_ready') and not c.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        if report.get('crash'):
            c.log('CRASH SYMBOLS: ' + '; '.join(report['crash'].get('symbols', [])))
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'fuzz_host', report)
        log(f'report: {rp}', run_dir / 'run.log')


def run_legacy_smoke(args):
    stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
    run_dir = RUNS_DIR / f'{stamp}_legacy_smoke'
    run_dir.mkdir(parents=True, exist_ok=True)
    kill_workspace_games()
    c = TestClient('legacy', Path(args.legacy_dir), Path(args.legacy_dll), Path(args.injector), run_dir, legacy=True)
    report = {'scenario': 'legacy_smoke', 'stamp': stamp, 'checks': []}

    def check(name, ok, detail=None):
        report['checks'].append({'name': name, 'ok': bool(ok), 'detail': detail})
        c.log(f'CHECK {name}: {"OK" if ok else "FAIL"}' + (f' {detail}' if detail else ''))
        if not ok:
            raise AssertionError(f'{name}: {detail}')

    try:
        c.start()
        c.wait_ping(timeout=120)
        check('legacy_driver_answers', True)
        st = c.wait_for(lambda s: s.get('player_ready') and s.get('in_coop'), 'legacy first start ready', timeout=180)
        check('legacy_game_started', st.get('player_ready') and st.get('game_state') == 9,
              {k: st.get(k) for k in ('game_state', 'player_ready', 'in_coop', 'online', 'screen_w', 'screen_h')})
        clear_prologue(c)
        st = c.state()
        check('legacy_clean_street_state', not st.get('in_prologue') and not st.get('on_mission') and st.get('controls_disabled', 1) == 0,
              {k: st.get(k) for k in ('in_prologue', 'on_mission', 'controls_disabled', 'fade_status')})
        c.wait_for(lambda s: s.get('fade_status') == 0, 'legacy fade clear', timeout=10)
        home = [2495.0, -1665.0, 13.5]
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        st = c.wait_for(lambda s: math.hypot(s['x'] - home[0], s['y'] - home[1]) < 12, 'legacy teleported', timeout=15)
        check('legacy_teleport', True, [round(st['x'], 2), round(st['y'], 2), round(st['z'], 2)])
        c.send('pad_reset'); time.sleep(0.3)
        p0 = c.state()
        c.send('pad_set LeftStickY=255'); time.sleep(1.1); c.send('pad_clear'); time.sleep(0.3)
        p1 = c.state()
        dist = math.hypot(p1['x'] - p0['x'], p1['y'] - p0['y'])
        check('legacy_pad_walk', dist > 0.4, round(dist, 2))
        c.send(f'teleport {home[0]} {home[1]} {home[2]}'); time.sleep(0.4)
        c.send('set_health 75')
        st = c.wait_for(lambda s: 60 <= s.get('health', 0) <= 90, 'legacy health set', timeout=10)
        check('legacy_health_command', 60 <= st.get('health', 0) <= 90, st.get('health'))
        c.send('set_health 100')
        c.send('give_weapon 24 999'); c.send('select_weapon 24')
        st = c.wait_for(lambda s: s.get('weapon_type') == 24, 'legacy weapon', timeout=10)
        check('legacy_weapon_commands', st.get('weapon_type') == 24, st.get('weapon_type'))
        c.send('set_health 50'); time.sleep(0.2)
        pk = c.send(f'spawn_pickup_health {home[0] + 2.0} {home[1]} {home[2]}', timeout=15.0)
        check('legacy_spawn_pickup', pk.get('ok') and pk.get('handle', -1) >= 0, pk)
        c.send(f'teleport {home[0] + 2.0} {home[1]} {home[2]}')
        st = c.wait_for(lambda s: s.get('health', 0) > 55, 'legacy pickup collected', timeout=12)
        check('legacy_pickup_collected', st.get('health', 0) > 55, st.get('health'))
        c.send(f'teleport {home[0]} {home[1]} {home[2]}'); time.sleep(0.3)
        v = c.send(f'spawn_vehicle 411 {home[0] + 4.0} {home[1]} {home[2]} 0', timeout=15.0)
        veh = v.get('handle', -1)
        check('legacy_spawn_vehicle', v.get('ok') and veh >= 0, v)
        c.send(f'warp_vehicle {veh}')
        st = c.wait_for(lambda s: s.get('in_vehicle') and s.get('veh_handle') == veh, 'legacy in vehicle', timeout=20)
        check('legacy_warp_vehicle', st.get('in_vehicle') and st.get('veh_handle') == veh, st.get('veh_handle'))
        c.send('pad_reset'); time.sleep(0.2)
        v0 = c.state()
        c.send('pad_set ButtonCross=255'); time.sleep(1.2); c.send('pad_clear'); time.sleep(0.2)
        v1 = c.state()
        vmove = math.hypot(v1.get('vx', 0) - v0.get('vx', 0), v1.get('vy', 0) - v0.get('vy', 0))
        check('legacy_drive_vehicle', vmove > 0.2 or max(v0.get('vspeed', 0), v1.get('vspeed', 0)) > 0.4, round(vmove, 2))
        c.send(f'teleport {home[0]} {home[1]} {home[2]}')
        c.wait_for(lambda s: not s.get('in_vehicle'), 'legacy out of vehicle', timeout=15)
        gp = c.send('gps_route 2495 -1665 13.5 2400 -1620', timeout=15.0)
        check('legacy_gps_route', gp.get('ok') and gp.get('nodes', 0) >= 2, gp)
        c.send('connect_menu 1'); c.wait_for(lambda s: s.get('connect_menu'), 'legacy connect menu', timeout=5)
        c.send('connect_menu 0'); c.wait_for(lambda s: not s.get('connect_menu'), 'legacy connect menu off', timeout=5)
        check('legacy_overlay_menu', True)
        shot = c.screenshot(f'{stamp}_legacy.bmp', overlay=True, scale=2, timeout=8)
        stats = bmp_stats(shot)
        check('legacy_screenshot_rendered', stats['width'] >= 320 and stats['height'] >= 240 and stats['stdev'] > 4 and stats['nonblack'] > 0.1, stats)
        final = c.state()
        report['final_state'] = final
        check('legacy_alive_final', c.alive and final.get('player_ready') and final.get('in_coop') and not c.crash_new())
        report['ok'] = True
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = crash_report_for(c)
        c.log(f'SCENARIO FAILED: {e!r}')
        if report.get('crash'):
            c.log('CRASH SYMBOLS: ' + '; '.join(report['crash'].get('symbols', [])))
        raise
    finally:
        report['coverage'] = c.coverage()
        c.stop()
        rp = write_report(run_dir, 'legacy_smoke', report)
        log(f'report: {rp}', run_dir / 'run.log')


def collect_coverage(cov_dir: Path, dll: Path):
    """Merge LLVM profile data from the run and write coverage_summary.json / coverage_export.json."""
    profraws = sorted(cov_dir.glob('*.profraw'))
    report = {'cov_dir': str(cov_dir), 'dll': str(dll), 'profraw_files': len(profraws)}
    if not profraws:
        report['ok'] = False
        report['error'] = 'no .profraw files written (was the --coverage DLL used? does the test driver flush?)'
        (cov_dir / 'coverage_summary.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
        print('coverage: no .profraw files written', flush=True)
        return
    toolchain = ROOT / 'toolchain' / 'llvm-mingw' / 'bin'
    profdata = cov_dir / 'coverage.profdata'
    export = cov_dir / 'coverage_export.json'
    r = subprocess.run([str(toolchain / 'llvm-profdata.exe'), 'merge', '-sparse'] + [str(p) for p in profraws] +
                       ['-o', str(profdata)], capture_output=True, text=True)
    if r.returncode != 0:
        report['ok'] = False
        report['error'] = (r.stdout + r.stderr)[-1000:]
    else:
        # PE/COFF DLLs carry the coverage map but not the per-function coverage records llvm-cov reads on Windows;
        # the instrumented object files do, so export from the coverage target's objects (no resource object).
        objdir = ROOT / 'build/release' / 'obj' / (dll.stem.replace('coop64_test_cov', 'client64_test_cov') + '-x64')
        objects = [str(o) for o in sorted(objdir.rglob('*.o')) if not o.name.endswith('.res.o')] if objdir.exists() else []
        target = objects if objects else [str(dll)]
        r = subprocess.run([str(toolchain / 'llvm-cov.exe'), 'export'] + target +
                           ['-instr-profile=' + str(profdata), '--summary-only'],
                           capture_output=True, text=True)
        if r.returncode != 0:
            report['ok'] = False
            report['error'] = (r.stdout + r.stderr)[-1000:]
        else:
            export.write_text(r.stdout, encoding='utf-8')
            data = json.loads(r.stdout)
            totals = data.get('data', [{}])[0].get('totals', {})
            report.update({'ok': True,
                           'lines': totals.get('lines'), 'functions': totals.get('functions'),
                           'regions': totals.get('regions'), 'instantiations': totals.get('instantiations')})
    (cov_dir / 'coverage_summary.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print('coverage report:', cov_dir / 'coverage_summary.json', flush=True)
    if report.get('ok'):
        print('coverage totals:', report.get('lines'), 'lines,', report.get('functions'), 'functions', flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('scenario', choices=['smoke-host', 'two-client', 'feature-host', 'feature-paired', 'reconnect', 'cross-target', 'save-load', 'cutscene-skin', 'mission-playthrough', 'fuzz-host', 'legacy-smoke', 'legacy-features', 'suite'])
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--steps', type=int, default=25)
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('--legacy-dir', default=str(WORKSPACE / 'test_game_legacy'))
    ap.add_argument('--legacy-dll', default=str(ROOT / 'build/release/bin/coop_test.dll'))
    ap.add_argument('--host', default=str(DEFAULT_HOST))
    ap.add_argument('--partner', default=str(DEFAULT_PARTNER))
    ap.add_argument('--injector', default=str(DEFAULT_INJECTOR))
    ap.add_argument('--dll', default=str(DEFAULT_TEST_DLL))
    ap.add_argument('--coverage', action='store_true', help='run instrumented DLL and collect LLVM coverage')
    args = ap.parse_args()
    if args.coverage:
        cov_dll = ROOT / 'build/release/bin/coop64_test_cov.dll'
        if args.dll == str(DEFAULT_TEST_DLL) and cov_dll.exists():
            args.dll = str(cov_dll)
        cov_dir = RUNS_DIR.parent / 'coverage' / datetime.now().strftime('%Y%m%d_%H%M%S')
        cov_dir.mkdir(parents=True, exist_ok=True)
        os.environ['COOP_COVERAGE_DIR'] = str(cov_dir)
        args.coverage_dir = str(cov_dir)
    if not Path(args.dll).exists():
        print(f'missing test DLL {args.dll}; run python tools/build.py client64_test')
        return 2
    if not Path(args.injector).exists():
        print(f'missing injector {args.injector}; run python tools/build.py injector64')
        return 2
    try:
        if args.scenario == 'smoke-host':
            run_smoke_host(args)
        elif args.scenario == 'two-client':
            run_two_client(args)
        elif args.scenario == 'feature-host':
            run_feature_host(args)
        elif args.scenario == 'feature-paired':
            run_feature_paired(args)
        elif args.scenario == 'reconnect':
            run_reconnect(args)
        elif args.scenario == 'cross-target':
            run_cross_target(args)
        elif args.scenario == 'save-load':
            run_save_load(args)
        elif args.scenario == 'cutscene-skin':
            run_cutscene_skin(args)
        elif args.scenario == 'mission-playthrough':
            run_mission_playthrough(args)
        elif args.scenario == 'fuzz-host':
            run_fuzz_host(args)
        elif args.scenario == 'legacy-smoke':
            run_legacy_smoke(args)
        elif args.scenario == 'legacy-features':
            run_legacy_features(args)
        elif args.scenario == 'suite':
            for name in ('smoke-host', 'feature-host', 'two-client', 'feature-paired', 'reconnect', 'cross-target', 'save-load', 'cutscene-skin', 'mission-playthrough'):
                print(f'=== scenario {name} ===', flush=True)
                if name == 'smoke-host': run_smoke_host(args)
                elif name == 'feature-host': run_feature_host(args)
                elif name == 'two-client': run_two_client(args)
                elif name == 'feature-paired': run_feature_paired(args)
                elif name == 'reconnect': run_reconnect(args)
                elif name == 'cross-target': run_cross_target(args)
                elif name == 'save-load': run_save_load(args)
                elif name == 'cutscene-skin': run_cutscene_skin(args)
                elif name == 'mission-playthrough': run_mission_playthrough(args)
            for seed in (args.seed, args.seed + 1):
                print(f'=== scenario fuzz-host seed={seed} ===', flush=True)
                args.seed = seed
                run_fuzz_host(args)
            if Path(args.legacy_dir).exists() and Path(args.legacy_dll).exists():
                print('=== scenario legacy-smoke ===', flush=True)
                run_legacy_smoke(args)
                print('=== scenario legacy-features ===', flush=True)
                run_legacy_features(args)
        return 0
    except Exception as e:
        print(f'FAILED: {e!r}', flush=True)
        return 1
    finally:
        if getattr(args, 'coverage_dir', None):
            collect_coverage(Path(args.coverage_dir), Path(args.dll))


if __name__ == '__main__':
    sys.exit(main())
