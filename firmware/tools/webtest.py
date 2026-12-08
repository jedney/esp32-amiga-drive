#!/usr/bin/env python3
"""Checks the drive's web server and JSON API on the real board (docs/TEST_PLAN.md, W1-W69).

    py -V:3.13 -m venv .venv && .venv\\Scripts\\pip install -r tools/requirements-dev.txt
    .venv\\Scripts\\python tools/webtest.py --host amigadrive.local [--only W3,W4] [--uart COM15]
    .venv\\Scripts\\python tools/webtest.py --host 10.0.0.221 --loop 120     # W1-W7 again and again

Each check prints PASS or FAIL with the reason; the exit code is the number of failures.
W8 changes the allowlist through the UART console (--uart; DTR/RTS held low so the board doesn't
reset) and always restores it. --loop repeats W1-W7 for that many seconds (web load for the USB
latency test, TEST_PLAN L1-Web) and prints a summary.
"""
import argparse
import hashlib
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import zlib

import requests
import websocket

TIMEOUT = 10
SECRETS = "\r\n[secrets]\r\n"  # unattend.ini's passwords section (the header names [secrets] too)
DP2 = "dp5.2_2.adf"  # Deluxe Paint's second disk, on the SD card; its folder follows the collection's name, which the user may change
TA = "/images/filea/test_a.adf"  # the writable test copies, in their collections' folders
TB = "/images/savetest/test_b.adf"


class Fail(Exception):
    pass


def check(cond, why):
    if not cond:
        raise Fail(why)


