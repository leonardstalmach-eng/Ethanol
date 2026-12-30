"""Client selection tests without a Wine prefix, a game or network access."""

import contextlib
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


path = Path(__file__).resolve().parents[1] / 'community.py'
spec = importlib.util.spec_from_file_location('community', path)
community = importlib.util.module_from_spec(spec)
spec.loader.exec_module(community)


class JoinArguments(unittest.TestCase):
    flags = ["--layer", "/synthetic", "--session", "A" * 36]
    data = b'{"name":"SamplePlayer","address":"8.8.8.8:7788"}'

    def test_pipe_and_explicit_arguments_agree(self):
        explicit = community.parse_arguments(self.flags + ["--address", "8.8.8.8:7788", "--name", "SamplePlayer"])
        piped = community.parse_arguments(self.flags + ["--join-stdin"], io.BytesIO(self.data.ljust(512)))
        self.assertEqual((explicit.name, explicit.address), (piped.name, piped.address))
        community.validate(piped.address, piped.name, piped.session)

    def test_invalid_inputs_are_bounded_and_not_echoed(self):
        for data in [b"", b"\xff", b"[]", b"null", b'{"name":"SamplePlayer"}', self.data + self.data,
                     self.data.replace(b'"SamplePlayer"', b'123'),
                     self.data.replace(b'"8.8.8.8:7788"', b'null'),
                     self.data[:-1] + b',"other":1}', self.data[:-1] + b',"name":"Again"}',
                     self.data.ljust(513), self.data.ljust(4096)]:
            with self.subTest(data=data[:50]):
                stream = io.BytesIO(data)
                with self.assertRaisesRegex(ValueError, "^Invalid multiplayer join request[.]$"):
                    community.parse_arguments(self.flags + ["--join-stdin"], stream)
                self.assertLessEqual(stream.tell(), 513)

    def test_reject_incomplete_or_mixed_input_before_reading(self):
        for extra in [[], ["--address", "8.8.8.8:7788"], ["--name", "SamplePlayer"],
                      ["--join-stdin", "--address", "8.8.8.8:7788"], ["--join-stdin", "--name="],
                      ["--join-stdin", "--name", "SamplePlayer", "--address", "8.8.8.8:7788"],
                      ["--join-stdin", "SamplePlayer"]]:
            stream, errors = io.BytesIO(self.data), io.StringIO()
            with contextlib.redirect_stderr(errors), self.assertRaises(SystemExit) as failure:
                community.parse_arguments(self.flags + extra, stream)
            self.assertEqual(failure.exception.code, 2)
            self.assertNotIn("SamplePlayer", errors.getvalue())
            self.assertNotIn("8.8.8.8", errors.getvalue())
            self.assertEqual(stream.tell(), 0)

    def test_launcher_rejects_bad_names_and_hosts_without_echoing(self):
        for data in [self.data.replace(b"8.8.8.8", candidate)
                     for candidate in (b"secret.invalid", b"127.0.0.1", b"10.0.0.1")] + [
                         self.data.replace(b"SamplePlayer", b"Sample Player")]:
            args = community.parse_arguments(self.flags + ["--join-stdin"], io.BytesIO(data))
            with patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(
                    ValueError, r"^(Choose a public server from the directory|Invalid multiplayer profile)[.]$"):
                community.play(args)


