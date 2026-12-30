"""Offline tests. Run with python3 -IB tests/test_online_installer.py."""

import hashlib
import io
import os
from pathlib import Path
import stat
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import warnings
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import install_online as setup


def digest(data):
    return hashlib.sha256(data).hexdigest()


def archive(version, entries, root=None):
    root = root or f"VI-MP-v{version}-windows-x64"
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as z:
        for name, data, kind in entries:
            info = zipfile.ZipInfo(f"{root}/{name}")
            info.external_attr = (kind | 0o600) << 16
            z.writestr(info, data)
        z.writestr("../outside", b"unrequested")
    return buffer.getvalue()


class Response(io.BytesIO):
    status = 200
    length = None

    def getheader(self, name):
        return self.length


class InstallOnlineTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.dest, self.pages = root / "VI-MP", root / "bundle"
        self.pages.mkdir()
        for name in setup.community.PAGE_PIN:
            (self.pages / name).write_bytes(name.encode())
        helpers = {p.name: digest(p.read_bytes()) for p in self.pages.iterdir()}
        self.official = [(name, name.encode() if name == "page.js" else ("official-" + name).encode(), stat.S_IFREG)
                         for name in helpers]
        self.mac = archive(None, self.official, setup.MAC_ROOT)
        official = {name: digest(data) for name, data, _ in self.official}
        self.stable, self.beta = setup.community.STABLE, setup.community.BETA
        self.clients = {}
        self.archives = {}
        self.responses = {}
        for version in (self.stable, self.beta):
            entries = [(name, (version + name).encode(), stat.S_IFREG)
                       for name in setup.community.CLIENTS[version]]
            data = archive(version, entries)
            self.clients[version] = {name: digest(raw) for name, raw, _ in entries}
            self.archives[version] = len(data), digest(data)
            self.responses[version] = data
        for target, key, value in [(setup, "ARCHIVES", self.archives),
                                   (setup.community, "CLIENTS", self.clients),
                                   (setup.community, "PAGE_PIN", helpers),
                                   (setup.community, "OFFICIAL_PAGE_PIN", official),
                                   (setup, "MAC_ARCHIVE", (len(self.mac), digest(self.mac)))]:
            edit = patch.object(target, key, value)
            edit.start()
            self.addCleanup(edit.stop)
        https = patch.object(setup.http.client, "HTTPSConnection")
        self.connect = https.start()
        self.addCleanup(https.stop)
        self.connection = self.connect.return_value
        self.connection.getresponse.side_effect = [
            Response(self.responses[v]) for v in (self.stable, self.beta)]
        self.messages = []
        self.stable_file = self.dest / self.stable / "windows/vimp.asi"

    def install(self):
        setup.install(self.dest, self.pages, self.messages.append)

    def install_official(self, mac_response=None):
        self.connection.getresponse.side_effect = [
            Response(self.responses[self.stable]), Response(self.responses[self.beta]),
            mac_response or Response(self.mac)]
        setup.install(self.dest, report=self.messages.append)

    def test_default_fetches_only_the_three_pinned_helpers_from_official_mac_zip(self):
        self.install_official()
        self.assertEqual(self.connect.call_count, 3)
        self.assertEqual(self.connect.call_args.args, ("updates.vimp.app",))
        self.assertEqual(self.connection.request.call_args.args, (
            "GET", "/download/v0.4.0/VI-MP-Launcher-v0.4.0-macos-universal-preview.zip"))
        helper = self.dest / self.stable / "nui-local"
        self.assertEqual({p.name for p in helper.iterdir()}, set(setup.community.OFFICIAL_PAGE_PIN))
        for name, data, _ in self.official:
            self.assertEqual((helper / name).read_bytes(), data)
        self.assertFalse((self.dest.parent / "outside").exists())
        self.assertTrue((helper / setup.HELPER).stat().st_mode & 0o100)
        self.assertEqual(setup.community.verify_pages(helper), (setup.community.OFFICIAL_PAGE_PIN, []))
        setup.install(self.dest, report=self.messages.append)
        self.assertEqual(self.connect.call_count, 3)

    def test_complete_local_install_works_without_pages_or_download(self):
        self.install()
        helper = self.dest / self.stable / "nui-local"
        self.assertEqual(setup.community.verify_pages(helper), (setup.community.PAGE_PIN, []))
        setup.install(self.dest, report=self.messages.append)
        self.assertEqual(self.connect.call_count, 2)

    def test_partial_local_refuses_mixed_repair_and_can_resume_with_pages(self):
        self.install()
        helper = self.dest / self.stable / "nui-local"
        (helper / "vimp-nui-mac.exe").unlink()
        with self.assertRaisesRegex(ValueError, "--pages"):
            setup.install(self.dest, report=self.messages.append)
        self.install()
        self.assertEqual(self.connect.call_count, 2)
        self.assertEqual(setup.community.verify_pages(helper), (setup.community.PAGE_PIN, []))

    def test_partial_official_install_refetches_only_the_mac_archive(self):
        self.install_official()
        helper = self.dest / self.stable / "nui-local"
        original = (helper / "vimp-nui-mac.exe").stat().st_ino
        (helper / setup.HELPER).unlink()
        self.connection.getresponse.side_effect = [Response(self.mac)]
        setup.install(self.dest, report=self.messages.append)
        self.assertEqual(self.connect.call_count, 4)
        self.assertEqual(self.connection.request.call_args.args, ("GET", setup.MAC_ROUTE))
        self.assertEqual((helper / "vimp-nui-mac.exe").stat().st_ino, original)
        self.assertEqual(setup.community.verify_pages(helper), (setup.community.OFFICIAL_PAGE_PIN, []))

    def test_launch_rechecks_tampered_mixed_or_nonexecutable_helpers(self):
        self.install_official()
        helper = self.dest / self.stable / "nui-local"
        host = helper / setup.HELPER
        host.chmod(0o600)
        with self.assertRaisesRegex(ValueError, "executable"):
            setup.community.verify_pages(helper)
        host.chmod(0o700)
        for bad in (b"tampered", (self.pages / setup.HELPER).read_bytes()):
            host.write_bytes(bad)
            with self.assertRaisesRegex(ValueError, "mixed"):
                setup.community.verify_pages(helper)
            with self.assertRaisesRegex(ValueError, "left in place"):
                setup.install(self.dest, report=self.messages.append)
            self.assertEqual(host.read_bytes(), bad)
        self.assertEqual(self.connect.call_count, 3)

    def test_play_refuses_post_install_changes_before_starting_any_process(self):
        self.install_official()
        helper = self.dest / self.stable / "nui-local"
        root = self.dest.parent / "Library"
        layer = root / "Engine"
        for path in (root / "Runtime-3/free-wine/wswine.bundle/bin/wine",
                     layer / "run_with_eb_shim.sh", self.dest / "free-prefix/system.reg"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        args = SimpleNamespace(layer=layer, address="8.8.8.8:7788", name="TestUser", session="B" * 36)
        env = dict(ETHANOL_PORTABLE_HOME=str(root), ETHANOL_GAME_DIR=str(root),
                   ETHANOL_SCARLETT_EXE=str(root / "fixture"))
        with patch.dict(os.environ, env, clear=True), \
                patch.multiple(setup.community, HOME=self.dest, PAGES=helper), \
                patch.object(setup.community, "subprocess") as processes:
            for path in (helper / "page.js", self.stable_file):
                original = path.read_bytes()
                path.write_bytes(b"tamper")
                with self.assertRaises(ValueError):
                    setup.community.play(args)
                path.write_bytes(original)
            self.assertEqual(processes.mock_calls, [])

    def test_unavailable_mac_host_can_retry_without_refetching_clients(self):
        response = Response(b"")
        response.status = 404
        with self.assertRaisesRegex(ValueError, "Mac menu helper 0.4.0 download failed.*404"):
            self.install_official(response)
        self.assertTrue(self.stable_file.exists())
        self.assertFalse((self.dest / self.stable / "nui-local").exists())
        self.connection.getresponse.side_effect = [Response(self.mac)]
        setup.install(self.dest, report=self.messages.append)
        self.assertEqual(self.connect.call_count, 4)

    def test_mac_archive_corruption_and_wrong_member_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "archive verification"):
            self.install_official(Response(b"?" + self.mac[1:]))
        for kind in (stat.S_IFLNK, stat.S_IFREG):
            entries = [(self.official[0][0], b"untrusted", kind)] + self.official[1:]
            data = archive(None, entries, setup.MAC_ROOT)
            with self.assertRaises(ValueError):
                setup._members("Mac helper", data, setup.MAC_ROOT, setup.community.OFFICIAL_PAGE_PIN)
        self.assertFalse((self.dest / self.stable / "nui-local").exists())

    def test_pinned_paths_progress_and_offline_repeat(self):
        self.install()
        self.assertEqual(self.connect.call_count, 2)
        for connect, request, version in zip(self.connect.call_args_list,
                                             self.connection.request.call_args_list,
                                             (self.stable, self.beta)):
            self.assertEqual(connect.args, ("updates.vimp.app",))
            self.assertEqual(request.args, ("GET", f"/download/v{version}/VI-MP-v{version}-windows-x64.zip"))
            installed = self.dest / version / "windows"
            self.assertEqual({str(p.relative_to(installed)) for p in installed.rglob("*") if p.is_file()},
                             set(self.clients[version]))
        self.assertFalse((self.dest.parent / "outside").exists())
        self.assertTrue((self.dest / self.stable / "nui-local/vimp-nui-host").stat().st_mode & 0o100)
        self.assertIn(f"Downloading VI:MP {self.stable} · 50%", self.messages)
        original = self.stable_file.stat().st_ino
        self.install()
        self.assertEqual(self.connect.call_count, 2)
        self.assertEqual(self.stable_file.stat().st_ino, original)
        self.assertEqual(self.messages[-2:], ["Checking Online files", "Online files verified"])

    def test_missing_files_are_repaired_without_replacing_neighbors(self):
        self.install()
        original = self.stable_file.stat().st_ino
        missing = self.stable_file.parent / "nui-cef/chromium.txt"
        missing.unlink()  # Synthetic fixture.
        self.connection.getresponse.side_effect = [Response(self.responses[self.stable])]
        self.install()
        self.assertTrue(missing.is_file())
        self.assertEqual(self.connect.call_count, 3)
        self.assertEqual(self.stable_file.stat().st_ino, original)

    def test_existing_conflict_and_publish_race_never_clobber(self):
        self.stable_file.parent.mkdir(parents=True)
        self.stable_file.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "left in place"):
            self.install()
        self.connect.assert_not_called()
        with self.assertRaises(FileExistsError):
            setup._publish(self.stable_file, b"other")
        self.assertEqual(self.stable_file.read_bytes(), b"keep")

    def test_linked_folder_and_bad_bundle_refused_before_download(self):
        (self.pages / "page.js").write_bytes(b"other")
        with self.assertRaises(ValueError):
            self.install()
        self.dest.mkdir()
        (self.dest / self.stable).symlink_to(self.pages, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "links"):
            self.install()
        self.connect.assert_not_called()
        self.assertFalse((self.pages / "windows").exists())

    def test_redirect_is_not_followed(self):
        response = Response(b"")
        response.status = 302
        self.connection.getresponse.side_effect = [response]
        with self.assertRaisesRegex(ValueError, "302"):
            self.install()
        self.assertEqual(self.connection.request.call_count, 1)
        self.assertFalse(self.dest.exists())

    def test_truncation_overflow_and_same_length_corruption(self):
        raw = self.responses[self.beta]
        self.connection.getresponse.side_effect = [
            Response(self.responses[self.stable]), Response(raw[:-1]), Response(raw + b"extra"),
            Response(b"?" + raw[1:]), Response(raw)]
        for _ in range(3):
            with self.assertRaisesRegex(ValueError, "archive verification"):
                self.install()
            self.assertTrue(self.stable_file.exists())
            self.assertFalse((self.dest / self.beta).exists())
        self.install()
        self.assertEqual(self.connect.call_count, 5)

    def test_wrong_digest_link_duplicate_or_missing_selected_member(self):
        entries = [(key, (self.stable + key).encode(), stat.S_IFREG) for key in self.clients[self.stable]]
        first = entries[0]
        for altered in [[], [first, first], [(first[0], b"bad", stat.S_IFREG)],
                        [(first[0], first[1], stat.S_IFLNK)]]:
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                data = archive(self.stable, altered + entries[1:])
            with self.assertRaises(ValueError):
                setup._files(self.stable, data)


if __name__ == "__main__":
    unittest.main()