class T:
    fake_port = 8089  # the pretend OpenAI server (labels)
    ART_TITLE = "9546"  # Lemmings: a catalogue title with artwork (Logo, Disc, Screenshot)

    def __init__(self, host, uart, gw=None):
        self.gw = gw
        self.host = host
        self.base = f"http://{host}"
        self.uart = uart
        self.s = requests.Session()

    # ------------------------------------------------------------ helpers
    def get(self, path, **kw):
        return self.s.get(self.base + path, timeout=TIMEOUT, **kw)

    def send(self, method, path, body=None, headers=None, ard=True):
        h = {"Content-Type": "application/json"}
        if ard:
            h["X-ARD"] = "1"
        h.update(headers or {})
        data = body if isinstance(body, (str, bytes)) or body is None else json.dumps(body)
        return self.s.request(method, self.base + path, data=data, headers=h, timeout=60)

    def ws(self, timeout=5):
        return websocket.create_connection(f"ws://{self.host}/ws", timeout=timeout)

    def setting(self, key):
        for s in self.get("/api/settings").json()["settings"]:
            if s["key"] == key:
                return s
        raise Fail(f"no setting {key}")

    @staticmethod
    def error_shape(r, status, code=None):
        check(r.status_code == status, f"expected {status}, got {r.status_code}: {r.text[:200]}")
        check(r.headers.get("Content-Type", "").startswith("application/json"), "error isn't JSON")
        j = r.json()
        check("error" in j and "message" in j, f"error without error/message: {j}")
        if code:
            check(j["error"] == code, f"error code {j['error']!r}, expected {code!r}")
        return j

    # ------------------------------------------------------------ checks
    def W1(self):
        """GET /api/info"""
        r = self.get("/api/info")
        check(r.status_code == 200, f"status {r.status_code}")
        j = r.json()
        for k in ("name", "fw", "idf", "chip", "mac", "serial", "uptimeS", "timeValid", "buildDate", "partitions"):
            check(k in j, f"missing {k}")
        check(j["name"] == "Retro Amiga Drive", "wrong name")
        check(j["serial"].startswith("GW"), "serial isn't GW + MAC")
        return f"firmware {j['fw']}, up {j['uptimeS']} s, partition {j['partitions']['running']}"

    def W2(self):
        """index.html: gzip, ETag, 304; a client-side route gets index.html"""
        r = self.get("/", headers={"Accept-Encoding": "gzip"})
        check(r.status_code == 200, f"status {r.status_code}")
        check(r.headers.get("Content-Encoding") == "gzip", "not gzip")
        etag = r.headers.get("ETag", "")
        check(etag.startswith('"') and len(etag) == 18, f"ETag {etag!r}")
        check(r.headers.get("Cache-Control") == "no-store", "index.html should be no-store")
        check(b"Retro Amiga Drive" in r.content, "not the page")
        r2 = self.get("/", headers={"If-None-Match": etag})
        check(r2.status_code == 304, f"If-None-Match gave {r2.status_code}")
        r3 = self.get("/drive/df0")
        check(r3.status_code == 200 and r3.headers.get("ETag") == etag, "a client route didn't get index.html")
        return f"ETag {etag}, 304 on revalidation"

    def W3(self):
        """guards: X-ARD, Origin, Host, Content-Type, preflight"""
        r = self.send("POST", "/api/time", {"epochMs": 0}, ard=False)
        self.error_shape(r, 403, "forbidden")
        r = self.send("POST", "/api/time", {"epochMs": 0}, headers={"Origin": "http://evil.example"})
        self.error_shape(r, 403, "forbidden")
        r = self.send("POST", "/api/time", {"epochMs": 0}, headers={"Origin": "null"})
        self.error_shape(r, 403, "forbidden")
        r = self.send("POST", "/api/time", {"epochMs": 0}, headers={"Origin": f"http://{self.host}"})
        check(r.status_code == 200, f"own Origin refused: {r.status_code} {r.text[:120]}")
        r = self.send("POST", "/api/time", "epochMs=0", headers={"Content-Type": "application/x-www-form-urlencoded"})
        self.error_shape(r, 415)
        r = self.s.options(self.base + "/api/time", headers={"Origin": "http://evil.example",
                           "Access-Control-Request-Method": "POST"}, timeout=TIMEOUT)
        check(r.status_code == 403 and "Access-Control-Allow-Origin" not in r.headers, "preflight not refused")
        info = self.get("/api/net").json()
        on_ap = self.host == "1.2.3.4"
        r = self.get("/api/info", headers={"Host": "evil.example"}, allow_redirects=False)
        if on_ap:
            check(r.status_code == 302 and r.headers.get("Location") == "http://1.2.3.4/", f"AP: {r.status_code}")
        else:
            self.error_shape(r, 421, "wrong_host")
        return f"X-ARD, Origin, Content-Type, preflight refused; wrong Host {r.status_code} ({info['state']})"

    def W4(self):
        """settings PATCH: plain error, all-or-nothing, a valid change, restore"""
        before = self.setting("drive.gapMs")["value"]
        r = self.send("PATCH", "/api/settings", {"drive.gapMs": 50})
        j = self.error_shape(r, 400, "invalid")
        check("drive.gapMs" in j.get("detail", {}), "no detail for the key")
        msg = j["detail"]["drive.gapMs"]
        check("between" in msg, f"message {msg!r}")
        new = 2000 if before != 2000 else 2500
        r = self.send("PATCH", "/api/settings", {"drive.gapMs": new, "log.trace": "loud"})
        self.error_shape(r, 400, "invalid")
        check(self.setting("drive.gapMs")["value"] == before, "a refused PATCH changed something")
        r = self.send("PATCH", "/api/settings", {"no.such": 1})
        self.error_shape(r, 400, "invalid")
        try:
            r = self.send("PATCH", "/api/settings", {"drive.gapMs": new})
            check(r.status_code == 200, f"valid PATCH: {r.status_code} {r.text[:120]}")
            check(r.json()["changed"] == ["drive.gapMs"], f"changed {r.json()}")
            check(self.setting("drive.gapMs")["value"] == new, "value not changed")
            secret = self.setting("wifi.pass")
            check(secret["value"] in ({"set": True}, {"set": False}), f"secret shown: {secret['value']}")
        finally:
            self.send("PATCH", "/api/settings", {"drive.gapMs": before})
        check(self.setting("drive.gapMs")["value"] == before, "not restored")
        return f"'{msg}'; {before} -> {new} -> {before}"

    def W5(self):
        """POST /api/console status"""
        r = self.send("POST", "/api/console", {"line": "status"})
        check(r.status_code == 200, f"status {r.status_code}")
        j = r.json()
        check(j["ok"] and "firmware" in j["text"], f"reply {j}")
        r = self.send("POST", "/api/console", {"line": "nosuchcommand"})
        check(r.status_code == 200 and not r.json()["ok"], "an unknown command reported ok")
        return j["text"].splitlines()[0]

    def W6(self):
        """WebSocket: hello, state within 1 s, log lines within 2 s of a command"""
        w = self.ws()
        try:
            t0 = time.time()
            hello = json.loads(w.recv())
            check(hello.get("t") == "hello" and "fw" in hello, f"first message {hello}")
            w.send(json.dumps({"t": "sub", "topics": ["state", "log"]}))
            got_state = None
            while time.time() - t0 < 1.5:
                m = json.loads(w.recv())
                if m["t"] == "state":
                    got_state = m
                    break
            check(got_state and "drive" in got_state["d"], "no state with drive within 1 s")
            t_state = time.time() - t0
            w.send(json.dumps({"t": "cmd", "id": 7, "line": "ip"}))
            t1 = time.time()
            got_log = got_out = False
            while time.time() - t1 < 2 and not (got_log and got_out):
                m = json.loads(w.recv())
                if m["t"] == "log" and any(l["src"] == "web" and l["text"] == "> ip" for l in m["lines"]):
                    got_log = True
                if m["t"] == "cmdout" and m["id"] == 7:
                    got_out = m["ok"] and "IPv4" in m["text"]
            check(got_out, "no cmdout for the command")
            check(got_log, "the command's log line didn't arrive within 2 s")
            w.send(json.dumps({"t": "ping"}))
            while True:
                m = json.loads(w.recv())
                if m["t"] == "pong":
                    break
            return f"state after {t_state * 1000:.0f} ms, log line and cmdout after {(time.time() - t1) * 1000:.0f} ms"
        finally:
            w.close()

    def W7(self):
        """GET /api/log: the since cursor and the gap flag"""
        j = self.get("/api/log?since=0&max=2048").json()
        check(j["lines"], "no lines")
        seqs = [l["seq"] for l in j["lines"]]
        check(seqs == sorted(seqs) and j["last"] == seqs[-1], "cursor doesn't match the lines")
        cursor = j["newest"]  # from now on (with log.trace all the ring turns over quickly)
        self.send("POST", "/api/console", {"line": "help"})  # logs "> help" (src web)
        lines, gap = [], False
        for _ in range(20):  # page through to the newest line
            j2 = self.get(f"/api/log?since={cursor}").json()
            check(all(l["seq"] > cursor for l in j2["lines"]), "lines at or before the cursor")
            lines += j2["lines"]
            gap |= j2["gap"]
            cursor = j2["last"]
            if j2["last"] >= j2["newest"] or any(l["src"] == "web" for l in j2["lines"]):
                break
        check(any(l["src"] == "web" for l in lines), "the console line isn't in the log")
        check(not gap, "gap without dropped lines")
        j3 = self.get(f"/api/log?since={j2['last']}").json()
        check(j3["last"] >= j2["last"], "cursor went back")
        j4 = self.get(f"/api/log?since={j2['newest'] + 100000}&max=512").json()
        check(j4["gap"] and j4["lines"], "a cursor from before a restart didn't start again with gap")
        return f"{len(j['lines'])} lines to seq {j['last']}, newest {j2['newest']}; gap on a stale cursor"

    def W8(self):
        """allowlist: a range without this PC closes the connection; net allow reset restores"""
        if not self.uart:
            raise Fail("needs --uart COMx")
        import serial

        before = self.setting("net.allow")["value"]
        me = self.get("/api/net").json()["callerIp"]
        u = serial.Serial()
        u.port, u.baudrate, u.timeout, u.dtr, u.rts = self.uart, 115200, 0.2, False, False
        u.open()

        def uart(line, wait=0.8):
            u.reset_input_buffer()
            u.write((line + "\n").encode())
            time.sleep(wait)
            return u.read(4096).decode("utf-8", "replace")

        try:
            out = uart("set net.allow 192.0.2.0/24")
            check("192.0.2.0/24" in out, f"UART set failed: {out!r}")
            time.sleep(0.3)
            refused = False
            try:
                s = requests.Session()  # a new connection
                s.get(self.base + "/api/info", timeout=5)
            except requests.exceptions.ConnectionError:
                refused = True
            check(refused, f"{me} still got a response")
        finally:
            uart("net allow reset")
            time.sleep(0.3)
            self.s = requests.Session()
            if before != self.setting("net.allow")["value"]:
                self.send("PATCH", "/api/settings", {"net.allow": before})
            u.close()
        r = self.get("/api/info")
        check(r.status_code == 200, "no access after net allow reset")
        return f"{me} refused (connection closed), allowed again after reset"

    def W9(self):
        """unknown /api path: JSON 404; wrong method: 405"""
        self.error_shape(self.get("/api/x"), 404, "not_found")
        self.error_shape(self.send("DELETE", "/api/info"), 405)
        return "404 and 405 as JSON"

    def W10(self):
        """five WebSocket clients: the fifth is refused with 1013"""
        # Pages already open elsewhere (a browser on the admin page) hold slots too: count them.
        import re
        text = self.send("POST", "/api/console", {"line": "web"}).json()["text"]
        m = re.search(r"WebSocket clients (\d+) of 4", text)
        others = int(m.group(1)) if m else 0
        check(others < 4, f"{others} other WebSocket clients are connected: close the admin page and retry")
        conns = []
        try:
            for _ in range(4 - others):
                w = self.ws()
                check(json.loads(w.recv())["t"] == "hello", "no hello")
                conns.append(w)
            w = self.ws()
            conns.append(w)
            op, frame = w.recv_data_frame(True)
            check(op == websocket.ABNF.OPCODE_CLOSE, f"fifth got opcode {op}")
            code = int.from_bytes(frame.data[:2], "big") if len(frame.data) >= 2 else None
            check(code == 1013, f"close code {code}")
            return (f"fifth closed with 1013 ({frame.data[2:].decode(errors='replace')})"
                    + (f"; {others} already connected elsewhere" if others else ""))
        finally:
            for w in conns:
                try:
                    w.close()
                except Exception:
                    pass
            time.sleep(0.5)


    def W11(self):
        """developer origin: WebSocket Origin rule, CORS only with web.devOrigin set"""
        dev = "http://localhost:8080"
        pre = {"Origin": dev, "Access-Control-Request-Method": "PATCH", "Access-Control-Request-Headers": "x-ard"}

        def ws_with(origin):
            try:
                w = websocket.create_connection(f"ws://{self.host}/ws", timeout=5, origin=origin)
            except websocket.WebSocketBadStatusException as e:
                return e.status_code
            ok = json.loads(w.recv())["t"] == "hello"
            w.close()
            return 101 if ok else 0

        check(ws_with(f"http://{self.host}") == 101, "own origin refused")
        check(ws_with("http://evil.example") == 403, "a foreign origin got a WebSocket")
        check(ws_with(dev) == 403, "the dev origin got a WebSocket while web.devOrigin is empty")
        r = self.s.options(self.base + "/api/settings", headers=pre, timeout=TIMEOUT)
        check(r.status_code == 403, "preflight answered without web.devOrigin")
        try:
            check(self.send("PATCH", "/api/settings", {"web.devOrigin": dev}).status_code == 200, "can't set it")
            r = self.s.options(self.base + "/api/settings", headers=pre, timeout=TIMEOUT)
            check(r.status_code == 204 and r.headers.get("Access-Control-Allow-Origin") == dev, f"preflight {r.status_code}")
            check("X-ARD" in r.headers.get("Access-Control-Allow-Headers", ""), "X-ARD not allowed")
            r = self.send("POST", "/api/console", {"line": "ip"}, headers={"Origin": dev})
            check(r.status_code == 200 and r.headers.get("Access-Control-Allow-Origin") == dev, "dev POST")
            check(ws_with(dev) == 101, "the dev origin was refused a WebSocket")
            check(ws_with("http://evil.example") == 403, "a foreign origin got a WebSocket")
        finally:
            self.send("PATCH", "/api/settings", {"web.devOrigin": None})
        check(self.setting("web.devOrigin")["value"] == "", "not reset")
        return "refused, then accepted with CORS headers while set, refused again after reset"


    def W12(self):
        """the web UI: index.html's files, app.js's modules and every page module in /api/ui are served (200, gzip)"""
        import re
        index = self.get("/").text
        paths = set(re.findall(r'(?:href|src)="(/[^"?#]+)"', index))
        app = self.get("/app.js").text
        paths |= {"/" + m for m in re.findall(r"""(?:import|from)\s+'\./([^']+)'""", app)}
        ui = self.get("/api/ui").json()
        check(ui["pages"], "/api/ui lists no pages")
        for p in ui["pages"]:
            for k in ("id", "title", "tip", "icon", "module", "order"):
                check(p.get(k) not in (None, ""), f"page {p.get('id')}: no {k}")
            paths.add("/" + p["module"])
        for path in sorted(paths):
            r = self.get(path, headers={"Accept-Encoding": "gzip"})
            check(r.status_code == 200, f"{path}: status {r.status_code}")
            check(r.headers.get("Content-Encoding") == "gzip", f"{path}: not gzip")
            check(r.headers.get("ETag"), f"{path}: no ETag")
            if path.endswith(".js"):
                check(r.headers.get("Content-Type", "").startswith("text/javascript"), f"{path}: type {r.headers.get('Content-Type')}")
                check(b"<!doctype html>" not in r.content[:200].lower(), f"{path}: got index.html (missing file)")
        drive = self.get("/api/state").json()["drive"]
        check(isinstance(drive.get("volume"), str), "drive state has no volume name")
        return f"{len(paths)} files, pages {', '.join(p['id'] for p in ui['pages'])}; DF0 volume {drive['volume']!r}"


    # ------------------------------------------------------------ the drive (DF0)
    def drive_state(self):
        return self.get("/api/state").json()["drive"]

    def insert(self, set_, disk=0):
        r = self.send("POST", "/api/drive/insert", {"set": set_, "disk": disk})
        check(r.status_code == 200, f"insert {set_} {disk}: {r.status_code} {r.text[:200]}")

    def wait_drive(self, cond, timeout=8):
        end = time.time() + timeout
        while time.time() < end:
            d = self.drive_state()
            if cond(d):
                return d
            time.sleep(0.25)
        raise Fail(f"drive state never matched: {d}")

    def restore_drive(self):
        first = self.get("/api/sets").json()["sets"][0]["name"]
        self.insert(first)
        self.wait_drive(lambda d: d["set"] == first and d["present"])

    def W13(self):
        """insert a set's chosen disk via the API: the WebSocket's drive state shows the gap, then the disk"""
        sets = {s["name"]: s for s in self.get("/api/sets").json()["sets"]}
        multi = next((n for n, s in sets.items() if len(s["disks"]) >= 3), None)
        check(multi, "no set with 3 or more disks")
        j = self.error_shape(self.send("POST", "/api/drive/insert", {"set": "nosuchset"}), 400, "invalid")
        check("no collection called 'nosuchset'" in j["message"], f"message {j['message']!r}")
        j = self.error_shape(self.send("POST", "/api/drive/insert", {"set": multi, "disk": 99}), 400, "invalid")
        check("has" in j["message"], f"message {j['message']!r}")
        self.restore_drive()
        w = self.ws()
        try:
            hello = json.loads(w.recv())
            check(hello["t"] == "hello", "no hello")
            w.send(json.dumps({"t": "sub", "topics": ["state"]}))
            t0 = time.time()
            self.insert(multi, 3)
            saw_gap = got = None
            while time.time() - t0 < 8 and not got:
                m = json.loads(w.recv())
                d = m.get("d", {}).get("drive") if m["t"] == "state" else None
                if not d:
                    continue
                if d["pending"] == 3 and not d["present"] and d["gapMs"] > 0:
                    saw_gap = d["gapMs"]
                if d["set"] == multi and d["disk"] == 3 and d["present"]:
                    got = time.time() - t0
            check(saw_gap, "never saw the eject gap counting down")
            check(got, "disk 3 never arrived in the drive state")
            return f"{multi} disk 3 in after {got:.1f} s (gap seen at {saw_gap} ms left); plain errors for a bad set and disk"
        finally:
            w.close()
            self.restore_drive()

    def W14(self):
        """GET /api/drive/dir: gamea shows volume TEST_A and README"""
        try:
            self.insert("gamea")
            self.wait_drive(lambda d: d["set"] == "gamea" and d["present"])
            j = self.get("/api/drive/dir").json()
            check(j["present"] and j["ok"], f"dir {j}")
            check(j["volume"] == "TEST_A", f"volume {j['volume']!r}")
            names = [e["name"] for e in j["entries"]]
            check("README" in names, f"entries {names}")
            check(j["bitmapValid"] and 0 < j["freeBlocks"] < j["totalBlocks"], f"free {j['freeBlocks']} of {j['totalBlocks']}")
            self.send("POST", "/api/drive/eject")
            self.wait_drive(lambda d: not d["present"] and not d["set"])
            j = self.get("/api/drive/dir").json()
            check(not j["present"] and "entries" not in j, f"empty drive dir {j}")
            return f"TEST_A, {names}, {j and 'empty after eject'}"
        finally:
            self.restore_drive()

    def W15(self):
        """sync, stats, sets, next (409 without a collection)"""
        j = self.send("POST", "/api/drive/sync").json()
        check(j["saved"] is True, f"sync {j}")
        st = self.get("/api/drive/stats").json()
        for k in ("inserts", "ejects", "reads", "writes", "flushes", "motorRunS"):
            check(isinstance(st.get(k), int), f"stats without {k}")
        sets = self.get("/api/sets").json()
        names = [s["name"] for s in sets["sets"]]
        check("gamea" in names and sets["current"], f"sets {names}, current {sets['current']!r}")
        try:
            self.send("POST", "/api/drive/eject")
            self.wait_drive(lambda d: not d["set"])
            self.error_shape(self.send("POST", "/api/drive/next"), 409, "no_set")
            self.restore_drive()
            before = self.drive_state()
            r = self.send("POST", "/api/drive/next")
            check(r.status_code == 200, f"next {r.status_code}")
            if before["count"] > 1:
                self.wait_drive(lambda d: d["disk"] == before["disk"] % before["count"] + 1 and d["present"])
        finally:
            self.restore_drive()
        return f"saved; {st['inserts']} inserts, {st['reads']} reads; {len(names)} sets; next 409 when empty"

    def W16(self):
        """toasts: a WebSocket subscribed to toast hears the insert and the eject"""
        w = self.ws()
        try:
            json.loads(w.recv())
            w.send(json.dumps({"t": "sub", "topics": ["toast"]}))
            time.sleep(0.3)
            self.insert("gamea")
            self.wait_drive(lambda d: d["set"] == "gamea" and d["present"])
            self.send("POST", "/api/drive/eject")
            got, t0 = [], time.time()
            while time.time() - t0 < 5 and len(got) < 2:
                try:
                    m = json.loads(w.recv())
                except websocket.WebSocketTimeoutException:
                    break
                if m["t"] == "toast":
                    got.append(m["text"])
            check(any("gamea is in" in t for t in got), f"toasts {got}")
            check(any("Disk ejected" in t for t in got), f"toasts {got}")
            return " | ".join(got)
        finally:
            w.close()
            self.restore_drive()

    def W17(self):
        """pages and live data: DF0 and Console in /api/ui, the tracks provider, ui.wizardDone"""
        ids = [p["id"] for p in self.get("/api/ui").json()["pages"]]
        check(ids[:1] == ["drive"] and "console" in ids, f"pages {ids}")
        st = self.get("/api/state").json()
        tr = st.get("tracks", {})
        check(len(tr.get("read", [])) == 160 and len(tr.get("write", [])) == 160, "tracks provider")
        check(all(0 <= v <= 60 for v in tr["read"] + tr["write"]), "track ages out of 0..60")
        d = st["drive"]
        for k in ("gapMs", "unit", "bus"):
            check(k in d, f"drive state without {k}")
        check(isinstance(st["sys"].get("psramMin"), int), "sys without psramMin")
        s = self.setting("ui.wizardDone")
        check(s["type"] == "bool" and s.get("advanced"), f"ui.wizardDone {s}")
        return f"pages {ids}; tracks 2 x 160; wizardDone {s['value']}"

    # ------------------------------------------------------------ the library
    def console(self, line):
        r = self.send("POST", "/api/console", {"line": line})
        check(r.status_code == 200, f"console {line}: {r.status_code}")
        return r.json()["text"]

    def disk_by_path(self, path):
        for d in self.get("/api/disks").json()["disks"]:
            if d["path"] == path:
                return d
        raise Fail(f"no disk with the file {path}")

    def dpaint_disk2(self):
        for d in self.get("/api/disks").json()["disks"]:
            if d["path"].startswith("sd:/") and d["path"].endswith("/" + DP2):
                return d
        raise Fail(f"no disk on the SD card with the file {DP2}")

    def dpaint_coll(self):
        """Deluxe Paint's collection, whatever it is called: the one its second disk is in."""
        d2 = self.dpaint_disk2()["id"]
        for c in self.get("/api/collections").json()["collections"]:
            if d2 in c["disks"] and c["count"] == 4:
                return c
        raise Fail("no four-disk collection holds the SD card's Deluxe Paint")

    def coll_by_name(self, name):
        for c in self.get("/api/collections").json()["collections"]:
            if c["name"].lower() == name.lower():
                return c
        return None

    def drop_coll(self, name):
        c = self.coll_by_name(name)
        if c:
            self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")

    def new_coll(self, name, disks):
        r = self.send("POST", "/api/collections", {"name": name, "disks": disks})
        check(r.status_code == 201, f"create {name}: {r.status_code} {r.text[:200]}")
        return r.json()

    def W18(self):
        """collections: create, read, change, delete, with plain validation errors"""
        a = self.disk_by_path("builtin:test_a.adf")["id"]
        b = self.disk_by_path("builtin:test_b.adf")["id"]
        self.drop_coll("wt coll")
        self.drop_coll("wt coll 2")
        rev0 = self.get("/api/state").json()["library"]["rev"]
        try:
            c = self.new_coll("wt coll", [a, b])
            check(c["count"] == 2 and [x["id"] for x in c["diskList"]] == [a, b], f"created {c}")
            j = self.error_shape(self.send("POST", "/api/collections", {"name": "WT COLL", "disks": [a]}), 409, "conflict")
            check("already a collection called 'wt coll'" in j["message"], j["message"])
            j = self.error_shape(self.send("POST", "/api/collections", {"name": "a,b", "disks": [a]}), 400, "invalid")
            check("commas" in j["message"], j["message"])
            j = self.error_shape(self.send("POST", "/api/collections", {"name": "eleven", "disks": [a] * 11}), 400, "invalid")
            check("1 to 10 disks" in j["message"], j["message"])
            j = self.error_shape(self.send("POST", "/api/collections", {"name": "ghost", "disks": ["d9999"]}), 400, "invalid")
            check("no disk d9999" in j["message"], j["message"])
            j = self.error_shape(self.send("POST", "/api/collections", {"name": "", "disks": [a]}), 400, "invalid")
            check("can't be empty" in j["message"], j["message"])
            self.error_shape(self.send("PATCH", f"/api/collections/{c['id']}", {"colour": "red"}), 400, "invalid")
            r = self.send("PATCH", f"/api/collections/{c['id']}", {"name": "wt coll 2", "title": "Web test", "disks": [b, a]})
            check(r.status_code == 200, f"patch {r.status_code} {r.text[:200]}")
            g = self.get(f"/api/collections/{c['id']}").json()
            check(g["name"] == "wt coll 2" and g["title"] == "Web test" and g["disks"] == [b, a], f"after patch {g}")
            check(any(s["name"] == "wt coll 2" for s in self.get("/api/sets").json()["sets"]), "not in /api/sets")
            rev1 = self.get("/api/state").json()["library"]["rev"]
            check(rev1 > rev0, f"library.rev {rev0} -> {rev1}")
            r = self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")
            check(r.status_code == 200, f"delete {r.status_code}")
            self.error_shape(self.get(f"/api/collections/{c['id']}"), 404, "not_found")
            self.error_shape(self.get("/api/disks/d9999"), 404, "not_found")
            return f"{c['id']} created, renamed, reordered, deleted; rev {rev0} -> {rev1}; 6 plain refusals"
        finally:
            self.drop_coll("wt coll")
            self.drop_coll("wt coll 2")

    def W19(self):
        """search: ranking, collection names, filters, the CRC32 duplicate lookup"""
        j = self.get("/api/disks", params={"q": "test_a"}).json()
        names = [d["name"] for d in j["disks"]]
        check(names and all(n == "test_a" for n in names[:2]), f"q=test_a -> {names}")
        name = self.dpaint_coll()["name"]
        dp = self.get("/api/disks", params={"q": name}).json()["disks"]  # the collection's name
        check(len(dp) >= 4 and all("dp5.2" in d["path"] for d in dp), f"q={name} -> {[d['path'] for d in dp]}")
        prog = self.get("/api/disks", params={"location": "program"}).json()["disks"]
        check(prog and all(d["system"] and d["readOnly"] for d in prog), "location=program")
        ta = self.disk_by_path("builtin:test_a.adf")
        check(ta["crc32"] == "535468db", f"test_a crc32 {ta['crc32']!r} (the background checks may not have run yet)")
        dup = self.get("/api/disks", params={"crc32": "535468DB", "bytes": 901120}).json()["disks"]
        check("builtin:test_a.adf" in [d["path"] for d in dup], f"crc lookup {dup}")
        none = self.get("/api/disks", params={"q": "zz no such disk zz"}).json()
        check(none["count"] == 0 and none["disks"] == [], f"no match {none}")
        four = self.get("/api/collections", params={"q": "four"}).json()["collections"]
        check([c["name"] for c in four] == ["fourdisk"], f"collections q=four -> {four}")
        self.error_shape(self.get("/api/disks", params={"location": "moon"}), 400, "invalid")
        return f"test_a first, dpaint by collection, {len(prog)} system disks, crc lookup {len(dup)} match(es)"

    def W20(self):
        """Trashcan: a disk's file moves to /trash and back, then is deleted for good"""
        path = "/images/wt_trash.adf"
        self.console(f"newdisk {path}")
        d = self.disk_by_path(path)
        try:
            r = self.send("DELETE", f"/api/disks/{d['id']}")
            check(r.status_code == 200 and "Trashcan" in r.json()["message"], f"trash {r.status_code} {r.text[:200]}")
            trash = self.console("ls /trash")
            check(f"{d['id']}-wt_trash.adf" in trash, f"ls /trash: {trash}")
            check("wt_trash.adf" not in self.console("ls /images"), "still in /images")
            t = self.get("/api/trash").json()
            check(any(x["id"] == d["id"] for x in t["disks"]) and t["bytes"] >= 901120, f"trash list {t['count']} {t['bytes']}")
            check(not any(x["id"] == d["id"] for x in self.get("/api/disks").json()["disks"]), "a trashed disk listed")
            r = self.send("POST", f"/api/trash/disk/{d['id']}/restore")
            check(r.status_code == 200, f"restore {r.status_code} {r.text[:200]}")
            check("wt_trash.adf" in self.console("ls /images"), "not back in /images")
            check(f"{d['id']}-wt_trash.adf" not in self.console("ls /trash"), "still in /trash")
            g = self.get(f"/api/disks/{d['id']}").json()
            check(g["path"] == path and not g["missing"] and "trashed" not in g, f"restored {g}")
        finally:
            self.send("DELETE", f"/api/disks/{d['id']}?permanent=1")
        check("wt_trash.adf" not in self.console("ls /images"), "file left after a permanent delete")
        self.error_shape(self.get(f"/api/disks/{d['id']}"), 404, "not_found")
        return f"{d['id']}: /images -> /trash -> /images, then deleted"

    def W21(self):
        """a disk in the drive, or in the collection in the drive, can't be trashed; nor can system disks"""
        try:
            self.insert("filea")
            self.wait_drive(lambda x: x["set"] == "filea" and x["present"])
            fa = self.disk_by_path(TA)
            j = self.error_shape(self.send("DELETE", f"/api/disks/{fa['id']}"), 409, "in_drive")
            check("Eject it first" in j["message"], j["message"])
            self.restore_drive()  # dpaint, disk 1
            d2 = self.dpaint_disk2()
            j = self.error_shape(self.send("DELETE", f"/api/disks/{d2['id']}"), 409, "in_drive")
            check("part of the collection in the drive" in j["message"], j["message"])
            sy = self.disk_by_path("builtin:test_c.adf")
            self.error_shape(self.send("DELETE", f"/api/disks/{sy['id']}"), 409, "system")
            check(self.get(f"/api/disks/{fa['id']}").json().get("trashed") is None, "trashed anyway")
            return "in the drive, in its collection and system disks refused"
        finally:
            self.restore_drive()

    def W22(self):
        """the collection in the drive: renaming or reordering keeps the disk in; removing the disk ejects it"""
        a = self.disk_by_path("builtin:test_a.adf")["id"]
        b = self.disk_by_path("builtin:test_b.adf")["id"]
        self.drop_coll("wt keep")
        self.drop_coll("wt keep 2")
        c = self.new_coll("wt keep", [a, b])
        try:
            r = self.send("POST", f"/api/collections/{c['id']}/insert", {"disk": 1})
            check(r.status_code == 200, f"insert {r.status_code} {r.text[:200]}")
            self.wait_drive(lambda x: x["setId"] == c["id"] and x["present"] and x["disk"] == 1)
            self.send("PATCH", f"/api/collections/{c['id']}", {"name": "wt keep 2"})
            d = self.wait_drive(lambda x: x["set"] == "wt keep 2")
            check(d["present"] and d["disk"] == 1 and d["path"] == "builtin:test_a.adf", f"after rename {d}")
            self.send("PATCH", f"/api/collections/{c['id']}", {"disks": [b, a]})
            d = self.wait_drive(lambda x: x["disk"] == 2)
            check(d["present"] and d["path"] == "builtin:test_a.adf" and d["count"] == 2, f"after reorder {d}")
            self.send("PATCH", f"/api/collections/{c['id']}", {"disks": [b]})
            d = self.wait_drive(lambda x: not x["present"] and not x["set"])
            return "renamed: still disk 1; reordered: now disk 2, still in; disk removed: ejected"
        finally:
            self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")
            self.restore_drive()

    def W23(self):
        """disks.txt export and import: a round trip changes nothing; a new set becomes a collection"""
        r = self.get("/api/library/export")
        check(r.status_code == 200 and r.headers.get("Content-Type", "").startswith("text/plain"), f"export {r.status_code}")
        check("attachment" in r.headers.get("Content-Disposition", ""), "no download header")
        text = r.text
        sets = [l for l in text.splitlines() if l.strip() and not l.startswith("#")]
        check(any(l.startswith(self.dpaint_coll()["name"] + ",") for l in sets), f"export {sets}")
        j = self.send("POST", "/api/library/import", {"text": text}).json()
        check(j["collectionsUnchanged"] == len(sets) and j["collectionsAdded"] == 0 and j["collectionsUpdated"] == 0
              and j["disksAdded"] == 0, f"round trip {j}")
        self.drop_coll("wtimport")
        try:
            j = self.send("POST", "/api/library/import", {"text": "wtimport,builtin:test_c.adf,builtin:test_d.adf\nbad,nopath\n"}).json()
            check(j["collectionsAdded"] == 1 and len(j["warnings"]) >= 1, f"import {j}")
            c = self.coll_by_name("wtimport")
            check(c and c["count"] == 2, f"imported {c}")
            self.error_shape(self.send("POST", "/api/library/import", {"txt": "x"}), 400, "invalid")
            return f"{len(sets)} collections unchanged; wtimport added; {len(j['warnings'])} warning(s)"
        finally:
            self.drop_coll("wtimport")

    def W24(self):
        """the library state, stats and Trashcan page; trashing the collection in the drive ejects it"""
        ids = [p["id"] for p in self.get("/api/ui").json()["pages"]]
        check("trash" in ids, f"pages {ids}")
        lib = self.get("/api/state").json()["library"]
        for k in ("rev", "disks", "collections", "trash"):
            check(isinstance(lib.get(k), int), f"library state {lib}")
        st = self.get("/api/library/stats").json()
        check(st["saved"] and st["journal"]["bytes"] > 0 and st["disks"] == lib["disks"], f"stats {st}")
        a = self.disk_by_path("builtin:test_a.adf")["id"]
        self.drop_coll("wt trashme")
        c = self.new_coll("wt trashme", [a])
        try:
            self.send("POST", f"/api/collections/{c['id']}/insert")
            self.wait_drive(lambda x: x["setId"] == c["id"] and x["present"])
            j = self.send("DELETE", f"/api/collections/{c['id']}").json()
            check(j["ejected"], f"trash in the drive {j}")
            self.wait_drive(lambda x: not x["present"] and not x["set"])
            t = self.get("/api/trash").json()
            check(any(x["id"] == c["id"] for x in t["collections"]), "not in the Trashcan")
            self.error_shape(self.send("POST", f"/api/collections/{c['id']}/insert"), 404, "not_found")
            r = self.send("POST", f"/api/trash/coll/{c['id']}/restore")
            check(r.status_code == 200 and self.coll_by_name("wt trashme"), f"restore {r.status_code}")
            self.error_shape(self.send("POST", "/api/trash/tag/x/restore"), 404, "not_found")
            return f"library {lib}; journal {st['journal']['bytes']} bytes; collection trashed from the drive and back"
        finally:
            self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")
            self.restore_drive()


    # ------------------------------------------------------------ storage and the SD card
    def storage(self):
        r = self.get("/api/storage")
        check(r.status_code == 200, f"/api/storage {r.status_code}")
        return r.json()

    def need_card(self):
        sd = self.storage()["sd"]
        check(sd["mounted"], f"needs a mounted SD card: {sd}")
        return sd

    def wait_jobs(self, ids, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            jobs = {j["id"]: j for j in self.get("/api/jobs").json()["jobs"]}
            if all(i in jobs and jobs[i]["state"] not in ("queued", "running") for i in ids):
                return [jobs[i] for i in ids]
            time.sleep(0.5)
        raise Fail(f"jobs {ids} didn't finish in {timeout} s")

    def move(self, disk_id, to):
        r = self.send("POST", f"/api/disks/{disk_id}/move", {"to": to})
        check(r.status_code == 202, f"move {disk_id} to {to}: {r.status_code} {r.text[:200]}")
        j = self.wait_jobs([r.json()["job"]])[0]
        check(j["state"] == "done", f"move {disk_id} to {to}: {j}")
        return j

    def W25(self):
        """storage info: both volumes, targets, the sd and storage state, the files of /images, the page"""
        s = self.storage()
        i = s["internal"]
        check(i["totalB"] > 0 and i["usedB"] + i["freeB"] == i["totalB"], f"internal {i}")
        for k in ("present", "mounted", "ejected", "type", "fs", "totalB", "freeB", "mhz", "error", "root"):
            check(k in s["sd"], f"sd lacks {k}: {s['sd']}")
        check(s["targets"]["images"] in ("auto", "internal", "sd") and "imagesNow" in s["targets"], f"targets {s['targets']}")
        check(isinstance(s["orphans"], list) and isinstance(s["trashBytes"], int), f"storage {s}")
        st = self.get("/api/state").json()
        check("sd" in st and "storage" in st and "freeMB" in st["sd"], f"state lacks sd/storage: {list(st)}")
        f = self.get("/api/storage/internal/files?dir=/images/filea").json()
        names = {e["name"]: e for e in f["entries"]}
        check("test_a.adf" in names and names["test_a.adf"]["inLibrary"], f"/images/filea {list(names)}")
        root = self.get("/api/storage/internal/files").json()
        check(any(e["name"] == "db" and e["dir"] and e["system"] for e in root["entries"]), "no /db marked system")
        self.error_shape(self.get("/api/storage/internal/files?dir=/../db"), 400, "invalid")
        self.error_shape(self.get("/api/storage/nowhere/files"), 404, "not_found")
        self.error_shape(self.get("/api/storage/internal/files?dir=/nosuchdir"), 404, "not_found")
        r = self.get("/api/storage/internal/file?path=/disks.txt.imported")
        check(r.status_code == 200 and "attachment" in r.headers.get("Content-Disposition", ""), f"download {r.status_code}")
        pages = [p["id"] for p in self.get("/api/ui").json()["pages"]]
        check("storage" in pages, f"pages {pages}")
        sd = s["sd"]
        card = f"{sd['type']} {sd['name']}, {sd['fs']}, {sd['freeB'] / 1e9:.1f} GB free, {sd['mhz']} MHz" if sd["mounted"] else "no card"
        return f"internal {i['freeB'] // 1024} KB free; SD: {card}; /images/filea lists {len(names)} entries"

    def W26(self):
        """move a disk to the SD card and back: the CRC32 matches, the files follow, it inserts from the card"""
        self.need_card()
        d = self.disk_by_path(TA)
        crc = d["crc32"]
        check(crc, "the disk's checks haven't run yet")
        self.insert("gamea")
        self.wait_drive(lambda x: x["set"] == "gamea" and x["present"])
        moved = False
        try:
            j = self.move(d["id"], "sd")
            moved = True
            g = self.get(f"/api/disks/{d['id']}").json()
            check(g["path"].startswith("sd:/") and g["location"] == "sd" and g["crc32"] == crc and not g["missing"], f"on SD {g}")
            sdir = g["path"][3:g["path"].rindex("/")] or "/"
            f = {e["name"]: e for e in self.get(f"/api/storage/sd/files?dir={sdir}").json()["entries"]}
            name = g["path"].rsplit("/", 1)[1]
            check(name in f and f[name]["inLibrary"] == d["id"] and f[name]["bytes"] == 901120, f"SD files {list(f)}")
            left = self.get("/api/storage/internal/files?dir=/images/filea")  # the folder goes when it's empty
            check(left.status_code == 404 or "test_a.adf" not in {e["name"] for e in left.json()["entries"]},
                  "the original is still in /images/filea")
            self.insert("filea")
            x = self.wait_drive(lambda x: x["set"] == "filea" and x["present"])
            check(x["path"] == g["path"], f"inserted {x['path']}")
            self.insert("gamea")
            self.wait_drive(lambda x: x["set"] == "gamea" and x["present"])
            self.move(d["id"], "internal")
            moved = False
            b = self.get(f"/api/disks/{d['id']}").json()
            check(b["path"] == TA and b["crc32"] == crc and not b["missing"], f"back {b}")
            return f"{d['id']} -> {g['path']} -> {TA}, CRC32 {crc} both ways ({j['total']} bytes); inserted from the card"
        finally:
            if moved:
                self.insert("gamea")
                self.wait_drive(lambda x: x["set"] == "gamea")
                self.send("POST", f"/api/disks/{d['id']}/move", {"to": "internal"})
                time.sleep(3)
            self.restore_drive()

    def W27(self):
        """deleting a file: library files, the library's data and bad paths are refused"""
        j = self.error_shape(self.send("DELETE", f"/api/storage/internal/files?path={TA}"), 409, "in_library")
        check("Library" in j["message"], j["message"])
        self.error_shape(self.send("DELETE", "/api/storage/internal/files?path=/db/library.jsonl"), 409, "system")
        self.error_shape(self.send("DELETE", "/api/storage/internal/files?path=/images/../db"), 400, "invalid")
        self.error_shape(self.send("DELETE", "/api/storage/internal/files?path=/images/nosuch.adf"), 404, "not_found")
        check("test_a.adf" in self.console("ls /images/filea"), "the file went anyway")
        return "library file, /db, '..' and a missing file refused"

    def W28(self):
        """moves that are refused: the inserted disk, one of the collection in the drive, a system disk, nowhere to go"""
        self.need_card()
        try:
            self.insert("filea")
            self.wait_drive(lambda x: x["set"] == "filea" and x["present"])
            fa = self.disk_by_path(TA)
            j = self.error_shape(self.send("POST", f"/api/disks/{fa['id']}/move", {"to": "sd"}), 409, "in_drive")
            check("Eject it first" in j["message"], j["message"])
            self.restore_drive()  # dpaint, disk 1
            d2 = self.dpaint_disk2()
            self.error_shape(self.send("POST", f"/api/disks/{d2['id']}/move", {"to": "internal"}), 409, "in_drive")
            sy = self.disk_by_path("builtin:test_c.adf")
            self.error_shape(self.send("POST", f"/api/disks/{sy['id']}/move", {"to": "sd"}), 409, "system")
            self.error_shape(self.send("POST", f"/api/disks/{fa['id']}/move", {"to": "internal"}), 409, "conflict")
            self.error_shape(self.send("POST", f"/api/disks/{fa['id']}/move", {"to": "moon"}), 400, "invalid")
            check(self.get(f"/api/disks/{fa['id']}").json()["path"] == TA, "moved anyway")
            return "in the drive, in its collection, system, already there and a bad target refused"
        finally:
            self.restore_drive()

    def W29(self):
        """the card taken out (simulated) and back: state, missing disks, inserts refused; eject and mount"""
        self.need_card()
        d = self.disk_by_path(TB)
        self.insert("gamea")
        self.wait_drive(lambda x: x["set"] == "gamea" and x["present"])
        moved = False

        def sd_state(cond, timeout=10):
            end = time.time() + timeout
            while time.time() < end:
                s = self.get("/api/state").json()["sd"]
                if cond(s):
                    return s
                time.sleep(0.25)
            raise Fail(f"sd state never matched: {s}")

        try:
            self.move(d["id"], "sd")
            moved = True
            self.console("sd simulate remove")
            sd_state(lambda s: not s["mounted"] and not s["present"])
            g = self.get(f"/api/disks/{d['id']}").json()
            check(g["missing"], f"not missing with the card out: {g}")
            j = self.error_shape(self.send("POST", f"/api/disks/{d['id']}/insert"), 400, "invalid")
            check("SD card isn't in" in j["message"], j["message"])
            self.error_shape(self.send("POST", f"/api/disks/{d['id']}/move", {"to": "internal"}), 409, "storage")
            self.console("sd simulate off")
            sd_state(lambda s: s["mounted"])
            time.sleep(0.5)
            check(not self.get(f"/api/disks/{d['id']}").json()["missing"], "still missing with the card back")
            r = self.send("POST", "/api/storage/sd/eject")
            check(r.status_code == 200, f"eject {r.status_code} {r.text[:200]}")
            sd_state(lambda s: s["ejected"] and not s["mounted"])
            r = self.send("POST", "/api/storage/sd/mount")
            check(r.status_code == 200, f"mount {r.status_code} {r.text[:200]}")
            sd_state(lambda s: s["mounted"])
            self.move(d["id"], "internal")
            moved = False
            return "removal seen, disk missing, insert and move refused; back: found; Safely remove, then Use again"
        finally:
            self.console("sd simulate off")
            if moved:
                sd_state(lambda s: s["mounted"], 15)
                self.send("POST", "/api/storage/sd/mount")
                self.send("POST", f"/api/disks/{d['id']}/move", {"to": "internal"})
                time.sleep(3)
            self.restore_drive()


    # ------------------------------------------------------------ the catalogue
    def W30(self):
        """GET /api/catalogue: present, version 1, the known counts, attribution"""
        j = self.get("/api/catalogue").json()
        check(j["present"] and j["version"] == 1, f"catalogue {j}")
        want = {"records": 38846, "disks": 50843, "images": 18612, "publishers": 8933}
        check(all(j[k] == v for k, v in want.items()), f"counts {j}")
        check(j["crcOk"] is True, f"crcOk {j['crcOk']}")
        names = [a["name"] for a in j["attribution"]]
        check(names == ["LaunchBox Games Database", "TOSEC"] and all(a["url"].startswith("https://") for a in j["attribution"]),
              f"attribution {j['attribution']}")
        return f"{j['records']} titles, {j['disks']} disks, {j['bytes']} bytes, CRC good"

    def W31(self):
        """catalogue search: space harrier (both), svar pa tal, limit, bad queries"""
        r = self.get("/api/catalogue/search", params={"q": "space harrier"})
        check(r.status_code == 200, f"status {r.status_code}")
        v = r.json()
        names = [x["name"] for x in v]
        check("Space Harrier" in names and "Space Harrier: Return to the Fantasy Zone" in names, f"space harrier -> {names}")
        for x in v:
            check(set(x) == {"id", "name", "year", "publisher", "type", "disks"}, f"fields {x}")
        sv = self.get("/api/catalogue/search", params={"q": "svar pa tal"}).json()
        check(sv and sv[0]["id"] == "424712" and sv[0]["name"] == "Svar På Tal", f"svar pa tal -> {sv[:2]}")
        check(len(self.get("/api/catalogue/search", params={"q": "the", "limit": 3}).json()) == 3, "limit 3")
        check(len(self.get("/api/catalogue/search", params={"q": "the"}).json()) == 20, "default limit 20")
        self.error_shape(self.get("/api/catalogue/search", params={"q": ""}), 400, "bad_query")
        self.error_shape(self.get("/api/catalogue/search", params={"q": " !! "}), 400, "bad_query")
        self.error_shape(self.get("/api/catalogue/search", params={"q": "the", "limit": 51}), 400, "bad_limit")
        t0 = time.time()
        self.get("/api/catalogue/search", params={"q": "ing", "limit": 50})
        return f"{len(v)} for space harrier; svar pa tal -> 424712; limits and empty refused; 'ing' in {1000 * (time.time() - t0):.0f} ms"

    def W32(self):
        """catalogue lookup: the Deluxe Paint V v5.2 disks, a pack, unknown, a bad CRC"""
        for crc, n in (("62746b9f", 1), ("c826cbe4", 2), ("74bced4d", 3), ("3cb7b52f", 4)):
            v = self.get("/api/catalogue/lookup", params={"crc": crc}).json()
            check(v == [{"id": "deluxe-paint-v-v5-2", "name": "Deluxe Paint V v5.2", "disk": n, "of": 4}], f"{crc} -> {v}")
        check(len(self.get("/api/catalogue/lookup", params={"crc": "000EC473"}).json()) > 1, "pack 000ec473")
        check(self.get("/api/catalogue/lookup", params={"crc": "12345678"}).json() == [], "unknown CRC")
        self.error_shape(self.get("/api/catalogue/lookup", params={"crc": "xyz"}), 400, "bad_crc")
        self.error_shape(self.get("/api/catalogue/lookup", params={"crc": "c826cbe4f"}), 400, "bad_crc")
        return "disks 1-4 of 4, a pack (upper-case hex), [] and bad CRCs"

    def W33(self):
        """catalogue entry: Worms (images, regions, link), a slug, an all-digit slug, unknown"""
        w = self.get("/api/catalogue/entry/130819").json()
        check(w["name"] == "Worms" and w["year"] == 1995 and w["publisher"] == "Ocean Software" and w["type"] == "Game", f"worms {w}")
        check(len(w["disks"]) == 5 and {"crc": "6c46e96b", "disk": 2, "of": 2} in w["disks"], f"disks {w['disks']}")
        check(w["url"] == "https://en.wikipedia.org/wiki/Worms_(1995_video_game)", f"url {w['url']}")
        check(len(w["images"]) == 5 and all(i["url"] == "https://images.launchbox-app.com/" + i["file"] for i in w["images"]), "images")
        eu = [i for i in w["images"] if i["region"] == "EU"]
        check(eu and eu[0]["regionName"] == "Europe" and eu[0]["kind"] == "Disc", f"regions {w['images']}")
        check(any(i["regionName"] == "No region recorded" and i["region"] == "" for i in w["images"]), "no-region image")
        dp = self.get("/api/catalogue/entry/deluxe-paint-v-v5-2").json()
        check(dp["type"] == "Application" and dp["url"] is None and len(dp["disks"]) == 4, f"dpaint {dp}")
        check(self.get("/api/catalogue/entry/1941").json()["name"] == "1941", "all-digit slug")
        self.error_shape(self.get("/api/catalogue/entry/no-such-title"), 404, "not_found")
        return "Worms with 5 disks, 5 images and its link; slugs; unknown 404"

    def W34(self):
        """the library's catalogue links: a recognised disk, a collection's catalogueId, clearing and setting"""
        d2 = self.dpaint_disk2()
        g = self.get(f"/api/disks/{d2['id']}").json()
        check(g["catalogue"] and g["catalogue"]["id"] == "deluxe-paint-v-v5-2" and g["catalogue"]["disk"] == 2 and
              g["catalogue"]["of"] == 4 and g["catalogue"]["name"] == "Deluxe Paint V v5.2", f"recognised {g['catalogue']}")
        c = self.dpaint_coll()
        before = c["catalogueId"]  # the user's own choice: put back at the end
        try:
            r = self.send("PATCH", f"/api/collections/{c['id']}", {"catalogueId": "deluxe-paint-v-v5-2"})
            check(r.status_code == 200, f"PATCH {r.status_code} {r.text[:200]}")
            j = r.json()
            check(j["catalogueId"] == "deluxe-paint-v-v5-2" and j["catalogue"]["name"] == "Deluxe Paint V v5.2" and
                  j["catalogue"]["publisher"] == "Electronic Arts", f"collection {j.get('catalogue')}")
            self.error_shape(self.send("PATCH", f"/api/collections/{c['id']}", {"catalogueId": "no-such-title"}), 400, "invalid")
            self.error_shape(self.send("PATCH", f"/api/collections/{c['id']}", {"catalogueId": 5}), 400, "invalid")
            # Clearing a disk's link: none, candidates offered, not recognised again; then set by hand.
            r = self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": None})
            j = r.json()
            check(r.status_code == 200 and j["catalogue"] is None and j["catalogueNone"] and
                  [x["id"] for x in j["candidates"]] == ["deluxe-paint-v-v5-2"], f"cleared {r.status_code} {j}")
            time.sleep(3)
            check(self.get(f"/api/disks/{d2['id']}").json()["catalogue"] is None, "recognised again after clearing")
            self.error_shape(self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": {"id": "deluxe-paint-v-v5-2", "disk": 25}}), 400, "invalid")
            self.error_shape(self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": {"id": "nope", "disk": 1}}), 400, "invalid")
            self.error_shape(self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": "deluxe-paint-v-v5-2"}), 400, "invalid")
            r = self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": {"id": "deluxe-paint-v-v5-2", "disk": 2, "of": 4}})
            j = r.json()
            check(r.status_code == 200 and j["catalogue"]["name"] == "Deluxe Paint V v5.2" and not j["catalogueNone"], f"set {j}")
            return f"{d2['id']} recognised as disk 2 of 4; collection linked; cleared (stays cleared) and set again"
        finally:
            self.send("PATCH", f"/api/collections/{c['id']}", {"catalogueId": before})
            self.send("PATCH", f"/api/disks/{d2['id']}", {"catalogue": {"id": "deluxe-paint-v-v5-2", "disk": 2, "of": 4}})


    # ------------------------------------------------------------ uploads, blank disks, rescan, downloads
    def adf(self, name):
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "testdisks", name), "rb") as f:
            return f.read()

    def upload(self, data, name, **params):
        return self.s.post(self.base + "/api/disks/upload", params={"name": name, **params}, data=data,
                           headers={"X-ARD": "1", "Content-Type": "application/octet-stream"}, timeout=120)

    def purge(self, disk_id):
        self.send("DELETE", f"/api/disks/{disk_id}?permanent=1")

    def W35(self):
        """upload test_c.adf to internal and SD, download both byte-identical; the record; a catalogue choice"""
        data = self.adf("test_c.adf")
        sha = hashlib.sha1(data).hexdigest()
        crc = f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"
        made, out = [], []
        try:
            for loc in ("internal", "sd"):
                t0 = time.time()
                r = self.upload(data, "W35 test_c.adf", location=loc, allowDuplicate="1")
                dt = time.time() - t0
                check(r.status_code == 201, f"{loc}: {r.status_code} {r.text[:200]}")
                j = r.json()
                made.append(j["id"])
                check(j["location"] == loc and j["crc32"] == crc and j["sha1"] == sha and j["volume"] == "TEST_C" and
                      j["dos"] == "OFS" and j["bytes"] == 901120 and not j["hd"], f"{loc} record {j}")
                check(j["suggest"]["base"] == "W35 test c" or j["suggest"]["base"].startswith("W35"), f"suggest {j['suggest']}")
                g = self.s.get(self.base + f"/api/disks/{j['id']}/image", timeout=60)
                check(g.status_code == 200 and g.content == data, f"{loc}: download differs ({g.status_code}, {len(g.content)} bytes)")
                check('filename="W35 test_c.adf"' in g.headers.get("Content-Disposition", ""), f"disposition {g.headers.get('Content-Disposition')}")
                out.append(f"{loc} {len(data) / dt / 1048576:.2f} MB/s (write {j['writeMs']} ms)")
            r = self.upload(data, "W35 linked.adf", location="internal", allowDuplicate="1",
                            catalogueId="130819", catalogueDisk="1", catalogueOf="2")
            check(r.status_code == 201, f"linked: {r.status_code} {r.text[:200]}")
            j = r.json()
            made.append(j["id"])
            check(j["catalogue"]["id"] == "130819" and j["catalogue"]["disk"] == 1 and j["catalogue"]["of"] == 2 and
                  j["catalogue"]["name"] == "Worms" and j["title"] == "Worms", f"linked {j['catalogue']} title {j['title']!r}")
            self.error_shape(self.upload(data, "x.adf", catalogueId="no-such-title", catalogueDisk="1"), 400, "invalid")
            return "; ".join(out) + "; the catalogue choice is stored"
        finally:
            for i in made:
                self.purge(i)

    def W36(self):
        """upload: wrong sizes refused with a plain message (and the body read, so the answer arrives)"""
        for n in (0, 1000, 901119, 901121, 2 * 1024 * 1024):
            r = self.upload(b"\0" * n, "wrong.adf")
            j = self.error_shape(r, 400, "not_adf")
            check("880 KB" in j["message"], f"message {j['message']!r}")
        self.error_shape(self.upload(self.adf("test_c.adf"), "///"), 400, "invalid")
        self.error_shape(self.upload(self.adf("test_c.adf"), "a.adf", location="moon"), 409, "no_target")
        return "0 B, 1000 B, 901,119, 901,121, 2 MB refused; an empty name and a bad location too"

    def W37(self):
        """upload: a duplicate (same SHA-1) is refused with the disk's name, then allowDuplicate adds it"""
        data = self.adf("test_c.adf")
        made = []
        try:
            r = self.upload(data, "W37 first.adf", allowDuplicate="1")
            check(r.status_code == 201, f"first {r.status_code} {r.text[:200]}")
            first = r.json()
            made.append(first["id"])
            r = self.upload(data, "W37 again.adf")
            j = self.error_shape(r, 409, "duplicate")
            check(j["detail"]["id"] in (first["id"],) or j["detail"]["name"], f"detail {j}")
            r = self.upload(data, "W37 again.adf", allowDuplicate="1")
            check(r.status_code == 201, f"allowDuplicate {r.status_code} {r.text[:200]}")
            made.append(r.json()["id"])
            dups = self.get(f"/api/disks?crc32={first['crc32']}&bytes=901120").json()["disks"]
            check(len(dups) >= 2, f"crc32 lookup found {len(dups)}")
            return f"409 duplicate of {j['detail']['name']}; allowDuplicate=1 added {made[1]}"
        finally:
            for i in made:
                self.purge(i)

    def W38(self):
        """upload: file names made safe, collisions numbered"""
        data = self.adf("test_c.adf")
        made = []
        try:
            # On the SD card: the drive's own memory holds only a few images.
            sd = "sd:/amiga/images/"
            want = [('a/b\\c:d*e?f"g<h>|i,j.ADF', sd + "abcdefghij.adf", "abcdefghij"),
                    ("  W38   spaced  .adf", sd + "W38 spaced.adf", "W38 spaced"),
                    ("W38 spaced.adf", sd + "W38 spaced (2).adf", "W38 spaced"),
                    ("W38 packed.adz", sd + "W38 packed.adf", "W38 packed"),
                    ("x" * 200, sd + "x" * 116 + ".adf", "x" * 64)]
            for given, path, name in want:
                r = self.upload(data, given, location="sd", allowDuplicate="1")
                check(r.status_code == 201, f"{given!r}: {r.status_code} {r.text[:200]}")
                j = r.json()
                made.append(j["id"])
                check(j["path"] == path and j["name"] == name, f"{given!r} -> {j['path']!r} / {j['name']!r}")
            return f"{len(want)} names: forbidden characters dropped, spaces tidied, (2) on a collision, 120-byte limit"
        finally:
            for i in made:
                self.purge(i)

    def W39(self):
        """blank disk: DD FFS, the image's blocks, inserted: the drive reads its volume and free space"""
        r = self.send("POST", "/api/disks/blank", {"name": "W39 blank", "volume": "W39Saves", "fs": "FFS", "location": "internal"})
        check(r.status_code == 201, f"blank {r.status_code} {r.text[:200]}")
        j = r.json()
        try:
            check(j["volume"] == "W39Saves" and j["dos"] == "FFS" and j["bytes"] == 901120, f"record {j}")
            img = self.s.get(self.base + f"/api/disks/{j['id']}/image", timeout=60).content
            check(len(img) == 901120 and img[:4] == b"DOS\x01" and img[8:12] == b"\x00\x00\x03\x70", "boot block")
            root = img[880 * 512:881 * 512]
            check(root[432] == 8 and root[433:441] == b"W39Saves", "root block name")
            check(sum(int.from_bytes(root[i:i + 4], "big") for i in range(0, 512, 4)) & 0xFFFFFFFF == 0, "root checksum")
            check(self.send("POST", f"/api/disks/{j['id']}/insert").status_code == 200, "insert")
            d = {}
            for _ in range(40):
                time.sleep(0.25)
                d = self.get("/api/drive/dir").json()
                if d.get("present") and d.get("ok"):
                    break
            check(d.get("ok") and d["volume"] == "W39Saves" and d["dos"] == "FFS" and d["bitmapValid"] and
                  d["freeBlocks"] == 1756 and d["entries"] == [], f"drive dir {d}")
            self.error_shape(self.send("POST", "/api/disks/blank", {"name": "x", "volume": "a:b"}), 400, "invalid")
            self.error_shape(self.send("POST", "/api/disks/blank", {"name": "x", "fs": "FFS-DC"}), 400, "invalid")
            return f"{j['id']}: DOS\\1, root W39Saves, checksum good; in the drive: FFS, 1756 blocks free, no files"
        finally:
            self.send("POST", "/api/drive/eject")
            time.sleep(0.5)
            self.purge(j["id"])

    def put_file(self, vol, rel, data):
        return self.s.put(self.base + f"/api/storage/{vol}/file", params={"path": rel}, data=data,
                          headers={"X-ARD": "1", "Content-Type": "application/octet-stream"}, timeout=60)

    def scan(self):
        """POST /api/storage/rescan and wait for that scan's report."""
        r = self.send("POST", "/api/storage/rescan")
        check(r.status_code == 202, f"rescan {r.status_code} {r.text[:200]}")
        want = r.json()["id"]
        for _ in range(240):
            time.sleep(0.5)
            s = self.get("/api/storage/rescan").json()
            if s["id"] >= want and s["state"] in ("done", "cancelled"):
                return s
        raise Fail("the scan didn't finish in 2 minutes")

    def W40(self):
        """files copied onto the card: a folder becomes a collection (disk order), a loose file a disk; raw file writes"""
        c, d = bytearray(self.adf("test_c.adf")), bytearray(self.adf("test_d.adf"))
        c[-1], d[-1] = 0x40, 0x41  # not duplicates of the test copies
        folder = "/amiga/images/W40 Pair"
        files = [(f"{folder}/W40 Pair (1990)(Tester)(Disk 2 of 2).adf", bytes(d)),
                 (f"{folder}/W40 Pair (1990)(Tester)(Disk 1 of 2).adf", bytes(c)),
                 ("/amiga/images/W40 loose.adf", bytes(c[:-1]) + b"\x42"),
                 (f"{folder}/notes.adf", b"not a disk")]
        for rel, data in files:
            r = self.put_file("sd", rel, data)
            check(r.status_code == 201, f"PUT {rel}: {r.status_code} {r.text[:200]}")
        coll = None
        try:
            self.error_shape(self.put_file("sd", files[0][0], b"x"), 409, "exists")
            self.error_shape(self.put_file("internal", "/db/x", b"x"), 409, "system")
            s = self.scan()
            rep = s["report"]
            check(s["state"] == "done" and rep["added"] == 3, f"scan {s['message']} added {rep['added']}")
            by = {f["path"].rsplit("/", 1)[1]: f for f in rep["found"]}
            loose = by["W40 loose.adf"]
            check(loose["outcome"] == "added" and loose["collection"] is None, f"loose {loose}")
            check(by["notes.adf"]["outcome"] == "not_image", f"notes {by['notes.adf']}")
            check(rep["madeCollections"] == ["W40 Pair"], f"collections made {rep['madeCollections']}")
            coll = self.coll_by_name("W40 Pair")
            full = self.get(f"/api/collections/{coll['id']}").json()
            names = [x["name"] for x in full["diskList"]]
            check(names == ["W40 Pair (1990)(Tester)(Disk 1 of 2)", "W40 Pair (1990)(Tester)(Disk 2 of 2)"], f"order {names}")
            d1 = self.get(f"/api/disks/{full['disks'][0]}").json()
            check(d1["title"] == "W40 Pair" and d1["year"] == 1990 and d1["publisher"] == "Tester" and d1["volume"] == "TEST_C" and
                  d1["path"] == f"sd:{folder}/W40 Pair (1990)(Tester)(Disk 1 of 2).adf", f"disk 1 {d1}")
            again = self.scan()
            check(again["report"]["added"] == 0, f"a second scan added {again['report']['added']}")
            return f"{s['message']} Disks in order; a second scan adds nothing"
        finally:
            if coll:
                self.send("DELETE", f"/api/collections/{coll['id']}?permanent=1")
            for dk in self.get("/api/disks", params={"q": "W40"}).json()["disks"]:
                self.purge(dk["id"])
            self.send("DELETE", f"/api/storage/sd/files?path={requests.utils.quote(folder + '/notes.adf')}")
            time.sleep(1)
            self.send("DELETE", f"/api/storage/sd/files?path={requests.utils.quote(folder)}")

    def wait_path(self, disk_id, want, timeout=15):
        """The storage task moves files in its spare time: wait for the disk's path."""
        end = time.time() + timeout
        p = None
        while time.time() < end:
            p = self.get(f"/api/disks/{disk_id}").json()["path"]
            if p == want:
                return p
            time.sleep(0.5)
        raise Fail(f"{disk_id} is at {p}, expected {want}")

    def W41(self):
        """download of the disk in the drive: gw write T5 onto a blank disk, then download at once: the writes are in it"""
        if not self.gw:
            raise Fail("needs --gw \"<command that runs gw>\" (the Greaseweazle tools) and the emulator closed")
        r = self.send("POST", "/api/disks/blank", {"name": "W41 target", "volume": "W41", "location": "internal"})
        check(r.status_code == 201, f"blank {r.status_code}")
        j = r.json()
        try:
            check(self.send("POST", f"/api/disks/{j['id']}/insert").status_code == 200, "insert")
            time.sleep(2)
            src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "testdisks", "test_c.adf")
            p = subprocess.run(f'{self.gw} write --format amiga.amigados "{src}"', shell=True, capture_output=True, text=True, timeout=300)
            check(p.returncode == 0, f"gw write failed: {p.stdout[-300:]} {p.stderr[-300:]}")
            unsaved = self.get("/api/state").json().get("drive", {}).get("unsavedSectors")
            t0 = time.time()
            g = self.s.get(self.base + f"/api/disks/{j['id']}/image", timeout=60)
            dt = time.time() - t0
            check(g.headers.get("X-ARD-Source") == "drive", "not read from the drive's RAM copy")
            check(g.content == self.adf("test_c.adf"), "the download doesn't hold the written disk")
            return f"downloaded {len(g.content)} bytes in {dt:.1f} s from the drive's copy, {unsaved} sectors not yet saved to the file"
        finally:
            self.send("POST", "/api/drive/eject")
            time.sleep(1)
            self.send("POST", "/api/drive/sync")
            self.purge(j["id"])


    def W42(self):
        """the layout: images/<collection>/<file>; renamed, shared (copied), in the drive (waits), no collection (back to images/)"""
        data = bytearray(self.adf("test_c.adf"))
        data[-1] = 0x42
        r = self.upload(bytes(data), "W42 a.adf", location="sd", allowDuplicate="1")
        check(r.status_code == 201, f"upload {r.status_code} {r.text[:200]}")
        d = r.json()
        root = "sd:/amiga/images/"
        check(d["path"] == root + "W42 a.adf", f"a disk with no collection lives in images/: {d['path']}")
        colls, copies = [], []
        try:
            r = self.send("POST", "/api/collections", {"name": "W42 Set: one", "disks": [d["id"]]})
            check(r.status_code == 201, f"collection {r.status_code} {r.text[:200]}")
            c1 = r.json()
            colls.append(c1["id"])
            self.wait_path(d["id"], root + "W42 Set one/W42 a.adf")
            r = self.send("PATCH", f"/api/collections/{c1['id']}", {"name": "W42 Renamed"})
            check(r.status_code == 200, f"rename {r.status_code}")
            self.wait_path(d["id"], root + "W42 Renamed/W42 a.adf")
            gone = self.get("/api/storage/sd/files", params={"dir": "/amiga/images/W42 Set one"})
            check(gone.status_code == 404, "the old folder is still there")
            # A second collection gets a copy of its own.
            r = self.send("POST", "/api/collections", {"name": "W42 Other", "disks": [d["id"]]})
            check(r.status_code == 201, f"second collection {r.status_code} {r.text[:200]}")
            c2 = r.json()
            colls.append(c2["id"])
            check(c2["copied"] == 1 and c2["disks"][0] != d["id"], f"copied {c2.get('copied')} disks {c2['disks']}")
            copies.append(c2["disks"][0])
            self.wait_path(c2["disks"][0], root + "W42 Other/W42 a.adf")
            check(self.get(f"/api/disks/{d['id']}").json()["path"] == root + "W42 Renamed/W42 a.adf", "the original moved")
            # The collection in the drive keeps its files where they are until it's out.
            self.insert("W42 Renamed")
            self.wait_drive(lambda x: x["set"] == "W42 Renamed" and x["present"])
            self.send("PATCH", f"/api/collections/{c1['id']}", {"name": "W42 Inserted"})
            time.sleep(3)
            check(self.get(f"/api/disks/{d['id']}").json()["path"] == root + "W42 Renamed/W42 a.adf", "moved while in the drive")
            check(self.get("/api/state").json()["drive"]["present"], "the disk left the drive")
            self.send("POST", "/api/drive/eject")
            self.wait_path(d["id"], root + "W42 Inserted/W42 a.adf")
            # No collection: back to images/.
            self.send("DELETE", f"/api/collections/{c1['id']}?permanent=1")
            colls.remove(c1["id"])
            self.wait_path(d["id"], root + "W42 a.adf")
            return "into its folder, renamed with it, copied for a second collection, held while in the drive, back to images/"
        finally:
            self.send("POST", "/api/drive/eject")
            for c in colls:
                self.send("DELETE", f"/api/collections/{c}?permanent=1")
            for i in [d["id"], *copies]:
                self.purge(i)
            self.restore_drive()

    # ------------------------------------------------------------ RFID (simulated tags)
    def sim(self, uid):
        r = self.send("POST", "/api/rfid/sim", {"uid": uid})
        check(r.status_code == 200, f"sim {uid}: {r.status_code} {r.text[:200]}")

    def put_tag(self, uid, coll, disk=1, nickname=None):
        body = {"coll": coll, "disk": disk}
        if nickname is not None:
            body["nickname"] = nickname
        return self.send("PUT", f"/api/tags/{uid}", body)

    def rfid_ws(self):
        w = self.ws(timeout=1)
        json.loads(w.recv())
        w.send(json.dumps({"t": "sub", "topics": ["state", "rfid"]}))
        return w

    @staticmethod
    def ws_until(w, pred, timeout):
        """Reads messages until pred(message) is true; returns it, or None after the timeout."""
        end = time.time() + timeout
        while time.time() < end:
            try:
                m = json.loads(w.recv())
            except websocket.WebSocketTimeoutException:
                continue
            if pred(m):
                return m
        return None

    def W43(self):
        """RFID: a known tag (simulated) puts its collection in at its disk; taken away, it ejects after rfid.removeMs"""
        uid = "0A0B0C0D"
        two = self.coll_by_name("twodisk")
        check(two and two["count"] == 2, "no collection twodisk with 2 disks")
        self.send("POST", "/api/drive/eject")
        w = self.rfid_ws()
        try:
            r = self.put_tag(uid, two["id"], 2)
            check(r.status_code == 200, f"put tag {r.status_code} {r.text[:200]}")
            t0 = time.time()
            self.sim(uid)
            m = self.ws_until(w, lambda m: m["t"] == "rfid" and m.get("event") == "arrived" and m.get("uid") == uid, 3)
            check(m and m.get("coll") == two["id"] and m.get("disk") == 2, f"rfid arrived message {m}")
            self.wait_drive(lambda d: d["set"] == "twodisk" and d["disk"] == 2 and d["present"], timeout=8)
            t_in = time.time() - t0
            st = self.get("/api/rfid").json()
            p = st["present"]
            check(p and p["uid"] == uid and p["sim"] and p["mapped"] and p["mapped"]["disk"] == 2, f"rfid state {st}")
            t1 = time.time()
            self.sim(None)
            m = self.ws_until(w, lambda m: m["t"] == "rfid" and m.get("event") == "left", 4)
            check(m and m["uid"] == uid, f"no left message: {m}")
            self.wait_drive(lambda d: not d["present"] and not d["set"], timeout=4)
            t_out = time.time() - t1
            check(t_out >= 1.3, f"ejected after only {t_out:.1f} s (rfid.removeMs is 1.5 s)")
            tag = next(x for x in self.get("/api/tags").json()["tags"] if x["uid"] == uid)
            clock = self.get("/api/info").json()["timeValid"]
            check(tag["lastSeen"] or not clock, f"lastSeen not saved: {tag}")
            return (f"in after {t_in:.1f} s (disk 2 of twodisk), ejected {t_out:.1f} s after the tag left; "
                    f"lastSeen {tag['lastSeen'] or '(clock not set)'}")
        finally:
            w.close()
            self.sim(None)
            self.send("DELETE", f"/api/tags/{uid}")
            time.sleep(2)
            self.restore_drive()

    def W44(self):
        """RFID: an unknown tag gives an rfid message with unknown, and changes nothing in the drive"""
        uid = "0E0E0E0E0E0E0E"
        self.send("DELETE", f"/api/tags/{uid}")
        self.insert("gamea")
        self.wait_drive(lambda d: d["set"] == "gamea" and d["present"])
        w = self.rfid_ws()
        try:
            self.sim(uid)
            m = self.ws_until(w, lambda m: m["t"] == "rfid" and "unknown" in m, 3)
            check(m and m["unknown"] == uid, f"no unknown message: {m}")
            st = self.get("/api/rfid").json()
            check(st["present"] and st["present"]["uid"] == uid and st["present"]["mapped"] is None, f"rfid state {st}")
            check(st["present"]["bytes"] == 7, "7-byte UID")
            self.sim(None)
            time.sleep(2.5)
            d = self.drive_state()
            check(d["set"] == "gamea" and d["present"], f"the drive changed: {d}")
            j = self.error_shape(self.send("POST", "/api/rfid/sim", {"uid": "12345"}), 400, "invalid")
            check("8, 14 or 20 hex digits" in j["message"], j["message"])
            return "rfid message {unknown: 0E0E0E0E0E0E0E}; gamea stayed in; a bad simulated UID refused"
        finally:
            w.close()
            self.sim(None)
            self.restore_drive()

    def W45(self):
        """RFID: tag create/change/forget with plain validation errors; a shrinking collection moves its tags"""
        uid = "0C0C0C0C"
        a = self.disk_by_path("builtin:test_a.adf")["id"]
        b = self.disk_by_path("builtin:test_b.adf")["id"]
        self.drop_coll("wt tags")
        c = self.new_coll("wt tags", [a, b])
        try:
            j = self.error_shape(self.put_tag("XYZ", c["id"]), 400, "invalid")
            check("hex digits" in j["message"], j["message"])
            self.error_shape(self.put_tag("0C0C0C0C0C0C", c["id"]), 400, "invalid")  # 6 bytes
            j = self.error_shape(self.send("PUT", f"/api/tags/{uid}", {"disk": 1}), 400, "invalid")
            check("Choose the collection" in j["message"], j["message"])
            j = self.error_shape(self.put_tag(uid, "c9999"), 400, "invalid")
            check("no collection" in j["message"], j["message"])
            j = self.error_shape(self.put_tag(uid, c["id"], 3), 400, "invalid")
            check("it has 2 disks" in j["message"], j["message"])
            j = self.error_shape(self.put_tag(uid, c["id"], 1, "x" * 41), 400, "invalid")
            check("40 characters" in j["message"], j["message"])
            r = self.put_tag(uid.lower(), c["id"], 2)
            check(r.status_code == 200, f"put {r.status_code} {r.text[:200]}")
            t = r.json()["tag"]
            check(t["uid"] == uid and t["disk"] == 2 and t["nickname"] == "wt tags disk 2" and t["of"] == 2, f"tag {t}")
            r = self.put_tag(uid, "wt tags", 1, "My floppy")  # by name, and a nickname
            check(r.status_code == 200 and r.json()["tag"]["nickname"] == "My floppy", f"change {r.text[:200]}")
            self.put_tag(uid, c["id"], 2, "My floppy")
            tags = self.get("/api/tags", params={"coll": c["id"]}).json()["tags"]
            check(len(tags) == 1 and tags[0]["uid"] == uid, f"?coll= {tags}")
            # The collection loses disk 2: the tag moves to disk 1.
            r = self.send("PATCH", f"/api/collections/{c['id']}", {"disks": [a]})
            check(r.status_code == 200, f"patch {r.status_code} {r.text[:200]}")
            tags = self.get("/api/tags", params={"coll": c["id"]}).json()["tags"]
            check(tags[0]["disk"] == 1, f"not clamped: {tags}")
            r = self.send("DELETE", f"/api/tags/{uid}")
            check(r.status_code == 200, f"forget {r.status_code}")
            self.error_shape(self.send("DELETE", f"/api/tags/{uid}"), 404, "not_found")
            check(not self.get("/api/tags", params={"coll": c["id"]}).json()["tags"], "still listed")
            # Deleting a collection for good deletes its tags.
            self.put_tag(uid, c["id"], 1)
            self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")
            check(all(x["uid"] != uid for x in self.get("/api/tags").json()["tags"]), "the tag outlived its collection")
            return "validation (UID, collection, disk, nickname), default nickname, by name, ?coll=, clamped 2 -> 1, forget, purge"
        finally:
            self.send("DELETE", f"/api/tags/{uid}")
            self.drop_coll("wt tags")

    def W46(self):
        """RFID: onLeave=keep keeps the disk; onArrive=nothing inserts nothing; a tag leaving doesn't eject a disk put in another way"""
        uid = "0D0D0D0D"
        ga = self.coll_by_name("gamea")
        check(ga, "no collection gamea")
        try:
            check(self.put_tag(uid, ga["id"]).status_code == 200, "put tag")
            self.send("POST", "/api/drive/eject")
            check(self.send("PATCH", "/api/settings", {"rfid.onLeave": "keep"}).status_code == 200, "onLeave")
            self.sim(uid)
            self.wait_drive(lambda d: d["set"] == "gamea" and d["present"])
            self.sim(None)
            time.sleep(2.5)
            check(self.drive_state()["set"] == "gamea", "ejected with onLeave=keep")
            self.send("PATCH", "/api/settings", {"rfid.onLeave": "eject"})
            # A disk inserted from the web isn't ejected by the tag leaving.
            self.sim(uid)  # gamea is already in: the tag takes it over
            time.sleep(1)
            self.insert("gameb")
            self.wait_drive(lambda d: d["set"] == "gameb" and d["present"])
            self.sim(None)
            time.sleep(2.5)
            check(self.drive_state()["set"] == "gameb", "a tag leaving ejected a disk the web put in")
            self.send("POST", "/api/drive/eject")
            check(self.send("PATCH", "/api/settings", {"rfid.onArrive": "nothing"}).status_code == 200, "onArrive")
            self.sim(uid)
            time.sleep(2.5)
            d = self.drive_state()
            check(not d["present"] and not d["set"], f"onArrive=nothing inserted {d}")
            return "kept with onLeave=keep; gameb (from the web) stayed when the tag left; nothing inserted with onArrive=nothing"
        finally:
            self.sim(None)
            self.send("PATCH", "/api/settings", {"rfid.onLeave": "eject", "rfid.onArrive": "insert"})
            self.send("DELETE", f"/api/tags/{uid}")
            time.sleep(2)
            self.restore_drive()


    # ------------------------------------------------------------ labels (tools/fake_openai.py, started here)
    def fake(self):
        """Starts the pretend OpenAI server (once) and points the drive at it. The drive must not hold a
        real API key: it would be sent to the pretend server."""
        if not getattr(self, "_fake", None):
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import fake_openai
            import threading
            from http.server import ThreadingHTTPServer
            fake_openai.JPEG_B64 = __import__("base64").b64encode(fake_openai.make_jpeg(900_000)).decode()
            self.fake_jpeg = __import__("base64").b64decode(fake_openai.JPEG_B64)
            self.fake_thumb = fake_openai.make_jpeg(0)
            srv = ThreadingHTTPServer(("0.0.0.0", self.fake_port), fake_openai.Handler)
            threading.Thread(target=srv.serve_forever, daemon=True).start()
            fake_openai.Handler.log_message = lambda *a: None
            self._fake = fake_openai
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:  # this PC's address towards the drive
                u.connect((self.host, 80))
                self.fake_ip = u.getsockname()[0]
        st = self.get("/api/labels/status").json()
        if st["keySet"] and not getattr(self, "_fakeKey", False):
            raise Fail("the drive holds an OpenAI API key: these checks would send it to the pretend server. "
                       "Clear it (Settings → Labels) and run them again")
        r = self.send("PATCH", "/api/settings", {"labels.key": "sk-fake-webtest", "labels.endpoint": f"http://{self.fake_ip}:{self.fake_port}/v1/images",
                                                 "labels.refs": True})
        check(r.status_code == 200, f"settings {r.status_code} {r.text[:200]}")
        self._fakeKey = True
        self.fake_mode("ok", 2)
        return self._fake

    def fake_mode(self, mode, delay=2):
        with self._fake.LOCK:
            self._fake.STATE["mode"], self._fake.STATE["delay"] = mode, delay
            self._fake.STATE["requests"] = []

    def fake_requests(self):
        with self._fake.LOCK:
            return list(self._fake.STATE["requests"])

    def unfake(self):
        if getattr(self, "_fakeKey", False):
            self.send("PATCH", "/api/settings", {"labels.key": "", "labels.endpoint": None, "labels.refs": None})
            self._fakeKey = False

    def label_job(self, coll, body=None, timeout=60):
        r = self.send("POST", f"/api/labels/{coll}/generate", body or {})
        check(r.status_code == 202, f"generate {r.status_code} {r.text[:200]}")
        job = r.json()["jobId"]
        end = time.time() + timeout
        while time.time() < end:
            j = self.get("/api/labels/status").json().get("job") or {}
            if j.get("id") == job and j.get("state") != "running":
                return j
            time.sleep(0.5)
        raise Fail(f"label job {job} didn't end in {timeout} s")

    def label_coll(self, name, catalogue_id=None):
        """A collection of one blank disk on the SD card, optionally linked to a catalogue title."""
        r = self.send("POST", "/api/disks/blank", {"name": f"{name} disk", "volume": "LBL", "location": "sd"})
        check(r.status_code == 201, f"blank {r.status_code} {r.text[:200]}")
        d = r.json()
        body = {"name": name, "disks": [d["id"]]}
        if catalogue_id:
            body["catalogueId"] = catalogue_id
        r = self.send("POST", "/api/collections", body)
        check(r.status_code == 201, f"collection {r.status_code} {r.text[:200]}")
        return d["id"], r.json()["id"]

    def drop_label_coll(self, disk_id, coll_id):
        if coll_id:
            self.send("DELETE", f"/api/collections/{coll_id}?permanent=1")
        if disk_id:
            self.purge(disk_id)

    def sd_files(self, rel):
        r = self.get("/api/storage/sd/files", params={"dir": rel})
        return [] if r.status_code == 404 else [f["name"] for f in r.json().get("files", r.json().get("entries", []))]

    def dpaint_catalogue(self):
        dp = self.dpaint_coll()
        p = self.get(f"/api/labels/{dp['id']}/prompt").json()
        check(p.get("catalogueId"), "dpaint has no catalogue title (is the catalogue flashed?)")
        return dp, p

    def W47(self):
        """labels: generate (pretend OpenAI) -> candidate -> accept -> the label (ETag, 304) in labels/<folder>/; JPEG asked;
        reference images as input images with a catalogue title, none with labels.refs off"""
        self.fake()
        cat = self.ART_TITLE
        disk = coll = None
        try:
            disk, coll = self.label_coll("W47 Label", cat)
            j = self.label_job(coll)
            check(j["state"] == "done", f"job {j}")
            reqs = self.fake_requests()
            check(len(reqs) == 1, f"{len(reqs)} requests")
            q = reqs[0]
            b = q["body"]
            check(q["path"] == "/v1/images/edits" and q["auth"], f"path {q['path']} auth {q['auth']}")
            check(b["output_format"] == "jpeg" and b["size"] == "1504x1696" and b["n"] == 1 and b["background"] == "opaque" and
                  b["output_compression"] == 92 and b["quality"] == "high", f"request {({k: v for k, v in b.items() if k != 'prompt'})}")
            imgs = [i["image_url"] for i in b.get("images", [])]
            check(1 <= len(imgs) <= 4 and all(u.startswith("https://images.launchbox-app.com/") for u in imgs), f"images {imgs}")
            refs = [r["url"] for r in self.get(f"/api/labels/{coll}/prompt").json()["references"]]
            check(imgs == refs, f"not the references the prompt shows, in order: {imgs} {refs}")
            check("Title: " in b["prompt"] and "63.5 mm wide" in b["prompt"] and "The attached reference images" in b["prompt"], "prompt")
            check("sk-fake" not in json.dumps(b), "the key is in the body")
            c = self.get(f"/api/labels/{coll}?candidate=1")
            check(c.status_code == 200 and c.content == self.fake_jpeg, f"candidate {c.status_code} {len(c.content)} bytes")
            r = self.send("POST", f"/api/labels/{coll}/accept")
            check(r.status_code == 200, f"accept {r.status_code} {r.text[:200]}")
            g = self.get(f"/api/labels/{coll}")
            check(g.status_code == 200 and g.headers["Content-Type"] == "image/jpeg" and g.content == self.fake_jpeg, f"label {g.status_code}")
            etag = g.headers.get("ETag")
            check(etag, "no ETag")
            check(self.get(f"/api/labels/{coll}", headers={"If-None-Match": etag}).status_code == 304, "no 304")
            t = self.s.put(self.base + f"/api/labels/{coll}", params={"thumb": "1"}, data=self.fake_thumb,
                           headers={"X-ARD": "1", "Content-Type": "image/jpeg"}, timeout=60)
            check(t.status_code == 200, f"thumb {t.status_code} {t.text[:200]}")
            names = self.sd_files("/amiga/labels/W47 Label")
            check("W47 Label-label.jpg" in names and "W47 Label-thumb.jpg" in names, f"files {names}")
            cl = self.get(f"/api/collections/{coll}").json()
            check(cl["label"] is True and cl["labelEtag"], f"collection {cl.get('label')} {cl.get('labelEtag')}")
            check(self.get(f"/api/labels/{coll}?thumb=1").content == self.fake_thumb, "thumbnail")
            # labels.refs off: the text-only endpoint, no images.
            self.fake_mode("ok", 1)
            self.send("PATCH", "/api/settings", {"labels.refs": False})
            j = self.label_job(coll)
            q = self.fake_requests()[0]
            check(j["state"] == "done" and q["path"] == "/v1/images/generations" and not q["body"].get("images") and
                  "reference images" not in q["body"]["prompt"], f"refs off: {q['path']} {len(q['body'].get('images') or [])}")
            check(self.send("POST", f"/api/labels/{coll}/discard").status_code == 200, "discard")
            check(self.get(f"/api/labels/{coll}?candidate=1").status_code == 404, "candidate still there")
            return f"{len(imgs)} reference images to /edits, none to /generations with refs off; {len(self.fake_jpeg)} byte JPEG kept, ETag {etag}"
        finally:
            self.drop_label_coll(disk, coll)
            time.sleep(1)
            check(not self.sd_files("/amiga/labels/W47 Label"), "the label folder stays after the collection is deleted")
            self.unfake()

    def W48(self):
        """labels: each OpenAI error has its plain message; a reference-fetch error retries once without references, with a notice"""
        self.fake()
        cat = self.ART_TITLE
        disk = coll = None
        want = {"401": "didn't accept the API key", "403": "must be verified", "429": "reached a limit",
                "moderation": "refused this picture", "500": "had a problem", "garbage": "didn't hold a JPEG"}
        try:
            disk, coll = self.label_coll("W48 Label", cat)
            seen = []
            for mode, text in want.items():
                self.fake_mode(mode, 0.5)
                j = self.label_job(coll)
                check(j["state"] == "failed" and text in j["msg"], f"{mode}: {j}")
                seen.append(mode)
            self.fake_mode("reffetch", 0.5)
            j = self.label_job(coll)
            reqs = self.fake_requests()
            check(j["state"] == "done", f"reffetch {j}")
            check([r["path"] for r in reqs] == ["/v1/images/edits", "/v1/images/generations"], f"paths {[r['path'] for r in reqs]}")
            check("reference images" not in reqs[1]["body"]["prompt"], "the retry still mentions the references")
            self.send("POST", f"/api/labels/{coll}/discard")
            # The notice comes with the job's end (WebSocket); the status shows the outcome only.
            return f"plain messages for {', '.join(seen)}; reffetch retried without references"
        finally:
            self.drop_label_coll(disk, coll)
            self.unfake()

    def W49(self):
        """labels: cancel while OpenAI draws: the job stops, nothing is kept"""
        self.fake()
        disk = coll = None
        try:
            disk, coll = self.label_coll("W49 Label")
            self.fake_mode("ok", 20)
            r = self.send("POST", f"/api/labels/{coll}/generate", {})
            check(r.status_code == 202, f"generate {r.status_code}")
            job = r.json()["jobId"]
            time.sleep(4)
            st = self.get("/api/labels/status").json()
            check(st["busy"] and st["job"]["stage"] == "drawing", f"not drawing: {st['job']}")
            check(self.send("POST", f"/api/labels/{coll}/generate", {}).status_code == 409, "a second job started")
            t0 = time.time()
            check(self.send("POST", "/api/labels/cancel").status_code == 200, "cancel")
            while time.time() - t0 < 5:
                j = self.get("/api/labels/status").json()["job"]
                if j["id"] == job and j["state"] != "running":
                    break
                time.sleep(0.2)
            check(j["state"] == "cancelled", f"after cancel: {j}")
            check(self.get(f"/api/labels/{coll}?candidate=1").status_code == 404, "a candidate was kept")
            check(self.send("POST", "/api/labels/cancel").status_code == 409, "cancel with nothing running")
            return f"stopped {time.time() - t0:.1f} s after cancel"
        finally:
            self.drop_label_coll(disk, coll)
            self.unfake()

    def W50(self):
        """labels: the prompt: dpaint (4 disks) says "4 disks"; a one-disk collection says nothing about disks; references"""
        dp, p = self.dpaint_catalogue()
        check("The original came on 4 disks." in p["contentSection"] and '"4 disks" small' in p["contentSection"], "4 disks")
        check(p["prompt"].startswith("Create the artwork for a printed adhesive label") and "[Describe the label here" not in p["prompt"], "brief")
        check(p["prompt"] == p["before"] + p["contentSection"].rstrip("\n") + p["after"] or
              p["prompt"] == p["before"] + p["contentSection"].rstrip("\n") + p["after"] + "\n", "before + content + after")
        refs = p["references"]
        check(len(refs) <= 4 and all(r["url"] in p["contentSection"] for r in refs), "the references are listed in the prompt")
        check(p["fields"]["of"] == 4 and p["fields"]["title"], f"fields {p['fields']}")
        disk = coll = None
        try:
            disk, coll = self.label_coll("W50 Single")
            q = self.get(f"/api/labels/{coll}/prompt").json()
            check("disks" not in q["contentSection"] and "disks" not in q["generateSection"], "a one-disk label mentions disks")
            check('- Back flap: "W50 Single"' in q["contentSection"], "back flap without publisher/year: the name")
            check(self.get("/api/labels/c99999/prompt").status_code == 404, "unknown collection")
            return f"dpaint: {p['fields']['title']} ({p['fields'].get('publisher')}, {p['fields'].get('year')}), {len(refs)} references"
        finally:
            self.drop_label_coll(disk, coll)

    def W51(self):
        """labels: upload label + thumbnail; a rename moves labels/<folder>/ with it; a PNG copied into labels/<folder>/ is taken; delete"""
        disk = coll = None
        jpeg = self.fake_thumb if getattr(self, "fake_thumb", None) else None
        if not jpeg:
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import fake_openai
            jpeg = self.fake_thumb = fake_openai.make_jpeg(0)
        png = (b"\x89PNG\r\n\x1a\n" + self.png_chunk(b"IHDR", bytes([0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0, 0])) +
               self.png_chunk(b"IDAT", zlib.compress(b"\x00\xff\x88\x00")) + self.png_chunk(b"IEND", b""))
        put = lambda c, data, ctype, **p: self.s.put(self.base + f"/api/labels/{c}", params=p, data=data,
                                                     headers={"X-ARD": "1", "Content-Type": ctype}, timeout=60)
        try:
            disk, coll = self.label_coll("W51 Label")
            check(put(coll, b"GIF89a....", "image/jpeg").status_code == 415, "not a picture accepted")
            check(put(coll, jpeg, "image/jpeg", thumb="1").status_code == 409, "a thumbnail without a label accepted")
            check(put(coll, jpeg, "image/jpeg").status_code == 200, "upload")
            check(put(coll, jpeg, "image/jpeg", thumb="1").status_code == 200, "thumbnail")
            check(set(self.sd_files("/amiga/labels/W51 Label")) >= {"W51 Label-label.jpg", "W51 Label-thumb.jpg"}, "files")
            check(self.send("PATCH", f"/api/collections/{coll}", {"name": "W51 Renamed"}).status_code == 200, "rename")
            end = time.time() + 15
            while time.time() < end and "W51 Renamed-label.jpg" not in self.sd_files("/amiga/labels/W51 Renamed"):
                time.sleep(0.5)
            names = self.sd_files("/amiga/labels/W51 Renamed")
            check({"W51 Renamed-label.jpg", "W51 Renamed-thumb.jpg"} <= set(names), f"after the rename: {names}")
            check(not self.sd_files("/amiga/labels/W51 Label"), "the old folder stays")
            check(self.get(f"/api/labels/{coll}").content == jpeg, "the label after the move")
            check(self.send("DELETE", f"/api/labels/{coll}").status_code == 200, "delete")
            check(self.get(f"/api/labels/{coll}").status_code == 404 and not self.sd_files("/amiga/labels/W51 Renamed"), "deleted")
            # A PNG copied in on a PC becomes the label on the next scan.
            check(self.put_file("sd", "/amiga/labels/W51 Renamed/scan.png", png).status_code == 201, "copy the PNG in")
            self.scan()
            end = time.time() + 15
            while time.time() < end and not self.get(f"/api/collections/{coll}").json()["label"]:
                time.sleep(0.5)
            g = self.get(f"/api/labels/{coll}")
            check(g.status_code == 200 and g.headers["Content-Type"] == "image/png" and g.content == png, f"PNG label {g.status_code}")
            check("W51 Renamed-label.png" in self.sd_files("/amiga/labels/W51 Renamed"), "renamed to <folder>-label.png")
            check(self.get(f"/api/labels/{coll}?thumb=1").status_code == 404, "a thumbnail out of nowhere")
            return "upload, thumbnail, moved with the rename, deleted, a PNG copied in taken as it is"
        finally:
            self.drop_label_coll(disk, coll)

    # ------------------------------------------------------------ front panel
    TOUCH_KEYS = ("touch.calCycles", "touch.thresh", "touch.calThresh", "touch.quality", "touch.hold", "touch.enabled", "touch.lockMs",
                  "touch.tapMs")

    def touch_save(self):
        return {k: self.setting(k)["value"] for k in self.TOUCH_KEYS}

    def patch(self, values):
        r = self.send("PATCH", "/api/settings", values)
        check(r.status_code == 200, f"PATCH {values}: {r.status_code} {r.text[:200]}")

    def touch(self):
        r = self.get("/api/touch")
        check(r.status_code == 200, f"GET /api/touch {r.status_code}")
        return r.json()

    def touch_sim(self, delta, noise=0, ms=0):
        body = {"delta": delta, "noise": noise}
        if ms:
            body["ms"] = ms
        r = self.send("POST", "/api/touch/sim", body)
        check(r.status_code == 200, f"touch sim {body}: {r.status_code} {r.text[:200]}")

    def tap(self, ms=200, delta=500):
        """A simulated touch of exactly ms (the drive times it), and long enough after for it to end."""
        self.touch_sim(delta, ms=ms)
        time.sleep(ms / 1000 + 0.4)

    def touch_done(self, before):
        self.send("POST", "/api/touch/sim", {"delta": None})
        self.send("POST", "/api/touch/calibrate", {"step": "cancel"})
        self.send("POST", "/api/touch/test", {"on": False})
        self.patch(before)
        time.sleep(2)  # a disk change under way
        self.restore_drive()

    def two_disks(self):
        self.insert("twodisk", 1)
        self.wait_drive(lambda d: d["set"] == "twodisk" and d["disk"] == 1 and d["present"])

    def disk_stays(self, disk, why, wait=2.5):
        time.sleep(wait)
        d = self.drive_state()
        check(d["present"] and d["set"] == "twodisk" and d["disk"] == disk, f"{why}: {d['set']} disk {d['disk']}, present {d['present']}")

    def W56(self):
        """touch logo: nothing uncalibrated; a tap is the next disk; a brush is nothing; a hold does what touch.hold says"""
        before = self.touch_save()
        try:
            self.patch({"touch.thresh": 0, "touch.hold": "nothing", "touch.enabled": True, "touch.tapMs": 80})
            self.two_disks()
            check(not self.touch()["calibrated"], "calibrated with touch.thresh 0")
            self.tap()
            self.disk_stays(1, "uncalibrated, a tap changed the disk")
            self.patch({"touch.thresh": 200})
            time.sleep(0.5)
            t = self.touch()
            check(t["calibrated"] and t["thresh"] == 200 and t["release"] == 140, f"state {t}")
            self.tap()
            self.wait_drive(lambda d: d["disk"] == 2 and d["present"])
            check(self.touch()["last"]["kind"] == "tap", "last isn't a tap")
            self.tap(50)
            self.disk_stays(2, "a 50 ms brush changed the disk")
            self.tap(1700)
            check(self.touch()["last"]["kind"] == "hold", "last isn't a hold")
            self.disk_stays(2, "a hold changed something with touch.hold=nothing")
            self.patch({"touch.enabled": False})
            self.tap()
            self.disk_stays(2, "turned off, a tap changed the disk")
            self.patch({"touch.enabled": True, "touch.hold": "eject"})
            self.tap(1700)
            self.wait_drive(lambda d: not d["present"] and not d["set"])
            return "uncalibrated ignored; 200 ms: next disk; 50 ms: nothing; 1.7 s: nothing, then eject with touch.hold=eject; off: nothing"
        finally:
            self.touch_done(before)

    def W57(self):
        """touch logo: ignored while a tag arrives (until touch.lockMs); test mode reports and does nothing; the fast watch"""
        before = self.touch_save()
        uid = "0F0F0F0F"
        w = None
        try:
            self.patch({"touch.thresh": 200, "touch.hold": "nothing", "touch.enabled": True, "touch.lockMs": 3000})
            self.two_disks()
            w = self.rfid_ws()
            self.sim(uid)  # an unknown tag: it locks the logo out and changes nothing
            check(self.ws_until(w, lambda m: m["t"] == "rfid" and m.get("event") == "arrived", 4), "the tag didn't arrive")
            self.tap()
            check(self.touch()["last"]["kind"] == "ignored", f"within lockMs: {self.touch()['last']}")
            self.disk_stays(1, "a touch just after a tag changed the disk", 1.5)
            time.sleep(1.5)
            self.tap()
            self.wait_drive(lambda d: d["disk"] == 2 and d["present"])
            self.sim(None)
            time.sleep(5)  # the tag leaves (1.5 s), and its lockout passes
            w.close()
            w = self.ws(timeout=1)
            json.loads(w.recv())
            w.send(json.dumps({"t": "sub", "topics": ["state", "toast"]}))
            r = self.send("POST", "/api/touch/test", {"on": True})
            check(r.status_code == 200 and self.touch()["test"], f"test mode {r.status_code}")
            at = self.touch()["last"]["at"]
            self.touch_sim(500, ms=200)
            m = self.ws_until(w, lambda m: m["t"] == "toast" and m["text"] == "Logo: tap", 4)
            check(m, "no toast 'Logo: tap'")
            last = self.touch()["last"]
            check(last["kind"] == "tap" and last["at"] != at, f"test mode didn't report the tap: {last}")
            self.disk_stays(2, "test mode changed the disk")

            def count(watch, seconds=2.0):
                self.touch_sim(50, noise=40)  # below the touch level, and always changing
                w.send(json.dumps({"t": "watch", "names": watch}))
                time.sleep(0.3)
                end = time.time() + 0.2
                while time.time() < end:
                    try:
                        w.recv()
                    except websocket.WebSocketTimeoutException:
                        break  # nothing left: unwatched updates can be more than a second apart
                n, end = 0, time.time() + seconds
                while time.time() < end:
                    try:
                        m = json.loads(w.recv())
                    except websocket.WebSocketTimeoutException:
                        continue
                    n += m["t"] == "state" and "touch" in m["d"]
                return n / seconds

            fast = count(["touch"])
            slow = count([])
            check(fast >= 6, f"watched, only {fast:.1f} touch updates a second")
            check(slow <= 1.5, f"not watched, {slow:.1f} touch updates a second")
            r = self.send("POST", "/api/touch/test", {"on": False})
            check(r.status_code == 200 and not self.touch()["test"], "test mode stays on")
            return (f"ignored for lockMs after a tag, then works; test mode: toast and state, disk unchanged; "
                    f"{fast:.1f} updates/s watched, {slow:.1f}/s not")
        finally:
            if w:
                w.close()
            self.sim(None)
            self.touch_done(before)

    def calibrate(self, step, timeout=8):
        r = self.send("POST", "/api/touch/calibrate", {"step": step})
        check(r.status_code == 200, f"calibrate {step}: {r.status_code} {r.text[:200]}")
        end = time.time() + timeout
        while time.time() < end:
            c = self.touch()["cal"]
            if c and c["step"] == step and c["progress"] >= 100 and (step == "idle" or c["result"]):
                return c["result"]
            time.sleep(0.25)
        raise Fail(f"calibration step {step} never finished: {self.touch()['cal']}")

    def W58(self):
        """touch logo calibration: a good signal saves its level; a weak one is refused in plain language"""
        before = self.touch_save()
        try:
            self.patch({"touch.thresh": 0, "touch.calThresh": 0, "touch.quality": 0})
            self.send("POST", "/api/touch/calibrate", {"step": "cancel"})
            j = self.error_shape(self.send("POST", "/api/touch/calibrate/save"), 400, "invalid")
            check("Calibrate first" in j["message"], j["message"])
            j = self.error_shape(self.send("POST", "/api/touch/calibrate", {"step": "touch"}), 400, "invalid")
            check("nothing touching" in j["message"], j["message"])
            self.touch_sim(0, noise=10)
            self.calibrate("idle")
            self.touch_sim(400)
            res = self.calibrate("touch")
            check(res["grade"] == "good" and 155 <= res["thresh"] <= 165, f"result {res}")
            r = self.send("POST", "/api/touch/calibrate/save")
            check(r.status_code == 200, f"save {r.status_code} {r.text[:200]}")
            th, q = self.setting("touch.thresh")["value"], self.setting("touch.quality")["value"]
            check(th == res["thresh"] == self.setting("touch.calThresh")["value"] and q >= 8, f"saved thresh {th}, quality {q}")
            check(self.touch()["cal"] is None, "the calibration stays open after saving")
            self.touch_sim(0, noise=10)
            self.calibrate("idle")
            self.touch_sim(25)
            res = self.calibrate("touch")
            check(res["grade"] == "too_weak" and not res["usable"], f"weak signal: {res}")
            j = self.error_shape(self.send("POST", "/api/touch/calibrate/save"), 400, "invalid")
            check("hardly notices your finger" in j["message"], j["message"])
            check(self.setting("touch.thresh")["value"] == th, "a refused save changed the level")
            return f"good signal: level {th}, quality {q}, saved; a weak one refused: '{j['message'][:50]}...'"
        finally:
            self.touch_done(before)

    def leds(self):
        return self.get("/api/state").json()["leds"]["front"]

    def run_gw(self, args):
        p = subprocess.run(f"{self.gw} {args}", shell=True, capture_output=True, text=True, timeout=300)
        check(p.returncode == 0, f"gw {args}: {p.stdout[-300:]} {p.stderr[-300:]}")

    def W59(self):
        """drive light: lit by gw read and gw write, not by saving the cache; brightness 0; the flash test"""
        if not self.gw:
            raise Fail("needs --gw \"<command that runs gw>\" (the Greaseweazle tools) and the emulator closed")
        before = self.setting("leds.front")["value"]
        r = self.send("POST", "/api/disks/blank", {"name": "W59 target", "volume": "W59", "location": "internal"})
        check(r.status_code == 201, f"blank {r.status_code}")
        disk = r.json()["id"]
        tmp = tempfile.mkdtemp()
        out = os.path.join(tmp, "w59.adf")
        src = os.path.join(tmp, "w59_src.adf")  # random data: every sector written differs, so there is something to save
        with open(src, "wb") as f:
            f.write(os.urandom(901120))
        tracks = '--tracks "c=0-4"'
        try:
            self.patch({"leds.front": 100})
            check(self.send("POST", f"/api/disks/{disk}/insert").status_code == 200, "insert")
            self.wait_drive(lambda d: d["present"])
            a = self.leds()
            self.run_gw(f'read --format amiga.amigados {tracks} "{out}"')
            time.sleep(0.5)
            b = self.leds()
            check(b["onCount"] > a["onCount"] and not b["on"], f"read: {a} -> {b}")
            # The cache is saved 1.5 s after the last write, which may be before gw has exited: watch
            # the state while gw runs and until everything is saved.
            samples = []  # (time, the status LED, the drive light, its onCount)
            done = threading.Event()

            def watch():
                end = None
                while end is None or time.time() < end:
                    st = self.s.get(self.base + "/api/state", timeout=TIMEOUT).json()
                    dr, fl = st["drive"], st["leds"]["front"]
                    samples.append((time.time(), dr["led"], fl["on"], fl["onCount"]))
                    if done.is_set() and end is None:
                        end = time.time() + 60
                    if end is not None and not dr["unsavedSectors"] and dr["led"] != "saving":
                        break
                    time.sleep(0.05)

            t = threading.Thread(target=watch)
            t.start()
            try:
                self.run_gw(f'write --format amiga.amigados {tracks} "{src}"')
            finally:
                done.set()
                t.join(90)
            time.sleep(0.5)
            e = self.leds()
            check(e["onCount"] > b["onCount"], f"write: {b} -> {e}")
            saving = [x for x in samples if x[1] == "saving"]
            check(saving, f"the cache was never seen being saved ({len(samples)} samples)")
            check(not any(x[2] for x in saving), "the drive light was on while the status LED showed saving")
            # After the last read or write, the light stays dark while the cache goes to storage.
            tail = []
            for x in reversed(samples):
                if x[1] in ("red", "green"):
                    break
                tail.append(x)
            check(tail and all(x[3] == e["onCount"] and not x[2] for x in tail),
                  f"the light came on after the last write: {tail[:3]}")
            self.patch({"leds.front": 0})
            self.run_gw(f'read --format amiga.amigados {tracks} "{out}"')
            f = self.leds()
            check(f["onCount"] == e["onCount"] and f["duty"] == 0, f"brightness 0: {e} -> {f}")
            j = self.error_shape(self.send("POST", "/api/leds/test"), 409, "off")
            self.patch({"leds.front": 100})
            time.sleep(0.5)
            g = self.leds()
            check(self.send("POST", "/api/leds/test").status_code == 200, "flash test")
            time.sleep(2.8)
            h = self.leds()
            check(h["onCount"] - g["onCount"] == 3, f"flash test: {g} -> {h}")
            check(800 <= h["onMs"] - g["onMs"] <= 1100, f"flash test lit for {h['onMs'] - g['onMs']} ms")
            return (f"read +{b['onCount'] - a['onCount']}, write +{e['onCount'] - b['onCount']}, dark in all "
                    f"{len(saving)} samples while saving; 0 %: none ('{j['message'][:30]}...'); flash test +3, "
                    f"{h['onMs'] - g['onMs']} ms lit")
        finally:
            self.patch({"leds.front": before})
            self.send("POST", "/api/drive/eject")
            time.sleep(1)
            self.send("POST", "/api/drive/sync")
            self.purge(disk)
            time.sleep(1)
            self.restore_drive()

    # ------------------------------------------------------------ backup, restore, firmware updates
    @staticmethod
    def make_tar(entries, fmt=None):
        """A tar in memory from [(name, bytes)], USTAR unless fmt is given."""
        import io
        import tarfile
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w", format=fmt or tarfile.USTAR_FORMAT) as t:
            for name, data in entries:
                i = tarfile.TarInfo(name)
                i.size = len(data)
                i.mtime = int(time.time())
                t.addfile(i, io.BytesIO(data))
        return buf.getvalue()

    @staticmethod
    def manifest(parts, **extra):
        m = {"format": 1, "fw": "test", "created": None, "host": "webtest", "serial": "", "parts": parts,
             "counts": {}, "bytes": {}, "catalogue": None, "missing": []}
        m.update(extra)
        return json.dumps(m).encode()

    def uptime(self):
        return self.get("/api/info").json()["uptimeS"]

    def wait_restart(self, before, timeout=120, until=None):
        """Waits for the drive to restart (its uptime goes back) and answer again: its /api/info."""
        end = time.time() + timeout
        time.sleep(3)
        while time.time() < end:
            try:
                i = self.s.get(self.base + "/api/info", timeout=3).json()
                if i["uptimeS"] < before or (until and until(i)):
                    time.sleep(2)  # the library and the SD card settle
                    return i
            except Exception:
                pass
            time.sleep(2)
        raise Fail(f"the drive didn't come back within {timeout} s")

    def restore_files(self):
        """The .restore files in /db and anything left of a restore (there must be none)."""
        r = self.get("/api/storage/internal/files", params={"dir": "/db"})
        check(r.status_code == 200, f"/db listing: {r.status_code}")
        return [f["name"] for f in r.json().get("entries", []) if f["name"].endswith(".restore") or f["name"] == "restore-report.json"]

    def library_view(self):
        """The library as comparable data: disks (id, name, path, crc32), collections (id, name, disks), tags."""
        disks = sorted((d["id"], d["name"], d["path"], d["crc32"]) for d in self.get("/api/disks").json()["disks"])
        colls = sorted((c["id"], c["name"], tuple(c["disks"])) for c in self.get("/api/collections").json()["collections"])
        tags = sorted((t["uid"], t["coll"], t["disk"]) for t in self.get("/api/tags").json()["tags"])
        return disks, colls, tags

    def settings_view(self):
        return {s["key"]: s["value"] for s in self.get("/api/settings").json()["settings"] if not s.get("session")}

    def uart_line(self, line, wait=1.0):
        """Runs a console line on the UART (DTR/RTS low: no reset) and returns what it printed."""
        if not self.uart:
            raise Fail("needs --uart COMx")
        import serial
        u = serial.Serial()
        u.port, u.baudrate, u.timeout, u.dtr, u.rts = self.uart, 115200, 0.2, False, False
        u.open()
        try:
            u.reset_input_buffer()
            u.write((line + "\n").encode())
            end, out = time.time() + wait, b""
            while time.time() < end:
                out += u.read(4096)
            return out.decode("utf-8", "replace")
        finally:
            u.close()

    def W52(self):
        """backup download: manifest first, counts match the library, secrets only on request"""
        import io
        import tarfile
        est = self.get("/api/backup/estimate").json()
        for k in ("settings", "library", "labels", "images-internal", "images-sd"):
            check(k in est["bytes"], f"estimate without {k}")
        stats = self.get("/api/library/stats").json()
        r = self.s.get(self.base + "/api/backup", params={"parts": "settings,library,labels", "now": int(time.time() * 1000)}, timeout=120)
        check(r.status_code == 200, f"backup: {r.status_code} {r.text[:200]}")
        check(r.headers.get("Content-Type") == "application/x-tar", f"type {r.headers.get('Content-Type')}")
        check("attachment" in r.headers.get("Content-Disposition", "") and ".tar" in r.headers["Content-Disposition"], "no file name")
        t = tarfile.open(fileobj=io.BytesIO(r.content))
        names = t.getnames()
        check(names[0] == "manifest.json", f"first entry {names[0]}")
        check("settings.json" in names and "library.jsonl" in names, f"entries {names[:5]}")
        m = json.load(t.extractfile("manifest.json"))
        check(m["format"] == 1 and m["fw"] == self.get("/api/info").json()["fw"], f"manifest {m.get('format')} {m.get('fw')}")
        for k in ("disks", "collections", "tags"):
            check(m["counts"][k] == stats[k], f"manifest {k} {m['counts'][k]}, library {stats[k]}")
        s = json.load(t.extractfile("settings.json"))
        check("wifi.pass" not in s and "labels.key" not in s, "a secret is in a backup without secrets")
        check("wifi.ssid" in s and "drive.gapMs" in s, "settings missing from the backup")
        lib = t.extractfile("library.jsonl").read().decode().splitlines()
        check(json.loads(lib[0])["t"] == "meta", "library.jsonl doesn't start with its meta line")
        check(not any(n.startswith(("internal/images", "sd/amiga/images")) for n in names), "images in a backup without them")
        # With secrets: the Wi-Fi password is in it (its value is never printed here).
        r2 = self.s.get(self.base + "/api/backup", params={"parts": "settings,secrets"}, timeout=60)
        s2 = json.load(tarfile.open(fileobj=io.BytesIO(r2.content)).extractfile("settings.json"))
        wifi_set = self.setting("wifi.pass")["value"].get("set")
        check(("wifi.pass" in s2) == bool(wifi_set), "the Wi-Fi password isn't in a backup with secrets")
        js = self.get("/pages/maintenance.js").text
        check("in plain text" in js and "Keep it somewhere safe" in js, "the page lacks the secrets warning")
        r3 = self.get("/api/backup", params={"parts": "nonsense"})
        self.error_shape(r3, 400, "invalid")
        return (f"{len(names)} entries, {len(r.content)} bytes; counts {m['counts']['disks']}/{m['counts']['collections']}/"
                f"{m['counts']['tags']}; secrets only on request")

    def W53(self):
        """factory reset (library) then restore (replace) from the SD card: library and settings as before"""
        if not self.get("/api/storage").json().get("sd", {}).get("mounted"):
            raise Fail("needs the SD card")
        lib0, set0 = self.library_view(), self.settings_view()
        r = self.send("POST", "/api/backup/to-sd", {"parts": "settings,secrets,library,labels", "now": int(time.time() * 1000)})
        check(r.status_code == 202, f"to-sd {r.status_code} {r.text[:200]}")
        name = r.json()["name"]
        end = time.time() + 60
        while time.time() < end and self.get("/api/backup/job").json()["state"] == "running":
            time.sleep(1)
        j = self.get("/api/backup/job").json()
        check(j["state"] == "done", f"backup job {j}")
        try:
            r = self.send("POST", "/api/system/factory-reset", {"confirm": "nope", "scope": "library"})
            self.error_shape(r, 400, "confirm")
            up = self.uptime()
            r = self.send("POST", "/api/system/factory-reset", {"confirm": "RESET", "scope": "library"})
            check(r.status_code == 200, f"factory reset {r.status_code} {r.text[:200]}")
            # The drive now has no Wi-Fi settings: it starts its setup network. The UART restores.
            time.sleep(25)
            out = self.uart_line("library stats", 2)
            check("disks" in out.lower(), f"no library stats on the UART: {out[-200:]}")
            out = self.uart_line(f"restore {name} replace", 3)
            check("Restoring" in out, f"restore didn't start: {out[-300:]}")
            i = self.wait_restart(10 ** 9, timeout=150, until=lambda x: x["uptimeS"] < 60)
            # The library the reset made may have moved files to its own folders before the
            # restore; the restored library finds them again (relinks) and moves them back.
            end = time.time() + 90
            while True:
                time.sleep(5)
                lib1, set1 = self.library_view(), self.settings_view()
                if lib1 == lib0 or time.time() > end:
                    break
            check(lib1 == lib0, f"library differs after the restore: {set(map(str, lib0[0])) ^ set(map(str, lib1[0]))}")
            diff = sorted(k for k in set0 if set0[k] != set1.get(k))
            check(not diff, f"settings differ after the restore: {diff}")
            rep = self.get("/api/restore/report").json()["report"]
            check(rep and rep["ok"] and rep["mode"] == "replace", f"report {rep}")
            check(not self.restore_files(), "restore files left behind")
            return (f"{len(lib0[0])} disks, {len(lib0[1])} collections, {len(set0)} settings identical after reset + restore "
                    f"(firmware {i['fw']})")
        finally:
            self.send("DELETE", f"/api/backup/sd/{name}")  # it holds the Wi-Fi password

    def W54(self):
        """restore (merge) with clashing ids and names: counts add up, remaps reported, files in place"""
        import zlib as z
        lib0 = self.library_view()
        stats0 = self.get("/api/library/stats").json()
        ids = [d[0] for d in lib0[0]]
        clash_coll = lib0[1][0]
        sd = self.get("/api/storage").json().get("sd", {}).get("mounted")
        vol, prefix = ("sd:/amiga/images/webtest-merge", "sd/amiga/images/webtest-merge") if sd else ("/images/webtest-merge", "internal/images/webtest-merge")
        imgs = []
        for n in (1, 2):
            data = bytes([n]) * 512 + os.urandom(1024) + bytes(901120 - 1536)
            imgs.append(data)
        lines = [{"t": "meta", "v": 1, "next": {"d": 3, "c": 2}}]
        for n in (1, 2):
            lines.append({"t": "disk", "id": ids[n - 1], "name": f"Merge test {n}", "path": f"{vol}/mt{n}.adf",
                          "bytes": 901120, "crc32": f"{z.crc32(imgs[n - 1]):08x}"})
        lines.append({"t": "coll", "id": clash_coll[0], "name": clash_coll[1], "disks": [ids[0], ids[1]], "order": 0})
        lib = ("\n".join(json.dumps(x) for x in lines) + "\n").encode()
        tar = self.make_tar([("manifest.json", self.manifest(["library", "images-sd" if sd else "images-internal"],
                                                              bytes={"library": len(lib), "imagesSd": 2 * 901120})),
                             ("library.jsonl", lib), (f"{prefix}/mt1.adf", imgs[0]), (f"{prefix}/mt2.adf", imgs[1])])
        up = self.uptime()
        r = self.s.post(self.base + "/api/restore", params={"mode": "merge"}, data=tar, timeout=180,
                        headers={"X-ARD": "1", "Content-Type": "application/x-tar"})
        check(r.status_code == 200, f"restore {r.status_code} {r.text[:300]}")
        rep = r.json()
        check(rep["applied"]["disks"] == 2 and rep["applied"]["collections"] == 1, f"applied {rep['applied']}")
        check(rep["applied"]["images"] == 2, f"images {rep['applied']}")
        check(any(f"disk {ids[0]} (Merge test 1) is now" in x for x in rep["remapped"]), f"remapped {rep['remapped']}")
        check(any(f"is now called {clash_coll[1]} (2)" in x for x in rep["renamed"]), f"renamed {rep['renamed']}")
        self.wait_restart(up)
        stats1 = self.get("/api/library/stats").json()
        check(stats1["disks"] == stats0["disks"] + 2 and stats1["collections"] == stats0["collections"] + 1,
              f"counts {stats0['disks']}/{stats0['collections']} -> {stats1['disks']}/{stats1['collections']}")
        new = [d for d in self.get("/api/disks").json()["disks"] if d["name"].startswith("Merge test")]
        check(len(new) == 2, f"merged disks {new}")
        try:
            end = time.time() + 30
            while time.time() < end and any(d["missing"] or not d["sha1"] for d in self.get("/api/disks").json()["disks"]
                                            if d["name"].startswith("Merge test")):
                time.sleep(1)
            for d in self.get("/api/disks").json()["disks"]:
                if d["name"].startswith("Merge test"):
                    check(not d["missing"], f"{d['name']}'s file is missing")
                    want = f"{z.crc32(imgs[int(d['name'][-1]) - 1]):08x}"
                    check(d["crc32"] == want, f"{d['name']} CRC {d['crc32']}, wanted {want}")
            check(self.get("/api/restore/report").json()["report"]["mode"] == "merge", "no report after the restart")
            # Nothing of the drive's own was lost.
            lib1 = self.library_view()
            check(set(lib0[0]) <= set(lib1[0]), "a disk of the drive's own changed")
            return f"2 disks and 1 collection added under new ids ({', '.join(rep['remapped'][:2])}); files checked"
        finally:
            colls = [c for c in self.get("/api/collections").json()["collections"] if c["name"] == f"{clash_coll[1]} (2)"]
            for c in colls:
                self.send("DELETE", f"/api/collections/{c['id']}?permanent=1")
            for d in new:
                self.purge(d["id"])

    def W55(self):
        """a damaged backup and one with ../ in a name are refused; nothing is left behind or locked"""
        import tarfile
        lib = b'{"t":"meta","v":1,"next":{"d":1,"c":1}}\n'
        good = self.make_tar([("manifest.json", self.manifest(["library"])), ("library.jsonl", lib)])
        bad = bytearray(good)
        bad[512 * 2 + 10] ^= 0x20  # the second header's name: its checksum no longer matches
        up = self.uptime()
        r = self.s.post(self.base + "/api/restore", params={"mode": "replace"}, data=bytes(bad), timeout=60,
                        headers={"X-ARD": "1", "Content-Type": "application/x-tar"})
        j = self.error_shape(r, 400)
        check("damaged" in j["message"], f"message {j['message']}")
        evil = self.make_tar([("manifest.json", self.manifest(["labels"])), ("../evil.txt", b"x")], fmt=tarfile.GNU_FORMAT)
        r = self.s.post(self.base + "/api/restore", params={"mode": "merge"}, data=evil, timeout=60,
                        headers={"X-ARD": "1", "Content-Type": "application/x-tar"})
        j2 = self.error_shape(r, 400)
        check("outside its own folders" in j2["message"], f"message {j2['message']}")
        notbackup = self.make_tar([("readme.txt", b"hello")])
        r = self.s.post(self.base + "/api/restore", params={"mode": "merge"}, data=notbackup, timeout=60,
                        headers={"X-ARD": "1", "Content-Type": "application/x-tar"})
        self.error_shape(r, 400, "not_backup")
        newer = self.make_tar([("manifest.json", self.manifest(["library"], format=99))])
        r = self.s.post(self.base + "/api/restore", params={"mode": "merge"}, data=newer, timeout=60,
                        headers={"X-ARD": "1", "Content-Type": "application/x-tar"})
        self.error_shape(r, 409, "newer_backup")
        check(self.uptime() >= up, "the drive restarted")
        check(not self.restore_files(), f"left behind: {self.restore_files()}")
        # The library isn't left frozen: a change goes through.
        d = self.get("/api/disks").json()["disks"][-1]
        r = self.send("PATCH", f"/api/disks/{d['id']}", {"notes": d.get("notes", "")})
        check(r.status_code == 200, f"the library refuses changes after a refused restore: {r.status_code} {r.text[:200]}")
        return f"damaged: {j['message'][:60]}…; traversal: {j2['message'][:60]}…"

    def W60(self):
        """backup to the SD card, listed with its manifest, restored from there (merge: nothing new), deleted"""
        if not self.get("/api/storage").json().get("sd", {}).get("mounted"):
            raise Fail("needs the SD card")
        stats0 = self.get("/api/library/stats").json()
        r = self.send("POST", "/api/backup/to-sd", {"parts": "settings,library,labels,images-internal", "now": int(time.time() * 1000)})
        check(r.status_code == 202, f"to-sd {r.status_code} {r.text[:200]}")
        name = r.json()["name"]
        ws = self.ws(timeout=2)
        ws.send(json.dumps({"t": "sub", "topics": ["job"]}))
        seen = set()
        end = time.time() + 180
        try:
            while time.time() < end:
                try:
                    m = json.loads(ws.recv())
                    if m.get("t") == "job" and m.get("kind") == "backup":
                        seen.add(m["state"])
                        if m["state"] != "running":
                            break
                except websocket.WebSocketTimeoutException:
                    if self.get("/api/backup/job").json()["state"] != "running":
                        break
        finally:
            ws.close()
        j = self.get("/api/backup/job").json()
        check(j["state"] == "done", f"backup job {j}")
        try:
            lst = self.get("/api/backup/list").json()
            b = next((x for x in lst["backups"] if x["name"] == name), None)
            check(b and b["manifest"] and b["manifest"]["format"] == 1, f"not listed with its manifest: {lst}")
            dl = self.s.get(self.base + f"/api/backup/sd/{name}", timeout=120)
            check(dl.status_code == 200 and len(dl.content) == b["bytes"], f"download {dl.status_code} {len(dl.content)}/{b['bytes']}")
            up = self.uptime()
            r = self.send("POST", "/api/restore/from-sd", {"name": name, "mode": "merge"})
            check(r.status_code == 200, f"restore {r.status_code} {r.text[:300]}")
            rep = r.json()
            check(rep["applied"]["disks"] == 0 and rep["alreadyHere"]["disks"] == stats0["disks"] + stats0["trash"]["disks"],
                  f"merge of the drive's own backup: {rep['applied']} {rep['alreadyHere']}")
            self.wait_restart(up)
            stats1 = self.get("/api/library/stats").json()
            check(stats1["disks"] == stats0["disks"] and stats1["collections"] == stats0["collections"], "the library changed")
            return f"{name}: {b['bytes']} bytes, job states {sorted(seen)}; merged back with nothing new"
        finally:
            r = self.send("DELETE", f"/api/backup/sd/{name}")
            check(r.status_code == 200, f"delete {r.status_code}")
            check(all(x["name"] != name for x in self.get("/api/backup/list").json()["backups"]), "still listed")

    def W61(self):
        """firmware update: build/esp32-amiga-drive.bin by OTA, the new version answers, confirmed after 30 s"""
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "esp32-amiga-drive.bin")
        data = open(path, "rb").read()
        want = data[48:80].split(b"\0")[0].decode()
        before = self.get("/api/info").json()
        r = self.s.post(self.base + "/api/ota", data=data, timeout=180, params={"allowDowngrade": "1"},
                        headers={"X-ARD": "1", "Content-Type": "application/octet-stream"})
        check(r.status_code == 200, f"update {r.status_code} {r.text[:300]}")
        check(r.json()["to"] == want, f"to {r.json()}")
        i = self.wait_restart(before["uptimeS"])
        check(i["fw"] == want, f"runs {i['fw']}, wanted {want}")
        check(i["partitions"]["running"] != before["partitions"]["running"], "the same slot runs")
        time.sleep(max(0, 36 - i["uptimeS"]))
        o = self.get("/api/ota").json()
        check(o["state"] == "confirmed" and o["check"] == "passed", f"not confirmed: {o}")
        check(o["other"]["version"] == before["fw"], f"the other slot holds {o['other']}")
        return f"{before['fw']} ({before['partitions']['running']}) -> {i['fw']} ({o['running']}), confirmed"

    def W62(self):
        """firmware update refuses a file that isn't firmware, another project's and a damaged one"""
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "esp32-amiga-drive.bin")
        data = bytearray(open(path, "rb").read())
        before = self.get("/api/info").json()
        h = {"X-ARD": "1", "Content-Type": "application/octet-stream"}
        r = self.s.post(self.base + "/api/ota", data=os.urandom(4096), headers=h, timeout=60)
        j = self.error_shape(r, 400, "not_firmware")
        other = bytearray(data[:4096])
        other[80:112] = b"some-other-project".ljust(32, b"\0")
        r = self.s.post(self.base + "/api/ota", data=bytes(other), headers=h, timeout=60)
        self.error_shape(r, 400, "not_firmware")
        damaged = bytearray(data)
        damaged[len(damaged) // 2] ^= 0xFF
        r = self.s.post(self.base + "/api/ota", data=bytes(damaged), headers=h, timeout=180, params={"allowDowngrade": "1"})
        j3 = self.error_shape(r, 400)
        check("damaged" in j3["message"], f"message {j3['message']}")
        i = self.get("/api/info").json()
        check(i["fw"] == before["fw"] and i["uptimeS"] >= before["uptimeS"], "the drive changed or restarted")
        return f"not firmware: {j['message'][:50]}…; damaged: {j3['message'][:50]}…"

    # ------------------------------------------------------------ unattend.ini
    @staticmethod
    def ini_lines(text):
        """{key: (active, value, line number)} and the order of [sections] in an unattend.ini."""
        keys, sections = {}, []
        for n, raw in enumerate(text.replace("\r\n", "\n").split("\n"), 1):
            line = raw.strip()
            if line.startswith("[") and line.endswith("]"):
                sections.append(line[1:-1])
                continue
            active = not line.startswith("#")
            body = line if active else line[1:].strip()
            if " = " not in body:
                continue
            k, v = body.split(" = ", 1)
            if "." in k and " " not in k:
                keys.setdefault(k, []).append((active, v, n))
        return keys, sections

    def W63(self):
        """unattend.ini: secrets first as {PASSWORD}, every setting once, defaults commented, tab order; the example is current"""
        r = self.get("/api/settings/unattend.ini")
        check(r.status_code == 200 and 'filename="unattend.ini"' in r.headers.get("Content-Disposition", ""), f"ini {r.status_code}")
        text = r.content.decode("utf-8")
        check("\r\n" in text, "not CRLF")
        check("FORMATS THE SD CARD" in text and "{PASSWORD}" in text.split(SECRETS)[0], "the header lacks the warning or instructions")
        keys, sections = self.ini_lines(text)
        schema = self.get("/api/settings").json()
        groups = [g["id"] for g in sorted(schema["groups"], key=lambda g: g.get("order", 0))]
        check(sections[0] == "secrets", f"first section {sections[0]}")
        check(sections[1:] == [g for g in groups if any(s["group"] == g and not s.get("session") for s in schema["settings"])],
              f"sections {sections[1:]}, groups {groups}")
        secrets_part = text.split(SECRETS)[1].split("\n[")[0]
        for s in schema["settings"]:
            k = s["key"]
            if s.get("session"):
                check(k not in keys, f"session setting {k} in the file")
                continue
            check(k in keys and len(keys[k]) == 1, f"{k}: {len(keys.get(k, []))} lines")
            active, v, _ = keys[k][0]
            if s["type"] == "secret":
                check(v == "{PASSWORD}" and k in secrets_part, f"{k} isn't a {{PASSWORD}} in [secrets]")
                check(active == bool(s["value"].get("set")), f"{k}: active {active}, set {s['value']}")
            else:
                check(active == (s["value"] != s.get("default")), f"{k}: active {active}, value {s['value']!r}, default {s.get('default')!r}")
        ex = self.get("/api/settings/unattend.ini", params={"example": "1"}).content.replace(b"\r\n", b"\n")
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "unattend-example.ini")
        have = open(path, "rb").read().replace(b"\r\n", b"\n")
        check(ex == have, "firmware/unattend-example.ini is out of date: run tools/make_unattend_example.py")
        exkeys, _ = self.ini_lines(ex.decode())
        check(not any(a for v in exkeys.values() for a, _, _ in v), "the example has an active line")
        active = sum(1 for v in keys.values() if v[0][0])
        return f"{len(keys)} settings, {active} set on this drive, {len(sections) - 1} sections; the example is current"

    def W64(self):
        """unattended setup: ignored on a set-up drive; a mistake changes nothing (unattend.log); applied, card formatted"""
        import io
        import tarfile
        if not self.get("/api/storage").json().get("sd", {}).get("mounted"):
            raise Fail("needs the SD card")
        set0 = self.settings_view()
        ssid = set0.get("wifi.ssid")
        check(ssid, "the drive isn't on Wi-Fi")
        # Passwords from a backup with secrets: kept in memory only, never printed or written to disk.
        sec = json.load(tarfile.open(fileobj=io.BytesIO(self.s.get(self.base + "/api/backup", params={"parts": "settings,secrets"},
                                                                    timeout=60).content)).extractfile("settings.json"))
        check("wifi.pass" in sec, "no Wi-Fi password in the backup")
        # The card's disk images, to put back afterwards (the setup formats the card).
        sd_images = [(d["path"], self.s.get(self.base + f"/api/disks/{d['id']}/image", timeout=60).content)
                     for d in self.get("/api/disks").json()["disks"] if d["location"] == "sd" and not d["missing"]]
        ini = self.get("/api/settings/unattend.ini").content.decode("utf-8")
        for k in ("wifi.pass", "labels.key"):
            if f"\n{k} = {{PASSWORD}}" in ini:
                ini = ini.replace(f"\n{k} = {{PASSWORD}}", f"\n{k} = {sec[k]}")
        check(not any(not ln.startswith("#") and "{PASSWORD}" in ln for ln in ini.split(SECRETS)[1].split("\r\n")),
              "a password not filled in")
        bad = ini + "drive.bogus = 1\r\n"
        bad_line = bad.count("\n")
        H = {"X-ARD": "1", "Content-Type": "application/octet-stream"}

        def put_ini(text):
            self.send("DELETE", "/api/storage/sd/files?path=/unattend.ini")
            r = self.s.put(self.base + "/api/storage/sd/file", params={"path": "/unattend.ini"}, data=text.encode(), headers=H, timeout=30)
            check(r.status_code == 201, f"put unattend.ini {r.status_code} {r.text[:200]}")

        def back_online(timeout=180):
            end = time.time() + timeout
            while time.time() < end:
                try:
                    return self.s.get(self.base + "/api/info", timeout=3).json()
                except Exception:
                    time.sleep(3)
            raise Fail("the drive didn't come back on the network")

        def sd_root():
            return [e["name"] for e in self.get("/api/storage/sd/files", params={"dir": "/"}).json()["entries"]]

        try:
            # (a) A drive that is set up ignores it, and warns.
            put_ini(bad)
            up = self.uptime()
            check(self.send("POST", "/api/system/restart").status_code == 200, "restart")
            self.wait_restart(up)
            u = self.get("/api/unattend").json()
            check(u["ignored"] is True, f"not ignored: {u}")
            check("unattend.ini" in sd_root() and "unattend.log" not in sd_root(), f"the card changed: {sd_root()}")
            # (b) Not set up, with a mistake: nothing changes; unattend.log says why.
            r = self.send("POST", "/api/system/factory-reset", {"confirm": "RESET", "scope": "settings"})
            check(r.status_code == 200, f"factory reset {r.status_code}")
            time.sleep(30)
            out = self.uart_line("unattend", 2)
            check("not set up yet" in out and "drive.bogus" in out and f"line {bad_line}" in out, f"unattend on the UART: {out[-400:]}")
            out = self.uart_line("ls sd:/", 2)
            check("unattend.log" in out and "unattend.ini" in out, f"ls sd:/ {out[-300:]}")
            self.uart_line(f"wifi join {ssid} {sec['wifi.pass']}", 1)
            back_online()
            time.sleep(3)
            log = self.get("/api/storage/sd/file", params={"path": "/unattend.log"}).text
            check("NOT applied" in log and f"line {bad_line}: there's no setting called 'drive.bogus'" in log, f"unattend.log: {log[:300]}")
            rep = self.get("/api/unattend").json()["report"]
            check(rep and rep["ok"] is False and not rep["applied"], f"failed report {rep}")
            # (c) Not set up, the file right: applied, the card formatted, restarted with every setting as before.
            put_ini(ini)
            r = self.send("POST", "/api/system/factory-reset", {"confirm": "RESET", "scope": "settings"})
            check(r.status_code == 200, f"factory reset {r.status_code}")
            time.sleep(20)
            i = back_online(240)
            time.sleep(8)
            set1 = self.settings_view()
            diff = sorted(k for k in set0 if set0[k] != set1.get(k))
            check(not diff, f"settings differ after the setup: {diff}")
            rep = self.get("/api/unattend").json()
            check(rep["report"] and rep["report"]["ok"] and rep["report"]["formatted"] and not rep["ignored"], f"report {rep}")
            check(self.get("/api/unattend").json()["report"] is None, "the report shown twice")
            root = sd_root()
            check("unattend.ini" not in root and "unattend.log" not in root and "amiga" in root, f"the card after: {root}")
            return f"ignored when set up; line {bad_line} refused with nothing changed; applied {len(rep['report']['applied'])} settings, card formatted (firmware {i['fw']})"
        finally:
            # (d) The card's images back, then a rescan finds them.
            try:
                if "unattend.ini" in sd_root():
                    self.send("DELETE", "/api/storage/sd/files?path=/unattend.ini")
                for p, data in sd_images:
                    rel = p[len("sd:"):]
                    self.s.put(self.base + "/api/storage/sd/file", params={"path": rel}, data=data, headers=H, timeout=60)
                self.send("POST", "/api/storage/rescan")
                time.sleep(10)
                self.console("library rescan")
                time.sleep(5)
            except Exception as e:
                print(f"  (W64 cleanup: {e})")

    # ------------------------------------------------------------ drive sounds
    SOUND_KEYS = ("sound.volume", "sound.mute", "sound.motor", "sound.spinWhen", "sound.spinVol", "sound.step",
                  "sound.insert", "sound.eject")

    def sound(self):
        r = self.get("/api/sound")
        check(r.status_code == 200, f"GET /api/sound {r.status_code}")
        return r.json()

    def sound_save(self):
        return {k: self.setting(k)["value"] for k in self.SOUND_KEYS}

    def sound_defaults(self):
        self.patch({"sound.volume": 60, "sound.mute": False, "sound.motor": True, "sound.spinWhen": "motor",
                    "sound.spinVol": 50, "sound.step": True, "sound.insert": True, "sound.eject": True})

    def wait_sound(self, cond, timeout=5, why="sound state"):
        end = time.time() + timeout
        while True:
            s = self.sound()
            if cond(s):
                return s
            if time.time() > end:
                raise Fail(f"{why} never came: {s}")
            time.sleep(0.1)

    def W65(self):
        """drive sounds API: each test sound counted; muted or volume 0 keeps the amplifier asleep; bad input"""
        before = self.sound_save()
        try:
            self.sound_defaults()
            s = self.sound()
            check(s["ok"], f"no sound hardware: {s}")
            check(s["audible"], f"not audible at the defaults: {s}")
            plays = [({"what": "step"}, {"steps": 1}), ({"what": "seek", "steps": 10}, {"steps": 10}),
                     ({"what": "insert"}, {"inserts": 1}), ({"what": "eject"}, {"ejects": 1}),
                     ({"what": "swap"}, {"ejects": 1, "inserts": 1})]
            for body, rise in plays:
                a = self.sound()["counts"]
                r = self.send("POST", "/api/sound/test", body)
                check(r.status_code == 200 and r.json()["ok"] and r.json()["audible"], f"{body}: {r.status_code} {r.text[:200]}")
                b = self.wait_sound(lambda x: all(x["counts"][k] - a[k] >= n for k, n in rise.items()), why=f"{body} counted")["counts"]
                check(all(b[k] - a[k] == rise.get(k, 0) for k in ("steps", "inserts", "ejects")), f"{body}: {a} -> {b}")
            self.wait_sound(lambda x: x["amp"], why="the amplifier on")
            check(self.send("POST", "/api/sound/test", {"what": "spin"}).status_code == 200, "spin")
            self.wait_sound(lambda x: x["spin"] == "running", why="the test spin")
            self.wait_sound(lambda x: x["spin"] != "running", timeout=6, why="the test spin's end")
            # Muted, then volume 0: the amplifier goes to sleep at once, and a test plays nothing.
            for change in ({"sound.mute": True}, {"sound.volume": 0}):
                self.patch(change)
                self.wait_sound(lambda x: not x["amp"] and not x["audible"], timeout=2, why=f"{change}: the amplifier asleep")
                a = self.sound()["counts"]
                r = self.send("POST", "/api/sound/test", {"what": "seek", "steps": 5})
                check(r.status_code == 200 and not r.json()["audible"], f"{change}: {r.text[:200]}")
                end = time.time() + 1.5
                while time.time() < end:
                    check(not self.sound()["amp"], f"{change}: the amplifier woke up")
                    time.sleep(0.1)
                check(self.sound()["counts"]["steps"] - a["steps"] == 5, f"{change}: not counted")
                self.sound_defaults()
            j = self.error_shape(self.send("POST", "/api/sound/test", {"what": "bogus"}), 400, "invalid")
            self.error_shape(self.send("POST", "/api/sound/test", {"what": "seek", "steps": 99}), 400, "invalid")
            self.error_shape(self.send("POST", "/api/sound/test", {"what": "seek", "steps": "x"}), 400, "invalid")
            d = self.sound()["counts"]
            check(d["dropped"] == 0, f"sounds dropped: {d}")
            return f"step, seek 10, insert, eject, swap and spin counted; muted and volume 0 silent; '{j['message']}'"
        finally:
            self.patch(before)

    def sound_disk_set(self):
        for s in self.get("/api/sets").json()["sets"]:
            if len(s["disks"]) >= 2 and not s["blocked"]:
                return s["name"]
        raise Fail("needs a collection of two or more disks that are all there (Deluxe Paint on the SD card)")

    def W66(self):
        """drive sounds: next disk = eject, pause (at least the eject gap, or the eject sound + 350 ms), insert; remove = eject only"""
        before, gap = self.sound_save(), self.setting("drive.gapMs")["value"]
        name = self.sound_disk_set()
        try:
            self.sound_defaults()
            self.insert(name, 0)
            self.wait_drive(lambda d: d["set"] == name and d["present"], timeout=20)
            time.sleep(1.5)
            out = []
            for g, least in ((1500, 1500), (300, 600 + 350)):
                self.patch({"drive.gapMs": g})
                a = self.sound()
                check(self.send("POST", "/api/drive/next").status_code == 200, "next")
                self.wait_drive(lambda d: d["present"] and d["disk"] == 2, timeout=20)
                b = self.wait_sound(lambda x: x["counts"]["inserts"] > a["counts"]["inserts"], why="the insert")
                check(b["counts"]["ejects"] - a["counts"]["ejects"] == 1, f"gap {g}: ejects {a['counts']} -> {b['counts']}")
                check(b["counts"]["inserts"] - a["counts"]["inserts"] == 1, f"gap {g}: inserts {a['counts']} -> {b['counts']}")
                pause = b["lastInsertMs"] - b["lastEjectMs"]
                check(pause >= least, f"gap {g}: the insert sound came {pause} ms after the eject (at least {least})")
                out.append(f"gap {g}: {pause} ms")
                self.insert(name, 0)
                self.wait_drive(lambda d: d["set"] == name and d["disk"] == 1 and d["present"], timeout=20)
                time.sleep(2)
            a = self.sound()["counts"]
            check(self.send("POST", "/api/drive/eject").status_code == 200, "eject")
            self.wait_drive(lambda d: not d["present"])
            time.sleep(2.5)
            b = self.sound()["counts"]
            check(b["ejects"] - a["ejects"] == 1 and b["inserts"] == a["inserts"], f"remove: {a} -> {b}")
            return "; ".join(out) + "; remove: one eject, no insert"
        finally:
            self.patch(before)
            self.patch({"drive.gapMs": gap})
            self.restore_drive()

    def gw_read_in_background(self, tracks):
        out = os.path.join(tempfile.mkdtemp(), "sound.adf")
        result = {}

        def go():
            try:
                self.run_gw(f'read --format amiga.amigados --tracks "{tracks}" "{out}"')
            except Exception as e:
                result["error"] = e

        t = threading.Thread(target=go)
        t.start()
        return t, result

    def W67(self):
        """drive sounds: every head step gw makes is a step sound (the controller's step count), none dropped"""
        if not self.gw:
            raise Fail("needs --gw \"<command that runs gw>\" (the Greaseweazle tools) and the emulator closed")
        before = self.sound_save()
        try:
            self.sound_defaults()
            self.restore_drive()
            a, sa = self.get("/api/drive/stats").json(), self.sound()["counts"]
            self.run_gw('read --format amiga.amigados --tracks "c=0-9" "' + os.path.join(tempfile.mkdtemp(), "w67.adf") + '"')
            self.run_gw('read --format amiga.amigados --tracks "c=40-45" "' + os.path.join(tempfile.mkdtemp(), "w67b.adf") + '"')
            time.sleep(0.5)
            b, sb = self.get("/api/drive/stats").json(), self.sound()["counts"]
            steps, heard = b["steps"] - a["steps"], sb["steps"] - sa["steps"]
            check(steps >= 30, f"gw moved the head only {steps} steps")
            check(heard == steps, f"{steps} steps, {heard} step sounds")
            check(sb["dropped"] == sa["dropped"], f"dropped {sa['dropped']} -> {sb['dropped']}")
            check(sb["underruns"] == sa["underruns"], f"underruns {sa['underruns']} -> {sb['underruns']}")
            return f"{steps} steps, {heard} step sounds; NoClickSteps {b['noClickSteps'] - a['noClickSteps']} (silent); none dropped"
        finally:
            self.patch(before)

    def W68(self):
        """drive sounds: the spin runs with the motor (off with only a disk in); 'whenever a disk is in' idles; no disk, no spin"""
        if not self.gw:
            raise Fail("needs --gw \"<command that runs gw>\" (the Greaseweazle tools) and the emulator closed")
        before = self.sound_save()
        try:
            self.sound_defaults()
            self.restore_drive()
            time.sleep(1)
            s = self.sound()
            check(s["disk"] and s["spin"] == "off", f"a disk in, no motor: {s}")
            t, res = self.gw_read_in_background("c=0-20")
            seen = set()
            while t.is_alive():
                x = self.sound()
                seen.add((x["spin"], x["motor"]))
                time.sleep(0.1)
            t.join()
            if "error" in res:
                raise res["error"]
            check(("running", True) in seen, f"the spin never ran with the motor: {seen}")
            self.wait_sound(lambda x: x["spin"] == "off" and not x["motor"], timeout=3, why="the spin off after gw")
            self.patch({"sound.spinWhen": "inserted"})
            self.wait_sound(lambda x: x["spin"] == "idle", timeout=2, why="idle with a disk in")
            check(self.send("POST", "/api/drive/eject").status_code == 200, "eject")
            self.wait_sound(lambda x: x["spin"] == "off" and not x["disk"], timeout=3, why="off with no disk")
            return f"motor: running ({len(seen)} states seen), off after; whenever in: idle, off when ejected"
        finally:
            self.patch(before)
            self.restore_drive()

    def W69(self):
        """UI level and volume: ui.level changes /api/ui's level and rev.ui; Console and Maintenance are Setup pages; the sound provider has volume and muted"""
        before = self.setting("ui.level")
        check(before["type"] == "enum" and before["default"] == "clean" and not before.get("advanced"), f"ui.level {before}")
        check([o["value"] for o in before["options"]] == ["clean", "setup", "advanced"], f"ui.level options {before['options']}")
        ui = self.get("/api/ui").json()
        levels = {p["id"]: p.get("level") for p in ui["pages"]}
        check(ui.get("level") == before["value"], f"/api/ui level {ui.get('level')}, setting {before['value']}")
        check(levels.get("console") == "setup" and levels.get("maintenance") == "setup", f"page levels {levels}")
        check(all(levels[i] == "clean" for i in ("drive", "library", "settings", "about") if i in levels), f"page levels {levels}")
        try:
            for want in ("setup", "advanced", "clean"):
                rev = self.get("/api/state").json()["rev"]["ui"]
                self.patch({"ui.level": want})
                ui = self.get("/api/ui").json()
                check(ui["level"] == want, f"after setting {want}: /api/ui level {ui['level']}")
                check(self.get("/api/state").json()["rev"]["ui"] != rev, f"rev.ui didn't change for {want}")
            r = self.send("PATCH", "/api/settings", {"ui.level": "expert"})
            check(r.status_code == 400, f"ui.level expert: {r.status_code}")
        finally:
            self.patch({"ui.level": before["value"]})
        snd = self.sound()
        vol, mute = self.setting("sound.volume")["value"], self.setting("sound.mute")["value"]
        check(snd.get("volume") == vol and snd.get("muted") == mute, f"sound provider {snd.get('volume')}/{snd.get('muted')}, settings {vol}/{mute}")
        return f"levels clean/setup/advanced round trip; restored {before['value']}; volume {vol}% muted {mute}"

    @staticmethod
    def png_chunk(kind, data):
        import struct
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


