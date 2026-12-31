"""No game or multiplayer connection required."""
import argparse
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import uuid
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import faster

class FasterSessions(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root=Path(tmp.name).resolve()/"Ethanol Integrated"/"FasterMP"
        self.root.mkdir(parents=True)
        self.good=b"8.8.8.8:30120 "+b"a"*64+b" free"
        self.prefix=self.root/'free-prefix'
        self.local=self.prefix/'drive_c/users/Example/AppData/Local'
        self.local.mkdir(parents=True)
        (self.prefix/'system.reg').touch()
        self.prefs=self.local/'larp/mods-data/sixm'
        self.req=self.prefs/'launch-join.txt'
        self.game=self.root.parent/'Game Files'
        self.game.mkdir()
        self.exe=self.game/'game_scarlett_master.exe'
        self.exe.touch()
        self.parent=dict(HOME=str(self.root.parent),ETHANOL_GAME_DIR=str(self.game),
            ETHANOL_SCARLETT_EXE=str(self.exe),ETHANOL_MENU='UNSAFE',LARP_MODS_DIR='UNSAFE',
            VIMP_NAME='UNSAFE',VIMP_SERVER='UNSAFE',SIXM_LAUNCH_JOIN='UNSAFE')
        self.opts=argparse.Namespace(target=self.good,session=str(uuid.uuid4()),size='1280x720',
            scale='0.67',metalfx=True,borderless=False,check=False,select_player=False)
        self.payload={'sixm.dll':b'stub','sixm_host.dll':b'host'}

    def test_strict_address(self):
        self.assertEqual(faster.destination(self.good),self.good+b'\n')
        for bad in [b"127.0.0.1:30120",b"10.0.0.1:30120",b"8.8.8.8:0",b"8.8.8.8:99999",b"localhost:9"]:
            with self.assertRaises(ValueError):
                faster.destination(bad+self.good[self.good.index(b' '):])
        for bad in [self.good+b'\n',self.good.replace(b'a'*64,b'a'*63),
                    self.good.replace(b' free',b' bad'),self.good+b' '*600]:
            with self.assertRaises(ValueError):
                faster.destination(bad)

    def test_aborted_launch_does_not_leave_request(self):
        env={}
        prefs=faster.settings(self.prefix)
        with self.assertRaises(RuntimeError):
            with faster.one_launch(prefs,self.good,env):
                self.assertEqual(env['SIXM_LAUNCH_JOIN'],'1')
                self.assertEqual(self.req.read_bytes(),self.good+b'\n')
                self.assertEqual(self.req.stat().st_mode & 0o777,0o600)
                raise RuntimeError
        self.assertFalse(self.req.exists())
        self.assertFalse(env)

    def test_existing_request_is_preserved(self):
        prefs=faster.settings(self.prefix)
        self.req.write_bytes(b'leave in place')
        with self.assertRaises(ValueError):
            with faster.one_launch(prefs,self.good,{}):
                self.fail()
        self.assertEqual(self.req.read_bytes(),b'leave in place')

    def test_no_story_or_other_multiplayer_input(self):
        for target,select in [(None,False),(self.good,False),(self.good.split()[0]+b' '+b'a'*64+b' free',True)]:
            self.opts.select_player=select
            self.opts.target=target
            self.opts.session=str(uuid.uuid4())
            def inspect(cmd,env,**kwargs):
                self.assertIn('--online-faster',cmd)
                self.assertIn('--no-fg',cmd)
                self.assertFalse(set(cmd)&{'--menu','--mods','--online-vimp'})
                self.assertNotIn('UNSAFE',env.values())
                self.assertNotIn('VIMP_NAME',env)
                self.assertNotIn('VIMP_SERVER',env)
                self.assertEqual(env['GTA6_FREE_PREFIX'],str(self.prefix))
                self.assertEqual(env['ETHANOL_TLS'],'0')
                self.assertEqual(env['LARP_MODS_DIR_ONLY'],'1')
                self.assertEqual(env['FASTERMP_NO_ANALYTICS'],'1')
                self.assertEqual(set(x.name for x in (kwargs['cwd']/'mods').iterdir()),set(self.payload))
                self.assertTrue((self.prefs/'no-update.txt').is_file())
                self.assertEqual(self.req.exists(),bool(target))
                self.assertEqual('SIXM_LAUNCH_JOIN' in env,bool(target))
                self.assertEqual('LARP_INPUT_SCRIPT' in env,select)
                if select:
                    fixture=kwargs['cwd']/'player.txt'
                    self.assertEqual(fixture.read_bytes(),b'f430 press A 275\n')
                    self.assertEqual(env['LARP_INPUT_SCRIPT'],'Z:'+str(fixture).replace('/',chr(92)))
                if target:
                    self.assertNotIn(target.decode().split()[0],' '.join(cmd))
                    self.req.unlink()
                return argparse.Namespace(returncode=0)
            with patch.object(faster.install_faster,'verified',return_value=self.payload),patch.object(faster.subprocess,'run',side_effect=inspect):
                self.assertEqual(faster.session(self.root,self.opts,self.parent,self.root/'Engine'),0)
            self.assertFalse(self.req.exists())

    def test_profile_selection_needs_free_roam(self):
        for target in [None, self.good.rsplit(b' ',1)[0]+b' story', self.good.rsplit(b' ',1)[0]+b' any']:
            self.opts.target=target
            self.opts.session=str(uuid.uuid4())
            self.opts.select_player=True
            with patch.object(faster.install_faster,'verified',return_value=self.payload),patch.object(faster.subprocess,'run') as run:
                with self.assertRaises(ValueError):
                    faster.session(self.root,self.opts,self.parent,self.root/'Engine')
                run.assert_not_called()

    def test_extra_plugin_or_bad_session_fails_closed(self):
        with patch.object(faster.install_faster,'verified',return_value={**self.payload,'extra.asi':b'no'}),patch.object(faster.subprocess,'run') as run:
            for session in [self.opts.session,"../escape"]:
                self.opts.session=session
                with self.assertRaises(ValueError):
                    faster.session(self.root,self.opts,self.parent,self.root/'Engine')
            run.assert_not_called()
        self.assertFalse((self.root/'Sessions').exists())
