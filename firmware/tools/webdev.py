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

    def fixture(self, path):
        name = path[len("/api/"):].strip("/").replace("/", "_") or "index"
        if self.command in ("GET", "HEAD"):
            f = os.path.join(FIXTURES, name + ".json")
            if not os.path.isfile(f):
                return self.error(404, "not_found", f"No fixture {os.path.relpath(f, HERE)} for {path}.")
            with open(f, "rb") as fh:
                return self.reply(200, fh.read())
        data = self.body()
        try:
            req = json.loads(data) if data else {}
        except ValueError:
            return self.error(400, "bad_json", "The dev server couldn't read that request (it isn't a JSON object).")
        if path == "/api/settings" and self.command == "PATCH":
            return self.reply(200, {"changed": list(req), "restart": False, "restartNeeded": False})
        if path == "/api/console":
            return self.reply(200, {"ok": True, "text": f"(mock) {req.get('line', '')}\n", "truncated": False})
        if path == "/api/time":
            return self.reply(200, {"set": False, "timeValid": True})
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
