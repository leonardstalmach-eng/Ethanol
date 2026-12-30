"""Offline WinMac installation checks. No real downloads, mounts or engine execution."""
import hashlib
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import engine_setup as setup


class MountTests(unittest.TestCase):
    def test_existing_mount_is_left_alone(self):
        with patch.object(setup, "mounted", return_value=Path("existing")), \
                patch.object(setup, "checked_run") as call, patch.object(setup.atexit, "register") as cleanup:
            self.assertEqual(setup.open_image(Path("toolkit")), Path("existing"))
            call.assert_not_called()
            cleanup.assert_not_called()

    def test_interactive_mount_goes_to_finder(self):
        with patch.object(setup, "mounted", return_value=None), \
                patch.object(setup, "checked_run", side_effect=OSError), \
                patch.object(setup, "finder_mount", return_value=Path("user-mounted")) as finder:
            self.assertEqual(setup.open_image(Path("image")), Path("user-mounted"))
            finder.assert_called_once_with(Path("image"))


class EngineSetupTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.dest = self.root / "Test Library" / "WinMac"
        self.cache = self.dest.parent / "WinMac-Downloads"
        self.image = self.root / "evaluation.dmg"
        self.image.write_bytes(b"fixture evaluation")
        self.mount = self.root / "mounted"
        self.lib = self.mount / "redist/lib"
        self.lib.mkdir(parents=True)
        self.enterContext(patch.object(setup, "EVALUATION", setup.digest(self.image)))
        self.mount_image = self.enterContext(patch.object(setup, "open_image", return_value=self.mount))
        self.enterContext(patch.object(setup, "report"))
        self.enterContext(patch.object(setup, "prerequisites"))
        self.run = self.enterContext(patch.object(setup.subprocess, "run", side_effect=self.command))
        self.payloads = {}
        for label, name in (("SCRIPTS", "scripts.zip"), ("ENGINE", "engine.tar.xz")):
            url = "https://example.invalid/" + name
            data = self.payloads[url] = label.encode()
            spec = url, len(data), hashlib.sha256(data).hexdigest()
            self.enterContext(patch.object(setup, label, spec))

    def command(self, args, **kwargs):
        if args[0] == "/usr/bin/curl":
            Path(args[args.index("--output") + 1]).write_bytes(self.payloads[args[-1]])
        else:
            self.assertEqual(list(args), ["/usr/bin/arch", "-x86_64", "/usr/bin/true"])
        return subprocess.CompletedProcess(args, 0)

    def test_prepare_only_fetches_verified_archives_and_reuses_them_offline(self):
        with patch.object(setup, "stage") as stage:
            setup.install(self.dest)
            self.assertEqual([c.args[0][-1] for c in self.run.call_args_list], list(self.payloads))
            self.assertEqual({p.name for p in self.cache.iterdir()}, {"scripts.zip", "engine.tar.xz"})
            self.run.reset_mock()
            setup.install(self.dest)
            self.run.assert_not_called()
            self.mount_image.assert_not_called()
            stage.assert_not_called()
            self.assertFalse(self.dest.exists())

    def test_bad_cache_digest_refetches_only_the_bad_archive(self):
        setup.install(self.dest)
        path = self.cache / "engine.tar.xz"
        path.write_bytes(b"X" * setup.ENGINE[1])
        self.run.reset_mock()
        setup.install(self.dest)
        self.run.assert_called_once()
        self.assertEqual(self.run.call_args.args[0][-1], setup.ENGINE[0])
        self.assertEqual(setup.digest(path), setup.ENGINE[2])

    def test_bad_download_never_reaches_cache_or_installer(self):
        self.payloads[setup.ENGINE[0]] = b"X" * setup.ENGINE[1]
        with self.assertRaises(ValueError):
            setup.install(self.dest, self.image)
        self.assertFalse((self.cache / "engine.tar.xz").exists())
        self.mount_image.assert_not_called()
        self.assertFalse(self.dest.exists())

    def test_installed_engine_is_preserved_without_network(self):
        self.dest.mkdir(parents=True)
        marker = self.dest / "keep"
        marker.write_bytes(b"existing")
        with self.assertRaises(ValueError):
            setup.install(self.dest, self.image)
        self.run.assert_not_called()
        self.assertEqual(marker.read_bytes(), b"existing")

    def test_linked_download_folder_or_archive_is_rejected(self):
        self.dest.parent.mkdir()
        for link, target in ((self.cache, self.mount), (self.cache / "scripts.zip", self.image)):
            with self.subTest(link=link):
                link.symlink_to(target)
                with self.assertRaises(ValueError):
                    setup.install(self.dest)
                self.run.assert_not_called()
                link.unlink()
                self.cache.mkdir(exist_ok=True)

    def test_unrecognized_or_linked_image_cannot_trigger_a_mount(self):
        link = self.root / "link.dmg"
        link.symlink_to(self.image)
        other = self.root / "wrong.dmg"
        other.write_bytes(b"other version")
        for path in (link, other, self.root / "missing.dmg"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                setup.apple_files(path)
        self.mount_image.assert_not_called()

    def test_apple_image_and_nested_evaluation_are_checked_before_mounting(self):
        outer = self.root / "toolkit.dmg"
        outer.write_bytes(b"fixture toolkit")
        inner = self.mount / "Evaluation environment for Windows games 4.0 beta 4.dmg"
        with patch.object(setup, "TOOLKIT", setup.digest(outer)):
            inner.write_bytes(b"bad evaluation")
            with self.assertRaises(ValueError):
                setup.apple_files(outer)
            self.mount_image.assert_called_once_with(outer)
            self.mount_image.reset_mock()
            inner.write_bytes(self.image.read_bytes())
            self.assertEqual(setup.apple_files(outer), self.lib)
            self.assertEqual([c.args[0] for c in self.mount_image.call_args_list], [outer, inner])

    def test_gptk3_and_gptk4_require_the_selected_image(self):
        image3 = self.root / "3.0.dmg"
        image3.write_bytes(b"fixture 3")
        with patch.object(setup, "EVALUATION3", setup.digest(image3)):
            with self.assertRaises(ValueError):
                setup.apple_files(image3)
            with self.assertRaises(ValueError):
                setup.apple_files(self.image, toolkit3=True)
            self.mount_image.assert_not_called()
            self.assertEqual(setup.apple_files(image3, toolkit3=True), self.lib)

    def test_cached_data_is_rechecked_in_private_staging(self):
        setup.install(self.dest)
        def tamper(image):
            (self.cache / "scripts.zip").write_bytes(b"X" * setup.SCRIPTS[1])
            return self.lib
        with patch.object(setup, "apple_files", side_effect=tamper), patch.object(setup, "stage") as stage:
            with self.assertRaises(ValueError):
                setup.install(self.dest, self.image)
            stage.assert_not_called()
        self.assertFalse(self.dest.exists())

    def test_failed_stage_is_never_published(self):
        def fail(root, scripts, engine, apple):
            self.assertEqual(apple, self.lib)
            self.assertEqual(setup.digest(scripts), setup.SCRIPTS[2])
            self.assertEqual(setup.digest(engine), setup.ENGINE[2])
            (root / "partial").write_bytes(b"incomplete")
            raise ValueError("fixture failure")
        with patch.object(setup, "stage", side_effect=fail), patch.object(setup, "publish") as publish:
            with self.assertRaisesRegex(ValueError, "fixture failure"):
                setup.install(self.dest, self.image)
            publish.assert_not_called()
        self.assertEqual(list(self.dest.parent.iterdir()), [self.cache])

    @unittest.skipUnless(sys.platform == "darwin", "macOS exclusive rename")
    def test_install_race_preserves_a_concurrent_installation(self):
        def competing_install(root, *args):
            (root / "staged").touch()
            self.dest.mkdir()
            (self.dest / "existing").touch()
        with patch.object(setup, "stage", side_effect=competing_install):
            with self.assertRaises(FileExistsError):
                setup.install(self.dest, self.image)
        self.assertEqual(list(self.dest.iterdir()), [self.dest / "existing"])

    def archive(self, *entries):
        path = self.root / "test.zip"
        with zipfile.ZipFile(path, "w") as archive:
            for name, mode in entries:
                info = zipfile.ZipInfo(name)
                info.create_system = 3
                info.external_attr = mode << 16
                archive.writestr(info, b"fixture")
        return path

    def test_rejects_bad_zip_and_unsafe_entries(self):
        with self.assertRaises(zipfile.BadZipFile):
            setup.scripts(self.image, self.dest)
        for name, mode in (("WinMac/../escape", stat.S_IFREG), ("Other/foo", stat.S_IFREG),
                           ("/WinMac/absolute", stat.S_IFREG), ("WinMac/link", stat.S_IFLNK),
                           ("WinMac/pipe", stat.S_IFIFO)):
            with self.subTest(name=name), self.assertRaises(ValueError):
                setup.scripts(self.archive((name, mode)), self.dest)
        self.assertFalse(self.dest.exists())

    def test_scripts_use_private_permissions_and_skip_the_other_app_and_hooks(self):
        path = self.archive(("WinMac/tools/test.sh", stat.S_IFREG | 0o7777),
                            ("WinMac/NOTICE", stat.S_IFREG | 0o666),
                            ("WinMac/WinMac.app/Contents/Info.plist", stat.S_IFREG),
                            ("WinMac/.githooks/pre-commit", stat.S_IFREG))
        setup.scripts(path, self.dest)
        self.assertEqual(stat.S_IMODE((self.dest / "tools/test.sh").stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE((self.dest / "NOTICE").stat().st_mode), 0o600)
        self.assertEqual(set(os.listdir(self.dest)), {"tools", "NOTICE"})


if __name__ == "__main__":
    unittest.main()
