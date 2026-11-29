"""One real catalog search, one selected edition and one saved UUID in an offline profile."""
import argparse
import base64
import json
import tempfile
from contextlib import ExitStack
from pathlib import Path

from test_online_artwork import CONTROL, GAME, PROVIDER, inventory, sha
from test_online_artwork_review import Case

def run(executable, reference):
    with tempfile.TemporaryDirectory(prefix="artwork-set-") as folder, ExitStack() as stack:
        case = Case(Path(folder), executable, reference, stack)
        host = case.host
        def frame():
            media = host.ok("media", uuid=GAME)
            return dict(uuid=GAME, provider=PROVIDER, revision=media["revision"], media_revision=media["media_revision"])
        scope = frame()
        before = inventory(case.art)
        apps = (case.profile/"apps.json").read_bytes()
        counts = case.counts()
        matches = host.ok("media-set-search", query="Namesake", **scope)["matches"]
        assert len(matches)==2 and case.counts()["search"]==counts["search"]+1
        assert inventory(case.art)==before
        print("PASS one search and no writes before choosing an edition", flush=True)
        # Each existing single-role preview is bound to the same chosen edition.
        edition = matches[1]
        assert edition["title"]=="Fixture edition two" and set(edition["roles"])=={"poster","hero","logo","icon"}
        def preview(role, index=0):
            match = edition["roles"][role]
            options = host.ok("media-choices",role=role,match=match,**scope)["choices"]
            picked = options[index]
            image = host.ok("media-preview",role=role,match=match,selection=picked["token"],choice="online",**scope)
            assert sha(base64.b64decode(image["image"]))==image["asset"]["image_digest"]
            return dict(role=role,selection=picked["token"],review=image["review"])
        poster, hero, logo, icon = (preview("poster",1), preview("hero"), preview("logo"), preview("icon"))
        assert inventory(case.art)==before and case.counts()["search"]==counts["search"]+1
        print("PASS four exact original previews and a swapped poster", flush=True)
        result=host.ok("media-set-apply",match=edition["token"],items=[poster,hero,logo,icon],**scope)
        assert result["saved"]==["poster","hero","logo","icon"] and result["errors"]==[]
        saved=host.ok("media", uuid=GAME)["assets"]
        for role in ["poster","hero","logo","icon"]:
            image=case.images / ("702-"+role+"-"+("2" if role=="poster" else "1")+"-full.png")
            assert saved[role]["image_digest"]==sha(image.read_bytes()) and saved[role]["match"]==edition["title"]
        assert host.ok("media", uuid=CONTROL)["assets"]=={} and (case.profile/"apps.json").read_bytes()==apps
        print("PASS one apply writes four credited originals for exactly one UUID", flush=True)
        # Reset only the poster through the same existing per-role UI contract.
        now=frame()
        reset=dict(uuid=GAME,role="poster",choice="automatic",revision=now["revision"],media_revision=now["media_revision"])
        auto=host.ok("media-preview",**reset)
        host.ok("media-save",automatic_review=auto["automatic_review"],**reset)
        kept=host.ok("media",uuid=GAME)["assets"]
        assert set(kept)=={"hero","logo","icon"} and all(kept[r]==saved[r] for r in kept)
        print("PASS resetting one role leaves every other saved image and its credit intact", flush=True)

