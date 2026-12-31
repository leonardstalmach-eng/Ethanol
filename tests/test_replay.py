import json
from pathlib import Path
import tempfile
import unittest
import importlib.util
import shutil
import uuid

src = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('op', src/'opening.py')
op = importlib.util.module_from_spec(spec)
spec.loader.exec_module(op)

class Replay(unittest.TestCase):
    def setUp(self):
        self.cat=json.loads((src/'Replay/missions_catalog.json').read_bytes())

    def test_all_pairs(self):
        good=set()
        for key,m in self.cat['missions'].items():
            for cp in m['checkpoints']:
                pick=key+':'+cp['hash']
                if m.get('replayable',True) and cp.get('playable',True):
                    row=op.request(self.cat,pick).strip().split('|')
                    self.assertEqual(len(row),20)
                    self.assertEqual(row[2:5],[key,cp['hash'],str(cp['ord'])])
                    self.assertEqual(row[14:18],['replay',m['replay_id'],'replay','auto'])
                    good.add(pick)
                else:
                    with self.assertRaises(ValueError): op.request(self.cat,pick)
        self.assertEqual(len(good),1490)
        self.assertEqual(len({k[:8] for k in good}),113)

    def test_strict_selection(self):
        for key in ['72E73A29:BAD','72E73A29:33824F3B|foo','72E73A29:33824F3B\n','--mods','../','00000000:00000000']:
            with self.assertRaises(ValueError): op.request(self.cat,key)

    def test_isolation(self):
        with tempfile.TemporaryDirectory() as d:
            root=Path(d).resolve()
            lib=root/'Library'
            story=lib/'Story/data'/op.TITLE
            original=story/'saves/player/game/SARC0015~0/v1/0'
            prefix=lib/'Runtime-3/free-prefix'
            prefix.mkdir(parents=True)
            (prefix/'system.reg').touch()
            res=root/'res'
            shutil.copytree(src/'Replay',res/'Replay')
            shutil.copy(src/'Replay/missions_catalog.json',res)
            def prepare(selection):
                return op.prepare(root,root/'logs',{'ETHANOL_REPLAY_ID':str(uuid.uuid4()),'LARP_MODS_DIR':'old','ETHANOL_MENU':'old'},selection,res)
            sel='72E73A29:33824F3B'
            with self.assertRaises(ValueError): prepare(sel)
            original.parent.mkdir(parents=True)
            original.write_bytes(b'old')
            with self.assertRaises(ValueError): prepare(sel)
            from unittest.mock import patch
            verify=op.verified
            with patch.object(op,'verified',side_effect=lambda f,d:b'dummy' if f.name=='ViceHook.dll' else verify(f,d)):
                for tail in ('',':scene'):
                    env=prepare(sel+tail)
                    mods=Path(env['GTA6_M5_STATE'])/'mods'
                    self.assertNotIn('ETHANOL_MENU',env)
                    self.assertEqual(env['ETHANOL_TLS'], '0')
                    self.assertEqual(env['LARP_MODS_DIR'],op.wine(mods))
                    self.assertTrue((mods/'EthanolReplay.asi').is_file())
                    self.assertFalse((mods/'EthanolMenu.asi').exists())
                    self.assertEqual((mods/'EthanolCamera.asi').exists(),True)
                    f=Path(env['LARP_MAC_DATA'])/original.relative_to(lib/'Story/data')
                    self.assertEqual(f.read_bytes(),b'old')
                    f.write_bytes(b'progress')
                    self.assertEqual(original.read_bytes(),b'old')
                (res/'Replay/EthanolReplay.asi').write_bytes(b'bad')
                with self.assertRaises(ValueError): prepare(sel)
