"""Exercise real catalog artwork choices and disk reads with the offline transport."""
import argparse
import base64
import concurrent.futures
import json
import os
import shutil
import struct
import sys
import tempfile
import zlib
from contextlib import ExitStack
from pathlib import Path

from steamgriddb_sample import chunk, create
from test_online_artwork import CONTROL, GAME, PROVIDER, Native, inventory, sha

# Three real 16x16 synthetic icons. The previews are separate generated PNGs.
ORIGINALS = {k: base64.b64decode(v) for k, v in {"jpg":"/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAAQABADASIAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPExcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/9oADAMBAAIRAxEAPwDkaKKK+jPHP//Z","webp":"UklGRjoAAABXRUJQVlA4IC4AAADQAQCdASoQABAAAUAmJaACdLoB+AADsAD+9bh//hV8bkLW//tof1of1of9kAAA","ico":"AAABAAEAEBAAAAAAIABSAAAAFgAAAIlQTkcNChoKAAAADUlIRFIAAAAQAAAAEAgCAAAAkJFoNgAAABlJREFUeJxjtDmRwkAKYCJJ9aiGUQ1DSgMAf9QBiHDnjGMAAAAASUVORK5CYII="}.items()}


class Case:
    def __init__(self, root, exe, reference, stack):
        self.profile = root / "profile"
        self.profile.mkdir()
        self.upstream = root / "upstream"
        create(self.upstream)
        self.images = self.upstream / "images"
        self.art = self.profile / "artwork/v1"
        (self.profile / "apps.json").write_text(json.dumps({"apps": [
            {"uuid": GAME, "name": "Namesake"}, {"uuid": CONTROL, "name": "Namesake"}]}))
        shutil.copyfile(reference, self.profile / "apps.json.repository-v1.json")
        self.host = Native(exe, self.profile, self.upstream, stack)
        index = self.host.ok("browse")
        entry = next(p for p in index["available"] if p["id"] == PROVIDER)
        installed = self.host.ok("install", id=PROVIDER, repository=PROVIDER, index_sha256=index["index_sha256"],
                                 revision=index["revision"], confirmed=entry["sha256"])
        self.host.ok("grant", id=PROVIDER, revision=installed["revision"])

    def context(self, role):
        frame = self.host.ok("media", uuid=GAME)
        matches = self.host.ok("media-search", uuid=GAME, role=role, provider=PROVIDER,
                               revision=frame["revision"], media_revision=frame["media_revision"])["matches"]
        return dict(uuid=GAME, role=role, provider=PROVIDER, match=matches[1]["token"],
                    revision=frame["revision"], media_revision=frame["media_revision"])

    def save(self, ctx, option, raw):
        pick = dict(**ctx, selection=option["token"], choice="online")
        review = self.host.ok("media-preview", **pick)
        assert base64.b64decode(review["image"]) == raw != base64.b64decode(option["image"])
        assert review["asset"]["image_digest"] == sha(raw) and review["asset"]["credit"] == option["credit"]
        self.host.ok("media-save", **pick, review=review["review"])
        slot = self.host.ok("media", uuid=GAME)["assets"][ctx["role"]]
        assert slot["image_digest"] == sha(raw) and slot["credit"] == option["credit"]

    def counts(self):
        return json.loads((self.upstream / "counts.json").read_bytes())


def alternatives(c):
    ctx = c.context("poster")
    first = c.images / "702-poster-1-preview.png"
    first.write_bytes(b"\x89PNG\r\n\x1a\ncorrupt")
    kept = c.host.ok("media-choices", **ctx)["choices"]
    assert len(kept) == 1 and kept[0]["credit"] == "Fixture artist two", "A corrupt PNG must drop only its own alternative"
    first.unlink()
    prev = c.counts()["preview"]
    kept = c.host.ok("media-choices", **ctx)["choices"]
    assert len(kept) == 1 and c.counts()["preview"] - prev == 2, "A missing thumbnail hid the other choice"
    c.save(ctx, kept[0], (c.images/"702-poster-2-full.png").read_bytes())
    stored = inventory(c.art)
    ctx = c.context("poster")
    (c.images/"702-poster-2-preview.png").write_bytes(b"not image data")
    reply = c.host.call("media-choices", **ctx)
    assert not reply["status"] and "preview" in reply["error"].lower(), "All failed previews need an accurate reason"
    (c.upstream/"mode").write_text("rate-limit")
    reply = c.host.call("media-choices", **ctx)
    assert not reply["status"] and "rate limiting" in reply["error"]
    (c.upstream/"mode").write_text("offline")
    reply = c.host.call("media-choices", **ctx)
    assert not reply["status"] and "reach" in reply["error"]
    assert stored == inventory(c.art)


