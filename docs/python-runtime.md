# Python for the Apple silicon build

The integrated preview bundles a verified interpreter for the offline viewer. See the [complete build procedure](build.md) for engine inputs. Start from the root of a clean source checkout.

```bash
./build.sh build/standalone
./check.sh "build/standalone/Ethanol Integrated.app"
```

The build host needs Xcode Command Line Tools and either Python 3.14 with `compression.zstd` or Python 3.9+ with `zstd` on PATH. Set `PYTHON` to an interpreter path if needed. The test runner supports 3.12–3.14. These build tools are unnecessary on the recipient’s Mac.

The Python packaging step downloads a single archive from the [Astral python-build-standalone 20260901 release](https://github.com/astral-sh/python-build-standalone/releases/tag/20260901). To package offline, supply a local copy of the exact archive below. Both paths verify its length and SHA-256 before extraction.

```bash
export ETHANOL_MAC_ZIP="$HOME/Downloads/Ethanol-Mac.zip"
export ETHANOL_PYTHON_ARCHIVE="$HOME/Downloads/cpython-3.12.14+20260901-aarch64-apple-darwin-pgo+lto-full.tar.zst"
./build.sh build/offline
```

## Provenance and notices

* [CPython 3.12.14 for arm64 macOS, PGO + LTO](https://github.com/astral-sh/python-build-standalone/releases/download/20260901/cpython-3.12.14%2B20260901-aarch64-apple-darwin-pgo%2Blto-full.tar.zst)
* Archive length 54,682,677 bytes
* SHA-256 `dbefa04d4107b449e17022f9c78d3eacbd37a1aa8c166c6220dbd95addf3f318`

The app contains Astral’s interpreter with a new ad hoc signature and a selection of unmodified Python standard library sources. The runtime excludes pip, site-packages, Tk, developer tools, test suites and sample data. The interpreter links system libraries and includes the required native modules. No user Python installation or virtual environment is copied.

Keep the [Python Software Foundation licensing history and notices](https://docs.python.org/3.12/license.html) in `Contents/Resources/Python/lib/python3.12/LICENSE.txt`. The archive’s 19 dependency and interpreter notices are preserved under `Contents/Resources/Python/licenses/`. Some notices describe optional dependencies omitted from the app. Python and its dependencies retain their upstream terms.

For other build tooling, call `bash bundle-python.sh "$app"` on a fresh unsigned bundle after creating `Contents/Resources` and before signing the outer app. The helper signs and checks only `Contents/Resources/Python/bin/python3.12`. The app uses that executable with isolated mode and bytecode writes disabled. The ad hoc signatures are for local review. Distribution signing and notarization are separate steps.
