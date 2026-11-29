"""Synthetic local games, desktop exports and harmless argv recorders for API 9."""
import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path

SYSTEMS = {"rom-folders": ("ROM Folders","player-chosen-rom-folders","rom-filenames-v1"),
           "linux-game-shortcuts": ("Linux Game Shortcuts","xdg-game-menu","desktop-entry-game-v1")}
TITLE = "miXeD Player’s $2 Game (USA)"
NATIVE = "org.example.NativeGame.desktop"
FLAT = "org.example.FlatGame"

def write(path, value):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(value)

def package_reference(root):
    rows = []
    for key,(name,files,fmt) in SYSTEMS.items():
        doc = dict(api=9,id=key,kind="source",name=name,publisher="Polaris",version="1.0.0",
                   store=key,installations=["native","flatpak"],recipe=dict(files=files,format=fmt))
        raw = json.dumps(doc,indent=2)+"\n"
        sha = hashlib.sha256(raw.encode()).hexdigest()
        path = "packages/"+sha+".json"
        write(root/path,raw)
        rows.append(dict({k:doc[k] for k in ("id","name","version","kind","api")},path=path,bytes=len(raw.encode()),sha256=sha))
    raw = json.dumps(dict(schema=1,version="9.0.0",packages=rows),sort_keys=True,separators=(",",":"))+"\n"
    write(root/"index.json",raw)
    return dict(mirror=str(root),index_sha256=hashlib.sha256(raw.encode()).hexdigest())

def desktop(file, command, name=TITLE, extra="", categories="Game;"):
    write(file, "[Desktop Entry]\nType=Application\nName="+name+"\nExec="+command+
          "\nCategories="+categories+"\n"+extra)

def seed(home, bin_dir, marker):
    home.mkdir(parents=True, exist_ok=True)
    data,system=home/".local/share",home/"System Applications"
    native,flat_dir=data/"applications",data/"flatpak"
    env=dict(HOME=str(home),XDG_CONFIG_HOME=str(home/".config"),XDG_DATA_HOME=str(data),
             XDG_DATA_DIRS=str(system)+":"+str(flat_dir/"exports/share"),XDG_CURRENT_DESKTOP="KDE",
             PATH=str(bin_dir)+":/usr/bin:/bin",SYNTHETIC_ARGV=str(marker),GIO_USE_VFS="local")
    for program in ["retroarch","flatpak","mgba-qt","native-game"]:
        path=bin_dir/program
        write(path,"#!/usr/bin/python3\nimport json,os,sys\nassert 'POLARIS_SAVED_LOCAL_GAME' not in os.environ\n"
              "with open(os.environ['SYNTHETIC_ARGV'],'a') as f: f.write(json.dumps([os.path.basename(sys.argv[0]),*sys.argv[1:]])+'\\n')\n")
        path.chmod(0o755)
    for app in ["org.libretro.RetroArch",FLAT]:
        write(flat_dir/"app"/app/"current/active/metadata","[Application]\nname="+app+"\n")
    # Build a harmless fixture shared library exporting the Libretro ABI. The
    # production discovery path only reads its headers and dynamic symbols.
    fixture_core=bin_dir/"fixture-core.so"
    subprocess.run(["c++","-shared","-fPIC","-x","c++","-","-o",str(fixture_core)],check=True,
        input=b'extern "C" { unsigned retro_api_version(){return 1;} void retro_init(){} bool retro_load_game(const void*){return false;} void retro_run(){} }')
    for config in [home/".config",home/".var/app/org.libretro.RetroArch/config"]:
        core=config/"retroarch/cores"
        core.mkdir(parents=True,exist_ok=True)
        for name in ["snes9x_libretro.so","genesis_plus_gx_libretro.so"]:
            shutil.copyfile(fixture_core,core/name)
    snes,genesis,again=home/"Library A"/"Games",home/"Library B"/"Games",home/"Library C"/"Games"
    for folder,suffix in [(snes,"sfc"),(genesis,"md"),(again,"sfc")]:
        write(folder/(TITLE+"."+suffix),"synthetic content\n")
        write(folder/"Notes.txt","private contents\n")
    write(snes/"List Only.smc","contents never needed")
    (snes/"List Only.smc").chmod(0)
    (snes/"Ignore.sfc").symlink_to(snes/"Notes.txt")
    write(snes/"Nested"/"Nested.sfc","not a direct file")
    desktop(native/NATIVE,"native-game --game native",extra="OnlyShowIn=KDE;\n")
    desktop(native/"zzGameAlias.desktop",str(bin_dir/"native-game")+" --game native %U")
    desktop(native/"ShellCommand.desktop","/bin/sh -c true")
    desktop(native/"WrongDeployment.desktop","flatpak run org.example.Other",extra="X-Flatpak="+FLAT+"\n")
    export=flat_dir/"app"/FLAT/"current/active/export/share/applications"/(FLAT+".desktop")
    desktop(export,"flatpak run "+FLAT,extra="X-Flatpak="+FLAT+"\n")
    exported=flat_dir/"exports/share/applications"/(FLAT+".desktop")
    exported.parent.mkdir(parents=True,exist_ok=True)
    exported.symlink_to(os.path.relpath(export,exported.parent))
    desktop(system/"applications"/"HiddenGame.desktop","native-game --hidden")
    write(native/"HiddenGame.desktop","[Desktop Entry]\nHidden=true\n")
    desktop(native/"NoDisplay.desktop","native-game",extra="NoDisplay=true\n")
    desktop(native/"NoKDE.desktop","native-game",extra="NotShowIn=KDE;\n")
    desktop(native/"Missing.desktop","native-game",extra="TryExec=missing-demo-2435\n")
    desktop(native/"Tool.desktop","native-game",categories="Utility;")
    desktop(native/"steam-742.desktop","native-game")
    desktop(native/"Launcher.desktop","native-game steam://rungameid/742")
    desktop(native/"SavedRoute.desktop","native-game --already-saved")
    return env, (snes,genesis,again)
