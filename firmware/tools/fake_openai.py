#!/usr/bin/env python3
"""A pretend OpenAI image API for testing the drive's label generation (docs/TEST_PLAN.md W47-W49).

Standard library only. It answers POST /v1/images/generations and /v1/images/edits like the real
API: after a delay, {"data": [{"b64_json": "<JPEG>"}]} with a 1504 x 1696 JPEG (drawn here: the
label's three parts in flat colours), or a canned error. It records every request (the body, and
whether an Authorization header came, never the key itself).

    python tools/fake_openai.py [--port 8089] [--delay 3] [--mode ok]

Point the drive at it:  set labels.endpoint http://<this PC's address>:8089/v1/images
(and `reset labels.endpoint` afterwards). Control it while it runs:
    POST /control {"mode": "ok"|"401"|"403"|"429"|"moderation"|"reffetch"|"500"|"garbage", "delay": 3}
    GET  /requests     the recorded requests (newest last)      POST /reset   forget them
Modes: reffetch fails a request that carries reference images (as OpenAI does when it can't fetch
one) and answers one without them normally.
"""
import argparse
import base64
import json
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

W, H = 1504, 1696

# ---------------------------------------------------------------------------- a JPEG of flat 8x8 blocks
# Each block has one colour, so only its DC coefficient is non-zero: the entropy coding is a DC
# difference and an end-of-block per block, with the standard DC tables and a one-symbol AC table.
DC_BITS = {0: [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0], 1: [0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0]}
DC_VALS = list(range(12))
AC_BITS = [1] + [0] * 15  # one code, "0": end of block
AC_VALS = [0]


