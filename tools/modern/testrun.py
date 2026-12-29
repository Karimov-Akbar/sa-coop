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
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT.parent.parent
DEFAULT_HOST = WORKSPACE / 'test_game_x64'
DEFAULT_PARTNER = WORKSPACE / 'test_game_x64_b'
DEFAULT_INJECTOR = ROOT / 'build/release/bin/SA-COOP-x64.exe'
DEFAULT_TEST_DLL = ROOT / 'build/release/bin/coop64_test.dll'
RUNS_DIR = WORKSPACE / 'scratch/testruns'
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
    cmd = (
        "Get-Process gta_sa,coop-server -ErrorAction SilentlyContinue | "
        "Where-Object { $_.Path -like 'D:\\Temp\\GTA_SA_Experiments\\*' } | Stop-Process -Force"
    )
    subprocess.run(['powershell.exe', '-NoProfile', '-Command', cmd], capture_output=True, text=True)


def crash_file(game_dir: Path) -> Path:
    return game_dir / 'coop' / 'crash.log'


def read_json_file(path: Path):
    try:
        return json.loads(path.read_text(encoding='utf-8', errors='replace'))
    except Exception:
        return None


class TestClient:
    def __init__(self, name: str, game_dir: Path, dll: Path, injector: Path, run_dir: Path):
        self.name = name
        self.game_dir = game_dir
        self.dll = dll
        self.injector = injector
        self.run_dir = run_dir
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
        target_dll = self.game_dir / self.dll.name
        if self.dll.resolve() != target_dll.resolve():
            shutil.copy2(self.dll, target_dll)
        self.dll_in_game = target_dll

    def start(self):
        self.setup()
        args = [str(self.injector), '--dll', str(self.dll_in_game), str(self.game_dir / 'gta_sa.exe')]
        self.log('launch: ' + ' '.join(args))
        self.started_at = time.time()
        self.proc = subprocess.Popen(args, cwd=str(self.game_dir))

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

    def send(self, command: str, timeout: float = 5.0):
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
        r = self.send('state', timeout=5.0)
        if not r.get('ok'):
            raise RuntimeError(f'{self.name}: state error {r}')
        return r.get('data', {})

    def wait_for(self, pred, desc: str, timeout: float = 90.0, interval: float = 0.25):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            self.tick_dialog()
            try:
                last = self.state()
                if pred(last):
                    return last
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
        check('screenshot_written', shot.exists() and shot.stat().st_size > 1000, {'path': str(shot), 'size': shot.stat().st_size})
        shot_ov = c.screenshot(f'{stamp}_overlay.bmp', overlay=True, scale=2)
        check('overlay_screenshot_written', shot_ov.exists() and shot_ov.stat().st_size > 1000, shot_ov.stat().st_size)

        final = c.state()
        report['final_state'] = final
        check('no_crash_log', not c.crash_new())
        report['ok'] = True
        report['crash'] = None
    except Exception as e:
        report['ok'] = False
        report['error'] = repr(e)
        report['crash'] = None
        if c.crash_new():
            try:
                report['crash'] = crash_file(c.game_dir).read_text(encoding='utf-8', errors='replace')[:4000]
            except Exception:
                pass
        c.log(f'SCENARIO FAILED: {e!r}')
        raise
    finally:
        c.stop()
        rp = write_report(run_dir, 'smoke_host', report)
        log(f'report: {rp}', run_dir / 'run.log')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('scenario', choices=['smoke-host'])
    ap.add_argument('--host', default=str(DEFAULT_HOST))
    ap.add_argument('--partner', default=str(DEFAULT_PARTNER))
    ap.add_argument('--injector', default=str(DEFAULT_INJECTOR))
    ap.add_argument('--dll', default=str(DEFAULT_TEST_DLL))
    args = ap.parse_args()
    if not Path(args.dll).exists():
        print(f'missing test DLL {args.dll}; run python tools/build.py client64_test')
        return 2
    if not Path(args.injector).exists():
        print(f'missing injector {args.injector}; run python tools/build.py injector64')
        return 2
    try:
        if args.scenario == 'smoke-host':
            run_smoke_host(args)
        return 0
    except Exception as e:
        print(f'FAILED: {e!r}', flush=True)
        return 1


if __name__ == '__main__':
    sys.exit(main())
