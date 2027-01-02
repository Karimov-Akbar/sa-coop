#!/usr/bin/env python3
"""End-to-end test of the launcher's sa_modern install/update path without GitHub.

Starts a local HTTP server with HTTP Range support, builds two variants of dist/SA-COOP.zip (the second removes an
obsolete file added by the first and adds a marker), creates a minimal modern game folder, and runs
`SA-COOP.exe --update-test` to exercise the same download/CRC/write/manifest/loader path as a real release update.
Then checks `--inspect` reports modern64 with the installed coop64.dll version.
"""
import http.server
import json
import os
import re
import shutil
import socketserver
import subprocess
import sys
import threading
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT.parent.parent
SCRATCH = WORKSPACE / 'scratch' / 'launcher_update_test'
LAUNCHER = ROOT / 'build/release/bin/SA-COOP.exe'
DIST_ZIP = ROOT / 'dist' / 'SA-COOP.zip'
HOST_GAME = WORKSPACE / 'test_game_x64_v050'


class RangeHandler(http.server.BaseHTTPRequestHandler):
    pkg = None

    def log_message(self, *args):
        pass

    def do_GET(self):
        path = self.pkg / Path(self.path).name
        if not path.exists():
            self.send_error(404)
            return
        data = path.read_bytes()
        total = len(data)
        rng = self.headers.get('Range')
        if rng:
            m = re.match(r'bytes=(\d+)-(\d*)', rng)
            if not m:
                self.send_error(416)
                return
            start = int(m.group(1))
            end = int(m.group(2)) if m.group(2) else total - 1
            end = min(end, total - 1)
            chunk = data[start:end + 1]
            self.send_response(206)
            self.send_header('Content-Range', f'bytes {start}-{end}/{total}')
            self.send_header('Content-Length', str(len(chunk)))
            self.end_headers()
            self.wfile.write(chunk)
            return
        self.send_response(200)
        self.send_header('Content-Length', str(total))
        self.end_headers()
        self.wfile.write(data)


def make_zip(src_zip: Path, dest: Path, add_marker: bool):
    with zipfile.ZipFile(src_zip) as src, zipfile.ZipFile(dest, 'w', zipfile.ZIP_DEFLATED) as out:
        for info in src.infolist():
            if not info.is_dir():
                out.writestr(info.filename, src.read(info.filename))
        if not add_marker:
            out.writestr('coop/old-only.txt', 'obsolete')
        else:
            out.writestr('coop/update-marker.txt', 'updated')


def main():
    if not LAUNCHER.exists():
        print(f'missing launcher: {LAUNCHER}')
        return 2
    if not DIST_ZIP.exists():
        print(f'missing dist archive: {DIST_ZIP}; run python tools/build.py dist')
        return 2
    if SCRATCH.exists():
        shutil.rmtree(SCRATCH)
    pkg = SCRATCH / 'pkg'
    pkg.mkdir(parents=True)
    z1, z2 = pkg / 'SA-COOP-1.zip', pkg / 'SA-COOP-2.zip'
    make_zip(DIST_ZIP, z1, False)
    make_zip(DIST_ZIP, z2, True)
    target = SCRATCH / 'game'
    (target / 'models').mkdir(parents=True)
    shutil.copy2(HOST_GAME / 'gta_sa.exe', target / 'gta_sa.exe')
    (target / 'models' / 'gta3.img').write_bytes(b'')
    RangeHandler.pkg = pkg
    server = socketserver.ThreadingTCPServer(('127.0.0.1', 0), RangeHandler)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    report = {'steps': []}
    try:
        def update(zip_path: Path, version: str, name: str):
            out = SCRATCH / f'{name}.txt'
            r = subprocess.run([str(LAUNCHER), '--update-test', f'http://127.0.0.1:{port}/{zip_path.name}',
                                str(zip_path.stat().st_size), version, str(target), str(out)],
                               capture_output=True, text=True, timeout=180)
            text = out.read_text(encoding='utf-8') if out.exists() else ''
            report['steps'].append({'name': name, 'rc': r.returncode, 'out': text.strip()})
            return r.returncode == 0 and text.startswith('ok')

        ok1 = update(z1, '0.3.7-test', 'install')
        installed = (target / 'coop64.dll').exists() and (target / 'SA-COOP-x64.exe').exists()
        layouts = len(list((target / 'coop' / 'layouts').glob('*.txt'))) if (target / 'coop' / 'layouts').exists() else 0
        old_present = (target / 'coop' / 'old-only.txt').exists()
        ok2 = update(z2, '0.3.7-test', 'update')
        old_gone = not (target / 'coop' / 'old-only.txt').exists()
        marker = (target / 'coop' / 'update-marker.txt').exists()
        inspect_out = SCRATCH / 'inspect.txt'
        r = subprocess.run([str(LAUNCHER), '--inspect', str(target), str(inspect_out)], capture_output=True, text=True, timeout=30)
        inspect_text = inspect_out.read_text(encoding='utf-8') if inspect_out.exists() else ''
        inspect_ok = 'kind=modern64' in inspect_text and 'modern64=1' in inspect_text and 'mod=0.3.6.1' in inspect_text
        report.update({'install_ok': ok1, 'installed_files': installed, 'layouts': layouts, 'old_only_after_install': old_present,
                       'update_ok': ok2, 'old_only_removed': old_gone, 'marker_written': marker,
                       'inspect': inspect_text.strip().splitlines(), 'inspect_ok': inspect_ok})
        ok = ok1 and installed and layouts >= 1 and old_present and ok2 and old_gone and marker and inspect_ok
        report['ok'] = bool(ok)
        print(json.dumps(report, indent=2))
        return 0 if ok else 1
    finally:
        server.shutdown()
        server.server_close()


if __name__ == '__main__':
    sys.exit(main())