ALL = [f"W{i}" for i in range(1, 70)]
LOOP = [f"W{i}" for i in range(1, 8)]


def run(t, name, quiet=False):
    fn = getattr(t, name)
    t0 = time.time()
    try:
        detail = fn()
        if not quiet:
            print(f"PASS {name} {fn.__doc__}: {detail} ({time.time() - t0:.1f} s)")
        return True
    except Fail as e:
        print(f"FAIL {name} {fn.__doc__}: {e}")
    except Exception as e:  # a crash is a failure too
        print(f"FAIL {name} {fn.__doc__}: {type(e).__name__}: {e}")
        if not quiet:
            traceback.print_exc()
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="amigadrive.local")
    ap.add_argument("--only", help="comma-separated checks, e.g. W3,W4")
    ap.add_argument("--uart", default="COM15", help="the UART console port, for W8")
    ap.add_argument("--loop", type=float, help="repeat W1-W7 for this many seconds")
    ap.add_argument("--fake-port", type=int, default=8089, help="the port of the pretend OpenAI server the label checks start (W47-W49)")
    ap.add_argument("--gw", help='the command that runs the Greaseweazle tools, for W41, W59, W67 and W68 (e.g. "python gw.py")')
    a = ap.parse_args()
    host = a.host
    if host.endswith(".local"):  # resolve once: Windows mDNS lookups are slow
        try:
            host = socket.gethostbyname(host)
        except OSError:
            pass
    t = T(host, a.uart, a.gw)
    t.fake_port = a.fake_port
    names = a.only.upper().split(",") if a.only else (LOOP if a.loop else ALL)
    failures = 0
    if a.loop:
        end, rounds = time.time() + a.loop, 0
        while time.time() < end:
            for n in names:
                failures += not run(t, n, quiet=True)
            rounds += 1
        print(f"loop: {rounds} rounds of {','.join(names)} in {a.loop:.0f} s, {failures} failures")
    else:
        for n in names:
            failures += not run(t, n)
        print(f"{len(names) - failures}/{len(names)} passed")
    sys.exit(failures)


if __name__ == "__main__":
    main()
