"""Real catalog requests across process restarts with synthetic Linux games and GIO."""
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_linux_sources import Profile, dump, write
from local_game_profiles import FLAT, NATIVE, SYSTEMS, TITLE, desktop, package_reference, seed

def exercise(fixture, dispatcher, reference=None):
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp)
        ref=reference or package_reference(root/"mirror")
        s=Profile(root/"profile",fixture)
        marker=root/"executed.jsonl"
        env,folders=seed(s.home,s.bin,marker)
        s.env.update(env)
        rom,menu=SYSTEMS
        existing=dict(s.control,uuid="12345678-0000-4000-8000-000000000002",cmd="native-game --already-saved",detached=["flatpak run "+FLAT+" --editor"])
        legacy=dict(existing,uuid="12345678-0000-4000-8000-000000000003",source="emulator",cmd="old launch",**{"rom-path":str(folders[0]/"Legacy.sfc")})
        write(folders[0]/"Legacy.sfc","legacy sample")
        write(s.apps,dump({"apps":[s.control,existing,legacy]}))
        original=s.apps.read_bytes()
        receipts={}
        for source in SYSTEMS:
            candidate,fields=s.select(source,ref)
            s.check(candidate["compatible"] and candidate["api"]==9,"the current host must support "+source)
            s.change(source,"install",**fields)
            s.call("discover",ok=False,id=source)
            s.change(source,"grant")
        s.call("rom-folders",False,id=menu)
        s.change(menu,"add-rom-folder",False,path=str(folders[0]),preset="snes-snes9x",installation="native")
        s.call("rom-folders",False,id=rom,selection="unexpected")
        s.check(not s.call("rom-folders",id=rom)["folders"],"each setup action is bound to the named source")
        s.check(s.review(rom)["input_state"]=="unconfigured","no implicit folder")
        settings=s.call("rom-folders",id=rom)
        options={(o["id"],o["installation"]) for o in settings["presets"] if o["available"]}
        core=s.home/".var/app/org.libretro.RetroArch/config/retroarch/cores/genesis_plus_gx_libretro.so"
        original_core=core.read_bytes()
        other=next(p for p in (Path("/usr/lib64/libm.so.6"),Path("/usr/lib/x86_64-linux-gnu/libm.so.6"),Path("/usr/lib/aarch64-linux-gnu/libm.so.6")) if p.is_file())
        core.write_bytes(other.read_bytes())
        invalid=s.call("rom-folders",id=rom)
        s.check(not any(o["available"] and (o["id"],o["installation"])==("genesis-plus-gx","flatpak") for o in invalid["presets"]),"an unrelated shared library cannot stand in for a Libretro core")
        core.write_bytes(original_core)
        for choice in [("snes-snes9x","native"),("genesis-plus-gx","flatpak"),("mgba-gba","native")]:
            s.check(choice in options,"stock emulator/core option "+str(choice))
        s.check(("mgba-gba","flatpak") not in options,"absent Flatpak")
        s.change(rom,"add-rom-folder",False,path=str(s.home),preset="snes-snes9x",installation="native")
        s.change(rom,"add-rom-folder",False,path=str(folders[0]),preset="custom-script",installation="native")
        s.change(rom,"add-rom-folder",False,path=str(folders[0]),preset="mgba-gba",installation="flatpak")
        s.change(rom,"add-rom-folder",False,path=str(s.home/"missing"),preset="snes-snes9x",installation="native")
        for folder,preset,install in zip(folders,["snes-snes9x","genesis-plus-gx","snes-snes9x"],["native","flatpak","native"]):
            settings=s.change(rom,"add-rom-folder",path=str(folder),preset=preset,installation=install)
        s.check(len({f["id"] for f in settings["folders"]})==3,"separate approved roots with the same basename")
        s.check(not marker.exists(),"browsing cannot launch a program")
        reviewed=s.review(rom)
        s.check({row["title"] for row in reviewed["records"]}=={TITLE,"List Only"},"only direct supported filenames; legacy route excluded")
        unreadable=next(row for row in reviewed["records"] if row["title"]=="List Only")
        s.check(unreadable["decision"]=="unavailable" and not unreadable["legacy"]["readable"],"list by filename and explain missing read permission")
        s.confirm(rom,unreadable,"confirm-import",False)
        namesakes=[row for row in reviewed["records"] if row["title"]==TITLE]
        s.check(len(namesakes)==len({row["record_id"] for row in namesakes})==3,"independent namesake identities")
        shortcuts=s.review(menu)["records"]
        s.check({row["legacy"]["desktop_id"] for row in shortcuts}=={NATIVE,FLAT+".desktop"},"XDG hidden/NoDisplay/desktop/TryExec and duplicate filters")
        s.check(all(row["title"]==TITLE for row in shortcuts),"literal localized menu names")
        # Two commands for the same Flatpak deployment can lead to different
        # games or to its editor. Suppress only a genuinely saved launch.
        write(s.apps,dump({"apps":[s.control,dict(existing,detached=["flatpak run "+FLAT]),legacy]}))
        s.check(not any(r["legacy"]["desktop_id"]==FLAT+".desktop" for r in s.review(menu)["records"]),"exact saved Flatpak route suppressed")
        s.apps.write_bytes(original)
        s.check(s.apps.read_bytes()==original,"browse does not change saved games")
        for source,rows in [(rom,namesakes),(menu,shortcuts)]:
            for row in rows:
                result=s.confirm(source,row)
                s.check(result["name"]==TITLE,"original title saved")
                receipts[row["record_id"]]=result["uuid"]
        saved=s.saved()
        s.check(saved[:3]==[s.control,existing,legacy],"legacy and manual rows and order preserved")
        s.check(len({a["uuid"] for a in saved})==len(saved)==8,"unique saved UUID per game")
        s.check(all(row["decision"]=="linked" for row in s.review(menu)["records"]),"fresh process reopens installed binding")
        view=s.call("published")["apps"]
        s.check(all("catalog-local-game" not in row for row in view),"private paths excluded from inventory")
        s.check({(a["catalog-rom"]["system"],a["catalog-rom"]["edition"]) for a in view if "catalog-rom" in a}=={("snes",TITLE),("genesis",TITLE)},"trusted system and literal edition")
        marker_rows=lambda: json.loads("["+",".join(marker.read_text().splitlines())+"]") if marker.exists() else []
        def launch(row, expected=True):
            count=len(marker_rows())
            target=row["catalog-launch"]["target"]
            result=subprocess.run([dispatcher,"--catalog-local-game",target],
              env=dict(s.env,POLARIS_SAVED_LOCAL_GAME=dump(row["catalog-local-game"])),capture_output=True,timeout=10)
            s.check((result.returncode==0)==expected,"saved dispatcher result")
            if expected:
                for _ in range(100):
                    if len(marker_rows())>count: break
                    time.sleep(.02)
                s.check(len(marker_rows())==count+1,"ordinary desktop/emulator child actually ran")
                return marker_rows()[-1]
            s.check(len(marker_rows())==count,"stale launch was refused")
        for row in saved[3:]:
            args=launch(row)
            binding=row["catalog-local-game"]
            if binding["source"]==menu:
                expected=["flatpak","run",FLAT] if binding["installation"]=="flatpak" else ["native-game","--game","native"]
            else:
                native=binding["installation"]=="native"
                core="snes9x_libretro.so" if native else "genesis_plus_gx_libretro.so"
                config=s.home/(".config" if native else ".var/app/org.libretro.RetroArch/config")
                prefix=["retroarch"] if native else ["flatpak","run","--file-forwarding","org.libretro.RetroArch"]
                expected=prefix+["-L",str(config/"retroarch/cores"/core)]+([binding["file"]] if native else ["@@",binding["file"],"@@"])
            s.check(args==expected,"separate OS argument vector "+binding["installation"])
        # Check stale review and per-action final validation on a changed file.
        selected=saved[3]
        changed=Path(selected["catalog-local-game"]["file"])
        changed.write_text("updated edition")
        launch(selected,False)
        row=next(r for r in s.review(rom)["records"] if r["record_id"]==selected["catalog-record-id"])
        s.check(row["decision"]=="link","updated file can be reviewed in place")
        s.confirm(rom,row,"link")
        updated=next(a for a in s.saved() if a["uuid"]==selected["uuid"])
        s.check(dict(updated,**{"catalog-local-game":selected["catalog-local-game"]})==selected,"only reviewed file binding changed")
        launch(updated)
        native_row=next(a for a in saved if a.get("catalog-local-game",{}).get("desktop_id")==NATIVE)
        desktop(Path(native_row["catalog-local-game"]["path"]),"native-game --game revised")
        launch(native_row,False)
        offered=next(r for r in s.review(menu)["records"] if r["record_id"]==native_row["catalog-record-id"])
        s.check(offered["decision"]=="link","changed menu entry needs a fresh explicit review")
        desktop(Path(native_row["catalog-local-game"]["path"]),"native-game --game another")
        s.confirm(menu,offered,"link",False)
        s.confirm(menu,next(r for r in s.review(menu)["records"] if r["record_id"]==native_row["catalog-record-id"]),"link")
        current=next(a for a in s.saved() if a["uuid"]==native_row["uuid"])
        s.check(launch(current)==["native-game","--game","another"],"changed approved entry launched")
        pocket=s.home/"Handheld"/"Games"
        write(pocket/"Micro-$2.GBA","synthetic handheld")
        s.change(rom,"add-rom-folder",path=str(pocket),preset="mgba-gba",installation="native")
        portable=next(r for r in s.review(rom)["records"] if r["title"]=="Micro-$2")
        s.change(rom,"revoke")
        s.confirm(rom,portable,"confirm-import",False)
        s.change(rom,"grant")
        s.change(rom,"add-rom-folder",path=str(pocket),preset="mgba-gba",installation="native")
        portable=s.confirm(rom,next(r for r in s.review(rom)["records"] if r["title"]=="Micro-$2"))
        portable=next(a for a in s.saved() if a["uuid"]==portable["uuid"])
        s.check(portable["catalog-rom"]["system"]=="gba" and launch(portable)==["mgba-qt","-f",str(pocket/"Micro-$2.GBA")],"standalone installed handheld emulator")
        for folder,preset,install in zip(folders,["snes-snes9x","genesis-plus-gx","snes-snes9x"],["native","flatpak","native"]):
            s.change(rom,"add-rom-folder",path=str(folder),preset=preset,installation=install)
        portable_id=next(f["id"] for f in s.call("rom-folders",id=rom)["folders"] if f["preset"]=="mgba-gba")
        s.change(rom,"remove-rom-folder",folder=portable_id)
        # A nested menu ID with legitimate environment and a literal title is
        # resolved through GIO, and a higher-priority Hidden override masks it.
        nested=s.home/"System Applications/applications/Tools/Example.desktop"
        desktop(nested,"env GAME_VARIANT=classic native-game --game handheld",name="My iD")
        candidate=next(r for r in s.review(menu)["records"] if r["legacy"]["desktop_id"]=="Tools-Example.desktop")
        s.check(candidate["title"]=="My iD","literal XDG name")
        write(s.home/".local/share/applications/Tools-Example.desktop","[Desktop Entry]\nHidden=true\n")
        s.confirm(menu,candidate,"confirm-import",False)
        access_state=s.apps.read_bytes()
        s.change(rom,"remove-rom-folder",folder=settings["folders"][0]["id"])
        s.check(len(s.call("rom-folders",id=rom)["folders"])==2,"remove one folder")
        s.change(rom,"revoke")
        s.call("rom-folders",False,id=rom)
        s.call("discover",False,id=rom)
        s.check(len(s.review(menu)["records"])==3,"independent source grant")
        s.change(rom,"grant")
        s.check(not s.call("rom-folders",id=rom)["folders"],"revocation cleared approvals")
        s.change(menu,"disable")
        s.call("discover",False,id=menu)
        for source in SYSTEMS: s.change(source,"remove")
        s.check(s.apps.read_bytes()==access_state,"remove and revoke preserve every saved route and artwork")
        launch(updated)
        launch(current)
        return {"assertions":s.checks,"source_confirmations":len(receipts)+1,"namesake_roms":3,"namesake_shortcuts":2,
                "actual_process_launches":len(marker_rows()),"source_files_read_only":(folders[0]/"List Only.smc").stat().st_mode & 0o777 == 0}

if __name__=="__main__":
    print(json.dumps(exercise(Path(sys.argv[1]).resolve(),Path(sys.argv[2] if len(sys.argv)>2 else sys.argv[1]).resolve(),
                             json.loads(Path(sys.argv[3]).read_text()) if len(sys.argv)>3 else None),sort_keys=True))
