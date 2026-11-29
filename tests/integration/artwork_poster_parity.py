"""Read the same published UUID from an already isolated console and paired client.

Call check_poster directly after each ordinary fixture setup/save/reset and before
listing games. The two GET callbacks use the operator's existing verified TLS
clients and return (status, headers, decoded HTTP body bytes). Neither lists games.
"""
from hashlib import sha256
from io import BytesIO
from uuid import UUID

from PIL import Image


def image_facts(body):
    with Image.open(BytesIO(body)) as picture:
        pixels = picture.convert("RGBA")
        return {"size": list(pixels.size), "rgba_sha256": sha256(pixels.tobytes()).hexdigest()}


def check_poster(uuid, console_get, paired_get, expected, mime, observe):
    """Expected is the original fixture file's bytes, or None for a missing role."""
    assert str(UUID(uuid)) == uuid.lower()
    routes = {"console": (console_get, f"/api/apps/{uuid}/artwork/poster?media=current"),
              "paired": (paired_get, f"/polaris/v1/games/{uuid}/artwork/poster")}
    expected_hash = sha256(expected).hexdigest() if expected is not None else None
    expected_pixels = image_facts(expected) if expected is not None else None
    first = {}
    for side, (get, path) in routes.items():
        status, raw, body = get(path, {})
        headers = {k.lower(): v for k, v in raw.items()}
        first[side] = (status, headers, body)
        log = {"side": side, "status": status, "mime": headers.get("content-type"),
               "cache": headers.get("cache-control"), "bytes": len(body)}
        if status == 200:
            log["sha256"] = sha256(body).hexdigest()
            log.update(image_facts(body))
        observe(log)

    if expected is None:
        assert first["console"][0] == first["paired"][0] == 404, "Missing poster differs"
        return
    for side, (status, headers, body) in first.items():
        assert status == 200, f"{side} poster returned HTTP {status}"
        assert body == expected and image_facts(body) == expected_pixels, f"{side} poster bytes changed"
        assert headers["content-type"] == mime, f"{side} poster MIME changed"
        assert headers["x-content-type-options"] == "nosniff"
        assert headers["cache-control"] == "private, no-cache"
        assert headers["etag"] == f'"{expected_hash}"'
        get, path = routes[side]
        status, raw, body = get(path, {"If-None-Match": headers["etag"]})
        revalidated = {k.lower(): v for k, v in raw.items()}
        observe({"side": side, "conditional": True, "status": status, "bytes": len(body)})
        assert (status, body, revalidated.get("etag")) == (304, b"", headers["etag"])
