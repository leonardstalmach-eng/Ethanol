"""Populate a fresh engine folder from local build products or the versioned release."""
from hashlib import sha256
import os
from pathlib import Path
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parent
VERSION = 'v2.4.3'
URL = f'https://github.com/leonardstalmach-eng/Ethanol/releases/download/{VERSION}/Ethanol-Mac.zip'
PREFIX = 'Ethanol Integrated.app/Contents/Resources/Engine/'


def materialize(destination, scratch):
    files = (ROOT / 'engine-inventory.txt').read_text().splitlines()
    hashes = {name: key for key, name in (line.split('  ', 1) for line in
              (ROOT / 'component-sha256.txt').read_text().splitlines())}
    source = os.environ.get('ETHANOL_COMPONENTS')
    archive = None
    if not source:
        package = os.environ.get('ETHANOL_MAC_ZIP')
        if not package:
            package = scratch / 'Ethanol-Mac.zip'
            print('Fetching verified runtime components from the 2.4.3 release', flush=True)
            subprocess.run(['/usr/bin/curl', '--disable', '--proto', '=https', '--proto-redir', '=https',
                            '--fail', '--location', '--silent', '--show-error', '--max-time', '300',
                            '--max-filesize', '180000000', '-o', str(package), URL], check=True)
        archive = zipfile.ZipFile(package)
    destination.mkdir()
    try:
        for name in files:
            if Path(name).is_absolute() or '..' in Path(name).parts:
                raise ValueError('Unsafe engine inventory entry')
            if name in hashes:
                if archive:
                    info = archive.getinfo(PREFIX + name)
                    if info.file_size > 96 * 1024**2:
                        raise ValueError('Unexpected component size')
                    data = archive.read(info)
                else:
                    data = (Path(source) / name).read_bytes()
                if sha256(data).hexdigest() != hashes[name]:
                    raise ValueError('Component failed verification: ' + name)
            else:
                data = (ROOT / 'Embedded' / name).read_bytes()
            out = destination / name
            out.parent.mkdir(parents=True, exist_ok=True)
            with out.open('xb') as f:
                f.write(data)
            out.chmod(0o755 if out.suffix in ('.sh', '.dylib', '.exe', '.asi', '.dll') else 0o644)
    finally:
        if archive:
            archive.close()


if __name__ == '__main__':
    materialize(Path(sys.argv[1]), Path(sys.argv[2]))
