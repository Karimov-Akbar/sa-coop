#!/usr/bin/env python3

import argparse
import hashlib
import json
from datetime import datetime, timezone
import shutil
import stat
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath



def sha256(path):
    digest = hashlib.sha256()

    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)

    return digest.hexdigest()


def create_manifest(game, archive, staging):
    files = []

    for path in sorted(staging.rglob("*")):
        if path.is_file():
            files.append({
                "path": path.relative_to(staging).as_posix(),
                "size": path.stat().st_size,
                "sha256": sha256(path),
            })

    manifest = {
        "schema_version": 1,
        "installed_at": datetime.now(timezone.utc).isoformat(),
        "archive": {
            "name": archive.name,
            "sha256": sha256(archive),
        },
        "game": {
            "executable_sha256": sha256(game / "gta_sa.exe"),
        },
        "loader": {
            "mode": "existing",
            "path": "vorbisFile.dll",
            "sha256": sha256(game / "vorbisFile.dll"),
        },
        "files": files,
    }

    target = staging / "coop" / ".sa-coop-linux.json"

    if target.exists():
        raise RuntimeError("Package contains a reserved manifest")

    target.write_text(
        json.dumps(manifest, indent=2) + "\n",
        encoding="utf-8",
    )

    print(f"Manifest created: {len(files)} files")


def install(args):
    game = Path(args.game).expanduser().resolve(strict=True)
    archive = Path(args.archive).expanduser().resolve(strict=True)

    for name in (
        "gta_sa.exe",
        "models/gta3.img",
        "vorbisFile.dll",
    ):
        if not (game / name).is_file():
            raise RuntimeError(f"Missing game file: {name}")

    existing_names = {
        item.name.casefold(): item
        for item in game.iterdir()
    }

    for name in ("coop", "coop.asi"):
        target = game / name
        if name.casefold() in existing_names:
            raise RuntimeError(
                f"Existing installation detected: {target}"
            )

    if not args.existing_loader:
        raise RuntimeError(
            "Confirm a working ASI loader with --existing-loader"
        )

    print(f"Game: {game}")
    print(f"Archive: {archive}")
    print("ASI loader: preserve existing vorbisFile.dll")

    with zipfile.ZipFile(archive) as package:
        selected = []
        seen = set()
        nodes = {}

        for entry in package.infolist():
            name = entry.filename
            path = PurePosixPath(name)

            if path.is_absolute() or ".." in path.parts:
                raise RuntimeError(f"Unsafe archive path: {name}")

            if "\\" in name or ":" in name:
                raise RuntimeError(f"Unsafe archive path: {name}")

            if not (
                name == "coop.asi"
                or name.startswith("coop/")
            ):
                continue

            canonical = path.as_posix()

            if entry.is_dir():
                canonical += "/"

            if name != canonical:
                raise RuntimeError(
                    f"Noncanonical archive path: {name}"
                )

            folded = path.as_posix().casefold()
            reserved = "coop/.sa-coop-linux.json"

            if (
                folded == reserved
                or folded.startswith(reserved + "/")
            ):
                raise RuntimeError(
                    f"Reserved manifest path: {name}"
                )

            for index in range(1, len(path.parts) + 1):
                node = PurePosixPath(*path.parts[:index])
                spelling = node.as_posix()
                key = spelling.casefold()

                is_directory = (
                    index < len(path.parts)
                    or entry.is_dir()
                )

                value = (spelling, is_directory)

                if key in nodes and nodes[key] != value:
                    raise RuntimeError(
                        f"Archive path conflict: {spelling}"
                    )

                nodes[key] = value

            mode = entry.external_attr >> 16

            if stat.S_ISLNK(mode):
                raise RuntimeError(f"Symbolic link rejected: {name}")

            key = str(path).casefold()

            if key in seen:
                raise RuntimeError(f"Duplicate archive entry: {name}")

            seen.add(key)
            selected.append(entry)

        files = {
            entry.filename
            for entry in selected
            if not entry.is_dir()
        }

        required = {
            "coop.asi",
            "coop/coop-server.exe",
        }

        if not required.issubset(files):
            raise RuntimeError("Incomplete SA:COOP package")

        size = sum(entry.file_size for entry in selected)

        print(f"Archive entries: {len(selected)}")
        print(f"Install size: {size / 1024**2:.1f} MiB")

        if not args.apply:
            print("Dry run successful. No files modified.")
            return

        if shutil.disk_usage(game).free < size:
            raise RuntimeError("Insufficient disk space")

        with tempfile.TemporaryDirectory(
            prefix=".sa-coop-install-",
            dir=game,
        ) as temporary:
            staging = Path(temporary)

            for entry in selected:
                package.extract(entry, staging)

            create_manifest(game, archive, staging)

            created = []

            try:
                for name in ("coop", "coop.asi"):
                    target = game / name

                    if target.exists() or target.is_symlink():
                        raise RuntimeError(
                            f"Destination already exists: {target}"
                        )

                    (staging / name).rename(target)
                    created.append(target)

            except Exception:
                for target in reversed(created):
                    target.rename(staging / target.name)
                raise

    print("SA:COOP installed successfully.")
    print("Existing ASI loader preserved.")


def main():
    parser = argparse.ArgumentParser(
        description="SA:COOP Linux installer"
    )

    parser.add_argument("--game", required=True)
    parser.add_argument("--archive", required=True)
    parser.add_argument("--existing-loader", action="store_true")
    parser.add_argument("--apply", action="store_true")

    try:
        install(parser.parse_args())
    except (OSError, RuntimeError, zipfile.BadZipFile) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
