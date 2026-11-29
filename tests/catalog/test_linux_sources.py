"""Exercise Linux source providers with disposable profiles and the real catalog adapter."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import sqlite3
import subprocess
import sys
import tempfile

TITLE = "miXeD Player Game"
MODES = ("native", "flatpak")
APPS = {"eden": "dev.eden_emu.eden", "lutris": "net.lutris.Lutris"}
SCHEMA = Path(__file__).with_name("fixtures") / "lutris-games.sql"


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def dump(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")) + "\n"


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def reference(root, old):
    specs = []
    for name in (("lutris",) if old else APPS):
        doc = dict(api=1 if old else 6, id=name, kind="source", name="Lutris games" if old else name.title(),
                   publisher="Polaris", version="2.0.0" if not old and name=="lutris" else "1.0.0",
                   store=name, installations=list(MODES))
        if old:
            doc["recipe"] = dict(files="lutris-game-configs",format="yaml-top-level-scalars",
                                 id_key="slug",fallback_id_key="game_slug",name_key="name")
        else:
            files, fmt = {"eden":("eden-configured-game-folders","eden-qt-gamedirs-v1"),
                          "lutris":("lutris-installed-database","lutris-pga-v1")}[name]
            doc["recipe"] = dict(files=files,format=fmt)
        raw = dump(doc)
        digest = sha(raw.encode())
        key = "packages/" + digest + ".json"
        write(root/key, raw)
        row = {key:doc[key] for key in ("api","id","kind","name","version")}
        specs.append(dict(row, bytes=len(raw.encode()),sha256=digest,path=key))
    index = dump(dict(schema=1,version="1.1.0" if old else "6.0.0",packages=specs))
    write(root/"index.json", index)
    return dict(mirror=str(root),index_sha256=sha(index.encode()))


class Profile:
    def __init__(self, root, fixture):
        self.root, self.fixture = root, fixture
        self.home, self.apps = root/"launcher-home", root/"apps.json"
        self.control = dict(uuid="12345678-0000-4000-8000-000000000001",source="manual",name=TITLE,
                            cmd="manual-choice",region="pLaYer Shelf",**{"image-path":"manual-art"})
        write(self.apps, dump({"apps":[self.control]}))
        self.bin = root/"bin"
        self.env = dict(os.environ,PATH=str(self.bin)+":/usr/bin:/bin",SYNTHETIC_ARGV=str(root/"args"))
        for exe in ("eden","lutris","flatpak"):
            program = self.bin/exe
            write(program,"#!/usr/bin/python3\nimport json,os,sys\n"
                          "assert 'POLARIS_SAVED_EDEN_FILE' not in os.environ\n"
                          "open(os.environ['SYNTHETIC_ARGV'],'w').write(json.dumps(sys.argv[1:]))\n")
            program.chmod(0o755)
        for app in APPS.values():
            write(self.home/".local/share/flatpak/app"/app/"current/active/metadata","[Application]\n")
        self.checks = 0

    def check(self, condition, label):
        assert condition, label
        self.checks += 1

    def call(self, action, ok=True, **fields):
        run = subprocess.run([self.fixture,self.root], input=dump(dict(action=action, **fields)), text=True,
                             capture_output=True, check=True, env=self.env, timeout=12)
        result=json.loads(run.stdout)
        self.check(result["status"] is ok, (action, result.get("error")))
        return result

    def change(self, id, action, ok=True, **fields):
        return self.call(action, ok, id=id, revision=self.call("list")["revision"], **fields)

    def select(self, id, ref):
        write(self.root/"apps.json.repository-v1.json", dump(ref))
        fields=dict(repository=id,index_sha256=ref["index_sha256"])
        item=self.call("inspect",**fields)["candidate"]
        return item,dict(**fields,confirmed=item["digest"],grant=False)

    def review(self,id):
        return self.call("discover",id=id)

    def confirm(self, id, record, action="confirm-import", ok=True):
        return self.change(id, action, ok, record_id=record["record_id"],review=record["review"])

    def saved(self):
        return json.loads(self.apps.read_text())["apps"]


def database(home, install):
    base = home/(".local/share/lutris" if install=="native" else ".var/app/net.lutris.Lutris/data/lutris")
    db=base/"pga.db"
    base.mkdir(parents=True,exist_ok=True)
    with sqlite3.connect(db) as connection:
        connection.executescript(SCHEMA.read_text())
        connection.executemany("INSERT INTO games (id,name,slug,configpath,installed,runner,executable) VALUES(?,?,?,?,?,?,?)", [
            (72849,TITLE,"duplicate","duplicate-1",1,"wine","unused"),
            (982740,TITLE,"duplicate","duplicate-2",1,"linux","unused"),
            (302,"LEGACY Name","old-full-slug-value","old-config",1,"wine","unused"),
            (147,"Not installed","gone","not-installed",0,"wine","unused"),
            (148,"Bad file key","bad-file","../../elsewhere",1,"wine","unused"),
            (149,"","invalid","empty-title",1,"wine","unused"),
        ])
    return db


def exercise(fixture, refs, dispatcher):
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp)
        old,new=refs or (reference(root/"old",True),reference(root/"new",False))
        s=Profile(root/"profile",fixture)
        host_copy = root/"Polaris Player's Host"
        shutil.copy2(fixture, host_copy)
        example_target = sha(b"opaque example")
        resolved = subprocess.check_output([host_copy, "--eden-host-command", example_target], text=True).strip()
        s.check(shlex.split(resolved) == [str(host_copy.resolve()), "--catalog-eden", example_target],
                "host command must survive PID isolation and preserve its installation path as one argument")
        dbs={mode:database(s.home,mode) for mode in MODES}
        legacy=s.home/".config/lutris/games"
        write(legacy/"ordinary.yml","game:\n  exe: /unused\nwine:\n  version: sample\n")
        inputs={db:db.read_bytes() for db in dbs.values()}
        _,args=s.select("lutris",old)
        s.change("lutris","install",**args)
        s.change("lutris","grant")
        s.check(s.review("lutris")["records"]==[], "Legacy YAML missed installed stock database rows")
        print("Legacy YAML with ordinary runner settings: zero installed proposals from two stock databases.",flush=True)
        write(legacy/"old-config.yml","name: LEGACY Name\nslug: old-full-slug-value\n")
        s.confirm("lutris",s.review("lutris")["records"][0])
        old_row=s.saved()[1]
        s.check(old_row["detached"]==["setsid lutris lutris:rungame/old-full-slug-value"],"legacy full slug route")
        old_bytes=s.apps.read_bytes()
        for id in ("eden","lutris"):
            item,args=s.select(id,new)
            s.check(item["compatible"] is True,f"Host must recognize the {id} Linux source")
            s.check(item["installations"]==list(MODES) and item["store"]==id,"closed installations")
            s.change(id,"install" if id=="eden" else "update",**args)
            s.call("discover",False,id=id)
        for action in ("browse","list","published","library-sources","scan"):
            s.check(s.call(action)["fixture_launcher_access"]==[], "Inactive sources performed I/O")
        s.check(s.apps.read_bytes()==old_bytes,"update changed old import")
        s.change("lutris","grant")
        found=s.review("lutris")
        observed=set(found["fixture_launcher_access"])
        expected={str(db.relative_to(s.root)) for db in dbs.values()}
        expected.update(str(f.relative_to(s.root)) for f in (legacy.parent/"lutris.conf",dbs["flatpak"].parent/"lutris.conf"))
        s.check(observed==expected,"only database selector and database observed")
        write(legacy.parent/"lutris.conf","[lutris]\npga_path=/different/never-opened.db\n")
        alternate=s.review("lutris")
        s.check(all(row["launch"]["installation"]=="flatpak" for row in alternate["records"]) and
                not any("never-opened" in f for f in alternate["fixture_launcher_access"]),"custom database followed or default misrouted")
        (legacy.parent/"lutris.conf").unlink()
        records=found["records"]
        s.check(len(records)==6 and len({row["record_id"] for row in records})==6,"database-only distinct records per installation")
        s.check(sum(row["title"]==TITLE for row in records)==4,"literal duplicate names")
        previous=next(row for row in records if row["legacy"]["game_id"]=="302" and row["launch"]["installation"]=="native")
        s.check(previous["decision"]=="link","historical route re-review")
        s.confirm("lutris",previous,"link")
        s.check(all(s.saved()[1][k]==v for k,v in old_row.items() if k!="catalog-record-id"),"legacy route, UUID, title and edits preserved")
        for mode in MODES:
            selected=next(x for x in s.review("lutris")["records"] if x["legacy"]["game_id"]=="982740" and x["launch"]["installation"]==mode)
            game=selected["legacy"]
            # Exactly the fields sent by useGameScanner for a staged Lutris row.
            staged=s.call("prepare-import",games=[{k:game[k] for k in ("source","install","slug","batch_review")}])["additions"]
            s.confirm("lutris",selected)
            saved=s.saved()[-1]
            s.check(saved["catalog-launch"]==selected["launch"]==dict(action="lutris-game-id",target="982740",installation=mode),"typed numeric binding")
            argv = (["flatpak","run","net.lutris.Lutris"] if mode=="flatpak" else ["lutris"])+["lutris:rungameid/982740"]
            s.check(staged[0]["detached"]==saved["detached"]==["setsid "+" ".join(argv)],"full numeric route and staged identity")
            subprocess.run(shlex.split(saved["detached"][0]),env=s.env,check=True,timeout=5)
            s.check(json.loads((s.root/"args").read_text())==argv[1:],"Lutris typed argv")
        final_lutris=s.review("lutris")["records"]
        s.check(sum(row["decision"]=="linked" for row in final_lutris)==3,"numeric and historical imports rereviewed")
        s.check(s.saved()[0]==s.control,"manual namesake changed")
        s.check(all(x.read_bytes()==v for x,v in inputs.items()),"Lutris DB mutated")
        for mode,db in dbs.items():
            s.check(set(db.parent.glob("pga.db*"))=={db},"Lutris sidecar created")
        # A formerly unique saved slug can become ambiguous after a later install.
        with sqlite3.connect(dbs["native"]) as db:
            db.execute("INSERT INTO games(id,name,slug,configpath,installed) VALUES(304,'Another','old-full-slug-value','different-config',1)")
        ambiguous=[row for row in s.review("lutris")["records"] if row["legacy"]["install"]=="native" and row["legacy"]["slug"]=="old-full-slug-value"]
        s.check(len(ambiguous)==2 and all(row["decision"]=="unavailable" for row in ambiguous),"historical slug now has two candidates")
        rows=s.apps.read_bytes()
        s.change("lutris","revoke");s.call("discover",False,id="lutris")
        s.check(s.apps.read_bytes()==rows,"Lutris revoke changed saved games")
        # A nonempty sidecar is reported, never read or updated, so stale main DB data is not offered.
        wal=Path(str(dbs["flatpak"])+"-wal");wal.write_bytes(b"pending")
        s.change("lutris","grant")
        retry=s.review("lutris")
        s.check(all(x["launch"]["installation"]=="native" for x in retry["records"]) and retry["warnings"],"active WAL used a stale DB")
        s.check(wal.read_bytes()==b"pending","journal mutated")
        wal.unlink()
        s.change("lutris","remove")
        for app in s.saved()[1:]:
            route=shlex.split(app["detached"][0])
            subprocess.run(route,env=s.env,check=True,timeout=5)
            s.check(json.loads((s.root/"args").read_text())==route[2:],"saved Lutris route after removal and restart")
        print("Lutris API 6: stock table, native/Flatpak, duplicates, slug upgrade, numeric argv, restart, revocation and database integrity passed.",flush=True)
        # Never read file contents to discover templates, homebrew or commercial file formats.
        eden_files={}
        cfg={}
        for mode in MODES:
            location=s.home/"My Games"/mode
            location.mkdir(parents=True)
            for name in (TITLE+".nRo", TITLE+".NSP", "Special '$(literal)' file.Xci"):
                f=location/name;f.write_bytes(b"synthetic suffix fixture");eden_files[mode,name]=f
            write(location/"nested"/"deeper.nro","ignored")
            write(location/"ordinary.txt","not a game")
            (location/"redirect.nro").symlink_to(location/(TITLE+".nRo"))
            os.mkfifo(location/"pipe.nsp")
            conf=s.home/(".config/eden" if mode=="native" else ".var/app/dev.eden_emu.eden/config/eden")/"qt-config.ini"
            cfg[mode]=conf
            write(conf,"[UI]\nPaths\\gamedirs\\size=4\nPaths\\gamedirs\\1\\path="+str(location)+
                  "\nPaths\\gamedirs\\1\\deep_scan=true\nPaths\\gamedirs\\2\\path="+str(s.home)+
                  "\nPaths\\gamedirs\\3\\path=UserNAND\nPaths\\gamedirs\\4\\path=/\n")
        for action in ("list","published","scan"):
            s.check(s.call(action)["fixture_launcher_access"]==[],"Eden ran before grant")
        s.change("eden","grant")
        result=s.review("eden")
        games=result["records"]
        s.check(len(games)==6 and len({g["record_id"] for g in games})==6,"Eden namesake identities and suffixes")
        s.check(sum(g["title"]==TITLE for g in games)==4,"Eden mixed-case source data")
        s.check(all(str(s.home) not in dump(g) for g in games),"private Eden path escaped in review")
        paths=set(result["fixture_launcher_access"])
        s.check(paths=={str(x.relative_to(s.root)) for x in [*cfg.values(),*(f.parent for f in eden_files.values())]},"only configured directories observed")
        native_folder=eden_files["native",TITLE+".nRo"].parent
        first=native_folder.with_name("unplugged")
        second=native_folder.with_name("another-folder")
        second.mkdir()
        private_file=second/(TITLE+".nRo");private_file.write_bytes(b"other")
        original=cfg["native"].read_bytes()
        config="[UI]\nPaths\\gamedirs\\size=3\n"
        for i,folder in enumerate((first,native_folder,second),1):
            config+=f"Paths\\gamedirs\\{i}\\path={folder}\n"
        cfg["native"].write_text(config)
        mixed=s.review("eden")
        namesakes=[g for g in mixed["records"] if g["title"]==TITLE and g["launch"]["installation"]=="native" and g["legacy"]["file_type"].lower()=="nro"]
        s.check({g["legacy"]["folder_number"] for g in namesakes}=={2,3} and len({g["record_id"] for g in namesakes})==2,
                "same filename and type in two folders must remain distinguishable")
        s.check(mixed["input_state"]=="available" and mixed["warnings"],"missing first folder concealed valid choices")
        cfg["native"].write_bytes(original)
        for mode in MODES:
            rec=next(g for g in s.review("eden")["records"] if g["launch"]["installation"]==mode and g["legacy"]["file_type"].lower()=="xci")
            f=eden_files[mode,"Special '$(literal)' file.Xci"]
            original=f.with_suffix(".hold");f.rename(original);f.write_bytes(b"replacement")
            before=s.apps.read_bytes();s.confirm("eden",rec,ok=False)
            s.check(s.apps.read_bytes()==before,"stale reviewed file mutated the library")
            f.unlink();original.rename(f)
            rec=next(g for g in s.review("eden")["records"] if g["record_id"]==rec["record_id"])
            s.confirm("eden",rec)
        saved=s.saved()
        s.check(saved[0]==s.control and len({g["uuid"] for g in saved})==len(saved),"namesakes, order or identity lost")
        # Replacing an existing saved target requires explicit confirmation.
        changed=eden_files["native","Special '$(literal)' file.Xci"]
        held=changed.with_suffix(".hold");changed.rename(held);changed.write_bytes(b"new fixture")
        native=saved[-2]
        updated=next(row for row in s.review("eden")["records"] if row["record_id"]==native["catalog-record-id"])
        s.check(updated["decision"]=="link","new object at the same path requires review")
        s.confirm("eden",updated,"link");held.unlink()
        again=s.saved()
        s.check(again[:-2]==saved[:-2] and again[-1]==saved[-1] and again[-2]["uuid"]==native["uuid"] and
                again[-2]["catalog-eden-file"]["inode"]!=native["catalog-eden-file"]["inode"],"explicit replacement affected another game")
        # A normal in-place update, even with its old size and mtime, can be
        # re-reviewed and launched without replacing or renaming the Library entry.
        native = again[-2]
        old_binding = native["catalog-eden-file"]
        target = native["catalog-launch"]["target"]
        original_stat = changed.stat()
        before_update = s.apps.read_bytes()
        changed.write_bytes(b"x" * original_stat.st_size)
        os.utime(changed, ns=(original_stat.st_atime_ns, original_stat.st_mtime_ns))
        command = [dispatcher, "--catalog-eden", target]
        old_env = dict(s.env, POLARIS_SAVED_EDEN_FILE=dump(old_binding))
        s.check(subprocess.run(command, env=old_env, timeout=5).returncode != 0, "old in-place binding still launched")
        new_record = next(row for row in s.review("eden")["records"] if row["record_id"] == native["catalog-record-id"])
        s.check(new_record["decision"] == "link" and s.apps.read_bytes() == before_update, "review must propose the updated file without writing")
        s.confirm("eden", new_record, "link")
        saved = s.saved()
        replacement = saved[-2]["catalog-eden-file"]
        s.check(saved[:-2] == again[:-2] and saved[-1] == again[-1] and
                dict(saved[-2], **{"catalog-eden-file": old_binding}) == native, "re-review must change only this file binding")
        s.check(replacement["inode"] == old_binding["inode"] and replacement != old_binding, "an in-place update requires a fresh binding")
        subprocess.run(command, env=dict(s.env, POLARIS_SAVED_EDEN_FILE=dump(replacement)), check=True, timeout=5)
        s.check(json.loads((s.root/"args").read_text()) == ["-f", "-g", str(changed)], "re-reviewed file was not relaunched")
        # A locally edited route remains player-owned and is never displayed as
        # the provider's verified route or echoed into its proposed match.
        unchanged=s.apps.read_bytes()
        edited=s.saved();private_route="/private/player-choice"
        edited[-2]["cmd"]=private_route
        write(s.apps,dump({"apps":edited}))
        conflict=next(row for row in s.review("eden")["records"] if row["record_id"]==edited[-2]["catalog-record-id"])
        s.check(conflict["decision"]=="unavailable" and private_route not in dump(conflict),"edited route advertised as a verified game")
        s.check(json.loads(s.apps.read_text())["apps"][-2]["cmd"]==private_route,"a review overwrote a player edit")
        s.apps.write_bytes(unchanged)
        visible=s.call("published")
        s.check(str(s.home) not in dump(visible) and "catalog-eden-file" not in dump(visible),"private path in published library")
        for mode in MODES:
            for suffix in ("nro","nsp"):
                row=next(g for g in s.review("eden")["records"] if g["launch"]["installation"]==mode and
                         g["legacy"]["file_type"].lower()==suffix)
                s.confirm("eden",row)
        saved=s.saved()
        before=s.apps.read_bytes()
        for action in ("revoke","disable","remove"):s.change("eden",action)
        saved_eden=[game for game in saved if game.get("catalog-source-id")=="eden"]
        s.check(len(saved_eden)==6,"each extension must be saved for each installation")
        for game in saved_eden:
            binding=game["catalog-eden-file"];f=Path(binding["file"]);mode=binding["installation"]
            target=game["cmd"].split()[-1]
            env=dict(s.env,POLARIS_SAVED_EDEN_FILE=dump(binding))
            s.check(game["catalog-launch"]==dict(action="eden-file",target=target,installation=mode),"typed opaque file binding")
            invocation=[dispatcher,"--catalog-eden",target]
            subprocess.run(invocation,env=env,check=True,timeout=5)
            expected=["-f","-g",str(f)] if mode=="native" else ["run","--file-forwarding","dev.eden_emu.eden","-f","-g","@@",str(f),"@@"]
            s.check(json.loads((s.root/"args").read_text())==expected,"fixed saved Eden launch argv")
            oldfile=f.with_suffix(".original");f.rename(oldfile);f.symlink_to(oldfile)
            s.check(subprocess.run(invocation,env=env,timeout=5).returncode!=0,"redirected saved file launched")
            f.unlink();oldfile.rename(f)
            stamp=f.stat()
            f.write_bytes(bytes([1])*stamp.st_size)
            os.utime(f,ns=(stamp.st_atime_ns,stamp.st_mtime_ns))
            s.check(subprocess.run(invocation,env=env,timeout=5).returncode!=0,"in-place replacement with restored mtime launched")
        s.check(s.apps.read_bytes()==before and len(s.call("published")["apps"])==len(saved),"restart/removal changed saved games")
        # An absent binary/deployment cannot resurrect leftover game databases or config.
        s.env["PATH"] = str(s.root/"no-installed-launchers")
        for id in APPS:
            _,args=s.select(id,new);s.change(id,"install",**args);s.change(id,"grant")
            absent=s.review(id)
            s.check(absent["input_state"]=="missing" and not absent["fixture_launcher_access"],"uninstalled launcher was scanned")
            s.change(id,"remove")
        s.env["PATH"] = str(s.bin)+":/usr/bin:/bin"
        for conf in cfg.values():conf.unlink()
        for db in dbs.values():db.unlink()
        for id in APPS:
            _,args=s.select(id,new);s.change(id,"install",**args);s.change(id,"grant")
            s.check(s.review(id)["input_state"]=="missing" and s.review(id)["records"]==[],"missing installation data")
        print(f"Eden API 6: direct NRO/NSP/XCI files, selective access, identity, privacy, saved argv and stale file refusal passed; {s.checks} assertions including adapter responses.",flush=True)


if __name__=="__main__":
    refs=tuple(json.loads(Path(p).read_text()) for p in sys.argv[2:4]) if len(sys.argv)>=4 else None
    exercise(Path(sys.argv[1]).resolve(),refs,Path(sys.argv[4]).resolve() if len(sys.argv)>4 else Path(sys.argv[1]).resolve())
