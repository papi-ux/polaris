"""Installed asset bytes and owner-scoped directory navigation across separate process reads."""
import base64
import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path

from local_game_profiles import package_reference
from test_linux_sources import Profile, dump, write

PINS = {
    "library-summary": "9fc3d09edcde8aaa953f61349a3ba2af32c0a747eeb1d16b547610469df7a3ca",
}

def exercise(fixture, assets, mode):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        s = Profile(root / "profile", fixture)
        s.env["POLARIS_TEST_INCLUDED_ASSETS"] = str(assets)
        sidecar = s.apps.with_name("apps.json.catalog-v1.json")
        if mode == "starters":
            offers = s.call("browse")["available"]
            starters = [p for p in offers if p.get("included")]
            s.check({p["id"] for p in starters} == set(PINS), "only Library by Source is Included")
            if sys.platform.startswith("linux"):
                index = json.loads((assets / "marketplace/index.json").read_bytes())
                s.check({p["id"] for p in offers} == {p["id"] for p in index["packages"]},
                        "the packaged Marketplace is available without a configured repository")
                s.check(all(p.get("repository_kind") == "polaris" for p in offers if not p.get("included")),
                        "optional offers identify the Polaris catalog")
            s.check(not sidecar.exists() and not s.call("list")["packages"], "browsing an existing profile never enrolls it")
            for p in starters:
                package = s.call("inspect", bundled=p["id"])["candidate"]
                raw = (assets / ("catalog-" + p["id"] + ".json")).read_bytes()
                s.check(p["included"] and package["included"] and p["origin"] == package["origin"] == "bundled"
                        and package["trust"] == "reviewed" and hashlib.sha256(raw).hexdigest() == package["digest"] == PINS[p["id"]],
                        "exact kit offer, inspection and bytes agree")
            s.call("inspect", False, bundled="steam")
            s.call("inspect", False, bundled="launcher-icons")
            s.check(all(p["id"] != "launcher-icons" for p in offers), "Launcher Icons is absent from the official offers")
            incomplete = root/"incomplete"
            incomplete.mkdir()
            for name in PINS:
                path = assets/("catalog-" + name + ".json")
                (incomplete/path.name).write_bytes(path.read_bytes() + (b" " if name == "library-summary" else b""))
            damaged = Profile(root/"damaged-image", fixture)
            damaged.env["POLARIS_TEST_INCLUDED_ASSETS"] = str(incomplete)
            damaged.call("fixture-new-install",False)
            s.check(not damaged.apps.with_name("apps.json.catalog-v1.json").exists() and not damaged.call("list")["packages"],
                    "a damaged starter cannot leave partial activation")
            s.check("included_error" in damaged.call("browse"), "a damaged host package receives an explicit verification error")
            games = [{**s.control, "name": title, "uuid": s.control["uuid"][:-1] + str(i)}
                     for i, title in enumerate(("Steam Big Picture", "Lutris", "Moonlight", "Epic Games Launcher", "Heroic", "SteamVR", "Battle.net", "Steam Linux Runtime"), 1)]
            write(s.apps, dump({"apps": games}))
            original = s.apps.read_bytes()
            previous = Profile(root / "established", fixture)
            previous.env["POLARIS_TEST_INCLUDED_ASSETS"] = str(assets)
            old = (Path(__file__).parent / "fixtures/packages/launcher-icons.json").read_bytes()
            old_hash = hashlib.sha256(old).hexdigest()
            previous.change("launcher-icons","install",file=base64.b64encode(old).decode(),pin=old_hash,confirmed=old_hash)
            previous.change("launcher-icons","disable")
            old_state = previous.apps.with_name("apps.json.catalog-v1.json")
            saved = old_state.read_bytes()
            previous.call("fixture-new-install")
            historical = previous.call("list")["packages"][0]
            s.check(saved == old_state.read_bytes() and not historical["enabled"] and not historical["granted"]
                    and historical["digest"]==old_hash and not historical["included"], "historical bytes and access preserved")
            installed = s.call("fixture-new-install")["packages"]
            s.check({p["id"] for p in installed} == set(PINS) and all(p["enabled"] and p["granted"] for p in installed),
                    "only the included grouping tool starts on a fresh Library")
            s.check(s.call("run",id="library-summary")["result"]["total"] == len(games), "included grouping works offline")
            for game in games:
                view = s.call("media", uuid=game["uuid"])
                s.check(not any(a.get("provider_id") for a in view["assets"].values()),
                        game["name"] + " has no packaged artwork provider on first use")
            imagepack = json.loads(old)
            s.change("launcher-icons","install",file=base64.b64encode(old).decode(),pin=old_hash,confirmed=old_hash)
            s.change("launcher-icons","grant")
            removed = s.root/"artwork"/"v1"/games[2]["uuid"]/"automatic-lookup.off"
            write(removed, '{"automatic_lookup":false}\n')
            s.check(not s.call("media",uuid=games[2]["uuid"])["assets"].get("icon"), "the existing artwork opt-out suppresses automatic icons")
            uuid = games[1]["uuid"]
            view = s.call("media",uuid=uuid)
            custom = imagepack["records"][0]["images"]["icon"]
            s.call("media-save",uuid=uuid,role="icon",choice="local",image=custom,revision=view["revision"],media_revision=view["media_revision"])
            for action in ("disable","enable","revoke","grant","remove"):
                s.change("launcher-icons",action)
                view = s.call("media",uuid=uuid)
                image = s.call("media-preview",uuid=uuid,choice="current",role="icon",revision=view["revision"],media_revision=view["media_revision"])
                s.check(image["image"] == custom and view["assets"]["icon"]["source"]=="override", "manual icon survives "+action)
                other = s.call("media",uuid=games[4]["uuid"])
                s.check(("icon" in other["assets"]) == (action in {"enable","grant"}), "automatic bytes follow "+action)
            s.change("library-summary","disable")
            before = sidecar.read_bytes()
            s.call("fixture-new-install")
            s.call("browse")
            s.check(removed.is_file() and sidecar.read_bytes() == before and s.apps.read_bytes() == original, "removal and disable persist after restart")
            s.call("inspect", False, bundled="launcher-icons")
        else:
            source = "rom-folders"
            s.call("browse-rom-folders",False,id=source)
            ref = package_reference(root / "mirror")
            _, fields = s.select(source, ref)
            s.change(source,"install",**fields)
            s.call("browse-rom-folders",False,id=source)
            s.change(source,"grant")
            location = s.home/"My Mixed Games"
            location.mkdir()
            (location/"Systems").mkdir()
            (location/".private").mkdir()
            (location/"No Access").mkdir(mode=0)
            (location/"Outside").symlink_to(root, target_is_directory=True)
            (location/"Never Show.sfc").write_text("synthetic control")
            before = sidecar.read_bytes()
            roots = s.call("browse-rom-folders",id=source)["roots"]
            key = next(r["id"] for r in roots if r["label"]=="Home")
            def browse(parts, ok=True):
                return s.call("browse-rom-folders",ok,id=source,root=key,segments=parts)
            s.check(not browse([])["selectable"], "home itself is not a ROM folder choice")
            page = browse(["My Mixed Games"])
            s.check(page["directories"] == ["Systems"] and page["selectable"] and Path(page["path"]) == location, "only readable immediate directories")
            for part in ("..", "/etc", ".private", "Outside", "No Access", "Never Show.sfc", "Systems/../Systems"):
                browse(["My Mixed Games",part],False)
            crowded = location/"More"
            crowded.mkdir()
            for n in range(257):
                (crowded/str(n)).mkdir()
            partial = browse(["My Mixed Games","More"])
            s.check(partial["partial"] and partial["selectable"] and len(partial["directories"])==256,
                    "large directories remain selectable within the picker budget")
            s.call("browse-rom-folders",False,id=source,root="unknown",segments=[])
            s.check(sidecar.read_bytes()==before and not s.call("rom-folders",id=source)["folders"], "browsing never approves the directory")
            s.change(source,"revoke")
            browse(["My Mixed Games"],False)
            (location/"No Access").chmod(0o700)
        print(mode, s.checks, "assertions passed")

if __name__ == "__main__":
    exercise(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),sys.argv[3])