def originals(c):
    (c.images/"702-icon-1-format").write_text("ico\n")
    (c.images/"702-icon-1-full.ico").write_bytes(ORIGINALS["ico"])
    for fmt in ("png", "jpg", "webp"):
        (c.images/"702-icon-2-format").write_text(fmt)
        full = c.images / f"702-icon-2-full.{fmt}"
        if fmt in ORIGINALS:
            full.write_bytes(ORIGINALS[fmt])
        ctx = c.context("icon")
        before = c.counts()
        listed = c.host.ok("media-choices", **ctx)["choices"]
        assert len(listed) == 1 and c.counts()["preview"] - before["preview"] == 1, "Known ICO was offered"
        c.save(ctx, listed[0], full.read_bytes())
        assert (c.art/GAME/f"icon.override.{fmt}").read_bytes() == full.read_bytes()
    stored = inventory(c.art)
    (c.images/"702-icon-2-format").write_text("png")
    (c.images/"702-icon-2-full.png").write_bytes(ORIGINALS["ico"])
    ctx = c.context("icon")
    choices = c.host.ok("media-choices", **ctx)["choices"]
    reply = c.host.call("media-preview", **ctx, choice="online", selection=choices[0]["token"])
    assert not reply["status"] and "format" in reply["error"].lower() and "review" not in reply
    assert stored == inventory(c.art)


def read_counter(pid):
    lines = Path(f"/proc/{pid}/io").read_text().splitlines()
    return int(next(line.split()[1] for line in lines if line.startswith("rchar:")))


def large_png(channel):
    width, height = 1600, 900
    row = b"\0" + bytes([channel, 90, 170]) * width
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(row * height, 0)) + chunk(b"IEND", b"")


def credit(c):
    original = large_png(16)
    changed = large_png(32)
    assert len(original) == len(changed) > 4 * 1024 * 1024
    ctx = c.context("hero")
    (c.images/"702-hero-2-full.png").write_bytes(original)
    choice = c.host.ok("media-choices", **ctx)["choices"][1]
    c.save(ctx, choice, original)
    file = c.art/GAME/"hero.override.png"
    stamp = file.stat().st_mtime_ns
    def role():
        return c.host.ok("media", uuid=GAME)["assets"]["hero"]
    def replace(raw, atomic):
        target = file.with_suffix(".stage") if atomic else file
        target.write_bytes(raw)
        os.utime(target, ns=(stamp, stamp))
        if atomic:
            os.replace(target,file)
    assert role()["image_digest"] == sha(original)
    if sys.platform.startswith("linux"):
        start = read_counter(c.host.process.pid)
        for _ in range(5):
            assert role()["credit"] == choice["credit"]
        delta = read_counter(c.host.process.pid) - start
        print(json.dumps({"large_asset_bytes":len(original),"warm_manifest_reads":5,"process_read_bytes":delta}), flush=True)
        assert delta < len(original), "Repeated metadata reads reread the full asset"
    for atomic in (False, True):
        replace(changed,atomic)
        assert "credit" not in role() and "image_digest" not in role(), "Restoring the mtime copied credit to different bytes"
        replace(original,atomic)
        assert role()["image_digest"] == sha(original)
    receipt = c.art/GAME/"media-hero.json"
    saved_receipt = receipt.read_bytes()
    damaged = json.loads(saved_receipt)
    damaged[-1]["credit"]["image_digest"] = sha(changed)
    receipt.write_text(json.dumps(damaged))
    assert "credit" not in role(), "Receipt content disagreed with the verified file"
    receipt.write_bytes(saved_receipt)
    # A profile can be edited outside Polaris. The bytes and credit in a successful
    # preview must describe the same file even during repeated atomic replacements.
    def alternate():
        for _ in range(34):
            replace(changed, True)
            replace(original, True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
        editing = pool.submit(alternate)
        for _ in range(10):
            frame = c.host.call("media",uuid=GAME)
            if not frame["status"]:
                continue
            reply = c.host.call("media-preview",uuid=GAME,role="hero",choice="current",
                                revision=frame["revision"],media_revision=frame["media_revision"])
            if reply["status"] and reply["asset"].get("credit"):
                assert sha(base64.b64decode(reply["image"])) == reply["asset"]["image_digest"]
        editing.result()
    assert role()["image_digest"] == sha(original)
    assert not c.host.ok("media", uuid=CONTROL)["assets"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("executable", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("cases", nargs="*", default=["alternatives","originals","credit"])
    args = parser.parse_args()
    for name in args.cases:
        with tempfile.TemporaryDirectory(prefix="catalog-review-") as directory, ExitStack() as stack:
            case = Case(Path(directory), args.executable, args.reference, stack)
            {"alternatives": alternatives, "originals": originals, "credit": credit}[name](case)
            print("PASS",name,flush=True)
