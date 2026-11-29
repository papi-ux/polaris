"""Persist platform only from a confirmed match or import, using the pinned Heroic package."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

FIXTURE, REFERENCE = map(Path, sys.argv[1:3])
SOURCE = "heroic-epic"
PACKAGE = "f10f1095f1c073faeb9cd7cb8d3f008a3fce3e2a2f7d80db066fda1b232d55b0"


def exercise(profile):
    apps = profile / "apps.json"
    home = profile / "launcher-home"
    def call(action, *, ok=True, **fields):
        proc = subprocess.run([FIXTURE, profile], input=json.dumps({"action": action, **fields}),
                              text=True, capture_output=True, timeout=20, check=True)
        result = json.loads(proc.stdout)
        assert result["status"] is ok, (action, result.get("error"))
        return result

    def change(action, **fields):
        return call(action, id=SOURCE, revision=call("list")["revision"], **fields)

    def discover():
        result = call("discover", id=SOURCE)
        return {row["legacy"]["app_name"]: row for row in result["records"]}

    def confirm(action, row, *, ok=True):
        return call(action, ok=ok, id=SOURCE, record_id=row["record_id"], review=row["review"],
                    revision=call("list")["revision"])

    def installed(installation, records):
        folder = ".config/heroic" if installation == "native" else ".var/app/com.heroicgameslauncher.hgl/config/heroic"
        path = home / folder / "legendaryConfig/legendary/installed.json"
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_text(json.dumps({key: {"app_name": key, "title": "Namesake", "is_dlc": False, **data}
                                    for key, data in records.items()}))

    def saved(key, install, number, **fields):
        return {"uuid": f"1a4ecdea-0fc7-45cf-8d00-{number:012d}", "name": "Player edit", "source": "heroic",
                "heroic-app-name": key, "heroic-store": "epic", "heroic-runner": "legendary",
                "heroic-install": install, "detached": [f"edited-route-{number}"], "image-path": "chosen.png",
                "catalog-region": "Player region", **fields}

    def owned(key):
        return {"catalog-source-id": SOURCE, "catalog-record-id": "heroic:epic:" + key}

    manual = {"uuid": "1a4ecdea-0fc7-45cf-8d00-000000000099", "name": "Player edit", "source": "manual",
              "cmd": "manual-control", "catalog-platform": "Player platform"}
    native = {"Windows": {"platform": "Win64"}, "Known": {"platform": "Windows"},
              "OtherInstall": {"platform": "Linux"}, "Missing": {}, "Unrecognized": {"platform": "unknown"},
              "WrongType": {"platform": 1, "is_linux_native": "true"}}
    flat = {"Linux": {"is_linux_native": True}, "Mac": {"platform": "OsX"}, "Refresh": {"platform": "LINUX"}}
    installed("native", native)
    installed("flatpak", flat)
    original = [manual, saved("Windows", "native", 1, **{"catalog-platform": "Owner classification"}),
                saved("Refresh", "flatpak", 2, **owned("Refresh")), saved("OtherInstall", "flatpak", 3),
                saved("Known", "native", 4, **{"heroic-platform": "linux"})]
    apps.write_text(json.dumps({"apps": original}))
    initial = apps.read_bytes()
    (profile / "apps.json.repository-v1.json").write_bytes(REFERENCE.read_bytes())
    index = json.loads(REFERENCE.read_bytes())["index_sha256"]
    offer = call("inspect", repository=SOURCE, index_sha256=index)["candidate"]
    assert offer["digest"] == PACKAGE
    change("install", repository=SOURCE, index_sha256=index, confirmed=PACKAGE, grant=False)
    call("discover", id=SOURCE, ok=False)
    change("grant")
    reviewed = discover()
    assert not call("published")["fixture_launcher_access"] and apps.read_bytes() == initial
    assert reviewed["Windows"]["decision"] == "link"
    confirm("link", reviewed["Windows"])
    after = json.loads(apps.read_bytes())["apps"]
    assert after[1].get("heroic-platform") == "windows", "Confirmed native Heroic match lost the reviewed Windows platform"
    assert after == [manual, {**original[1], **owned("Windows"), "heroic-platform": "windows"}, *original[2:]]

    # A previous release linked this row before it could save the platform.
    previous = apps.read_bytes()
    refresh = discover()["Refresh"]
    assert refresh["decision"] == "refresh-platform" and refresh["reviewed_platform"] == "linux"
    assert apps.read_bytes() == previous
    flat["Refresh"]["platform"] = "Windows"
    installed("flatpak", flat)
    confirm("link", refresh, ok=False)
    assert apps.read_bytes() == previous
    flat["Refresh"]["platform"] = "LINUX"
    installed("flatpak", flat)
    confirm("link", discover()["Refresh"])
    assert json.loads(apps.read_bytes())["apps"][2] == {**original[2], "heroic-platform": "linux"}
    assert discover()["Refresh"]["decision"] == "linked"
    for key, pos in (("OtherInstall", 3), ("Known", 4)):
        row = discover()[key]
        assert "reviewed_platform" not in row
        confirm("link", row)
        assert json.loads(apps.read_bytes())["apps"][pos] == {**original[pos], **owned(key)}

    # Individual and staged imports must use the same reviewed, host-derived value.
    row = discover()["Linux"]
    confirm("confirm-import", row)
    imported = json.loads(apps.read_bytes())["apps"][-1]
    assert imported["heroic-platform"] == "linux" and imported["heroic-install"] == "flatpak"
    assert imported["detached"] == [row["legacy"]["cmd"]]
    assert imported["catalog-record-id"] == row["record_id"]
    previous = apps.read_bytes()
    staged = [g for g in call("scan")["heroic_games"] if not g["already_imported"]]
    assert {g["app_name"] for g in staged} == {"Mac", "Missing", "Unrecognized", "WrongType"}
    forged = [{**g, "platform": "windows"} for g in staged]
    additions = call("prepare-import", games=forged)["additions"]
    by_id = {a["heroic-app-name"]: a for a in additions}
    assert by_id["Mac"]["heroic-platform"] == "mac"
    assert all("heroic-platform" not in by_id[k] for k in ("Missing", "Unrecognized", "WrongType"))
    assert all(by_id[g["app_name"]]["detached"] == [g["cmd"]] for g in staged)
    native["Missing"]["platform"] = "windows"
    installed("native", native)
    call("prepare-import", games=staged, ok=False)
    assert apps.read_bytes() == previous
    change("revoke")
    call("discover", id=SOURCE, ok=False)
    call("prepare-import", games=staged, ok=False)
    change("remove")
    visible = call("published")
    assert not visible["fixture_launcher_access"] and visible["apps"] == json.loads(previous)["apps"]
    assert apps.read_bytes() == previous
    print("Confirmed link, explicit refresh, stale review, both import paths, unknowns, installation and owner controls passed.")


with tempfile.TemporaryDirectory() as directory:
    exercise(Path(directory))