def codes(bits, vals):
    out, code, k = {}, 0, 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            out[vals[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return out


class Bits:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, value, length):
        for i in range(length - 1, -1, -1):
            self.acc = (self.acc << 1) | ((value >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                if self.acc == 0xFF:
                    self.out.append(0)
                self.acc = self.n = 0

    def flush(self):
        while self.n:
            self.put(1, 1)
        return bytes(self.out)


def region_colour(bx, by):
    """The colour (R, G, B) of block (bx, by): the label's front, spine and back flap, and a frame."""
    y = (by * 8 + 4) / H
    if bx < 2 or bx > W // 8 - 3 or by < 2 or by > H // 8 - 3:
        return (255, 255, 255)
    if y < 0.749:
        return (0, 85, 170) if (bx // 12 + by // 12) % 2 else (20, 110, 200)
    if y < 0.796:
        return (255, 136, 0)
    return (40, 40, 60)


def make_jpeg(pad=0):
    """pad: about this many bytes of comment segments, so the answer is as big as a real label's."""
    dc = {0: codes(DC_BITS[0], DC_VALS), 1: codes(DC_BITS[1], DC_VALS)}
    ac = codes(AC_BITS, AC_VALS)
    q = 8  # every quantiser 8: DC = the block's level-shifted value
    seg = bytearray(b"\xFF\xD8")
    seg += b"\xFF\xE0" + struct.pack(">H", 16) + b"JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00"
    n = 0
    while n < pad:
        chunk = bytes((i * 131 + n) & 0x7F for i in range(min(60000, pad - n)))
        seg += b"\xFF\xFE" + struct.pack(">H", len(chunk) + 2) + chunk
        n += len(chunk)
    for t in (0, 1):
        seg += b"\xFF\xDB" + struct.pack(">HB", 67, t) + bytes([q] * 64)
    seg += b"\xFF\xC0" + struct.pack(">HBHHB", 17, 8, H, W, 3) + bytes([1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1])
    for cls_id, bits, vals in ((0x00, DC_BITS[0], DC_VALS), (0x10, AC_BITS, AC_VALS), (0x01, DC_BITS[1], DC_VALS), (0x11, AC_BITS, AC_VALS)):
        body = bytes([cls_id]) + bytes(bits) + bytes(vals)
        seg += b"\xFF\xC4" + struct.pack(">H", len(body) + 2) + body
    seg += b"\xFF\xDA" + struct.pack(">HB", 12, 3) + bytes([1, 0x00, 2, 0x11, 3, 0x11]) + bytes([0, 63, 0])
    out = Bits()
    prev = [0, 0, 0]
    for by in range(H // 8):
        for bx in range(W // 8):
            r, g, b = region_colour(bx, by)
            ycc = (0.299 * r + 0.587 * g + 0.114 * b,
                   -0.1687 * r - 0.3313 * g + 0.5 * b + 128,
                   0.5 * r - 0.4187 * g - 0.0813 * b + 128)
            for c in range(3):
                v = round((ycc[c] - 128) * 8 / q)  # F(0,0) = 8 x the level-shifted value
                d = v - prev[c]
                prev[c] = v
                size = 0 if d == 0 else abs(d).bit_length()
                code, length = dc[0 if c == 0 else 1][size]
                out.put(code, length)
                if size:
                    out.put(d if d > 0 else d + (1 << size) - 1, size)
                code, length = ac[0]
                out.put(code, length)
    seg += out.flush() + b"\xFF\xD9"
    return bytes(seg)


# ---------------------------------------------------------------------------- the server
STATE = {"mode": "ok", "delay": 3.0, "requests": []}
LOCK = threading.Lock()
JPEG_B64 = ""

ERRORS = {
    "401": (401, {"error": {"message": "Incorrect API key provided.", "type": "invalid_request_error", "code": "invalid_api_key"}}),
    "403": (403, {"error": {"message": "Your organization must be verified to use the model. Please go to: https://platform.openai.com/settings/organization/general and click on Verify Organization.", "type": "invalid_request_error", "code": None}}),
    "429": (429, {"error": {"message": "You exceeded your current quota, please check your plan and billing details.", "type": "insufficient_quota", "code": "insufficient_quota"}}),
    "moderation": (400, {"error": {"message": "Your request was rejected as a result of our safety system.", "type": "image_generation_user_error", "code": "moderation_blocked"}}),
    "reffetch": (400, {"error": {"message": "Failed to download image from https://images.launchbox-app.com/x.png.", "type": "invalid_request_error", "code": "invalid_image_url"}}),
    "500": (500, {"error": {"message": "The server had an error while processing your request.", "type": "server_error", "code": None}}),
}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        print("fake_openai: " + fmt % args)

    def reply(self, status, obj):
        body = json.dumps(obj).encode() if not isinstance(obj, (bytes, bytearray)) else bytes(obj)
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            print("fake_openai: the client went away (cancelled?)")

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n) if n else b""

    def do_GET(self):
        if self.path == "/requests":
            with LOCK:
                return self.reply(200, {"requests": STATE["requests"], "mode": STATE["mode"], "delay": STATE["delay"]})
        self.reply(404, {"error": {"message": "Not found"}})

    def do_POST(self):
        raw = self.body()
        if self.path == "/control":
            c = json.loads(raw or b"{}")
            with LOCK:
                STATE["mode"] = str(c.get("mode", STATE["mode"]))
                STATE["delay"] = float(c.get("delay", STATE["delay"]))
            return self.reply(200, {"mode": STATE["mode"], "delay": STATE["delay"]})
        if self.path == "/reset":
            with LOCK:
                STATE["requests"] = []
            return self.reply(200, {"ok": True})
        if self.path not in ("/v1/images/generations", "/v1/images/edits"):
            return self.reply(404, {"error": {"message": f"Unknown path {self.path}"}})
        try:
            req = json.loads(raw)
        except ValueError:
            return self.reply(400, {"error": {"message": "We could not parse the JSON body of your request."}})
        auth = self.headers.get("Authorization") or ""
        rec = {"t": time.time(), "path": self.path, "auth": auth.startswith("Bearer ") and len(auth) > 7,
               "contentType": self.headers.get("Content-Type"), "body": req, "answered": None}
        with LOCK:
            STATE["requests"].append(rec)
            del STATE["requests"][:-50]
            mode, delay = STATE["mode"], STATE["delay"]
        refs = bool(req.get("images"))
        print(f"fake_openai: {self.path} model={req.get('model')} size={req.get('size')} quality={req.get('quality')} "
              f"format={req.get('output_format')} images={len(req.get('images') or [])} prompt={len(req.get('prompt') or '')} chars mode={mode}")
        time.sleep(delay)
        if not rec["auth"]:
            rec["answered"] = 401
            return self.reply(*ERRORS["401"])
        if mode in ERRORS and (mode != "reffetch" or refs):
            rec["answered"] = ERRORS[mode][0]
            return self.reply(*ERRORS[mode])
        if mode == "garbage":
            rec["answered"] = 200
            return self.reply(200, {"data": [{"b64_json": "not*base64"}]})
        rec["answered"] = 200
        self.reply(200, {"created": int(time.time()), "background": "opaque", "output_format": "jpeg", "quality": req.get("quality"),
                         "size": f"{W}x{H}", "data": [{"b64_json": JPEG_B64}],
                         "usage": {"input_tokens": 1, "output_tokens": 1, "total_tokens": 2}})


def main():
    global JPEG_B64
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=8089)
    ap.add_argument("--delay", type=float, default=3.0)
    ap.add_argument("--mode", default="ok")
    ap.add_argument("--pad", type=int, default=900_000, help="bytes of padding in the JPEG (a real label is ~1 MB)")
    ap.add_argument("--write", help="also write the canned JPEG to this file and exit")
    a = ap.parse_args()
    jpeg = make_jpeg(a.pad)
    if a.write:
        open(a.write, "wb").write(jpeg)
        print(f"wrote {a.write}: {len(jpeg)} bytes, {W} x {H}")
        return
    JPEG_B64 = base64.b64encode(jpeg).decode()
    STATE["mode"], STATE["delay"] = a.mode, a.delay
    print(f"fake_openai: {W} x {H} JPEG of {len(jpeg)} bytes; listening on port {a.port} (mode {a.mode}, delay {a.delay} s)")
    ThreadingHTTPServer(("0.0.0.0", a.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
