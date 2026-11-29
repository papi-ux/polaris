"""Fresh authorized imports use only the selected launcher's images, with no network or API key."""
import base64
import hashlib
import json
from pathlib import Path
import shutil
import sqlite3
import struct
import sys
import tempfile
import zlib

from test_linux_sources import Profile, SCHEMA, dump, sha, write

# A 32x32 solid blue JPEG generated for this test.
JPEG = base64.b64decode("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAYEBQYFBAYGBQYHBwYIChAKCgkJChQODwwQFxQYGBcUFhYaHSUfGhsjHBYWICwgIyYnKSopGR8tMC0oMCUoKSj/2wBDAQcHBwoIChMKChMoGhYaKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCj/wAARCAAgACADASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAb/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFQEBAQAAAAAAAAAAAAAAAAAAAAb/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIRAxEAPwCfAXyHAAAAAAf/2Q==")
TITLE = "Same Shelf Title"


def png(rgb):
    def chunk(kind, value):
        body = kind + value
        return struct.pack(">I", len(value)) + body + struct.pack(">I", zlib.crc32(body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"\x00" + rgb)) + chunk(b"IEND", b""))


def image(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def reference(root, modern):
    steam = json.loads((SCHEMA.parent/"packages/steam.json").read_bytes())
    steam.update(api=4, version="1.1.0", library_folders="player-approved-registered-native")
    lutris = dict(api=6, id="lutris", kind="source", name="Lutris", publisher="Polaris", version="2.0.0",
                  store="lutris", installations=["native","flatpak"],
                  recipe=dict(files="lutris-installed-database", format="lutris-pga-v1"))
    rows = []
    for obj, version, artwork in [(steam,"1.2.0","steam-publisher-cache-v1"),(lutris,"2.1.0","lutris-cover-icon-v1")]:
        if modern:
            obj.update(api=14, version=version, artwork=artwork)
        raw = dump(obj)
        hashcode = sha(raw.encode())
        path = "packages/" + hashcode + ".json"
        write(root/path, raw)
        rows.append(dict({k:obj[k] for k in ("api","id","kind","name","version")},
                         sha256=hashcode, bytes=len(raw.encode()), path=path))
    raw = dump(dict(schema=1, version="15.0.0" if modern else "14.0.0", packages=rows))
    write(root/"index.json", raw)
    return dict(mirror=str(root), index_sha256=sha(raw.encode()))


def exercise(root, fixture):
    old, new = reference(root/"old",False), reference(root/"new",True)
    s = Profile(root/"profile",fixture)
    s.env.update(HOME=str(s.home), XDG_DATA_HOME=str(s.home/".local/share"), XDG_CONFIG_HOME=str(s.home/".config"))
    # A real saved manual namesake and an unselected same-name Steam app cannot acquire these bytes.
    s.control["name"] = TITLE
    write(s.apps, dump({"apps":[s.control]}))
    data = s.home/".local/share"
    for number in ("101000","101001","101002"):
        write(data/"Steam/steamapps"/("appmanifest_"+number+".acf"),
              '"AppState" { "appid" "'+number+'" "StateFlags" "4" "name" "'+TITLE+'" }')
    cache = data/"Steam/appcache/librarycache"
    art = cache/"101000"
    logo = png(b"\x60\x10\x70")
    image(art/"library_600x900.jpg",JPEG)
    image(art/("1"*40)/"library_hero.jpg",JPEG)
    image(art/"logo.png",logo)
    image(art/(hashlib.sha1(JPEG).hexdigest()+".jpg"),JPEG)
    image(cache/"101001"/"library_header.jpg",JPEG)
    image(cache/"101001"/"library_hero_blur.jpg",JPEG)
    image(cache/"101001"/"library_600x900.jpg",b"unreadable")
    image(cache/"101002"/("1"*40)/"logo.png",logo)
    image(cache/"101002"/("2"*40)/"logo.png",png(b"\x70\x10\x10"))
    db = data/"lutris/pga.db"
    db.parent.mkdir(parents=True)
    with sqlite3.connect(db) as con:
        con.executescript(SCHEMA.read_text())
        for i,slug in [(34,"one-installation"),(55,"shared"),(56,"shared")]:
            con.execute("INSERT INTO games(id,name,slug,configpath,installed) VALUES(?,?,?,?,1)",
                        (i,TITLE,slug,"config-"+str(i)))
    for slug in ("one-installation","shared"):
        image(data/"lutris/coverart"/(slug+".jpg"),JPEG)
        image(data/"lutris/banners"/(slug+".jpg"),JPEG)
        image(data/"icons/hicolor/128x128/apps"/("lutris_"+slug+".png"),logo)
    # Valid native art exists before the upgrade. The old listing grant still imports only a game.
    legacy = Profile(root/"old-grant", fixture)
    shutil.copytree(s.home, legacy.home, dirs_exist_ok=True)
    legacy.env.update(HOME=str(legacy.home), XDG_DATA_HOME=str(legacy.home/".local/share"),
                      XDG_CONFIG_HOME=str(legacy.home/".config"))

    def image_inputs(result):
        return [p for p in result["fixture_launcher_access"] if p.endswith((".png",".jpg")) or "/librarycache/" in p]
    for key, match, roles in [("steam",lambda g:g["legacy"]["appid"]=="101000",{"poster","hero","logo","icon"}),
                              ("lutris",lambda g:g["legacy"]["game_id"]=="34",{"poster","icon"})]:
        _, previous = legacy.select(key, old)
        legacy.change(key, "install", **previous)
        legacy.change(key, "grant")
        old_record = next(g for g in legacy.review(key)["records"] if match(g))
        old_import = legacy.confirm(key, old_record)
        assert not image_inputs(old_import) and not legacy.call("media", uuid=old_import["uuid"])["assets"]

        _,previous=s.select(key,old)
        s.change(key,"install",**previous)
        s.change(key,"grant")
        assert not image_inputs(s.review(key))
        _,successor=s.select(key,new)
        s.change(key,"update",**successor)
        s.call("discover",False,id=key)
        assert not image_inputs(s.call("scan"))
        s.change(key,"grant")
        s.change(key,"disable")
        s.call("discover",False,id=key)
        assert not image_inputs(s.call("scan"))
        s.change(key,"enable")
        discovery=s.review(key)
        assert not image_inputs(discovery)
        row=next(g for g in discovery["records"] if match(g))
        result=s.confirm(key,row)
        uuid=result["uuid"]
        assert set(result["native_artwork"]) == roles
        assert all("userdata" not in path and "banner" not in path and "header" not in path for path in image_inputs(result))
        assert all("101001" not in path and "101002" not in path and "/shared." not in path for path in image_inputs(result))
        view=s.call("media",uuid=uuid)
        assert set(view["assets"])==roles
        for role,a in view["assets"].items():
            original = logo if (role=="logo" or key=="lutris" and role=="icon") else JPEG
            assert a["image_digest"]==sha(original) and a["provider_id"]==key and a["match"]==row["record_id"]
        linked=next(g for g in s.review(key)["records"] if match(g))
        assert linked["decision"]=="linked" and linked["saved_uuid"]==uuid
        # Explicit local art survives rescans and source revocation; other native roles stay cached.
        local=png(b"\xf0\x21\x9a")
        s.change(key,"media-save",uuid=uuid,media_revision=view["media_revision"],role="poster",choice="local",
                 image=base64.b64encode(local).decode())
        assert s.call("media",uuid=uuid)["assets"]["poster"]["selection"]=="local"
        others=[g for g in s.review(key)["records"] if g["decision"]=="import"]
        for g in others:
            other=s.confirm(key,g)
            assert not other["native_artwork"] and not s.call("media",uuid=other["uuid"])["assets"]
        s.change(key,"revoke")
        assert not image_inputs(s.call("scan"))
        final=s.call("media",uuid=uuid)["assets"]
        assert final["poster"]["selection"]=="local" and set(final)==roles
    assert not s.call("media",uuid=s.control["uuid"])["assets"] and s.saved()[0]==s.control
    assert len(s.saved())==7 and len({row["uuid"] for row in s.saved()})==7


if __name__=="__main__":
    with tempfile.TemporaryDirectory() as tmp:
        exercise(Path(tmp),Path(sys.argv[1]).resolve())
    print("Fresh Steam and Lutris imports, role identity, grants, conflicting and absent art, manual picks and namesakes passed.")