def boundaries(executable, reference):
    with tempfile.TemporaryDirectory(prefix="artwork-set-limits-") as folder, ExitStack() as stack:
        c=Case(Path(folder),executable,reference,stack)
        host=c.host
        def scope():
            frame=host.ok("media",uuid=GAME)
            return dict(uuid=GAME,provider=PROVIDER,revision=frame["revision"],media_revision=frame["media_revision"])
        def prepare():
            ctx=scope()
            return ctx,host.ok("media-set-search",query="Manual Title",**ctx)["matches"][0]
        def pick(ctx,edition,role):
            match=edition["roles"][role]
            choices=host.ok("media-choices",match=match,role=role,**ctx)["choices"]
            item=choices[0]["token"]
            image=host.ok("media-preview",match=match,role=role,selection=item,choice="online",**ctx)
            return {"role":role,"selection":item,"review":image["review"]}
        def apply(ctx,edition,items):
            return host.call("media-set-apply",match=edition["token"],items=items,**ctx)
        path=c.profile/"apps.json"
        rows=json.loads(path.read_bytes()); rows["apps"][0]["image-path"]="/synthetic/keeper-offline.png"
        path.write_text(json.dumps(rows))
        library=path.read_bytes()
        ctx,edition=prepare()
        assert host.ok("media",uuid=GAME)["configured_poster"]
        hero,logo=pick(ctx,edition,"hero"),pick(ctx,edition,"logo")
        art=inventory(c.art)
        # A saved per-role choice and a deliberately removed game use the real host checks.
        local=dict(uuid=GAME,role="icon",choice="local",revision=ctx["revision"],media_revision=ctx["media_revision"])
        host.ok("media-save",image=base64.b64encode((c.images/"701-icon-2-full.png").read_bytes()).decode(),**local)
        manual=inventory(c.art)
        assert not apply(ctx,edition,[hero,logo])["status"] and inventory(c.art)==manual
        ctx,edition=prepare()
        hero,logo=pick(ctx,edition,"hero"),pick(ctx,edition,"logo")
        protected=pick(ctx,edition,"icon"); no_file=pick(ctx,edition,"poster")
        for item in [protected,no_file]:
            before=c.counts(); refusal=apply(ctx,edition,[hero,item])
            assert not refusal["status"] and "already" in refusal["error"] and before==c.counts() and inventory(c.art)==manual
        print("PASS manual image, unavailable custom poster and concurrent edit survive",flush=True)
        original=c.images/"701-logo-1-full.png"
        raw=original.read_bytes()
        original.write_bytes((c.images/"701-logo-2-full.png").read_bytes())
        refusal=apply(ctx,edition,[hero,logo])
        assert not refusal["status"] and "image changed" in refusal["error"] and inventory(c.art)==manual
        original.write_bytes(raw)
        print("PASS changed second original refuses every write",flush=True)
        marker=c.art/GAME/"automatic-lookup.off";marker.write_text("off")
        before=c.counts()
        assert not apply(ctx,edition,[hero])["status"]
        assert not host.ok("media",uuid=GAME)["online_providers"] and c.counts()==before
        assert marker.is_file() and not (c.art/GAME/"hero.override.png").exists()
        marker.unlink()
        host.ok("revoke",id=PROVIDER,revision=host.ok("list")["revision"])
        assert not apply(ctx,edition,[hero])["status"] and c.counts()==before and inventory(c.art)==manual
        assert host.ok("media",uuid=CONTROL)["assets"]=={} and path.read_bytes()==library
        print("PASS removed and revoked art stay untouched with zero provider requests",flush=True)
        host.ok("grant",id=PROVIDER,revision=host.ok("list")["revision"])
        ctx,edition=prepare()
        # A legitimate provider response can have no images for one role.
        (c.upstream/"empty-logo").touch()
        assert not host.ok("media-choices",role="logo",match=edition["roles"]["logo"],**ctx)["choices"]
        hero=pick(ctx,edition,"hero")
        result=apply(ctx,edition,[hero])
        assert result["status"] and result["saved"]==["hero"] and not result["errors"]
        current=host.ok("media",uuid=GAME)["assets"]
        assert set(current)=={"hero","icon"} and (c.art/GAME/"icon.override.png").read_bytes()==(c.images/"701-icon-2-full.png").read_bytes()
        assert path.read_bytes()==library
        print("PASS partial edition saves exactly one selected missing role",flush=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("executable",type=Path)
    parser.add_argument("reference",type=Path)
    args=parser.parse_args()
    run(args.executable,args.reference)
    boundaries(args.executable,args.reference)
