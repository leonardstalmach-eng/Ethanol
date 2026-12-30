"""Portable viewer tests run on tiny synthetic files without a game install."""

import os
import struct
import tempfile
import threading
import unittest
from http.client import HTTPConnection
from pathlib import Path
from unittest.mock import patch
from urllib.parse import urlencode

from rpf9 import portable


class PortableBrowserTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve() / "Own files Ø"
        self.root.mkdir()
        (self.root / "Game.RPF").write_bytes(struct.pack("<4s3I20xI24x", b"9FPR", 64, 32, 0, 7))
        (self.root / "pack").mkdir()
        (self.root / "pack" / "config 1.xml").write_text("<config/>")
        (self.root / ".ignore").write_text("hidden")
        (self.root.parent / "outside.txt").write_text("external")
        (self.root / "shortcut").symlink_to(self.root.parent)
        (self.root / "link.txt").symlink_to(self.root.parent / "outside.txt")

    def test_selected_folder_without_exe(self):
        with patch.dict(os.environ, {"ETHANOL_GAME_DIR": str(self.root)}, clear=True):
            self.assertEqual(portable.selected_root(), self.root)
            os.environ["ETHANOL_GAME_DIR"] = str(self.root / "pack")
            with self.assertRaises(ValueError):
                portable.selected_root()
        with patch.dict(os.environ, {"ETHANOL_SCARLETT_EXE": str(self.root / "optional.exe")}, clear=True):
            self.assertEqual(portable.selected_root(), self.root)
        with patch.dict(os.environ, {}, clear=True), self.assertRaises(ValueError):
            portable.selected_root()

    def test_files_and_header(self):
        files = portable.inventory(self.root)
        self.assertEqual([x["rel_path"] for x in files["items"]], ["Game.RPF", "pack/config 1.xml"])
        fields = portable.inspect(self.root, "Game.RPF")["fields"]
        self.assertEqual([x["value"] for x in fields], ["9FPR", 64, 32, 0, 7])
        self.assertEqual(fields[0]["hex"], "39 46 50 52")
        (self.root / "Game.RPF.part").touch()
        self.assertNotIn("fields", portable.inspect(self.root, "Game.RPF"))
        (self.root / "broken.rpf").write_bytes(b"9FPR")
        self.assertNotIn("fields", portable.inspect(self.root, "broken.rpf"))

    def test_bounded_text_and_paths(self):
        self.assertEqual(portable.inspect(self.root, "pack/config 1.xml")["text"], "<config/>")
        (self.root / "text.txt").write_bytes(b"x" * (portable.TEXT_LIMIT + 1))
        self.assertEqual(len(portable.inspect(self.root, "text.txt")["text"]), portable.TEXT_LIMIT)
        for rel in ["../outside.txt", "/etc/passwd", ".ignore", "shortcut/outside.txt", "link.txt", "pack/../Game.RPF", ""]:
            with self.subTest(path=rel), self.assertRaises((ValueError, OSError)):
                portable.inspect(self.root, rel)

    def test_read_only_server_and_media_ranges(self):
        token = "01ab" * 8
        server = portable.make_server(self.root, 0, token)
        self.addCleanup(server.server_close)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.shutdown)
        (self.root / "sample.mp4").write_bytes(b"0123456789")

        def request(route, headers=None, method="GET", session=token):
            conn = HTTPConnection("127.0.0.1", server.server_port, timeout=5)
            conn.request(method, f"/{session}/{route}", headers=headers or {})
            response = conn.getresponse()
            body = response.read()
            conn.close()
            return response.status, body

        self.assertIn(b"Game files", request("")[1])
        self.assertEqual(request("api/info")[0], 200)
        self.assertEqual(request("api/files", session="other")[0], 404)
        self.assertEqual(request("api/files", {"Host": "invalid.local"})[0], 404)
        self.assertEqual(request("api/files", method="POST")[0], 501)
        for path in ["link.txt", "shortcut/outside.txt", "../outside.txt"]:
            self.assertEqual(request("api/files/inspect?" + urlencode({"path": path}))[0], 403)
        self.assertEqual(request("api/files/media?path=Game.RPF")[0], 400)
        url = "api/files/media?path=sample.mp4"
        self.assertEqual(request(url, method="HEAD"), (200, b""))
        self.assertEqual(request(url, {"Range":"bytes=2-5"}), (206, b"2345"))
        self.assertEqual(request(url, {"Range":"bytes=-2"}), (206, b"89"))
        self.assertEqual(request(url, {"Range":"bytes=10-"}), (416, b""))


if __name__ == "__main__":
    unittest.main()
