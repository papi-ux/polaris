"""Replay the opt-in catalog provider with its independently pinned private repository."""
import base64
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path

from steamgriddb_sample import DIMENSIONS, ROLES, create, png


GAME = "91a369e4-c502-4fc4-a877-01c6097f5a11"
CONTROL = "91a369e4-c502-4fc4-a877-01c6097f5a22"
PROVIDER = "steamgriddb"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def inventory(path):
    return {file.relative_to(path).as_posix(): sha(file.read_bytes())
            for file in path.rglob("*") if file.is_file()}


class Native:
    def __init__(self, executable, profile, upstream, stack):
        self.process = stack.enter_context(subprocess.Popen(
            [executable, profile], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
            env={**os.environ, "POLARIS_CATALOG_SGDB_FIXTURE_DIR": str(upstream)}))
        stack.callback(self.close)

    def close(self):
        if self.process.stdin and not self.process.stdin.closed:
            self.process.stdin.close()
        self.process.wait(timeout=10)

    def send(self, body):
        self.process.stdin.write(json.dumps(body) + "\n")
        self.process.stdin.flush()

    def receive(self):
        line = self.process.stdout.readline()
        assert line, "Native fixture terminated before answering"
        return json.loads(line)

    def call(self, action, **options):
        self.send({"action": action, **options})
        return self.receive()

    def ok(self, action, **options):
        result = self.call(action, **options)
        assert result["status"], f"{action}: {result.get('error')}"
        return result


