"""Steam account consent, app identity, native/Flatpak paths and persistent media, offline."""
import base64
import hashlib
import json
from pathlib import Path
import sys
import tempfile

from test_linux_sources import Profile, SCHEMA, dump, sha, write
from test_native_source_art import JPEG, image, png

NAMED = "Same Library Game"
ACCOUNTS = ("12345","98765")
ROOTS = {"native":".local/share/Steam","flatpak":".var/app/com.valvesoftware.Steam/.local/share/Steam"}
PICKS = {account:png(rgb) for account,rgb in zip(ACCOUNTS,(b"red",b"blu"))}

def repository(root,version):
    obj=json.loads((SCHEMA.parent/"packages/steam.json").read_bytes())
    obj.update(api=version,version="1.2.0" if version==14 else "1.3.0",
               library_folders="player-approved-registered-native",
               installations=["native"] if version==14 else list(ROOTS),
               artwork="steam-publisher-cache-v1" if version==14 else "steam-selected-account-grid-v1")
    raw=dump(obj);pin=sha(raw.encode());path="packages/"+pin+".json";write(root/path,raw)
    entry={k:obj[k] for k in ("api","id","kind","name","version")}
    idx=dump(dict(schema=1,version="15.0.0" if version==14 else "16.0.0",packages=[dict(entry,sha256=pin,bytes=len(raw.encode()),path=path)]))
    write(root/"index.json",idx)
    return dict(mirror=str(root),index_sha256=sha(idx.encode()))

def exercise(root,exe,mode):
    s=Profile(root/"profile",exe)
    s.env.update(HOME=str(s.home),XDG_CONFIG_HOME=str(s.home/".config"),XDG_DATA_HOME=str(s.home/".local/share"))
    for name,relative in ROOTS.items():
        steam=s.home/relative
        for appid in ("780001","780002","780003","780004"):
            write(steam/"steamapps"/("appmanifest_"+appid+".acf"),'"AppState" {"appid" "'+appid+'" "name" "'+NAMED+'" "StateFlags" "4"}')
        image(steam/"appcache/librarycache/780001/library_600x900.jpg",JPEG)
        image(steam/"appcache/librarycache/780001/logo.png",png(b"log"))
        for account in ACCOUNTS:
            grid=steam/"userdata"/account/"config/grid"
            image(grid/"780001p.png",PICKS[account])
            image(grid/"780001_hero.png",png(b"her"))
            image(grid/"780001.png",png(b"wid"))
            image(grid/"780004p.png",png(b"one"))
            image(grid/"780004p.jpg",JPEG)
    def found(appid):
        return next(r for r in s.review("steam")["records"] if r["record_id"]=="steam:"+appid)
    def media(uuid):
        return s.call("media",uuid=uuid)["assets"]
    def grant(number):
        listing=s.call("steam-art-accounts",id="steam",installation=mode)
        s.check([r["number"] for r in listing["accounts"]]==list(ACCOUNTS),"choose between two numeric accounts")
        s.check(all("/config" not in path for path in listing["fixture_launcher_access"]),"listing does not inspect any account files")
        row=next(a for a in listing["accounts"] if a["number"]==number)
        return s.change("steam","approve-steam-art-account",installation=mode,**row)
    _,old=s.select("steam",repository(root/"old",14))
    s.change("steam","install",**old);s.change("steam","grant")
    s.call("steam-art-accounts",False,id="steam",installation=mode)
    _,new=s.select("steam",repository(root/"new",15))
    s.change("steam","update",**new)
    s.call("steam-art-accounts",False,id="steam",installation=mode)
    s.change("steam","grant")
    s.check(s.call("steam-art-status",id="steam")["selected"] is None,"update cannot choose account")
    s.check(not any("userdata" in path for path in s.review("steam")["fixture_launcher_access"]),"review without consent")
    grant(ACCOUNTS[0])
    r=found("780001")
    s.check(r["launch"]["installation"]==mode,"chosen installation wins same-app duplicate")
    incoming=s.confirm("steam",r);uid=incoming["uuid"]
    accessed=incoming["fixture_launcher_access"]
    s.check(all(ACCOUNTS[1] not in path and "780001.png" not in path and "localconfig" not in path for path in accessed),"only selected account and role filenames")
    a=media(uid)
    s.check(a["poster"]["image_digest"]==sha(PICKS[ACCOUNTS[0]]) and a["poster"]["credit"]=="Steam custom artwork","first import prefers chosen custom poster")
    s.check(a["hero"]["credit"]=="Steam custom artwork" and a["logo"]["credit"]=="Steam publisher artwork" and "icon" not in a,"per-role priority and missing icon")
    saved=s.saved()
    s.check(saved[-1]["detached"]==["setsid "+("flatpak run com.valvesoftware.Steam" if mode=="flatpak" else "steam")+" steam://rungameid/780001"],"reviewed launch binding")
    s.check(found("780001")["saved_uuid"]==uid and s.saved()==saved,"rescan preserves UUID, order and target")
    s.check(not media(s.control["uuid"]),"manual namesake is independent")
    other=s.confirm("steam",found("780002"))
    s.check(other["uuid"]!=uid and not media(other["uuid"]),"different app ID with same title stays empty")
    uncertain=s.confirm("steam",found("780004"))
    s.check(not media(uncertain["uuid"]),"conflicting exact files stay unfilled")
    s.change("steam","remove-steam-art-account")
    s.check(s.call("steam-art-status",id="steam")["selected"] is None and media(uid)==a,"removal preserves saved art, selects no substitute")
    grant(ACCOUNTS[1])
    changed=s.change("steam","refresh-steam-art-game",uuid=uid)
    s.check(changed["roles"]==["poster"] and media(uid)["poster"]["image_digest"]==sha(PICKS[ACCOUNTS[1]]),"explicit refresh of one UUID after changing account")
    s.check(s.change("steam","refresh-steam-art-game",uuid=uid)["roles"]==[],"repeat makes no write")
    local=png(b"man");view=s.call("media",uuid=uid)
    s.change("steam","media-save",uuid=uid,media_revision=view["media_revision"],role="poster",choice="local",image=base64.b64encode(local).decode())
    s.check(s.change("steam","refresh-steam-art-game",uuid=uid)["roles"]==[] and media(uid)["poster"]["selection"]=="local","manual remains ahead of account art")
    # Replacing a once-approved grid at the same path requires an explicit new choice.
    grid=s.home/ROOTS[mode]/"userdata"/ACCOUNTS[1]/"config/grid"
    held=grid.with_name("offline");grid.rename(held);image(grid/"780003p.png",png(b"new"))
    replacement=s.confirm("steam",found("780003"))
    s.check(not media(replacement["uuid"]),"replacement directory did not inherit consent")
    s.change("steam","disable");s.call("steam-art-accounts",False,id="steam",installation=mode)
    s.change("steam","enable");s.change("steam","revoke")
    s.call("refresh-steam-art-game",False,id="steam",uuid=uid,revision=s.call("list")["revision"])
    s.change("steam","grant")
    s.check(s.call("steam-art-status",id="steam")["selected"] is None and media(uid)["poster"]["selection"]=="local","fresh grant and offline manual choice")
    s.check(s.saved()[0]==s.control and s.saved()[1]==saved[1],"all reads and refreshes preserve saved identity")
    return s.checks

if __name__=="__main__":
    with tempfile.TemporaryDirectory() as temp:
        print(json.dumps({mode:exercise(Path(temp)/mode,Path(sys.argv[1]).resolve(),mode) for mode in ROOTS}))
