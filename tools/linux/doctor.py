#!/usr/bin/env python3

import argparse
import platform
import shutil
import subprocess
import sys
from pathlib import Path


class Doctor:
    def __init__(self):
        self.errors = 0
        self.warnings = 0

    def ok(self, message):
        print(f"[OK]   {message}")

    def warn(self, message):
        self.warnings += 1
        print(f"[WARN] {message}")

    def fail(self, message):
        self.errors += 1
        print(f"[FAIL] {message}")

    def command(self, name, required=True):
        path = shutil.which(name)

        if path:
            self.ok(f"{name}: {path}")
            return path

        if required:
            self.fail(f"{name} not found")
        else:
            self.warn(f"{name} not found")

        return None

    def check_file(self, path):
        if path.is_file():
            self.ok(str(path))
        else:
            self.fail(f"Missing file: {path}")

    def summary(self):
        print()
        print(f"Errors: {self.errors}")
        print(f"Warnings: {self.warnings}")

        if self.errors:
            print("Environment requires attention.")
            return 1

        print("Basic environment checks passed.")
        return 0


def main():
    parser = argparse.ArgumentParser(
        description="SA:COOP Linux environment diagnostic"
    )

    parser.add_argument("--game", required=True)
    parser.add_argument("--prefix")
    parser.add_argument("--installed", action="store_true")

    args = parser.parse_args()
    doctor = Doctor()

    print("=== SYSTEM ===")

    doctor.ok(f"OS: {platform.system()}")
    doctor.ok(f"Architecture: {platform.machine()}")
    doctor.ok(f"Kernel: {platform.release()}")
    doctor.ok(f"Python: {platform.python_version()}")

    if platform.system() != "Linux":
        doctor.fail("This tool targets Linux")

    print("\n=== DEPENDENCIES ===")

    wine = doctor.command("wine")
    doctor.command("bash")
    doctor.command("realpath")
    doctor.command("winetricks", required=False)

    if wine:
        try:
            result = subprocess.run(
                [wine, "--version"],
                capture_output=True,
                text=True,
                timeout=10,
                check=True,
            )

            doctor.ok(result.stdout.strip())

        except (OSError, subprocess.SubprocessError):
            doctor.fail("Unable to query Wine version")

    print("\n=== GAME ===")

    game = Path(args.game).expanduser().resolve()

    if not game.is_dir():
        doctor.fail(f"Game directory not found: {game}")
        return doctor.summary()

    doctor.check_file(game / "gta_sa.exe")
    doctor.check_file(game / "models/gta3.img")
    doctor.check_file(game / "vorbisFile.dll")

    free = shutil.disk_usage(game).free
    doctor.ok(f"Available storage: {free / 1024**3:.2f} GiB")

    if free < 2 * 1024**3:
        doctor.warn("Less than 2 GiB of available storage")

    print("\n=== SA:COOP ===")

    if args.installed:
        doctor.check_file(game / "coop.asi")
        doctor.check_file(game / "coop/coop-server.exe")

        manifest = game / "coop/.sa-coop-linux.json"

        if manifest.is_file():
            doctor.ok("Managed Linux installation detected")
        else:
            doctor.warn("Installation manifest not found")
    else:
        if (game / "coop.asi").exists():
            doctor.warn("Existing SA:COOP installation detected")
        else:
            doctor.ok("SA:COOP not installed")

    print("\n=== WINE PREFIX ===")

    if args.prefix:
        prefix = Path(args.prefix).expanduser().resolve()

        if (prefix / "system.reg").is_file():
            doctor.ok(f"Initialized prefix: {prefix}")
        else:
            doctor.warn(f"Prefix not initialized: {prefix}")
    else:
        doctor.warn("No explicit Wine prefix provided")

    return doctor.summary()


if __name__ == "__main__":
    sys.exit(main())