def replay(executable, reference, root):
    upstream = root / "upstream"
    create(upstream)
    expected = json.loads((upstream / "expected.json").read_bytes())
    profile = root / "profile"
    profile.mkdir()
    (profile / "apps.json").write_text(json.dumps({"apps": [
        {"name": "Shared title", "uuid": GAME, "catalog-source-id": "workshop-shelf",
         "catalog-record-id": "fixture-record"},
        {"name": "Shared title", "uuid": CONTROL},
    ]}))
    shutil.copyfile(reference, profile / "apps.json.repository-v1.json")
    apps_hash = sha((profile / "apps.json").read_bytes())
    art = profile / "artwork" / "v1"
    count = lambda: json.loads((upstream / "counts.json").read_bytes())
    checks = []

    def passed(name):
        checks.append(name)
        print("PASS", name, flush=True)

    with ExitStack() as stack:
        host = Native(executable, profile, upstream, stack)

        def media(uuid=GAME):
            return host.ok("media", uuid=uuid)

        def scope(role="poster", uuid=GAME):
            frame = media(uuid)
            return {"role": role, "uuid": uuid, "revision": frame["revision"],
                    "media_revision": frame["media_revision"]}

        def online(role="poster", uuid=GAME):
            return {**scope(role, uuid), "provider": PROVIDER}

        def change(action, package=PROVIDER, **fields):
            return host.ok(action, id=package, revision=host.ok("list")["revision"], **fields)

        def install(package):
            offers = host.ok("browse")
            args = {"repository": package, "index_sha256": offers["index_sha256"]}
            inspected = host.ok("inspect", **args)["candidate"]
            expected_trust = "reviewed" if package == "launcher-icons" else "repository-pinned"
            assert inspected["compatible"] and inspected["trust"] == expected_trust
            return change("install", package, confirmed=inspected["digest"], **args)

        def local(uuid, role, raw):
            fields = {**scope(role, uuid), "choice": "local", "image": base64.b64encode(raw).decode()}
            host.ok("media-save", **fields)

        def denied(action, fields, message=None, *, no_calls=True):
            before, stored = count(), inventory(art)
            reply = host.call(action, **fields)
            assert not reply["status"], f"Unexpected success for {action}"
            if message:
                assert message.lower() in reply["error"].lower(), f"{action}: {reply['error']}"
            if no_calls:
                assert count() == before, f"{action} contacted transport without permission"
            assert inventory(art) == stored, f"{action} modified saved art on refusal"

        def selection(role):
            fields = online(role)
            matches = host.ok("media-search", **fields, query="Fixture edition")["matches"]
            assert len(matches) == 2 and len({m["token"] for m in matches}) == 2
            assert all(set(m) <= {"token", "title", "year"} for m in matches)
            match = matches[1]["token"]
            images = host.ok("media-choices", **fields, match=match)["choices"]
            assert len(images) == 2 and len({i["token"] for i in images}) == 2
            for index, image in enumerate(images, 1):
                assert set(image) == {"token", "credit", "image", "mime_type"}
                assert sha(base64.b64decode(image["image"])) == expected[f"702-{role}-{index}-preview"]
            pick = {**fields, "match": match, "selection": images[1]["token"], "choice": "online"}
            review = host.ok("media-preview", **pick)
            reviewed_bytes = base64.b64decode(review["image"])
            assert sha(reviewed_bytes) == expected[f"702-{role}-2-full"]
            assert struct.unpack(">II", reviewed_bytes[16:24]) == tuple(4 * v for v in DIMENSIONS[role])
            assert review["asset"]["credit"] == "Fixture artist two"
            assert review["asset"]["match"] == matches[1]["title"]
            assert review["asset"]["provider_asset_id"] == "7022"
            return {**pick, "review": review["review"]}, matches, images

        def saved(uuid, role):
            return host.ok("media-preview", **scope(role, uuid), choice="current")

        def still_saved():
            for role in ROLES:
                readback = saved(GAME, role)
                wanted = expected[f"702-{role}-2-full"]
                assert sha(base64.b64decode(readback["image"])) == wanted
                assert readback["asset"]["image_digest"] == wanted
                assert readback["asset"]["package_digest"] == package_digest
                assert readback["asset"]["credit"] == "Fixture artist two"
                assert readback["asset"]["source"] == "override"
            assert inventory(art / CONTROL) == control_snapshot
            assert sha((profile / "apps.json").read_bytes()) == apps_hash

        index = host.ok("browse")
        assert len(index["available"]) == 6 and index["index_sha256"] == json.loads(reference.read_bytes())["index_sha256"]
        for offer in index["available"]:
            assert host.ok("inspect", repository=offer["id"], index_sha256=index["index_sha256"])["candidate"]["compatible"]
        package_digest = next(x["digest"] for x in index["available"] if x["id"] == PROVIDER)
        mirror = Path(json.loads(reference.read_bytes())["mirror"])
        genuine = json.loads((mirror / "packages" / (package_digest + ".json")).read_bytes())
        for updates in ({"provider": "other"}, {"permissions": ["read-provider-artwork"]},
                        {"roles": list(reversed(ROLES))}, {"endpoint": "unsupported"},
                        {"api": 2}, {"kind": "source"}):
            modified = json.dumps({**genuine, **updates}).encode()
            refused = host.call("inspect", file=base64.b64encode(modified).decode(), pin=sha(modified))
            assert not refused["status"], "Unsupported package fields passed schema review"
        passed("six out-of-contract manifests refused despite matching file digests")
        assert not media()["online_providers"]
        denied("media-search", online(), "access")
        zero = count()
        assert all(zero[op] == 0 for op in ("search", "list", "preview", "full"))
        install(PROVIDER)
        assert not media()["online_providers"]
        denied("media-search", online(), "access")
        assert count() == zero
        change("grant")
        assert [p["id"] for p in media()["online_providers"]] == [PROVIDER] and count() == zero
        passed("pinned six-offer review, denied install, explicit grant and idle access")

        for role in ROLES:
            local(CONTROL, role, png("control-" + role, 5))
            local(GAME, role, png("original-" + role, 7))
        control_snapshot = inventory(art / CONTROL)
        before_lookup = inventory(art)
        assert len(control_snapshot) == 8 and len(before_lookup) == 16
        assert count() == zero
        passed("local choices for two namesakes and four independent slots")

        selected, matches, images = selection("poster")
        first_counts = count()
        assert [first_counts[k] for k in ("search", "list", "preview", "full")] == [1, 1, 2, 1]
        assert inventory(art) == before_lookup
        assert not any("https://" in token for token in (selected["match"], selected["selection"], selected["review"]))
        passed("explicit corrected match and alternatives, full preview, cancel leaves all bytes and credit intact")

        denied("media-save", {**selected, **scope("poster", CONTROL)}, "another selection")
        denied("media-save", {**selected, **scope("logo")}, "another selection")
        denied("media-save", {**selected, "match": matches[0]["token"]}, "match")
        denied("media-save", {**selected, "selection": images[0]["token"]}, "match")
        denied("media-save", {**selected, "review": "0" * 48}, "another selection")
        denied("media-save", {**selected, "revision": selected["revision"] - 1}, "changed")
        denied("media-save", {**selected, "media_revision": "old"}, "changed")
        denied("media-search", {**online(), "extra": "unexpected"})
        passed("opaque choices bind game, role, both revisions, match and chosen image")

        # A second rendering at the same address must be explicitly reviewed again.
        image_file = upstream / "images/702-poster-2-full.png"
        original = image_file.read_bytes()
        image_file.write_bytes(png("replacement", 13))
        denied("media-save", selected, "image changed", no_calls=False)
        image_file.write_bytes(original)
        passed("changed full bytes rejected without losing the current role or namesake")

        for mode, message in (("missing-key", "not configured"), ("offline", "could not reach"), ("rate-limit", "rate limiting")):
            (upstream / "mode").write_text(mode)
            assert media()["online_providers"][0]["configured"] == (mode != "missing-key")
            denied("media-search", online(), message, no_calls=mode == "missing-key")
            denied("media-save", selected, message, no_calls=mode == "missing-key")
            assert saved(CONTROL, "poster")["asset"]["selection"] == "local"
        before_local = count()
        new_local = png("local fallback without a service", 6)
        local(GAME, "logo", new_local)
        assert base64.b64decode(saved(GAME, "logo")["image"]) == new_local and count() == before_local
        (upstream / "mode").write_text("ready")
        passed("missing key, offline and rate limit with local readback and zero writes")

        for role in ROLES:
            previous = inventory(art)
            fields, _, _ = selection(role)
            new_revision = host.ok("media-save", **fields)["media_revision"]
            assert new_revision != fields["media_revision"]
            delta = {k for k,v in inventory(art).items() if v != previous.get(k)}
            assert delta == {f"{GAME}/{role}.override.png", f"{GAME}/media-{role}.json"}
            readback = saved(GAME, role)
            assert sha(base64.b64decode(readback["image"])) == expected[f"702-{role}-2-full"]
            assert readback["asset"]["selection"] == "provider" and readback["asset"]["credit"] == "Fixture artist two"
        still_saved()
        passed("four full-byte saves, precise per-role attribution and unchanged unrelated files")

        fields, _, _ = selection("icon")
        for off, on in (("disable", "enable"), ("revoke", "grant")):
            change(off)
            assert not media()["online_providers"]
            denied("media-search", online(), "access")
            denied("media-save", fields, "access")
            still_saved()
            change(on)
            denied("media-save", fields, "changed")
        marker = art / GAME / "automatic-lookup.off"
        marker.write_text("off")
        assert not media()["online_providers"]
        denied("media-search", online(), "lookup is off")
        marker.unlink()
        fields, _, _ = selection("hero")
        preview = host.ok("preview-hide", id="workshop-shelf")
        change("hide", "workshop-shelf", review=preview["review"])
        denied("media-save", fields, "hidden")
        denied("media-search", {k: fields[k] for k in ("uuid", "role", "provider", "revision", "media_revision")}, "hidden")
        assert saved(CONTROL, "hero")["asset"]["selection"] == "local"
        change("undo-hide", "workshop-shelf")
        passed("disconnect, revoke, per-game lookup off and deliberate hide gate transport and preserve saved art")

        fields, _, _ = selection("logo")
        retained = inventory(art)
        # Another native process updates the real catalog while the full image is pending.
        other = Native(executable, profile, upstream, stack)
        hold = upstream / "hold-full"
        hold.touch()
        before = count()["full"]
        host.send({"action": "media-save", **fields})
        try:
            deadline = time.monotonic() + 3
            while count()["full"] == before:
                assert time.monotonic() < deadline, "Full-image transfer did not reach its observation point"
                time.sleep(0.015)
            other.ok("revoke", id=PROVIDER, revision=other.ok("list")["revision"])
        finally:
            hold.unlink()
        assert not host.receive()["status"] and inventory(art) == retained
        assert not media()["online_providers"]
        passed("in-flight revoke refuses commit without changing saved bytes or credit")

        # Install an independent, offline artwork package and read one embedded option with upstream offline.
        install("launcher-icons")
        change("grant", "launcher-icons")
        (upstream / "mode").write_text("offline")
        counters = count()
        candidate = media(CONTROL)["candidates"]["icon"][0]
        preview = host.ok("media-preview", **scope("icon", CONTROL), choice="provider",
                          provider=candidate["provider_id"], record=candidate["record"],
                          package_digest=candidate["package_digest"], image_digest=candidate["image_digest"])
        assert sha(base64.b64decode(preview["image"])) == candidate["image_digest"]
        assert count() == counters and inventory(art / CONTROL) == control_snapshot
        change("remove")
        denied("media-search", online(), "access")
        still_saved()
        old = host
        old.close()
        host = Native(executable, profile, upstream, stack)
        assert not media()["online_providers"]
        still_saved()
        assert count() == counters
        passed("offline pack, removal, fresh process, durable original full bytes and credit")
        counters = count()
        print(json.dumps({"passed_groups": len(checks), "namesakes": 2, "saved_roles": len(ROLES),
                          "saved_library_unchanged": True, "transport": counters}, sort_keys=True))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="catalog-online-") as directory:
        replay(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(directory))
