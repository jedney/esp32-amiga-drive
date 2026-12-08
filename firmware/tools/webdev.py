#!/usr/bin/env python3
"""Serves firmware/web/ from disk, so a change to the web UI shows on reload, with no rebuild.

    python tools/webdev.py --drive 10.0.0.221     # the API from the drive
    python tools/webdev.py --mock                 # the API from tools/webdev_fixtures/*.json

--drive <ip>  forwards /api/* to the drive and adds X-ARD: 1. The page opens its WebSocket
              straight to the drive (open http://localhost:8080/?ws=<ip>), which the drive
              accepts only from its developer origin: on the drive's console, run
                  set web.devOrigin http://localhost:8080
              and `reset web.devOrigin` when you're done.
--mock        answers /api/* from JSON fixtures: GET /api/a/b -> webdev_fixtures/a_b.json.
              PATCH /api/settings, POST /api/console and other POSTs get a plain success reply.
              There's no WebSocket: open http://localhost:8080/?mock=1 and the page polls
              /api/state instead. Each feature adds fixtures for its endpoints (docs/web-api.md
              is the contract they follow).

Listens on 127.0.0.1 only. Like the drive, it refuses cross-site requests: a state-changing
request whose Origin isn't this server, and every CORS preflight. Standard library only.
"""
import argparse
import http.client
import http.server
import json
import mimetypes
import os
import sys
import time
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.normpath(os.path.join(HERE, "..", "web"))
FIXTURES = os.path.join(HERE, "webdev_fixtures")
mimetypes.add_type("text/javascript", ".js")
mimetypes.add_type("image/svg+xml", ".svg")


