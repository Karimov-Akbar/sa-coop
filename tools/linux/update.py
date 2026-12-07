#!/usr/bin/env python3

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile

from pathlib import Path, PurePosixPath
from types import SimpleNamespace

from install import install, sha256
from uninstall import move_installation, validate_installation


MANIFEST = "coop/.sa-coop-linux.json"


def verify(root):
    subprocess.run(
        [
            sys.executable,
            str(Path(__file__).resolve().with_name("verify.py")),
            "--game",
            str(root),
        ],
        check=True,
    )


def read_manifest(root):
    validate_installation(root)

    data = json.loads(
        (root / MANIFEST).read_text(encoding="utf-8")
    )

    seen = set()

    for entry in data["files"]:
        name = entry["path"]
        path = PurePosixPath(name)

        if (
            path.is_absolute()
            or ".." in path.parts
            or "\\" in name
            or ":" in name
            or name != path.as_posix()
            or name == MANIFEST
            or not (
                name == "coop.asi"
                or name.startswith("coop/")
            )
        ):
            raise RuntimeError(f"Unsafe manifest path: {name}")

        key = name.casefold()

        if key in seen:
            raise RuntimeError(f"Duplicate manifest path: {name}")

        seen.add(key)

    return data


def collect_user_files(game, manifest):
    managed = {
        entry["path"]
        for entry in manifest["files"]
    }

    managed.add(MANIFEST)
    result = []

    for path in sorted((game / "coop").rglob("*")):
        if path.is_symlink():
            raise RuntimeError(f"Symbolic link rejected: {path}")

        if path.is_dir():
            continue

        if not path.is_file():
            raise RuntimeError(f"Unsupported file: {path}")

        relative = path.relative_to(game).as_posix()

        if relative not in managed:
            result.append(relative)

    return result


def preserve_user_files(game, staging, files):
    occupied = {
        path.relative_to(staging).as_posix().casefold(): path
        for path in (staging / "coop").rglob("*")
    }

    for name in files:
        target = staging / name

        if name.casefold() in occupied:
            raise RuntimeError(
                f"User file conflicts with new package: {name}"
            )

        for parent in target.parents:
            if parent == staging:
                break

            key = parent.relative_to(staging).as_posix().casefold()
            existing = occupied.get(key)

            if existing is not None and (
                existing != parent or not existing.is_dir()
            ):
                raise RuntimeError(f"Path conflict: {parent}")

        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(game / name, target)

        occupied[name.casefold()] = target

        for parent in target.parents:
            if parent == staging:
                break

            occupied[
                parent.relative_to(staging).as_posix().casefold()
            ] = parent


def prepare_staging(game, staging):
    for name in ("gta_sa.exe", "vorbisFile.dll"):
        shutil.copy2(game / name, staging / name)

    (staging / "models").mkdir()

    (staging / "models" / "gta3.img").symlink_to(
        game / "models" / "gta3.img"
    )


def update(args):
    game = Path(args.game).expanduser().resolve(strict=True)
    archive = Path(args.archive).expanduser().resolve(strict=True)

    manifest = read_manifest(game)

    print("Checking current installation...", flush=True)
    verify(game)

    digest = sha256(archive)

    if (
        digest == manifest["archive"]["sha256"]
        and not args.allow_same_package
    ):
        raise RuntimeError(
            "Package already installed. "
            "Use --allow-same-package for reinstall tests."
        )

    user_files = collect_user_files(game, manifest)

    print(f"Current package: {manifest['archive']['name']}")
    print(f"New package: {archive.name}")
    print(f"User files to preserve: {len(user_files)}")

    backups = game / ".sa-coop-backups"

    if backups.is_symlink():
        raise RuntimeError("Unsafe backup directory")

    with tempfile.TemporaryDirectory(
        prefix=".sa-coop-update-",
        dir=game if args.apply else None,
    ) as temporary:

        staging = Path(temporary)

        prepare_staging(game, staging)

        install(SimpleNamespace(
            game=str(staging),
            archive=str(archive),
            existing_loader=True,
            apply=args.apply,
        ))

        if not args.apply:
            print("Dry run successful. Installation unchanged.")
            return

        preserve_user_files(game, staging, user_files)

        print("Checking staged installation...", flush=True)
        verify(staging)

        backups.mkdir(exist_ok=True)

        backup = Path(tempfile.mkdtemp(
            prefix="backup-",
            dir=backups,
        ))

        move_installation(game, backup)

        try:
            move_installation(staging, game)

        except Exception:
            print("Activation failed. Restoring previous version...")

            move_installation(backup, game)
            raise

        print("SA:COOP updated successfully.")
        print(f"Preserved user files: {len(user_files)}")
        print(f"Backup ID: {backup.name}")


def main():
    parser = argparse.ArgumentParser(
        description="SA:COOP Linux updater"
    )

    parser.add_argument("--game", required=True)
    parser.add_argument("--archive", required=True)
    parser.add_argument("--allow-same-package", action="store_true")
    parser.add_argument("--apply", action="store_true")

    try:
        update(parser.parse_args())

    except (
        OSError,
        RuntimeError,
        ValueError,
        KeyError,
        TypeError,
        zipfile.BadZipFile,
        subprocess.CalledProcessError,
    ) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
