"""Drive the actual host-watchdog branch against a private sleeping fixture."""
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time
import unittest

LAUNCH = Path(__file__).resolve().parents[1] / 'Embedded/run_with_eb_shim.sh'
SCRIPT = LAUNCH.read_text()
GUARD = SCRIPT[SCRIPT.index('            # Only exempt this Story renderer'):SCRIPT.index('            cur_ecl="$(awk')]
TEST = 'set -eu\nfor pass in 1; do\n' + GUARD + '  echo checked; exit 0\ndone\necho exempt\n'


@unittest.skipUnless(os.uname().sysname == 'Darwin', 'Mac host ps format')
class StoryWatchdog(unittest.TestCase):
    def test_only_stopped_owner_exempt_and_orphan_wakes(self):
        with tempfile.TemporaryDirectory() as folder, subprocess.Popen(['/bin/sleep', '15']) as child:
            try:
                def ps(field):
                    return subprocess.check_output(['/bin/ps','-ww','-p',str(child.pid),'-o',field+'='], text=True).strip()
                def branch():
                    return subprocess.check_output(['/bin/bash', '-c', TEST], text=True, env=env).strip()
                base = Path(folder)
                marker = base / 'session.hold'
                env = {'PATH':'/usr/bin:/bin', 'RUN_LOG': str(base / 'run.log'),
                       'VODKA_WIN':ps('comm'), 'ETHANOL_STORY_HOLD':str(marker)}
                self.assertEqual(branch(), 'checked')
                marker.write_text(f'{child.pid} {os.getpid()} trial\n')
                self.assertEqual(branch(), 'checked')
                child.send_signal(signal.SIGSTOP)
                for _ in range(10):
                    if 'T' in ps('state'): break
                    time.sleep(.02)
                self.assertEqual(branch(), 'exempt')
                target = env['VODKA_WIN']
                env['VODKA_WIN'] = 'another renderer'
                self.assertEqual(branch(), 'checked')
                env['VODKA_WIN'] = target
                with subprocess.Popen(['/usr/bin/true']) as exited:
                    exited.wait()
                marker.write_text(f'{child.pid} {exited.pid} trial\n')
                self.assertEqual(branch(), 'exempt')
                self.assertFalse(marker.exists())
                self.assertTrue((base / 'session.hold.wake').is_file())
                self.assertNotIn('T', ps('state'))
            finally:
                if child.poll() is None:
                    child.send_signal(signal.SIGCONT)
                    child.terminate()