class Handler(http.server.BaseHTTPRequestHandler):
    drive = None
    mock = False
    origins = ()
    server_version = "webdev"
    cal = None       # the mock touch calibration: (step, when it began)
    test = False     # the mock's test mode
    flash = 0.0      # when the mock's flash test began
    saved = {}       # settings changed with PATCH /api/settings (kept until the dev server stops)
    changes = 0      # how many: bumps rev.settings and rev.ui in the mock state

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.command, fmt % args))

    def reply(self, status, body, ctype="application/json", headers=None):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def error(self, status, code, message):
        self.reply(status, {"error": code, "message": message})

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n) if n else b""

    def cross_site(self):
        o = self.headers.get("Origin")
        return o is not None and o not in self.origins

    # ------------------------------------------------------------ routing
    def do_GET(self):
        self.route()

    def do_HEAD(self):
        self.route()

    def do_POST(self):
        self.route()

    def do_PUT(self):
        self.route()

    def do_PATCH(self):
        self.route()

    def do_DELETE(self):
        self.route()

    def do_OPTIONS(self):
        self.error(403, "forbidden", "This request came from another web site, so the dev server refused it.")

    def route(self):
        path = urllib.parse.urlsplit(self.path).path
        if path == "/api" or path.startswith("/api/"):
            if self.command not in ("GET", "HEAD") and self.cross_site():
                return self.error(403, "forbidden", "This request came from another web site, so the dev server refused it.")
            return self.proxy() if self.drive else self.fixture(path)
        if self.command not in ("GET", "HEAD"):
            return self.error(405, "method", "Only GET for web files.")
        self.static(path)

    def static(self, path):
        rel = urllib.parse.unquote(path).lstrip("/") or "index.html"
        full = os.path.normpath(os.path.join(WEB, rel))
        if not full.startswith(WEB) or not os.path.isfile(full):
            full = os.path.join(WEB, "index.html")  # a client-side route
        ctype = mimetypes.guess_type(full)[0] or "application/octet-stream"
        if ctype.startswith("text/") or ctype == "application/json":
            ctype += "; charset=utf-8"
        with open(full, "rb") as f:
            self.reply(200, f.read(), ctype)

    def proxy(self):
        headers = {"Host": self.drive, "X-ARD": "1"}
        for h in ("Content-Type", "If-None-Match", "Accept"):
            if self.headers.get(h):
                headers[h] = self.headers[h]
        data = self.body()
        try:
            c = http.client.HTTPConnection(self.drive, 80, timeout=60)
            c.request(self.command, self.path, body=data or None, headers=headers)
            r = c.getresponse()
            payload = r.read()
        except OSError as e:
            return self.error(502, "drive_unreachable", f"The dev server couldn't reach the drive at {self.drive}: {e}")
        self.send_response(r.status)
        for k, v in r.getheaders():
            if k.lower() not in ("connection", "transfer-encoding", "content-length", "access-control-allow-origin", "vary"):
                self.send_header(k, v)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    @staticmethod
    def load(name):
        with open(os.path.join(FIXTURES, name + ".json"), encoding="utf-8") as fh:
            return json.load(fh)

    def mock_disk(self, disk_id):
        """A disk as GET /api/disks/{id} gives it, from disks.json and collections.json."""
        d = next((x for x in self.load("disks")["disks"] if x["id"] == disk_id), None)
        if d is None:
            return None
        colls = self.load("collections")["collections"]
        d = dict(d, notes="", label="", collections=[{"id": c["id"], "name": c["name"]} for c in colls if disk_id in c["disks"]])
        if d.get("catalogue"):
            e = self.load("catalogue_entry_130819") if d["catalogue"]["id"] == "130819" else \
                {"name": "Deluxe Paint V v5.2", "type": "Application", "year": 1995, "publisher": "Electronic Arts"}
            d["catalogue"] = dict(d["catalogue"], name=e["name"], type=e["type"], year=e["year"], publisher=e["publisher"])
        else:
            d["candidates"] = []
        return d

    def mock_collection(self, coll_id):
        c = next((x for x in self.load("collections")["collections"] if x["id"] == coll_id), None)
        if c is None:
            return None
        disks = {x["id"]: x for x in self.load("disks")["disks"]}
        c = dict(c, diskList=[{k: disks[i][k] for k in ("id", "name", "path", "volume", "readOnly", "missing")} | {"trashed": False}
                              for i in c["disks"] if i in disks])
        if c.get("catalogueId"):
            c["catalogue"] = {"id": c["catalogueId"], "name": "Deluxe Paint V v5.2", "type": "Application", "year": 1995, "publisher": "Electronic Arts"}
        return c

    def dynamic_get(self, path):
        """GETs with an id in the path, answered from the list fixtures."""
        parts = path.strip("/").split("/")[1:]
        if len(parts) == 2 and parts[0] == "disks":
            return self.mock_disk(urllib.parse.unquote(parts[1]))
        if len(parts) == 3 and parts[0] == "disks" and parts[2] == "dir":
            return dict(self.load("drive_dir"), id=parts[1], fromDrive=False)
        if len(parts) == 2 and parts[0] == "collections":
            return self.mock_collection(urllib.parse.unquote(parts[1]))
        if len(parts) == 3 and parts[:2] == ["catalogue", "entry"]:
            return self.load("catalogue_entry_130819")
        return None

    def mock_new_disk(self, name, **extra):
        stem = os.path.splitext(name)[0] or "Disk"
        return {"id": "d99", "name": stem[:64], "title": stem, "path": f"/images/{stem}.adf", "location": "internal",
                "bytes": 901120, "hd": False, "crc32": "12345678", "sha1": "0" * 40, "volume": stem[:30], "dos": "OFS",
                "readOnly": False, "system": False, "publisher": "", "year": None, "catalogue": None, "catalogueNone": False,
                "added": "", "updated": "", "missing": False, "inserted": False, "inSets": 0, "keywords": [], "notes": "",
                "label": "", "collections": [], "candidates": [], **extra}

    def mock_touch(self):
        """The touch provider, moving: a finger comes and goes every 4 seconds; calibration steps take 3 s."""
        t = self.load("touch")
        now = time.time()
        step = Handler.cal[0] if Handler.cal else None
        finger = step == "touch" or (step is None and now % 4 < 1.2)
        delta = (400 if finger else 0) + int(5 * ((now * 7) % 2 - 1))
        t.update(delta=delta, smooth=t["benchmark"] + delta, touched=finger and delta >= t["thresh"], test=Handler.test)
        if Handler.test:
            t["last"] = {"kind": "tap", "at": int(now // 4) * 4000}
        if Handler.cal:
            done = min(100, int((now - Handler.cal[1]) / 3 * 100))
            result = {"grade": "good", "usable": True, "signal": 400, "noise": 10, "quality": 40, "thresh": 160,
                      "message": "Good: the logo feels your finger clearly."} if step == "touch" and done >= 100 else None
            t["cal"] = {"step": step, "progress": done, "result": result}
        return t

    def mock_leds(self):
        since = time.time() - Handler.flash
        on = int(since / 0.3) % 2 == 1 if since < 2.1 else time.time() % 3 < 1
        return {"front": {"on": on, "duty": 100, "onCount": 12, "onMs": 3400}}

    def label_picture(self, path):
        """GET /api/labels/<id>[?thumb=1]: the pretend server's drawn label (collections with label: true)."""
        parts = path.strip("/").split("/")
        if len(parts) != 3 or parts[1] != "labels" or parts[2] in ("status", "cancel"):
            return False
        c = next((x for x in self.load("collections")["collections"] if x["id"] == parts[2]), None)
        if not c or not c.get("label"):
            self.error(404, "no_label", "This collection has no label yet.")
            return True
        if not hasattr(Handler, "_jpeg"):
            sys.path.insert(0, HERE)
            import fake_openai
            Handler._jpeg = fake_openai.make_jpeg(0)
        self.reply(200, Handler._jpeg, "image/jpeg", {"ETag": f'"{c.get("labelEtag", "x")}"'})
        return True

    def fixture(self, path):
        name = path[len("/api/"):].strip("/").replace("/", "_") or "index"
        if self.command in ("GET", "HEAD") and self.label_picture(path):
            return
        if self.command in ("GET", "HEAD") and path == "/api/settings/unattend.ini":  # the example file stands in
            with open(os.path.join(HERE, "..", "unattend-example.ini"), "rb") as fh:
                return self.reply(200, fh.read(), "text/plain; charset=utf-8",
                                  {"Content-Disposition": 'attachment; filename="unattend.ini"'})
        if self.command in ("GET", "HEAD") and path == "/api/touch":
            return self.reply(200, self.mock_touch())
        if self.command in ("GET", "HEAD") and path == "/api/state":
            st = dict(self.load("state"), touch=self.mock_touch(), leds=self.mock_leds())
            st["rev"] = {k: v + Handler.changes for k, v in st["rev"].items()}
            st["sound"] = dict(st["sound"], volume=Handler.saved.get("sound.volume", st["sound"]["volume"]),
                               muted=Handler.saved.get("sound.mute", st["sound"]["muted"]))
            return self.reply(200, st)
        if self.command in ("GET", "HEAD") and path == "/api/settings":
            s = self.load("settings")
            for d in s["settings"]:
                if d["key"] in Handler.saved:
                    d["value"] = Handler.saved[d["key"]]
            return self.reply(200, s)
        if self.command in ("GET", "HEAD") and path == "/api/ui":
            return self.reply(200, dict(self.load("ui"), level=Handler.saved.get("ui.level", "clean")))
        if self.command in ("GET", "HEAD"):
            f = os.path.join(FIXTURES, name + ".json")
            if not os.path.isfile(f):
                dyn = self.dynamic_get(path)
                if dyn is not None:
                    return self.reply(200, dyn)
                return self.error(404, "not_found", f"No fixture {os.path.relpath(f, HERE)} for {path}.")
            with open(f, "rb") as fh:
                return self.reply(200, fh.read())
        if path == "/api/disks/upload":  # a raw disk image, not JSON
            q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
            data = self.body()
            if len(data) not in (901120, 1802240):
                return self.error(400, "not_adf", "This isn't an Amiga disk image: ADF files are 880 KB or 1.76 MB.")
            fname = q.get("name", ["Disk.adf"])[0]
            return self.reply(201, self.mock_new_disk(fname, bytes=len(data), hd=len(data) == 1802240,
                                                      suggest={"base": os.path.splitext(fname)[0], "n": 0, "of": 0, "year": None, "publisher": ""}))
        data = self.body()
        try:
            req = json.loads(data) if data else {}
        except ValueError:
            return self.error(400, "bad_json", "The dev server couldn't read that request (it isn't a JSON object).")
        if path == "/api/settings" and self.command == "PATCH":
            defaults = {d["key"]: d.get("default") for d in self.load("settings")["settings"]}
            for k, v in req.items():
                Handler.saved[k] = defaults.get(k) if v is None else v
            Handler.changes += 1
            return self.reply(200, {"changed": list(req), "restart": False, "restartNeeded": False})
        if path == "/api/touch/calibrate":
            Handler.cal = None if req.get("step") == "cancel" else (req.get("step"), time.time())
        if path == "/api/touch/calibrate/save":
            Handler.cal = None
            return self.reply(200, {"ok": True, "message": "Calibration saved: the signal is good."})
        if path == "/api/touch/test":
            Handler.test = bool(req.get("on"))
        if path == "/api/leds/test":
            Handler.flash = time.time()
        if path == "/api/sound/test":
            if req.get("what") not in ("spin", "step", "seek", "insert", "eject", "swap"):
                return self.error(400, "invalid", "Choose one of: spin, step, seek, insert, eject, swap.")
            return self.reply(200, {"ok": True, "audible": True, "message": "Playing it now."})
        if path == "/api/console":
            return self.reply(200, {"ok": True, "text": f"(mock) {req.get('line', '')}\n", "truncated": False})
        if path == "/api/time":
            return self.reply(200, {"set": False, "timeValid": True})
        if path == "/api/disks/blank":
            return self.reply(201, self.mock_new_disk(req.get("name") or "Blank disk", volume=req.get("volume") or req.get("name", ""), dos=req.get("fs", "OFS")))
        if path == "/api/disks/import":
            added = [{"path": p, "id": f"d{100 + i}", "name": os.path.splitext(p.rsplit("/", 1)[-1])[0]} for i, p in enumerate(req.get("paths", []))]
            return self.reply(200, {"ok": True, "added": added, "failed": [], "message": f"Added {len(added)} disks to the library."})
        if path == "/api/storage/rescan":
            return self.reply(202, self.load("storage_rescan"))
        if path == "/api/collections" and self.command == "POST":
            return self.reply(201, dict(req, id="c99", count=len(req.get("disks", [])), diskList=[], order=99, blocked="", inserted=False, missing=0, copied=0))
        parts = path.strip("/").split("/")[1:]
        if self.command == "PATCH" and len(parts) == 2 and parts[0] == "disks":
            d = self.mock_disk(parts[1])
            return self.reply(200, dict(d or self.mock_new_disk("Disk"), **req)) if d is not None else self.error(404, "not_found", "There's no such disk.")
        if self.command == "PATCH" and len(parts) == 2 and parts[0] == "collections":
            c = self.mock_collection(parts[1])
            return self.reply(200, dict(c, **req)) if c else self.error(404, "not_found", "There's no such collection.")
        if path == "/api/collections/reorder":
            return self.reply(200, self.load("collections"))
        self.reply(200, {"ok": True, "message": "(mock) done"})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--drive", metavar="IP", help="the drive's address (an IPv4 address or amigadrive.local)")
    g.add_argument("--mock", action="store_true", help="answer /api/* from tools/webdev_fixtures/")
    ap.add_argument("--port", type=int, default=8080)
    a = ap.parse_args()
    Handler.drive, Handler.mock = a.drive, a.mock
    Handler.origins = (f"http://localhost:{a.port}", f"http://127.0.0.1:{a.port}")
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    print(f"Serving {WEB}")
    if a.drive:
        print(f"Open http://localhost:{a.port}/?ws={a.drive}")
        print(f"On the drive's console, allow this dev origin for the WebSocket:\n"
              f"    set web.devOrigin http://localhost:{a.port}\n"
              f"and `reset web.devOrigin` when you're done.")
    else:
        print(f"Open http://localhost:{a.port}/?mock=1   (fixtures: {FIXTURES})")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
