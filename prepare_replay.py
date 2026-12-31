"""Supply only the two pinned replay plug-ins for a source build."""
from hashlib import sha256
import os
from pathlib import Path
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parent
VERSION = 'v2.4.4'
URL = f'https://github.com/leonardstalmach-eng/Ethanol/releases/download/{VERSION}/Ethanol-Mac.zip'
PREFIX = 'Ethanol Integrated.app/Contents/Resources/Replay/'
EXPECTED = {
    'EthanolReplay.asi': '1a677ff9dbb475f27aee452c0046806f6b358f350cf90d2ce093a6dbcb9c9d7e',
    'EthanolCamera.asi': '0fbefdf44950ae75c28a57f9b503e9f2a4f692170042e72ad7095e735c58a6de',
}


def materialize(directory, scratch):
    missing = []
    for name, digest in EXPECTED.items():
        path = directory / name
        if not path.exists():
            missing.append(name)
        elif path.is_symlink() or sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f'Unexpected local plug-in {name}. Check your build before continuing.')
    if not missing:
        return

    local = os.environ.get('ETHANOL_REPLAY_ZIP')
    if not local and (scratch / 'Ethanol-Mac.zip').is_file():
        local = scratch / 'Ethanol-Mac.zip'
    archive = Path(local) if local else scratch / 'replay-mac.zip'
    if not local:
        subprocess.run(['/usr/bin/curl', '--disable', '--proto-redir', '=https',
                        '--max-time', '300', '--max-filesize', '180000000',
                        '--fail', '--location', '--proto', '=https',
                        '--retry', '2', '--output', str(archive), URL], check=True)

    pending = {}
    with zipfile.ZipFile(archive) as source:
        for name in missing:
            with source.open(PREFIX + name) as member:
                data = member.read(16 * 1024 * 1024)
            if sha256(data).hexdigest() != EXPECTED[name]:
                raise ValueError(f'Unexpected replay file {name}')
            pending[name] = data
    for name, data in pending.items():
        with (directory / name).open('xb') as output:
            output.write(data)


if __name__ == '__main__':
    materialize(ROOT / 'Replay', Path(sys.argv[1]))
