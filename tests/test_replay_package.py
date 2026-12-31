"""Offline release and source-build checks. No executable is run."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

import prepare_replay as plugins


class PluginSourceBuild(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.dest = self.root / "Replay"
        self.dest.mkdir()
        self.src = plugins.ROOT / "Replay"
        self.zip = self.root / "Ethanol-Mac.zip"

    def bundle(self, wrong=False):
        with ZipFile(self.zip, 'x') as out:
            for name in plugins.EXPECTED:
                data = (self.src / name).read_bytes()
                if wrong and name == "EthanolCamera.asi":
                    data += b"modified"
                out.writestr(plugins.PREFIX + name, data)
            out.writestr(plugins.PREFIX + "../extra", b"unrelated")

    def test_import_only_pinned_pair(self):
        self.bundle()
        with patch.dict(os.environ, {'ETHANOL_REPLAY_ZIP': ''}):
            plugins.materialize(self.dest, self.root)
        self.assertEqual(set(p.name for p in self.dest.iterdir()), set(plugins.EXPECTED))
        self.assertFalse((self.root / "extra").exists())
        for name in plugins.EXPECTED:
            self.assertEqual((self.dest / name).read_bytes(), (self.src / name).read_bytes())

    def test_reject_modified_plugin_before_writing(self):
        self.bundle(wrong=True)
        with patch.dict(os.environ, {'ETHANOL_REPLAY_ZIP': str(self.zip)}):
            with self.assertRaises(ValueError):
                plugins.materialize(self.dest, self.root)
        self.assertEqual(list(self.dest.iterdir()), [])

    def test_never_replace_local_build(self):
        path = self.dest / "EthanolCamera.asi"
        path.write_bytes(b"custom")
        with self.assertRaises(ValueError):
            plugins.materialize(self.dest, self.root)
        self.assertEqual(path.read_bytes(), b"custom")
