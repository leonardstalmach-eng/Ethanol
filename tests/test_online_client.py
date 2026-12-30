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


class ClientFixture(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        home = Path(temp.name).resolve() / 'VI-MP'
        home.mkdir()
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
        stub = patch.multiple(community, HOME=home, CLIENTS=clients, PAGES=home / community.STABLE / "nui-local")
        stub.start()
        self.addCleanup(stub.stop)


class Clients(ClientFixture):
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


class WinMac(ClientFixture):
    engines = ("WinMac-0.1.22", "WinMac-0.1.22-GPTK3")
    required = ("tools/macos/repro-native.sh", "target/wine-cx/bin/wine", "target/wine-cx/bin/wineserver",
                "target/engine/x86_64-pc-windows-gnullvm/release/winmac.exe")

    def setUp(self):
        super().setUp()
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.processes = stack.enter_context(patch.object(community, "subprocess"))
        self.pages = stack.enter_context(patch.object(community, "server_pages"))
        for operation in ("socket.socket", "socket.getaddrinfo"):
            stack.enter_context(patch(operation, side_effect=AssertionError("Unexpected network access")))

        # Exercise the actual helper integrity check with synthetic files.
        community.PAGES.mkdir(parents=True)
        pins = {}
        for name in community.OFFICIAL_PAGE_PIN:
            path = community.PAGES / name
            path.write_bytes(name.encode())
            if name == "vimp-nui-host":
                path.chmod(0o700)
            pins[name] = hashlib.sha256(path.read_bytes()).hexdigest()
        stack.enter_context(patch.object(community, "OFFICIAL_PAGE_PIN", pins))

        root = community.HOME.parent
        self.library = root / "Library"
        self.game = root / "Game Files"
        self.game.mkdir()
        self.exe = root / "Separate executable.exe"
        self.exe.touch()
        for engine in self.engines:
            for name in self.required:
                path = self.library / engine / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
        self.picture = dict(WINMAC_OUTPUT="1280x720", WINMAC_CONSOLE="series-s", WINMAC_UPSCALER="metalfx",
                            WINMAC_UPSCALER_MODE="quality", WINMAC_FIDELITYFX_METALFX="temporal",
                            WINMAC_METAL_FPS_OVERLAY="1")
        env = dict(HOME=str(root), ETHANOL_PORTABLE_HOME=str(self.library),
                   ETHANOL_GAME_DIR=str(self.game), ETHANOL_SCARLETT_EXE=str(self.exe), **self.picture)
        for key in ("WINEPREFIX", "WINEDLLOVERRIDES", "WINMAC_DATA_DIR", "WINMAC_CACHE_DIR", "WINMAC_MODS",
                    "WINMAC_MODS_DIR", "WINMAC_KEYS", "WINMAC_SAVES_FOLDER", "WINMAC_GAME_DIR", "WINMAC_GPU",
                    "WINMAC_FRAME_RATE", "WINMAC_METALFX_FG", "WINMAC_CROWD_DENSITY", "WINMAC_TRAFFIC_DENSITY",
                    "WINMAC_DRAW_SCALE", "VIMP_SERVER", "VIMP_NAME", "VIMP_NUI_MAC_TOKEN", "VIMP_NUI_HOST",
                    "ETHANOL_ONLINE_SESSION", "DYLD_INSERT_LIBRARIES", "BASH_ENV", "PATH"):
            env[key] = "untrusted-parent-value"
        stack.enter_context(patch.dict(os.environ, env, clear=True))
        self.serial = 0

    def args(self, engine=engines[0], client=community.STABLE, check=True):
        self.serial += 1
        flags = ["--winmac", "--layer", str(self.library / engine), "--session", f"{self.serial:036x}",
                 "--client", client, "--join-stdin"]
        if check:
            flags.append("--check")
        return community.parse_arguments(flags, io.BytesIO(JoinArguments.data))

    def test_check_is_offline_and_executes_nothing(self):
        for engine in self.engines:
            args = self.args(engine)
            self.assertEqual(community.play(args), 0)
            self.assertTrue((community.HOME / "Sessions" / args.session / "mods/vimp.ini").is_file())
        self.assertEqual(self.processes.mock_calls, [])
        self.pages.assert_not_called()
        self.assertFalse((community.HOME / "active.lock").exists())

    def test_isolated_launch_for_each_engine_and_client(self):
        self.processes.Popen.return_value.__enter__.return_value.wait.return_value = 17
        for engine in self.engines:
            for client in (community.STABLE, community.BETA):
                with self.subTest(engine=engine, client=client):
                    args = self.args(engine, client, check=False)
                    layer = self.library / engine
                    profile = community.HOME / engine
                    folder = community.HOME / "Sessions" / args.session
                    mods = folder / "mods"
                    self.assertEqual(community.play(args), 17)
                    command = ["/bin/bash", str(layer / self.required[0]), str(self.exe), "--", "-skipToIIS"]
                    env = self.processes.Popen.call_args.kwargs["env"]
                    self.processes.Popen.assert_called_once_with(command, env=env, cwd=layer, start_new_session=True)
                    self.pages.assert_called_once_with(folder, env)
                    self.processes.Popen.reset_mock()
                    self.pages.reset_mock()
                    self.assertNotIn("untrusted-parent-value", env.values())
                    wanted = dict(self.picture, WINEPREFIX=str(profile / "prefix"),
                                  WINMAC_DATA_DIR=community.wine(profile / "data"),
                                  WINMAC_CACHE_DIR=community.wine(profile / "cache"),
                                  WINMAC_GAME_DIR=community.wine(self.game), WINMAC_MODS_DIR=community.wine(mods),
                                  WINMAC_SAVES_FOLDER="0", WINMAC_MODS="0", WINMAC_KEYS="", WINMAC_GPU="metal", WINMAC_PREWARM="auto",
                                  WINMAC_FRAME_RATE="30", WINMAC_METALFX_FG="0", WINMAC_CROWD_DENSITY="1",
                                  WINMAC_TRAFFIC_DENSITY="1", WINMAC_DRAW_SCALE="1",
                                  VIMP_NUI_HOST=community.wine(community.PAGES / "vimp-nui-mac.exe"),
                                  VIMP_SERVER=args.address, VIMP_NAME=args.name, VIMP_FREEROAM="1")
                    for key, value in wanted.items():
                        self.assertEqual(env.get(key), value, key)
                    self.assertEqual((mods / "vimp.ini").read_text().splitlines(), [
                        "[vimp]", "voice=0", "personal_pages=0", "log_upload=0", "log_upload_previous=0"])
                    for name in community.CLIENTS[client]:
                        self.assertEqual((mods / name).read_bytes(), (client + "/" + name).encode())
                    self.assertFalse((layer / "target/wineprefix-play").exists())

    def test_toolkit_root_cannot_redirect_to_another_install(self):
        original = self.library / self.engines[0]
        original.rename(self.library / "Previous")
        original.symlink_to(self.library / self.engines[1])
        with self.assertRaisesRegex(ValueError, "WinMac"):
            community.play(self.args())
        self.pages.assert_not_called()

    def test_cancel_during_prewarm_only_stops_the_child_group(self):
        proc = self.processes.Popen.return_value.__enter__.return_value
        proc.pid = 123456
        def finish(**kwargs):
            if kwargs.get('timeout') == 0.5:
                community.signal.getsignal(community.signal.SIGTERM)()
                raise TimeoutError
            return -15
        self.processes.TimeoutExpired = TimeoutError
        proc.wait.side_effect = finish
        prior = community.signal.getsignal(community.signal.SIGTERM)
        with patch.object(community.os, "killpg") as stop:
            self.assertEqual(community.play(self.args(check=False)), -15)
            stop.assert_called_once_with(proc.pid, community.signal.SIGTERM)
        self.assertEqual(community.signal.getsignal(community.signal.SIGTERM), prior)
        self.pages.return_value.__exit__.assert_called_once()

    def test_missing_engine_components_and_unknown_installations_fail_before_staging(self):
        with self.assertRaises((ValueError, FileNotFoundError)):
            community.play(self.args("Missing"))
        for name in self.required:
            with self.subTest(name=name):
                path = self.library / self.engines[0] / name
                path.unlink()
                with self.assertRaisesRegex(ValueError, "WinMac"):
                    community.play(self.args())
                path.touch()
        original = self.library / self.engines[0]
        unknown = original.rename(self.library / "OtherEngine")
        with self.assertRaisesRegex(ValueError, "WinMac"):
            community.play(self.args(unknown.name))
        original.symlink_to(unknown.rename(self.library.parent / original.name))
        with self.assertRaisesRegex(ValueError, "WinMac"):
            community.play(self.args())
        self.assertFalse((community.HOME / "Sessions").exists())
        self.assertEqual(self.processes.mock_calls, [])

    def test_redirected_engine_components_are_refused(self):
        target = self.library.parent / "outside the engine"
        target.touch()
        for name in self.required:
            with self.subTest(name=name):
                path = self.library / self.engines[0] / name
                path.unlink()
                path.symlink_to(target)
                try:
                    with self.assertRaisesRegex(ValueError, "WinMac"):
                        community.play(self.args())
                finally:
                    path.unlink()
                    path.touch()
        self.assertFalse((community.HOME / "Sessions").exists())
        self.assertEqual(self.processes.mock_calls, [])

    def test_linked_profiles_and_sessions_never_touch_the_target(self):
        external = community.HOME.parent / "Story"
        external.mkdir()
        profile = community.HOME / self.engines[0]
        for linked in (community.HOME / "Sessions", profile, profile / "prefix", profile / "data", profile / "cache"):
            with self.subTest(link=linked.name):
                linked.parent.mkdir(exist_ok=True)
                linked.symlink_to(external)
                with self.assertRaisesRegex(ValueError, "without links"):
                    community.play(self.args())
                linked.unlink()
                self.assertEqual(list(external.iterdir()), [])
        self.assertEqual(self.processes.mock_calls, [])

    def test_invalid_or_reused_session_is_rejected(self):
        args = self.args()
        for invalid in ("../Story", "SamplePlayer", "a" * 35 + "/"):
            args.session = invalid
            with self.assertRaisesRegex(ValueError, "profile"):
                community.play(args)
        self.assertFalse((community.HOME / "Sessions").exists())
        args = self.args()
        self.assertEqual(community.play(args), 0)
        with self.assertRaises(FileExistsError):
            community.play(args)
        self.assertEqual(self.processes.mock_calls, [])


if __name__ == '__main__':
    unittest.main()
