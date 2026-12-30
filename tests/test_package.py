"""Exercise the client package allowlist without a real installation."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from check_package import CLIENT, verify


class PackagePrivacyTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.app = Path(temp.name) / "Client.app"
        for name in CLIENT:
            dest = self.app / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.touch()

    def test_client_only(self):
        self.assertEqual(verify(self.app), (len(CLIENT), 0))

    def test_refuse_local_state_or_extra_runtime_content(self):
        for name in ("VI-MP/recent-servers.json", "Sessions/sample/pages.log",
                     "directory.png", "Python/lib/example.py", "Resources.env"):
            with self.subTest(name=name):
                path = self.app / "Contents/Resources" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
                with self.assertRaises(ValueError):
                    verify(self.app)
                path.unlink()

    def test_refuse_symbolic_link(self):
        (self.app / "Contents/Resources/link").symlink_to(self.app.parent)
        with self.assertRaises(ValueError):
            verify(self.app)
