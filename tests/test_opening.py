import os
from pathlib import Path
import tempfile
import unittest
import importlib.util
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('opening',Path(__file__).resolve().parents[1]/'opening.py')
opening = importlib.util.module_from_spec(spec)
spec.loader.exec_module(opening)

class Opening(unittest.TestCase):
    def setUp(self):
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root=Path(temp.name).resolve()
        self.lib=self.root/'Library'
        self.game=self.lib/'Story/data'/opening.TITLE
        self.slot=self.game/'saves'/'0009000000000001'/'00000000-0000-0000-0000-00007952987a'
        self.prefix=self.lib/'Runtime-3/free-prefix'
        self.prefix.mkdir(parents=True)
        (self.prefix/'system.reg').write_text('test')
        for k in ('SettingsProfileSettings','Player','SARC0015','Legacy'):
            d=self.slot/(k+'~ff0123456789abcd')/'v5'
            d.mkdir(parents=True)
            (d/'0').write_text(k)
        (self.game/'settings.ini').write_text('density=100%')
        self.cache=self.lib/'Story/cache'
        self.cache.mkdir()
        (self.cache/'pipelines').write_text('old')
        self.env={'GTA6_FREE_PREFIX':str(self.prefix),'GTA6_M5_STATE':str(self.lib/'Story'),'LARP_INPUT_SCRIPT':'qa',
                  'ETHANOL_MENU':'story','LARP_MODS_DIR':'mods','GTA6_EXTRA_DLL':'test','LARP_MAC_DATA':'story'}
    def prep(self):
        return opening.prepare(self.root,self.root/'Logs/Prologue',self.env)
    def test_isolated_writes(self):
        env=self.prep()
        for key in ('ETHANOL_MENU','LARP_MODS_DIR','LARP_INPUT_SCRIPT','GTA6_EXTRA_DLL'):
            self.assertNotIn(key,env)
        game=Path(env['LARP_MAC_DATA'])/opening.TITLE
        self.assertTrue(game.is_relative_to(self.root/'Prologue'))
        self.assertEqual({'Player','SettingsProfileSettings'}, {p.read_text() for p in game.glob('saves/*/*/*/v5/0')})
        (game/'settings.ini').write_text('edited')
        (Path(env['LARP_MAC_CACHE'])/'pipelines').write_text('edited')
        (Path(env['GTA6_FREE_PREFIX'])/'system.reg').write_text('edited')
        self.assertEqual((self.prefix/'system.reg').read_text(),'test')
        self.assertEqual((self.game/'settings.ini').read_text(),'density=100%')
        self.assertEqual((self.cache/'pipelines').read_text(),'old')
    def test_each_play_is_new(self):
        first=self.prep()
        (Path(first['LARP_MAC_DATA'])/'progress').touch()
        second=self.prep()
        self.assertNotEqual(first['LARP_MAC_DATA'],second['LARP_MAC_DATA'])
        self.assertFalse((Path(second['LARP_MAC_DATA'])/'progress').exists())
        self.assertEqual(first['LARP_MAC_CACHE'],second['LARP_MAC_CACHE'])
    def test_refuse_redirected_profile(self):
        (self.slot/'Player~ff0123456789abcd'/'link').symlink_to(self.game)
        with self.assertRaises(ValueError): self.prep()
    def test_refuse_shared_prefix(self):
        target=self.root/'Prologue'
        target.mkdir()
        (target/'free-prefix').symlink_to(self.prefix)
        with self.assertRaises(ValueError): self.prep()
    def test_no_mods_or_multiplayer(self):
        with patch.dict(os.environ, {'ETHANOL_SCARLETT_EXE':__file__}):
            for bad in ['--mods','--menu','--vimp','--faster','--','--prepare']:
                with self.assertRaises(ValueError):opening.launch([bad,__file__])
