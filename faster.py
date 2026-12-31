"""One private FasterMP session. Never stage a Story or VI:MP plugin here."""
import argparse, fcntl, ipaddress, os, re, sys, subprocess, tempfile, uuid
from contextlib import contextmanager
from pathlib import Path
RES=Path(__file__).resolve().parent
sys.path.insert(0,str(RES))
import runtime_setup as rt
import install_faster

def ready_prefix(root, runtime):
    prefix=root/'free-prefix'
    if not prefix.exists():
        bundle=runtime/'free-wine/wswine.bundle'
        compiler=rt.compiler_bytes(None,runtime/'free-prefix/drive_c/windows/system32/d3dcompiler_47.dll',False)
        with tempfile.TemporaryDirectory(dir=root,prefix='.setup-') as td:
            stage=Path(td)/'free-prefix'
            rt.init_prefix(bundle,stage,compiler)
            rt.publish(stage,prefix)
    if prefix.resolve()!=prefix or not (prefix/'system.reg').is_file():
        raise ValueError('Check the FasterMP profile.')
    return prefix

def private(path):
    if path.resolve()!=path:
        raise ValueError('Unexpected linked directory.')
    path.mkdir(mode=0o700,parents=True,exist_ok=True)
    return path

def destination(raw):
    """Match the publisher's one-line launch-join.txt protocol."""
    if len(raw) > 512:
        raise ValueError('FasterMP selected server is invalid.')
    match = re.fullmatch(rb'([0-9.]+):([1-9][0-9]{0,4}) ([a-fA-F0-9]{64}) (free|story|any)', raw)
    if not match:
        raise ValueError('FasterMP selected server is invalid.')
    host = ipaddress.IPv4Address(match[1].decode('ascii'))
    if not host.is_global or host.is_multicast or host.is_reserved or int(match[2]) > 65535:
        raise ValueError('Choose a public FasterMP entry.')
    return raw + b'\n'


def settings(prefix):
    users = prefix/'drive_c/users'
    candidates = [p for p in users.glob('*/AppData/Local') if p.parent.parent.name.lower() not in ('public', 'default', 'default user')]
    if len(candidates) != 1:
        raise ValueError('Expected a single FasterMP user.')
    prefs = private(candidates[0]/'larp/mods-data/sixm')
    pin = prefs/'no-update.txt'
    if pin.is_symlink() or (pin.exists() and not pin.is_file()):
        raise ValueError('Unexpected update file.')
    if not pin.exists():
        pin.touch(exist_ok=False)
    return prefs


@contextmanager
def one_launch(prefs, raw, env):
    # A launcher request belongs only to the confirmed launch. A failed
    # startup must not leave the server endpoint for a later attempt.
    if raw is None:
        yield
        return
    line = destination(raw)
    target = prefs/'launch-join.txt'
    if target.is_symlink() or target.exists():
        raise ValueError('Another launch request is pending.')
    with tempfile.NamedTemporaryFile(dir=prefs, prefix='.join-') as staged:
        staged.write(line)
        staged.flush()
        os.link(staged.name, target)
        env['SIXM_LAUNCH_JOIN'] = '1'
        try:
            yield
        finally:
            env.pop('SIXM_LAUNCH_JOIN',None)
            if not target.is_symlink() and target.exists() and os.path.samefile(staged.name, target):
                target.unlink()


