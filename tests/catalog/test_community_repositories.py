"""Exercise actual HTTPS indexes and packages with disposable host catalog state."""
import base64
import hashlib
import http.server
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest

FIXTURE = Path(sys.argv.pop(1)).resolve()
ASSETS = Path(sys.argv.pop(1)).resolve()
def encode(value):
    return (json.dumps(value, separators=(",", ":"), ensure_ascii=False) + "\n").encode()

def sha(data):
    return hashlib.sha256(data).hexdigest()

def package(name="Player's MiXeD Shelf", version="1.0.0", id="local-shelf"):
    return {"api":1,"id":id,"kind":"tool","name":name,"version":version,"publisher":"Community Studio","group_by":"source"}

def build_index(packages, version="1.0.0"):
    entries, files = [], {}
    for spec in packages:
        raw = encode(spec)
        row = {key:spec[key] for key in ("id","name","api","kind","version")}
        path = "packages/" + sha(raw) + ".json"
        row.update(path=path, sha256=sha(raw), bytes=len(raw))
        entries.append(row)
        files[path] = raw
    files["index.json"] = encode({"schema":1, "version":version, "packages":entries})
    return files

class RepositoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.root = Path(cls.tmp.name)
        cls.ca = cls.root / "fixture.pem"
        key = cls.root / "fixture.key"
        subprocess.run(["openssl","req","-x509","-newkey","rsa:2048","-nodes","-days","1",
                        "-subj","/CN=localhost","-addext","subjectAltName=DNS:localhost,IP:127.0.0.1",
                        "-keyout",str(key),"-out",str(cls.ca)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        cls.resources, cls.reads = {}, []
        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                cls.reads.append((self.path, bool(self.headers.get("Cookie")), bool(self.headers.get("Authorization"))))
                code, headers, raw = cls.resources.get(self.path,(404,{},b""))
                self.send_response(code)
                for k,v in headers.items():
                    self.send_header(k,v)
                self.send_header("Content-Length",str(len(raw)))
                self.end_headers()
                try: self.wfile.write(raw)
                except (BrokenPipeError, ssl.SSLError, ConnectionResetError): pass
            def log_message(self, *args): pass
        cls.http = http.server.ThreadingHTTPServer(("127.0.0.1",0),Handler)
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cls.ca,key)
        cls.http.socket=ctx.wrap_socket(cls.http.socket,server_side=True)
        cls.origin="https://localhost:"+str(cls.http.server_port)
        cls.thread=threading.Thread(target=cls.http.serve_forever,daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.http.shutdown()
        cls.thread.join()
        cls.http.server_close()
        cls.tmp.cleanup()

    def setUp(self):
        self.profile=Path(tempfile.mkdtemp(dir=self.root))
        self.apps=self.profile/"apps.json"
        self.original=encode({"apps":[{"uuid":"aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa","name":"My MiXeD Game","source":"manual"}]})
        self.apps.write_bytes(self.original)
        self.state=self.profile/"apps.json.catalog-v1.json"
        self.resources.clear()
        self.reads.clear()

    def serve(self, folder, packages, version="1.0.0"):
        for path, raw in build_index(packages,version).items():
            self.resources["/"+folder+"/"+path]=(200,{},raw)
        return self.origin+"/"+folder+"/index.json"

    def call(self, action, ok=True, trust=True, **body):
        env={**os.environ,"POLARIS_TEST_INCLUDED_ASSETS":str(ASSETS)}
        if trust: env["POLARIS_TEST_REPOSITORY_CA"]=str(self.ca)
        else: env.pop("POLARIS_TEST_REPOSITORY_CA",None)
        proc=subprocess.run([str(FIXTURE),str(self.profile)],input=encode({"action":action,**body}),env=env,capture_output=True,check=True,timeout=20)
        reply=json.loads(proc.stdout)
        self.assertIs(reply["status"],ok, (action,reply.get("error")))
        return reply

    def change(self, action, ok=True, **body):
        return self.call(action,ok,revision=self.call("list")["revision"],**body)

    def add(self,url):
        data=self.call("repository-preview",url=url)
        preview=data["repository"]
        self.call("repository-add",url=url,index_sha256=preview["index_sha256"],revision=data["revision"])
        return preview

    def select(self,source,id):
        row=next(r for r in self.call("browse")["available"] if r.get("source_id")==source["source_id"] and r["id"]==id)
        return dict(source_id=row["source_id"],repository=id,index_sha256=row["index_sha256"],package_sha256=row["digest"])

    def test_explicit_preview_add_install_update_and_remove(self):
        first=package()
        url=self.serve("one",[first])
        p=self.call("repository-preview",url=url)
        self.assertEqual(p["repository"]["offers"][0]["name"],first["name"])
        self.assertFalse(self.state.exists())
        self.assertEqual(p["repository"]["source_id"], sha(url.encode()))
        self.assertEqual([r[0] for r in self.reads],["/one/index.json"])
        a=self.add(url)
        b=self.add(self.serve("two",[package(name=first["name"]),package(id="other-shelf")]))
        before=len(self.reads)
        browse=self.call("browse")
        self.assertEqual(len(self.reads),before)
        self.assertEqual(len(browse["repositories"]),2)
        duplicates=[r for r in browse["available"] if r["id"]==first["id"]]
        self.assertEqual({r["source_id"] for r in duplicates},{a["source_id"],b["source_id"]})
        self.assertTrue(all(r["trust"]=="community-pinned" and not r["included"] for r in duplicates))
        self.assertFalse(browse["packages"])
        s=self.select(a,first["id"])
        checked=self.call("inspect",**s)["candidate"]
        self.assertIn("access",checked)
        self.assertEqual((checked["publisher"],checked["repository_url"],checked["repository_origin"]),(first["publisher"],url,self.origin))
        self.change("install",id=first["id"],confirmed=checked["digest"],**s)
        installed=self.call("list")["packages"][0]
        self.assertFalse(installed["granted"])
        self.assertEqual(installed["source_id"],a["source_id"])
        self.change("grant",id=first["id"])
        self.assertEqual(self.call("run",id=first["id"])["result"]["total"],1)
        self.serve("two",[package(version="2.0.0")],"2.0.0")
        self.change("repository-refresh",source_id=b["source_id"])
        other=self.select(b,first["id"])
        saved=self.state.read_bytes()
        self.change("update",False,id=first["id"],confirmed=other["package_sha256"],**other)
        self.assertEqual(self.state.read_bytes(),saved)
        self.serve("one",[package(version="1.1.0")],"1.1.0")
        self.call("inspect",False,**s)
        self.change("repository-refresh",source_id=a["source_id"])
        self.call("inspect",False,**s)
        new=self.select(a,first["id"])
        upgraded=self.change("update",id=first["id"],confirmed=new["package_sha256"],**new)["packages"][0]
        self.assertEqual(upgraded["version"],"1.1.0")
        self.assertFalse(upgraded["granted"])
        self.change("grant",id=first["id"])
        self.change("repository-remove",source_id=a["source_id"])
        persisted=self.call("list")
        self.assertEqual([r["source_id"] for r in persisted["repositories"]],[b["source_id"]])
        self.assertEqual((persisted["packages"][0]["source_id"],persisted["packages"][0]["repository_url"]),(a["source_id"],url))
        reads=len(self.reads)
        detached=self.call("inspect",installed=first["id"])["candidate"]
        self.assertEqual((detached["source_id"],detached["repository_url"],detached["repository_origin"],detached["index_sha256"]),
                         (a["source_id"],url,self.origin,new["index_sha256"]))
        self.assertEqual(len(self.reads),reads)
        self.assertEqual(self.call("run",id=first["id"])["result"]["groups"],{"manual":1})
        self.call("inspect",False,**new)
        self.assertEqual(self.add(url)["source_id"],a["source_id"])
        self.assertEqual(self.apps.read_bytes(),self.original)
        self.assertTrue(all(not cookie and not auth for _,cookie,auth in self.reads))

    def test_rejections_keep_confirmed_state(self):
        url=self.serve("repo",[package()])
        self.call("repository-preview",False,trust=False,url=url)
        for invalid in ("http://localhost/repo/index.json",url+"?key=value",url+"#here",
                        url.replace("localhost","user@localhost"),url.replace("index.json","other.json"),
                        url.replace("/repo/","/../doc/"),url.replace("/repo/","/a%2fb/")):
            self.call("repository-preview",False,url=invalid)
        a=self.add(url)
        self.change("repository-add",False,url=url,index_sha256=a["index_sha256"])
        s=self.select(a,"local-shelf");raw=self.state.read_bytes()
        self.call("repository-refresh",False,source_id=a["source_id"],revision=0)
        invalid=s.copy();invalid["package_sha256"]="0"*64
        self.call("inspect",False,**invalid)
        path="/repo/packages/"+s["package_sha256"]+".json"
        original=self.resources[path]
        self.resources[path]=(200,{},b"x"*len(original[2]))
        self.change("install",False,id="local-shelf",confirmed=s["package_sha256"],**s)
        self.resources[path]=(200,{},b"x"*(len(original[2])+1))
        self.call("inspect",False,**s)
        self.resources[path]=original
        target="/unrelated/secret"
        self.resources["/repo/index.json"]=(302,{"Location":self.origin+target},b"")
        self.change("repository-refresh",False,source_id=a["source_id"])
        self.assertNotIn(target,[r[0] for r in self.reads])
        self.resources["/repo/index.json"]=(200,{},b" "*65537)
        self.change("repository-refresh",False,source_id=a["source_id"])
        self.resources["/repo/index.json"]=(404,{},b"unrelated upstream text")
        error=self.change("repository-refresh",False,source_id=a["source_id"])
        self.assertNotIn("unrelated upstream",error["error"])
        self.assertEqual(self.state.read_bytes(),raw)
        self.assertEqual(self.call("browse")["repositories"][0]["index_sha256"],a["index_sha256"])
        self.assertEqual(self.apps.read_bytes(),self.original)

    def test_only_static_validated_index_and_package_fields_are_accepted(self):
        spec = package()
        url = self.serve("static", [spec])
        canonical = self.call("repository-preview", url=url)["repository"]
        alias = url.replace("localhost", "LOCALHOST").replace("/static/", "/%73tatic/")
        self.assertEqual(self.call("repository-preview", url=alias)["repository"], canonical)
        good = build_index([spec])
        index = json.loads(good["index.json"])
        item = index["packages"][0]
        for invalid in (
            {**index, "schema": 2},
            {**index, "packages": [item, item]},
            {**index, "packages": [{**item, "path": self.origin + "/different/file.json"}]},
            {**index, "packages": [{**item, "bytes": 768 * 1024 + 1}]},
        ):
            self.resources["/static/index.json"] = (200, {}, encode(invalid))
            self.call("repository-preview", False, url=url)
            self.assertFalse(self.state.exists())

        self.serve("static", [spec], "1.0.1")
        self.change("repository-add", False, url=url, index_sha256=canonical["index_sha256"])
        self.assertFalse(self.state.exists())
        self.resources["/static/index.json"] = (200, {}, encode({**index, "packages": [{**item, "name": "Different Index Title"}]}))
        source = self.add(url)
        selection = self.select(source, spec["id"])
        self.call("inspect", False, **selection)
        self.assertFalse(self.call("list")["packages"])

        self.serve("static", [{**spec, "command": "not a declarative field"}])
        self.change("repository-refresh", source_id=source["source_id"])
        selection = self.select(source, spec["id"])
        self.call("inspect", False, **selection)
        self.change("install", False, id=spec["id"], confirmed=selection["package_sha256"], **selection)
        self.assertFalse(self.call("list")["packages"])
        self.assertEqual(self.apps.read_bytes(), self.original)

    def test_official_bytes_served_by_a_community_keep_community_provenance(self):
        original = (ASSETS / "catalog-library-summary.json").read_bytes()
        spec = json.loads(original)
        files = build_index([spec])
        index = json.loads(files["index.json"])
        record = index["packages"][0]
        digest = sha(original)
        record.update(bytes=len(original), sha256=digest, path=f"packages/{digest}.json")
        self.resources["/local/index.json"] = (200, {}, encode(index))
        self.resources["/local/" + record["path"]] = (200, {}, original)
        source = self.add(self.origin + "/local/index.json")
        selected = self.select(source, spec["id"])
        candidate = self.call("inspect", **selected)["candidate"]
        self.assertEqual((candidate["trust"], candidate["origin"], candidate["included"]), ("community-pinned", "community", False))
        self.change("install", id=spec["id"], confirmed=digest, **selected)
        self.change("repository-remove", source_id=source["source_id"])
        reloaded = self.call("inspect", installed=spec["id"])["candidate"]
        self.assertEqual(reloaded, candidate)
        bundled = self.call("inspect", bundled=spec["id"])["candidate"]
        self.assertEqual((bundled["digest"], bundled["trust"], bundled["included"]), (digest, "reviewed", True))

    def test_existing_distribution_and_source_identity(self):
        included=(ASSETS/"catalog-library-summary.json").read_bytes()
        spec=json.loads(included)
        mirror=self.profile/"mirror";(mirror/"packages").mkdir(parents=True)
        historical=build_index([package(id="mirror-shelf")])
        for name,data in historical.items():(mirror/name).write_bytes(data)
        (self.profile/"apps.json.repository-v1.json").write_bytes(encode({"mirror":str(mirror),"index_sha256":sha(historical["index.json"])}))
        self.change("install",id="mirror-shelf",repository="mirror-shelf",index_sha256=sha(historical["index.json"]),confirmed=sha(encode(package(id="mirror-shelf"))))
        self.change("install",id=spec["id"],bundled=spec["id"],confirmed=sha(included))
        cloud=self.add(self.serve("p",[package(id=spec["id"],version="9.0.0"),package(id="mirror-shelf", version="2.0.0"),package()]))
        for id in (spec["id"],"mirror-shelf"):
            sel=self.select(cloud,id)
            self.change("update",False,id=id,confirmed=sel["package_sha256"],**sel)
        sel=self.select(cloud,"local-shelf")
        self.change("install",id="local-shelf",confirmed=sel["package_sha256"],**sel)
        local=encode(package(version="3.0.0"))
        self.change("update",False,id="local-shelf",file=base64.b64encode(local).decode(),pin=sha(local),confirmed=sha(local))
        standalone=encode(package(id="file-shelf"))
        self.change("install",id="file-shelf",file=base64.b64encode(standalone).decode(),pin=sha(standalone),confirmed=sha(standalone))
        self.assertEqual({r["id"]:r["origin"] for r in self.call("list")["packages"]},
                         {"library-summary":"bundled","mirror-shelf":"repository","local-shelf":"community","file-shelf":"file"})
        self.assertEqual(self.apps.read_bytes(),self.original)

if __name__=="__main__":
    unittest.main(verbosity=2)
