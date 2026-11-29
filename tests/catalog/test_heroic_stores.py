"""Exercise the four declared Heroic stores against the real catalog fixture, one process per request."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCE = "heroic-epic"
STORES = {"epic": "legendary", "gog": "gog", "amazon": "nile", "sideload": "sideload"}
FILES = ("legendaryConfig/legendary/installed.json", "store_cache/legendary_library.json",
         "gog_store/installed.json", "store_cache/gog_library.json", "store_cache/nile_library.json",
         "sideload_apps/library.json")
ROOTS = {"native": ".config/heroic", "flatpak": ".var/app/com.heroicgameslauncher.hgl/config/heroic"}
TITLE = "my MiXeD sHElf"
KEY = {"native": "Native.Same-77", "flatpak": "Flat.Same-77"}


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False))


def seed(home):
    for install, folder in ROOTS.items():
        root = home / folder
        key = KEY[install]
        platform = "WINDOWS" if install == "native" else "linux"
        row = {"app_name": key, "title": TITLE, "is_dlc": False, "platform": platform}
        installed = {key: row}
        # A game present in both installations has one canonical store identity.
        duplicate = dict(row, app_name="Both")
        installed["Both"] = duplicate
        installed["BadKey"] = row
        write_json(root / FILES[0], installed)
        details = {"is_dlc": False, "platform": platform}
        cached = {"app_name": key, "title": TITLE, "is_installed": True, "install": details}
        write_json(root / FILES[1], {"library": [cached, dict(cached, app_name="Cache." + key),
                                                   dict(cached, app_name="Offline", is_installed=False)]})
        write_json(root / FILES[2], {"installed": [{"appName": key, "is_dlc": False, "platform": platform}]})
        write_json(root / FILES[3], {"games": [dict(cached, is_installed=False), 3,
                                                dict(cached, app_name="NotInstalled")]})
        for idx, store in ((4, "amazon"), (5, "sideload")):
            good = dict(cached, runner=STORES[store])
            # Deliberately ignore untrusted art, executable and alternate routes.
            good.update(art_cover={"irrelevant": True}, executable="ignored", install_path="unrelated")
            items = [good, {}, dict(good, app_name="WrongRunner", runner="legendary"),
                     dict(good, app_name="DLC", is_dlc=True),
                     dict(good, app_name="BadFlag", is_installed="true"),
                     dict(good, app_name="bad id"), dict(good, app_name="Broken", title=47)]
            write_json(root / FILES[idx], {"games" if store == "sideload" else "library": items})


def expected_command(store, app, install):
    prefix = "setsid heroic --no-gui --no-sandbox" if install == "native" else "setsid flatpak run com.heroicgameslauncher.hgl"
    return f"{prefix} 'heroic://launch?appName={app}&runner={STORES[store]}'"


class Session:
    def __init__(self, binary, root):
        self.binary = binary
        self.root = root
        self.apps = root / "apps.json"
        self.reference = root / "apps.json.repository-v1.json"
        self.home = root / "launcher-home"
        write_json(self.apps, {"apps": [{"uuid": "1eee0000-0000-4000-a000-000000000001", "source": "manual",
                                          "name": TITLE, "region": "pLaYer ReGion", "cmd": "manual-control",
                                          "image-path": "manual-art"}]})

    def call(self, action, ok=True, **fields):
        cmd = subprocess.run([self.binary, self.root], input=json.dumps(dict(action=action, **fields)),
                             text=True, capture_output=True, check=True, timeout=20)
        answer = json.loads(cmd.stdout)
        assert answer["status"] is ok, (action, answer.get("error"))
        return answer

    def change(self, action, **fields):
        return self.call(action, id=SOURCE, revision=self.call("list")["revision"], **fields)

    def select(self, path):
        self.reference.write_bytes(path.read_bytes())
        pin = json.loads(path.read_bytes())["index_sha256"]
        row = self.call("inspect", repository=SOURCE, index_sha256=pin)["candidate"]
        args = dict(repository=SOURCE, index_sha256=pin, confirmed=row["digest"], grant=False)
        return row, args

    def review(self):
        return self.call("discover", id=SOURCE)

    def confirm(self, row, ok=True):
        return self.change("confirm-import", ok=ok, record_id=row["record_id"], review=row["review"])


def table(reply):
    return {(x["legacy"]["store"], x["legacy"]["app_name"]): x for x in reply["records"]}


def exercise(binary, previous, successor):
    with tempfile.TemporaryDirectory() as tmp:
        s = Session(binary, Path(tmp))
        seed(s.home)
        original = json.loads(s.apps.read_bytes())["apps"][0]
        original_bytes = s.apps.read_bytes()
        row, args = s.select(previous)
        assert row["name"] == "Epic games in Heroic" and row["store"] == "epic"
        assert not s.change("install", **args)["fixture_launcher_access"]
        assert not s.call("scan")["fixture_launcher_access"]
        assert not s.change("grant")["fixture_launcher_access"]
        old = s.review()
        assert len(old["fixture_launcher_access"]) == 2
        assert all(x.endswith(FILES[0]) for x in old["fixture_launcher_access"])
        assert set(table(old)) == {("epic", key) for key in [*KEY.values(), "Both"]}
        print("Legacy package: native and Flatpak Epic only; two granted metadata reads.", flush=True)
        old_flat = table(old)["epic", KEY["flatpak"]]
        s.confirm(old_flat)
        saved = json.loads(s.apps.read_bytes())["apps"]
        assert saved[0] == original and len(saved) == 2
        assert saved[1]["detached"] == [expected_command("epic", KEY["flatpak"], "flatpak")]
        saved_bytes = s.apps.read_bytes()
        new, args = s.select(successor)
        assert new["compatible"] is True, "The host does not recognize the reviewed four-store Heroic package"
        assert new["stores"] == list(STORES) and new["installations"] == list(ROOTS)
        assert new["name"] == "Heroic" and set(new["input_files"]) == set(FILES)
        assert s.apps.read_bytes() == saved_bytes
        s.change("update", **args)
        assert not s.call("scan")["fixture_launcher_access"]
        s.call("discover", ok=False, id=SOURCE)
        for action in ("list", "published", "browse", "library-sources"):
            assert not s.call(action)["fixture_launcher_access"]
        s.change("grant")
        result = s.review()
        games = table(result)
        assert set(result["fixture_launcher_access"]) == {f"launcher-home/{base}/{file}" for base in ROOTS.values() for file in FILES}
        expected = {(store, key) for store in STORES for key in KEY.values()}
        expected.update({("epic", "Both"), *(("epic", "Cache." + key) for key in KEY.values())})
        assert set(games) == expected, sorted(games)
        assert games["epic", "Both"]["legacy"]["install"] == "native"
        assert games["epic", KEY["flatpak"]]["decision"] == "linked"
        for store in STORES:
            for install, key in KEY.items():
                candidate = games[store, key]
                assert candidate["title"] == TITLE
                assert candidate["record_id"] == f"heroic:{store}:{key}"
                assert candidate["legacy"]["cmd"] == expected_command(store, key, install)
                assert candidate["legacy"]["platform"] == ("windows" if install == "native" else "linux")
                print(f"{store}/{install}: registered identity, literal title, platform and exact route matched")
        assert s.apps.read_bytes() == saved_bytes
        # A fresh host process reads the persisted update and grant for every call.
        for store in STORES:
            for install, key in KEY.items():
                if store == "epic" and install == "flatpak":
                    continue
                rows = table(s.review())
                s.confirm(rows[store, key])
        rows = json.loads(s.apps.read_bytes())["apps"]
        assert rows[:2] == saved and len(rows) == 9 and len({r["uuid"] for r in rows}) == 9
        for item in rows[1:]:
            store, key, install = (item["heroic-" + f] for f in ("store", "app-name", "install"))
            assert item["name"] == TITLE and item["detached"] == [expected_command(store, key, install)]
        reviewed = table(s.review())["epic", "Cache." + KEY["flatpak"]]
        staged = s.call("prepare-import", games=[reviewed["legacy"]])
        assert len(staged["additions"]) == 1 and staged["additions"][0]["detached"] == [reviewed["legacy"]["cmd"]]
        assert all(p.endswith((FILES[0], FILES[1])) for p in staged["fixture_launcher_access"])
        protected = s.apps.read_bytes()
        primary = s.home / ROOTS["native"] / FILES[0]
        installed = json.loads(primary.read_bytes())
        flatkey = KEY["flatpak"]
        installed[flatkey] = dict(installed[KEY["native"]], app_name=flatkey)
        write_json(primary, installed)
        same_game = table(s.review())["epic", flatkey]
        assert same_game["legacy"]["install"] == "native" and same_game["decision"] == "linked"
        assert s.apps.read_bytes() == protected and rows[1]["detached"] == [expected_command("epic", flatkey, "flatpak")]
        s.change("disable")
        assert not s.call("scan")["fixture_launcher_access"]
        s.change("enable")
        assert table(s.review())["gog", KEY["native"]]["decision"] == "linked"
        s.change("revoke")
        s.confirm(reviewed, ok=False)
        assert not s.call("scan")["fixture_launcher_access"]
        assert s.apps.read_bytes() == protected and original_bytes != protected
        s.change("remove")
        assert not s.call("scan")["fixture_launcher_access"] and s.apps.read_bytes() == protected
        print("Reviewed updates, namesakes, manual data, eight saved routes, staged read scope, restart and revocation passed.")


def exercise_limits(binary, reference):
    with tempfile.TemporaryDirectory() as tmp:
        s = Session(binary, Path(tmp))
        saved = s.apps.read_bytes()
        offer, args = s.select(reference)
        s.change("install", **args)
        s.change("grant")
        assert s.review()["input_state"] == "missing"
        path = s.home / ROOTS["native"] / FILES[4]
        write_json(path, {"library": []})
        assert s.review()["input_state"] == "available" and not table(s.review())
        path.chmod(0)
        try:
            denied = s.review()
            assert denied["input_state"] == "denied" and not table(denied) and denied["warnings"]
        finally:
            path.chmod(0o600)
        path.write_text("{")
        bad = s.review()
        assert bad["input_state"] == "unavailable" and not table(bad) and bad["warnings"]
        path.unlink()
        elsewhere = s.root / "outside-metadata"
        write_json(elsewhere, {"library": []})
        path.symlink_to(elsewhere)
        assert s.review()["input_state"] == "unavailable" and not table(s.review())
        path.unlink()
        seed(s.home)
        docs = json.loads(path.read_bytes())
        good = docs["library"][0]
        docs["library"].extend([dict(good, app_name="Conflict", title="First"),
                                dict(good, app_name="Conflict", title="Second"),
                                dict(good, app_name="Identical"), dict(good, app_name="Identical")])
        write_json(path, docs)
        inspected = s.review()
        assert ("amazon","Conflict") not in table(inspected) and ("amazon","Identical") in table(inspected)
        assert inspected["warnings"] and ("sideload", KEY["native"]) in table(inspected)
        stale = table(inspected)["amazon", KEY["native"]]
        docs["library"][0]["title"] = "different CASE after review"
        write_json(path, docs)
        s.confirm(stale, ok=False)
        assert s.apps.read_bytes() == saved
        # A missing GOG membership file cannot turn its library cache into an install.
        (s.home / ROOTS["flatpak"] / FILES[2]).unlink()
        assert ("gog", KEY["flatpak"]) not in table(s.review())
        assert ("gog", KEY["native"]) in table(s.review())
        # Non-Heroic grants never authorize a Heroic file read, even on a broad scan.
        s.change("revoke")
        pin = json.loads(reference.read_bytes())["index_sha256"]
        steam = s.call("inspect", repository="steam", index_sha256=pin)["candidate"]
        s.call("install", id="steam", revision=s.call("list")["revision"], repository="steam",
               index_sha256=pin, confirmed=steam["digest"], grant=False)
        s.call("grant", id="steam", revision=s.call("list")["revision"])
        assert all("heroic" not in file for file in s.call("scan")["fixture_launcher_access"])
        assert not s.call("published")["fixture_launcher_access"] and s.apps.read_bytes() == saved
        print("Missing, empty, denied, malformed, linked-file, mixed-validity and conflict controls passed.")


def exercise_display_updates(binary, original, successor):
    with tempfile.TemporaryDirectory() as tmp:
        s = Session(binary, Path(tmp))
        packages = {"mame-machines": ("MAME machines", "MAME Machines"),
                    "workshop-shelf": ("Workshop shelf", "Workshop Shelf"),
                    "library-summary": ("Library by source", "Library by Source"),
                    "launcher-icons": ("Launcher icons", "Launcher Icons")}
        for ref, version, action in ((original, 0, "install"), (successor, 1, "update")):
            s.reference.write_bytes(ref.read_bytes())
            pin = json.loads(ref.read_bytes())["index_sha256"]
            for package, titles in packages.items():
                def change(op, **fields):
                    return s.call(op, id=package, revision=s.call("list")["revision"], **fields)
                before = s.apps.read_bytes()
                offer = s.call("inspect", repository=package, index_sha256=pin)["candidate"]
                assert offer["name"] == titles[version] and offer["version"] == ("1.0.1" if version else "1.0.0")
                change(action, confirmed=offer["digest"], repository=package, index_sha256=pin, grant=False)
                installed = next(x for x in s.call("list")["packages"] if x["id"] == package)
                assert installed["granted"] is False and installed["digest"] == offer["digest"]
                if offer["api"] == 2:
                    s.call("discover", id=package, ok=False)
                    target = "example.retro.Machine.desktop"
                    if package == "mame-machines":
                        record = {"shortname": "Machine", "description": TITLE, "desktop_id": target}
                    else:
                        record = {"edition": "Machine", "caption": TITLE, "application": target}
                    write_json(s.root / "catalog-inputs" / package / "records.json", {"Machine": record})
                    write_json(s.root / "catalog-approved-targets.json", {k: [target] for k in packages})
                change("grant")
                assert s.apps.read_bytes() == before
                if offer["api"] == 2:
                    selected, = s.call("discover", id=package)["records"]
                    assert selected["record_id"] == "Machine" and selected["title"] == TITLE
                    assert selected["launch"] == {"action":"desktop-id","target":target}
                    if not version:
                        change("confirm-import", record_id="Machine", review=selected["review"])
                    else:
                        assert selected["decision"] == "linked" and s.apps.read_bytes() == before
        assert len(json.loads(s.apps.read_bytes())["apps"]) == 3
        print("Four display-only package updates required new grants; both API 2 saved targets survived.")


if __name__ == "__main__":
    fixture, previous, successor = map(Path, sys.argv[1:4])
    exercise(fixture, previous, successor)
    exercise_limits(fixture, successor)
    exercise_display_updates(fixture, previous, successor)