def session(root, args, parent, layer):
    if str(uuid.UUID(args.session))!=args.session.lower():
        raise ValueError('Unexpected session ID.')
    runtime=root.parent/'Library/Runtime-3'
    game=Path(parent['ETHANOL_SCARLETT_EXE'])
    directory=Path(parent['ETHANOL_GAME_DIR'])
    if (not game.is_absolute() or game.name.lower()!='game_scarlett_master.exe'
            or not game.is_file() or not directory.is_absolute() or not directory.is_dir()):
        raise ValueError('Reconnect game files.')
    checked=install_faster.verified(root)
    if set(checked)!={'sixm.dll','sixm_host.dll'}:
        raise ValueError('FasterMP failed verification.')
    prefix=ready_prefix(root,runtime)
    prefs=settings(prefix)
    data=private(root/'data')
    sessions=private(root/'Sessions')
    folder=sessions/args.session
    folder.mkdir(mode=0o700)
    mods=private(folder/'mods')
    for name,payload in checked.items():
        with (mods/name).open('xb') as f:
            f.write(payload)
    env={k:parent[k] for k in ('HOME','USER','LOGNAME','LANG','TMPDIR','ETHANOL_SHADER_PANEL',
        'ETHANOL_DOCK_ICON','ETHANOL_SOUND_DEVICE') if k in parent}
    env.update(PATH='/usr/bin:/bin:/usr/sbin:/sbin', WINEDEBUG='fixme-win',
        ETHANOL_GAME_DIR=str(directory), ETHANOL_PORTABLE_HOME=str(root.parent/'Library'),
        GTA6_FREE_PREFIX=str(prefix), GTA6_FREE_WINE_DIR=str(runtime/'free-wine'),
        GTA6_M5_STATE=str(root), GTA6_M5_LOGS=str(folder/'logs'), LARP_MAC_DATA=str(data),
        LARP_MAC_CACHE=str(root/'shader-cache'), ETHANOL_ONLINE_SESSION=args.session,
        # Use the stock VODKA thread-local storage thunks for the FasterMP host.
        # This setting only applies to this Online child, never to Story.
        ETHANOL_TLS='0', LARP_MODS_DIR_ONLY='1', FASTERMP_NO_ANALYTICS='1')
    cmd=['/bin/bash',str(layer/'run_with_eb_shim.sh'),'--ethanol','--lit','--smooth','--no-hud',
        '--sun-pack','--borderless' if args.borderless else '--windowed','--res',args.size,
        '--fps','30','--no-fg','--online-faster']
    if args.scale=='1':
        cmd+=['--no-fsr']
    else:
        cmd+=['--scale',args.scale,'--metalfx' if args.metalfx else '--fsr']
    if args.check:
        cmd+=['--print-env']
    cmd.append(str(game))
    if args.select_player:
        if not args.target or not destination(args.target).endswith(b' free\n'):
            raise ValueError('Player selection needs an explicit free-roam destination.')
        # One gamepad event in this engine instance only. The profile prompt
        # renders at ~frame 250 on this Mac. Avoid wall-clock or repeated input.
        fixture=folder/'player.txt'
        with fixture.open('x',encoding='ascii') as f:
            f.write('f430 press A 275\n')
        env['LARP_INPUT_SCRIPT']='Z:'+str(fixture).replace('/',chr(92))
    with one_launch(prefs, args.target, env):
        return subprocess.run(cmd,env=env,cwd=folder,stdin=subprocess.DEVNULL).returncode

def main():
    os.umask(0o077)
    parser=argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument('--session',required=True)
    parser.add_argument('--size',choices=['1280x720','1600x900','1920x1080','2560x1440'],default='1280x720')
    parser.add_argument('--scale',choices=['1','0.67','0.58','0.50'],default='0.67')
    for flag in ['--metalfx','--borderless','--check']:
        parser.add_argument(flag,action='store_true')
    parser.add_argument('--select-player',action='store_true')
    parser.add_argument('--join-stdin',action='store_true')
    args=parser.parse_args()
    args.target = sys.stdin.buffer.read(513) if args.join_stdin else None
    if args.target is not None:
        destination(args.target)
    root=Path.home()/'Library/Application Support/Ethanol Integrated/FasterMP'
    with os.fdopen(os.open(root/'active.lock',os.O_CREAT|os.O_RDWR|os.O_NOFOLLOW,0o600),'r+b') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        return session(root,args,os.environ,RES/'Engine')
if __name__=='__main__':
    try: sys.exit(main())
    except (OSError,ValueError,KeyError,subprocess.SubprocessError) as error:
        print('FasterMP failed verification or startup.',type(error).__name__,file=sys.stderr)
        sys.exit(1)
