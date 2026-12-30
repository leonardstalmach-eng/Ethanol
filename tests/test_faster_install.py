"""Network-free tests for the pinned FasterMP player installer."""

import hashlib
import io
import os
from pathlib import Path
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import install_faster as f


def archive(contents):
    data = io.BytesIO()
    with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as writer:
        for name, blob in contents.items():
            writer.writestr(name, blob)
    return data.getvalue()


class PlayerInstallerTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve() / "App Support" / "FasterMP"
        self.dest = self.root / "Client"
        self.contents = {name: b"mock " + name.encode() for name in f.MEMBERS}
        files = {name: (len(self.contents[name]), hashlib.sha256(self.contents[name]).hexdigest())
                 for name in f.FILES}
        self.enterContext(patch.multiple(f, FILES=files, DLLS={k: files[k] for k in f.DLLS}))
        self.data = archive(self.contents)
        self.pin(self.data)
        self.download = self.enterContext(patch.object(f, "_download", return_value=self.data))

    def pin(self, blob):
        self.enterContext(patch.multiple(f, SIZE=len(blob), ARCHIVE=hashlib.sha256(blob).hexdigest()))

    def install(self):
        f.install(self.root, report=lambda _: None)

    def test_exact_dll_pair_and_no_automatic_update(self):
        self.install()
        self.install()
        self.download.assert_called_once()
        self.assertEqual(f.verified(self.root), {name: self.contents[name] for name in f.DLLS})
        self.assertEqual({p.name for p in self.dest.iterdir()}, set(f.FILES))
        self.assertEqual(stat.S_IMODE(self.dest.stat().st_mode), 0o700)
        for file in self.dest.iterdir():
            self.assertEqual(stat.S_IMODE(file.stat().st_mode), 0o600)

    def test_partial_install_preserves_valid_files(self):
        self.install()
        host = self.dest / "sixm_host.dll"
        stamp = host.stat().st_ino
        (self.dest / "sixm.dll").unlink()
        with self.assertRaises(FileNotFoundError):
            f.verified(self.root)
        self.install()
        self.assertEqual(host.stat().st_ino, stamp)
        self.assertEqual(self.download.call_count, 2)

    def test_reject_modified_without_touching_or_downloading(self):
        self.install()
        dll = self.dest / "sixm.dll"
        dll.write_bytes(b"X" * dll.stat().st_size)
        self.download.reset_mock()
        with self.assertRaises(ValueError):
            self.install()
        with self.assertRaises(ValueError):
            f.verified(self.root)
        self.assertTrue(dll.read_bytes().startswith(b"X"))
        self.download.assert_not_called()

    def test_destination_has_extra_mod(self):
        self.install()
        (self.dest / "unrelated.asi").touch()
        with self.assertRaises(ValueError):
            f.verified(self.root)

    def test_no_link_in_ancestry(self):
        outside = self.root.parent.with_name("elsewhere")
        outside.mkdir()
        self.root.parent.symlink_to(outside, target_is_directory=True)
        with self.assertRaises(OSError):
            self.install()
        self.assertEqual(list(outside.iterdir()), [])
        self.download.assert_not_called()

    def test_no_link_or_multi_link_in_client(self):
        self.install()
        dll = self.dest / "sixm.dll"
        other = self.root / "outside"
        dll.rename(other)
        dll.symlink_to(other)
        with self.assertRaises(OSError):
            self.install()
        dll.unlink()
        os.link(other, dll)
        with self.assertRaises(ValueError):
            f.verified(self.root)

    def test_archive_must_match_before_parsing(self):
        self.download.return_value = self.data[:-1] + b"!"
        with self.assertRaisesRegex(ValueError, "archive changed"):
            self.install()
        self.assertEqual(list(self.dest.iterdir()), [])

    def test_extra_member_never_extracted(self):
        data = archive({**self.contents, "../other.dll": b"junk"})
        self.pin(data)
        with self.assertRaisesRegex(ValueError, "layout"):
            f._unpack(data)

    def test_independent_member_checks(self):
        corrupt = {**self.contents, "sixm_host.dll": b"x" * len(self.contents["sixm_host.dll"])}
        data = archive(corrupt)
        self.pin(data)
        with self.assertRaisesRegex(ValueError, "failed verification"):
            f._unpack(data)

    def test_no_overwrite_even_if_another_process_wins(self):
        self.install()
        with f._client(self.root) as handle:
            with self.assertRaises(FileExistsError):
                f._publish(handle, "sixm.dll", b"wrong")
        self.assertEqual(f.verified(self.root)["sixm.dll"], self.contents["sixm.dll"])

    def test_current_release_pins(self):
        self.assertEqual((f.BUILD, f.PROTOCOL), (215, 11))
        self.assertEqual((f.HOST, f.ROUTE), ("fastermp.app", "/downloads/sixm-mod-p11.zip"))


class DownloadTests(unittest.TestCase):
    def test_no_redirect_or_oversize_response(self):
        with patch.object(f.http.client, "HTTPSConnection") as factory:
            connection = factory.return_value
            response = connection.getresponse.return_value.__enter__.return_value
            response.status = 302
            with self.assertRaisesRegex(ValueError, "HTTP 302"):
                f._download(print)
            factory.assert_called_once_with("fastermp.app", timeout=30)
            response.status = 200
            response.getheader.return_value = str(f.SIZE + 1)
            with self.assertRaisesRegex(ValueError, "changed"):
                f._download(print)
            response.read1.assert_not_called()

    def test_bounded_stream_without_content_length(self):
        with patch.object(f.http.client, "HTTPSConnection") as factory, patch.object(f, "SIZE", 12):
            response = factory.return_value.getresponse.return_value.__enter__.return_value
            response.status = 200
            response.getheader.return_value = None
            response.read1.return_value = bytes(13)
            with self.assertRaisesRegex(ValueError, "archive changed"):
                f._unpack(f._download(lambda _: None))
            response.read1.assert_called_once_with(13)


if __name__ == "__main__":
    unittest.main()
