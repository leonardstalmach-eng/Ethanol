"""Launch an isolated intro or Dear Diary mission using the locally attached game."""
from pathlib import Path
import fcntl
import hashlib
import json
import os
import re
import stat
import subprocess
import sys
import uuid

TITLE = "7952987A"

def secure_dir(folder):
    folder.mkdir(mode=0o700,parents=True,exist_ok=True)
    if folder.resolve()!=folder or not folder.is_dir() or folder.stat().st_uid!=os.getuid():
        raise ValueError("Invalid local folder")
    return folder

def clone_directory(src, dest, prefix=False):
    """Only copy to new paths. Copy on write when supported by the host volume."""
    if not src.is_dir() or src.resolve()!=src or dest.exists() or dest.is_symlink():
        raise ValueError("Unsafe directory")
    for parent,dirs,names in os.walk(src,followlinks=False):
        for name in dirs+names:
            item=Path(parent)/name
            if item.is_symlink():
                allow={"dosdevices/c:":"../drive_c","dosdevices/z:":"/"} if prefix else {}
                if allow.get(str(item.relative_to(src)))!=os.readlink(item):
                    raise ValueError("Unexpected link")
            elif not (item.is_dir() or item.is_file()):
                raise ValueError("Invalid file")
    stage=dest.with_name(".copy-"+uuid.uuid4().hex)
    subprocess.run(["/bin/cp","-cR",str(src),str(stage)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    if dest.exists() or dest.is_symlink():
        raise ValueError("Destination changed")
    stage.rename(dest)

def seed_settings(game, target):
    """The two profile containers hold player preferences. Never seed SARC, storage or autosaves."""
    if not game.exists():
        return
    if game.resolve()!=game: raise ValueError("Redirected profile")
    ini=game/"settings.ini"
    if ini.is_file() and not ini.is_symlink() and ini.stat().st_size<=1024*1024:
        (target/"settings.ini").write_bytes(ini.read_bytes())
    for item in (game/"saves").glob("*/*/*"):
        if not re.fullmatch(r"(?:SettingsProfileSettings|Player)~[a-fA-F0-9]{16}",item.name):
            continue
        if not re.fullmatch(r"[a-fA-F0-9]{16}",item.parent.parent.name) or not re.fullmatch(r"[a-fA-F0-9-]{36}",item.parent.name):
            continue
        dest=target/item.relative_to(game)
        secure_dir(dest.parent)
        clone_directory(item,dest)

# Dear Diary by githmagl, https://github.com/githmagl/dear-diary
# Modified integration for Ethanol. See Replay/NOTICE.md for credits and GPLv3 terms.

def verified(file,digest):
    if file.is_symlink() or not file.is_file() or file.stat().st_size>6_000_000:
        raise ValueError("Missing replay resource")
    data=file.read_bytes()
    if hashlib.sha256(data).hexdigest()!=digest: raise ValueError("Unexpected replay resource")
    return data

def request(catalog,selection):
    if not re.fullmatch(r"[A-F0-9]{8}:[A-F0-9]{8}",selection):
        raise ValueError("Invalid checkpoint")
    key,cp=selection.split(":")
    mission=catalog["missions"].get(key)
    if not mission or mission.get("replayable",True) is False or not mission.get("replay_id"):
        raise ValueError("Mission unavailable")
    point=next((p for p in mission["checkpoints"] if p["hash"]==cp and p.get("playable",True)),None)
    if not point: raise ValueError("Checkpoint unavailable")
    t=mission.get("trigger")
    coord=[str(t[k]) for k in ("x","y","z","heading")] if t else ["none","none","none","0"]
    char=DEFAULT_ACTOR.get(key,"any")
    fields=["ARMED","E_"+uuid.uuid4().hex[:12],key,cp,str(point["ord"]),"","",*coord,
            mission["title_en"],point["scene"],"1","replay",mission["replay_id"],"replay","auto",char,"vanilla"]
    if any(any(c in s for c in "|\n\r") for s in fields): raise ValueError("Invalid record")
    return "|".join(fields)+"\n"

def replay_setup(resources,state,story,selection):
    src=resources/"Replay"
    catalog=verified(resources/"missions_catalog.json","49c4615d86eed75716c629889890e4f30840741814693fe80737f3dce39de9c0")
    line=request(json.loads(catalog),selection.removesuffix(":scene"))
    game=story/"data"/TITLE
    if game.resolve()!=game or not any(f.is_file() and not f.is_symlink() and f.stat().st_size>0 for f in (game/"saves").glob("*/*/SARC*/*/0")):
        raise ValueError("No Story saves")
    target=secure_dir(state/"data"/TITLE)
    clone_directory(game/"saves",target/"saves")
    if (game/"settings.ini").is_file() and not (game/"settings.ini").is_symlink() and (game/"settings.ini").stat().st_size<=1024*1024:
        (target/"settings.ini").write_bytes((game/"settings.ini").read_bytes())
    mods=secure_dir(state/"mods")
    hook=resources/"Engine/ethanol/menu/mods/ViceHook.dll"
    (mods/"ViceHook.dll").write_bytes(verified(hook,"46392d8109bb86ebf2135725b2ad0a5aefc13c855d362841b74a8f68cbeb6db0"))
    (mods/"EthanolReplay.asi").write_bytes(verified(src/"EthanolReplay.asi","1a677ff9dbb475f27aee452c0046806f6b358f350cf90d2ce093a6dbcb9c9d7e"))
    (mods/"EthanolCamera.asi").write_bytes(verified(src/"EthanolCamera.asi","0fbefdf44950ae75c28a57f9b503e9f2a4f692170042e72ad7095e735c58a6de"))
    diary=secure_dir(mods/"Kerosene/save_diary")
    (diary/"missions_catalog.json").write_bytes(catalog)
    (diary/"armed_checkpoint.txt").write_text(line)
    (diary/"config.ini").write_text("saves_root="+wine(state/"data")+"\n")
    (state/"selection").write_text(selection)
    return mods

def wine(path):
    return "Z:"+str(path).replace("/",chr(92))

DEFAULT_ACTOR = {'557D0EB1': 'lucia', 'FEDF9406': 'lucia', '220B60AA': 'lucia', '098C0329': 'jason', 'FA91B547': 'jason', '5CBDA7AE': 'jason', 'C00BE7F1': 'jason', '1CE36626': 'jason', '033D1CB3': 'jason'}

def prepare(support,logs,env,selection=None,resources=None):
    root=secure_dir(support/"Prologue")
    prefix=root/"free-prefix"
    story=support/"Library"/"Story"
    if not prefix.exists():
        clone_directory(support/"Library"/"Runtime-3"/"free-prefix",prefix,True)
    if not (prefix/"system.reg").is_file() or prefix.resolve()!=prefix:
        raise ValueError("Missing runtime")
    cache=root/"cache"
    if not cache.exists() and (story/"cache").is_dir():
        clone_directory(story/"cache",cache)
    secure_dir(cache)
    run=str(uuid.UUID(env["ETHANOL_REPLAY_ID"])) if selection and "ETHANOL_REPLAY_ID" in env else str(uuid.uuid4())
    state=secure_dir(root/"Runs")/run
    state.mkdir(mode=0o700)
    if selection is None:
        seed_settings(story/"data"/TITLE,secure_dir(state/"data"/TITLE))
    else:
        mods=replay_setup(resources,state,story,selection)
    child=dict(env)
    for k in ("ETHANOL_MENU","ETHANOL_STORY_HOLD","LARP_INPUT_SCRIPT","LARP_MODS_DIR","GTA6_EXTRA_DLL","LARP_GAME_DIR","WINEPREFIX","LARP_MODS","LARP_DATA_DIR"):
        child.pop(k,None)
    child.update(GTA6_FREE_PREFIX=str(prefix),GTA6_M5_STATE=str(state),GTA6_M5_LOGS=str(secure_dir(logs)),
                 LARP_MAC_DATA=str(state/"data"), LARP_MAC_CACHE=str(cache))
    if selection:
        # Keep the engine's compatibility path for thread-local storage in
        # replay only. The game reinitializes its scripts on every save load.
        child.update(ETHANOL_TLS="0", LARP_MODS_DIR=wine(mods), LARP_MODS=wine(mods))
    return child

def launch(args):
    os.umask(0o077)
    resources=Path(__file__).resolve().parent
    support=Path.home()/"Library/Application Support/Ethanol Integrated"
    logs=Path.home()/"Library/Logs/Ethanol Integrated/Prologue"
    exe=os.environ["ETHANOL_SCARLETT_EXE"]
    if not args or args[-1]!=exe or not Path(exe).is_file():
        raise ValueError("Missing game")
    allowed={"--ethanol","--lit","--smooth","--no-hud","--sun-pack","--fsr","--fps","30",
             "--windowed","--borderless","--res","1280x720","1600x900","1920x1080","2560x1440",
             "--scale","0.67","0.58","0.50","--no-fsr","--metalfx","--no-fg","--fg"}
    if not set(args[:-1]).issubset(allowed):
        raise ValueError("Invalid launch configuration")
    root=secure_dir(support/"Prologue")
    lock=os.open(root/"active.lock",os.O_RDWR|os.O_CREAT|os.O_NOFOLLOW,0o600)
    if not stat.S_ISREG(os.fstat(lock).st_mode): raise ValueError("Not a lock")
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    selection=os.environ.get("ETHANOL_CHECKPOINT")
    env=prepare(support,logs,os.environ,selection,resources)
    if selection is not None:
        args=["--mods"]+args
    engine=resources/"Engine"
    os.chdir(engine)
    os.set_inheritable(lock,True)
    os.execve("/bin/bash",["bash",str(engine/"run_with_eb_shim.sh"),*args],env)

if __name__=="__main__":
    try: launch(sys.argv[1:])
    except Exception:
        print("Ethanol could not prepare this mission. Check the Story save and game setup.",file=sys.stderr)
        sys.exit(1)