class Clients(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        home = Path(temp.name).resolve()
        self.out = home / 'mods'
        self.out.mkdir()
        clients = {}
        for version, files in community.CLIENTS.items():
            pins = {}
            for name in files:
                dest = home / version / 'windows' / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                payload = (version + '/' + name).encode()
                dest.write_bytes(payload)
                pins[name] = hashlib.sha256(payload).hexdigest()
            clients[version] = pins
        stub = patch.multiple(community, HOME=home, CLIENTS=clients)
        stub.start()
        self.addCleanup(stub.stop)

    def test_session_privacy_and_client_handoff(self):
        home = community.HOME
        for path in ["run_with_eb_shim.sh", "Runtime-3/free-wine/wswine.bundle/bin/wine", "free-prefix/system.reg"]:
            (home / path).parent.mkdir(parents=True, exist_ok=True)
            (home / path).touch()
        env = dict(ETHANOL_PORTABLE_HOME=str(home), ETHANOL_GAME_DIR=str(home),
                   ETHANOL_SCARLETT_EXE=str(home / "stub.exe"))
        with patch.dict(os.environ, env, clear=True), patch.object(community, "verify_pages"), \
                patch.object(community.subprocess, "run") as run:
            for version, key in zip(community.CLIENTS, ("A" * 36, "B" * 36)):
                args = community.parse_arguments(
                    ["--layer", str(home), "--session", key, "--client", version, "--join-stdin", "--check"],
                    io.BytesIO(JoinArguments.data))
                community.play(args)
                config = home / "Sessions" / key / "mods/vimp.ini"
                self.assertEqual(config.read_text().splitlines(), [
                    "[vimp]", "voice=0", "personal_pages=0", "log_upload=0", "log_upload_previous=0"])
                command = " ".join(run.call_args.args[0])
                child_env = run.call_args.kwargs["env"]
                for field, expected in (("VIMP_SERVER", "8.8.8.8:7788"), ("VIMP_NAME", "SamplePlayer")):
                    self.assertNotIn(expected, command)
                    self.assertEqual(child_env[field], expected)

    def test_missing_portable_environment_is_rejected_before_staging(self):
        args = SimpleNamespace(address="8.8.8.8:7788", name="TestUser", session="A" * 36)
        with patch.dict(os.environ, {}, clear=True), patch.object(community.subprocess, "run") as run:
            for value in ("", "relative"):
                os.environ["ETHANOL_PORTABLE_HOME"] = value
                with self.assertRaisesRegex(ValueError, "portable runtime"):
                    community.play(args)
            os.environ["ETHANOL_PORTABLE_HOME"] = str(community.HOME)
            with self.assertRaisesRegex(ValueError, "game folder"):
                community.play(args)
            run.assert_not_called()
        self.assertFalse((community.HOME / 'Sessions').exists())

    def test_builds_have_the_same_limited_plugin_set(self):
        self.assertEqual(set(community.CLIENTS), {'0.4.0', '0.4.1-beta.2'})
        for version, files in community.CLIENTS.items():
            out = self.out / version
            out.mkdir()
            (community.HOME / version / 'windows' / 'extra.asi').write_bytes(b'ignored')
            community.session_files(out, version)
            self.assertEqual({p.name for p in out.iterdir()}, {'ViceHook.dll', 'vimp.asi', 'vimp.exe', 'nui-cef'})
            for name in files:
                self.assertEqual((out / name).read_bytes(), (version + '/' + name).encode())

    def test_bad_release_is_rejected(self):
        for choice in ['../0.4.0', '0.4.1-beta.3', 'https://example.com', '', None]:
            with self.assertRaises(ValueError):
                community.session_files(self.out, choice)
        self.assertEqual(list(self.out.iterdir()), [])

    def test_mixed_build_never_stages_or_falls_back(self):
        last = 'nui-cef/vimp_nui_game.dll'
        target = community.HOME / community.BETA / 'windows' / last
        target.write_bytes((community.HOME / community.STABLE / 'windows' / last).read_bytes())
        with self.assertRaises(ValueError):
            community.session_files(self.out, community.BETA)
        self.assertEqual(list(self.out.iterdir()), [])

    def test_linked_files_are_rejected_even_with_matching_hash(self):
        target = community.HOME / community.STABLE / 'windows/vimp.asi'
        moved = target.rename(self.out.parent / 'linked')
        target.symlink_to(moved)
        with self.assertRaises(ValueError):
            community.session_files(self.out, community.STABLE)
        self.assertEqual(list(self.out.iterdir()), [])


if __name__ == '__main__':
    unittest.main()
