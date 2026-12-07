import hashlib
import json
import stat
import subprocess
import sys
import tempfile
import unittest
import zipfile

from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


TOOLS = Path(__file__).resolve().parents[1]

sys.path.insert(0, str(TOOLS))

import update as updater

from uninstall import move_installation


class LifecycleTests(unittest.TestCase):

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)

        self.root = Path(self.temporary.name)
        self.game = self.root / "game"
        self.game.mkdir()

        (self.game / "models").mkdir()

        (self.game / "gta_sa.exe").write_bytes(b"fake-gta")
        (self.game / "vorbisFile.dll").write_bytes(b"fake-loader")
        (self.game / "models/gta3.img").write_bytes(b"fake-models")

        self.archive = self.make_package("v1.zip", b"version-one")
        self.new_archive = self.make_package("v2.zip", b"version-two")

    def make_package(self, name, payload):
        archive = self.root / name

        with zipfile.ZipFile(archive, "w") as package:
            package.writestr("coop.asi", payload)
            package.writestr("coop/coop-server.exe", payload)
            package.writestr("coop/packs/test.dat", b"test-asset")

        return archive

    def run_tool(self, name, *args, expected=0):
        result = subprocess.run(
            [
                sys.executable,
                str(TOOLS / name),
                "--game",
                str(self.game),
                *map(str, args),
            ],
            capture_output=True,
            text=True,
        )

        self.assertEqual(
            result.returncode,
            expected,
            result.stdout + result.stderr,
        )

        return result

    def install(self):
        return self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
        )

    def verify(self):
        return self.run_tool("verify.py")

    def manifest(self):
        return json.loads(
            (self.game / "coop/.sa-coop-linux.json").read_text()
        )

    def test_01_install_dry_run(self):
        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
        )

        self.assertFalse((self.game / "coop.asi").exists())
        self.assertFalse((self.game / "coop").exists())

    def test_02_install_and_verify(self):
        self.install()
        self.verify()

        self.assertEqual(len(self.manifest()["files"]), 3)

    def test_03_preserve_loader(self):
        loader = self.game / "vorbisFile.dll"
        original = loader.read_bytes()

        self.install()

        self.assertEqual(loader.read_bytes(), original)

    def test_04_reject_existing_installation(self):
        self.install()

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.verify()

    def test_05_detect_corruption(self):
        self.install()

        (self.game / "coop.asi").write_bytes(b"corrupted")

        self.run_tool("verify.py", expected=1)

    def test_06_detect_missing_file(self):
        self.install()

        (self.game / "coop/coop-server.exe").unlink()

        self.run_tool("verify.py", expected=1)

    def test_07_reject_zip_traversal(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            package.writestr("coop/../../escape.txt", b"unsafe")

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertFalse((self.root / "escape.txt").exists())
        self.assertFalse((self.game / "coop").exists())

    def test_08_reject_zip_symlink(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            entry = zipfile.ZipInfo("coop/unsafe-link")
            entry.create_system = 3
            entry.external_attr = (stat.S_IFLNK | 0o777) << 16

            package.writestr(entry, "../../outside")

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertFalse((self.game / "coop").exists())

    def test_09_uninstall_restore(self):
        self.install()

        user_file = self.game / "coop/player.dat"
        user_file.write_bytes(b"player-progress")

        self.run_tool("uninstall.py", "--apply")

        self.assertFalse((self.game / "coop").exists())
        self.assertFalse((self.game / "coop.asi").exists())

        backups = list(
            (self.game / ".sa-coop-backups").glob("backup-*")
        )

        self.assertEqual(len(backups), 1)

        self.run_tool(
            "uninstall.py",
            "--restore", backups[0].name,
            "--apply",
        )

        self.verify()

        self.assertEqual(
            user_file.read_bytes(),
            b"player-progress",
        )

    def test_10_update_dry_run(self):
        self.install()

        original = self.manifest()

        self.run_tool(
            "update.py",
            "--archive", self.new_archive,
        )

        self.assertEqual(self.manifest(), original)

    def test_11_update_different_package(self):
        self.install()

        user_file = self.game / "coop/player.dat"
        user_file.write_bytes(b"player-progress")

        self.run_tool(
            "update.py",
            "--archive", self.new_archive,
            "--apply",
        )

        self.verify()

        self.assertEqual(
            (self.game / "coop.asi").read_bytes(),
            b"version-two",
        )

        self.assertEqual(
            user_file.read_bytes(),
            b"player-progress",
        )

        self.assertEqual(
            self.manifest()["archive"]["sha256"],
            hashlib.sha256(
                self.new_archive.read_bytes()
            ).hexdigest(),
        )

        backups = list(
            (self.game / ".sa-coop-backups").glob("backup-*")
        )

        self.assertEqual(len(backups), 1)

        self.assertEqual(
            (backups[0] / "coop.asi").read_bytes(),
            b"version-one",
        )

    def test_12_reject_same_package(self):
        self.install()

        self.run_tool(
            "update.py",
            "--archive", self.archive,
            "--apply",
            expected=1,
        )

        self.verify()

    def test_13_reject_user_file_conflict(self):
        self.install()

        user_file = self.game / "coop/player.dat"
        user_file.write_bytes(b"player-progress")

        with zipfile.ZipFile(self.new_archive, "a") as package:
            package.writestr("coop/player.dat", b"conflict")

        self.run_tool(
            "update.py",
            "--archive", self.new_archive,
            "--apply",
            expected=1,
        )

        self.verify()

        self.assertEqual(
            user_file.read_bytes(),
            b"player-progress",
        )

    def test_14_rollback_on_activation_failure(self):
        self.install()

        original = self.manifest()

        user_file = self.game / "coop/player.dat"
        user_file.write_bytes(b"player-progress")

        def simulate_failure(source, destination):
            if source.name.startswith(".sa-coop-update-"):
                raise OSError("Simulated activation failure")

            return move_installation(source, destination)

        args = SimpleNamespace(
            game=str(self.game),
            archive=str(self.new_archive),
            allow_same_package=False,
            apply=True,
        )

        with patch.object(
            updater,
            "move_installation",
            side_effect=simulate_failure,
        ):
            with self.assertRaises(OSError):
                updater.update(args)

        self.verify()

        self.assertEqual(self.manifest(), original)

        self.assertEqual(
            (self.game / "coop.asi").read_bytes(),
            b"version-one",
        )

        self.assertEqual(
            user_file.read_bytes(),
            b"player-progress",
        )



    def test_15_reject_case_insensitive_existing_mod(self):
        existing = self.game / "COOP.ASI"
        existing.write_bytes(b"existing-mod")

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertEqual(
            existing.read_bytes(),
            b"existing-mod",
        )

        self.assertFalse((self.game / "coop.asi").exists())

    def test_16_reject_case_conflict_in_archive(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            package.writestr(
                "coop/PACKS/another.dat",
                b"conflict",
            )

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertFalse((self.game / "coop").exists())

    def test_17_reject_file_directory_conflict(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            package.writestr(
                "coop/packs",
                b"not-a-directory",
            )

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertFalse((self.game / "coop").exists())

    def test_18_reject_noncanonical_path(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            package.writestr(
                "coop//invalid.dat",
                b"invalid",
            )

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            "--apply",
            expected=1,
        )

        self.assertFalse((self.game / "coop").exists())

    def test_19_reject_reserved_manifest(self):
        with zipfile.ZipFile(self.archive, "a") as package:
            package.writestr(
                "coop/.sa-coop-linux.json",
                b"fake-manifest",
            )

        self.run_tool(
            "install.py",
            "--archive", self.archive,
            "--existing-loader",
            expected=1,
        )

        self.assertFalse((self.game / "coop").exists())


if __name__ == "__main__":
    unittest.main()
