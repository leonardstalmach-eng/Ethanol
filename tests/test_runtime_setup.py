"""Offline checks for runtime setup. No mounts, game, network or Wine required."""
import hashlib
import io
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import runtime_setup as setup


class SetupTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.dest = self.root / "version 1"
        self.image = self.root / "image.dmg"
        self.image.write_bytes(b"fixture")

    def test_bad_image_cannot_trigger_mount(self):
        with patch.object(setup, "open_image") as open_image:
            with self.assertRaises(ValueError):
                setup.apple_source(self.image)
            open_image.assert_not_called()

    def test_nested_image_requires_finder(self):
        outer = self.root / "outer"
        inner = outer / "Evaluation environment for Windows games 3.0.dmg"
        outer.mkdir()
        inner.write_bytes(b"evaluation fixture")
        lib = self.root / "inner/redist/lib"
        (lib / "external/D3DMetal.framework").mkdir(parents=True)
        with patch.object(setup, "TOOLKIT", setup.digest(self.image)), \
                patch.object(setup, "EVALUATION", setup.digest(inner)), \
                patch.object(setup, "open_image", side_effect=[outer, self.root / "inner"]) as open_image:
            self.assertEqual(setup.apple_source(self.image), lib)
            self.assertEqual([call.args[0] for call in open_image.call_args_list], [self.image, inner])

    def test_existing_destination_or_link_cannot_be_replaced(self):
        self.dest.mkdir()
        link = self.root / "link"
        link.symlink_to(self.root)
        for dest in (self.dest, link / "new"):
            with self.assertRaises(ValueError):
                setup.install(dest, self.image)
        self.assertFalse((self.root / "new").exists())

    @unittest.skipUnless(sys.platform == "darwin", "macOS exclusive rename")
    def test_publish_refuses_even_an_empty_existing_directory(self):
        self.dest.mkdir()
        stage = self.root / "stage"
        stage.mkdir()
        (stage / "marker").touch()
        with self.assertRaises(FileExistsError):
            setup.publish(stage, self.dest)
        self.assertTrue((stage / "marker").exists())
        self.assertEqual(list(self.dest.iterdir()), [])

    def test_bad_compiler_or_missing_consent_cannot_download_sdk(self):
        with patch.object(setup, "fetch") as fetch:
            for compiler in (None, self.image):
                with self.assertRaises(ValueError):
                    setup.compiler_bytes(self.root, compiler, False)
            fetch.assert_not_called()

    def test_read_only_pinned_member_from_sdk(self):
        data = b"fixture compiler bytes"
        package = self.root / "sdk.zip"
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("../outside", b"unrelated")
            archive.writestr("c/Redist/D3D/x64/d3dcompiler_47.dll", data)
        with patch.object(setup, "fetch", return_value=package), \
                patch.object(setup, "COMPILER_SIZE", len(data)):
            with self.assertRaises(ValueError):
                setup.compiler_bytes(self.root, None, True)
            with patch.object(setup, "COMPILER_HASH", hashlib.sha256(data).hexdigest()):
                self.assertEqual(setup.compiler_bytes(self.root, None, True), data)
        self.assertEqual(set(self.root.iterdir()), {self.image, package})

    def test_corrupt_download_refused(self):
        asset = ("https://example.invalid/fixture", 3, hashlib.sha256(b"abc").hexdigest())
        (self.root / "fixture").write_bytes(b"xyz")
        with patch.object(setup.subprocess, "run") as curl:
            with self.assertRaises(ValueError):
                setup.fetch(self.root, asset)
            self.assertIn("=https", curl.call_args.args[0])

    def archive(self, *items):
        path = self.root / "template.tar.xz"
        with tarfile.open(path, "w:xz") as archive:
            for name, link in items:
                item = tarfile.TarInfo(name)
                if link:
                    item.type = tarfile.SYMTYPE
                    item.linkname = link
                else:
                    item.size = 3
                archive.addfile(item, io.BytesIO(b"abc"))
        return path

    def test_relative_framework_links_work(self):
        tar = self.archive(("ignored", None), ("lib/current", "v1"), ("lib/v1", None))
        setup.unpack(tar, "lib", self.dest)
        self.assertEqual((self.dest / "current").read_bytes(), b"abc")
        self.assertFalse((self.dest / "ignored").exists())

    def test_reject_unsafe_paths_and_links(self):
        for i, item in enumerate([("../other", None), ("/absolute", None),
                                  ("lib/bad", "../outside"), ("lib/bad", "/")]):
            with self.assertRaises(ValueError):
                setup.unpack(self.archive(item), "lib", self.root / str(i))

    @unittest.skipUnless(sys.platform == "darwin", "macOS exclusive rename")
    def test_online_prefix_is_optional_and_existing_data_is_kept(self):
        def fake_prefix(bundle, prefix, compiler):
            prefix.mkdir(parents=True)
            (prefix / "system.reg").write_bytes(b"clean")
            (prefix / "internal").symlink_to("system.reg")

        with patch.object(setup, "apple_source"), patch.object(setup, "compiler_bytes"), \
                patch.object(setup, "install_wine"), patch.object(setup, "install_apple"), \
                patch.object(setup, "init_prefix", side_effect=fake_prefix):
            online = self.root / "other/online"
            setup.install(self.dest, self.image, online_prefix=online)
            self.assertEqual((online / "internal").read_bytes(), b"clean")
            (online / "system.reg").write_bytes(b"keep")
            setup.install(self.root / "v2", self.image, online_prefix=online)
            self.assertEqual((online / "system.reg").read_bytes(), b"keep")
            nested = self.root / "v3/online"
            setup.install(self.root / "v3", self.image, online_prefix=nested)
            self.assertEqual((nested / "internal").read_bytes(), b"clean")


if __name__ == "__main__":
    unittest.main()
