# Retro Amiga Drive – Web API

The contract between the drive's admin web page and its firmware. `tools/webdev.py --mock` fixtures (`firmware/tools/webdev_fixtures/`) follow it. Each feature that adds endpoints adds them here.

The server is `main/web.*` (guards, routing, workers, static files), `main/web_ws.*` (WebSocket hub, state providers), `main/webui.*` (menu manifest) and `main/api_*.cpp` (handlers). See DESIGN §12.

## 1. Conventions

**Transport.** Plain HTTP/1.1 on port 80, IPv4 only. The drive answers to its station address, `1.2.3.4` (setup network), `<wifi.host>` and `<wifi.host>.local` (default `amigadrive.local`).

**Guards** (in this order):

| Guard | Rule | Refusal |
|---|---|---|
| Allowlist | The peer address must be in `net.allow` (default: RFC 1918 ranges), the setup network `1.2.3.0/24` or loopback. Checked when the connection opens, before any request is read. | The TCP connection is closed with no response. The drive logs `web: refused <ip> (not on the allowlist)` at most once a minute per address. |
| Host | The `Host` header names the drive (see above; port optional, case-insensitive). | On the setup network: `302 Location: http://1.2.3.4/` (captive portal: phones open the page by themselves). On the user's network: `421 {"error":"wrong_host"}` (DNS-rebinding guard). |
| CORS preflight | `OPTIONS` is answered only for the developer origin (`web.devOrigin`). | `403 {"error":"forbidden"}` without CORS headers. |
| State-changing requests (POST, PUT, PATCH, DELETE) | Header `X-ARD: 1`. It isn't a CORS-safe header, so a cross-site page can't send it without a preflight, which the drive refuses. | `403 {"error":"forbidden"}` |
| Origin | If an `Origin` header is present, it must be `http://` + a name the drive answers to, or exactly `web.devOrigin`. | `403 {"error":"forbidden","message":"This request came from another web site, so the drive refused it."}` |
| JSON body | `Content-Type: application/json`, at most 16 KB (unless the route reads a raw body, e.g. uploads). | `415 {"error":"unsupported_type"}`; `413 {"error":"too_large"}` (the connection then closes) |
| WebSocket upgrade | The Host and Origin rules above (WebSockets ignore CORS). | `421` or `403` and the connection closes |

**Developer origin.** The advanced setting `web.devOrigin` (default empty), e.g. `http://localhost:8080`, is accepted as an Origin for state-changing requests and the WebSocket, and gets `Access-Control-Allow-Origin` and `Vary: Origin` on responses. Only `tools/webdev.py` needs it; reset it afterwards.

**Errors.** Every API error is JSON with a plain-language message for the user:
```json
{"error": "invalid", "message": "Nothing was changed: Eject gap must be between 300 and 10000 ms.", "detail": {"drive.gapMs": "Eject gap must be between 300 and 10000 ms."}}
```
`detail` is optional. Codes used so far: `forbidden`, `wrong_host`, `not_found`, `method` (405), `too_large`, `unsupported_type`, `bad_json`, `incomplete`, `invalid`, `no_set` (409), `busy`, `unsaved`, `scan_failed`, `internal`.

**Unknown paths.** `/api/*` → `404 {"error":"not_found"}`; a known path with the wrong method → `405 {"error":"method"}`. Any other GET path serves the web UI's file of that name, or `index.html` (client-side routes).

**Long requests.** Routes marked *async* below run in one of two web workers, so the server keeps answering other requests meanwhile. With both busy: `503 {"error":"busy","message":"The drive is busy with another transfer. Try again in a moment."}`. Retry after a moment.

**Caching.** API responses: `Cache-Control: no-store`. Web UI files: gzip (`Content-Encoding: gzip`), a strong `ETag`, `Cache-Control: no-cache` (`no-store` for `index.html`, so a firmware update shows at once); `If-None-Match` gets `304`.

**Text.** All JSON is UTF-8. Invalid byte sequences (a Latin-1 name, a log line from a driver) are replaced with U+FFFD.

**Numbers and names.** Times since boot are milliseconds (`ms`) or seconds (`uptimeS`). Wall-clock times are ISO 8601 UTC (`2026-11-27T03:59:40Z`), or `null` while the clock isn't set. Addresses are dotted IPv4 strings, `""` for none. Disk numbers in `drive` state are 1-based, `0` for none.

## 2. System

### `GET /api/info`
```json
{"name": "Retro Amiga Drive", "fw": "0.54", "idf": "v6.1", "chip": "ESP32-S3 rev 0.2, 2 cores",
 "mac": "02:00:00:00:00:01", "serial": "GW020000000001", "uptimeS": 17,
 "time": "2026-11-27T03:59:40Z", "timeValid": true, "buildDate": "Nov 27 2026 16:57:33",
 "partitions": {"running": "app0", "next": "app1"}}
```
`serial` is the USB serial number. `partitions.next` is where a firmware update would go.

### `GET /api/ui`
The menu manifest and capabilities. A page appears only when the capability it needs is on.
```json
{"pages": [{"id": "settings", "title": "Settings", "tip": "Wi-Fi, sound, drive behaviour and network access.",
            "icon": "prefs", "module": "pages/settings.js", "order": 80},
           {"id": "about", "title": "About", "tip": "Version, health and licences.",
            "icon": "info", "module": "pages/about.js", "order": 99}],
 "capabilities": {"console": true, "wifi": true}}
```
Sorted by `order`. `icon` names a symbol in `img/icons.svg`; `module` is the page's ES module, relative to the site root. Firmware: `webui::addPage({...})` in the owning module's `begin()` (a tip is required); `webui::setCapability(name, on)`. Pages are added by the features that own them; see [WEB_UI.md](WEB_UI.md).

### `GET /api/state`
Every state provider at once (as the WebSocket's `state` message, §5), for clients without a WebSocket.
```json
{"drive": {...}, "sys": {...}, "rev": {...}, "net": {...}}
```

### `POST /api/time` `{"epochMs": 1764215980000}`
Sets the clock from the browser's, only while it isn't set (no internet time on the setup network). → `{"set": true, "timeValid": true}`. `set` is false when the clock was already valid.

### `POST /api/system/restart` (async)
Saves disk changes first (up to 30 s), replies, and restarts 0.5 s later. → `{"ok": true, "message": "The drive is restarting."}`. If the changes couldn't be saved: `503 {"error":"unsaved"}` and no restart.

## 3. Settings

### `GET /api/settings`
The settings schema and current values, grouped. Secret values are never sent: `{"set": true|false}` instead.
```json
{"groups": [{"id": "drive", "title": "Drive", "tip": "...", "icon": "disk", "order": 10}],
 "settings": [{"key": "drive.gapMs", "group": "drive", "label": "Eject gap", "tip": "...", "type": "int",
               "value": 1500, "default": 1500, "min": 300, "max": 10000, "step": 1, "unit": "ms", "order": 1},
              {"key": "wifi.pass", "type": "secret", "value": {"set": true}, "...": "..."}],
 "restartNeeded": false}
```
Types: `bool`, `int` (`min`, `max`, `step`, `unit`), `enum` (`options: [{value, label, tip}]`), `string` and `secret` (`maxLen`, `minLen`, `pattern`: a regex character-class body), `text`, `list` (array of strings). Flags: `restart` (takes effect after a restart), `session` (not saved), `advanced` (behind "Show advanced").

### `PATCH /api/settings` `{"drive.gapMs": 2000, "sound.mute": true}`
All-or-nothing: every value is checked first, and if any is wrong (or a key is unknown) nothing changes.
- Values: JSON bool, number, string; an array of strings for a `list`; `null` puts a setting back to its default. A secret given as `{"set": ...}` is skipped.
- → `200 {"changed": ["drive.gapMs", "sound.mute"], "restart": false, "restartNeeded": false}`. `restart`: a changed setting needs a restart; `restartNeeded`: some setting changed since boot does.
- → `400 {"error":"invalid","message":"Nothing was changed: ...","detail":{"<key>":"<message>"}}`

**`ui.wizardDone`** (bool, advanced, group `ui` "Admin page"): the web UI offers its first-time setup to a browser on the setup network (1.2.3.x) while no Wi-Fi network is saved and this is off; finishing or skipping the setup sets it.

## 4. Console and log

### `GET /api/console/commands`
```json
{"commands": [{"name": "status", "usage": "", "help": "...", "tip": "...", "group": "drive",
               "flags": {"web": false, "danger": false, "slow": false}}]}
```

### `POST /api/console` `{"line": "status"}` (async)
Runs one console line, as typed on the UART. → `{"ok": true, "text": "...", "truncated": false}`. `ok` is false for an unknown command. Output past 16 KB is dropped (`truncated`). The line (passwords masked) goes into the log with source `web`.

### `GET /api/log?since=<seq>&max=<bytes>`
Lines with `seq > since` (default 0), oldest first, until their text reaches `max` bytes (default 16384, at most 32768).
```json
{"lines": [{"seq": 25, "ms": 88974, "src": "web", "lvl": "I", "text": "> status"}],
 "last": 25, "newest": 31, "gap": false}
```
- `src`: `console`, `evt` (drive events), `sys` (ESP-IDF), `web`. `lvl`: `E`, `W`, `I`, `D`, `V`.
- Pass `last` back as `since` for the next lines; `last < newest` means more are waiting.
- `gap`: lines after `since` were already dropped from the 64 KB ring, or `since` is from before a restart (the reply then starts again from the oldest line).

## 5. WebSocket `/ws`

At most 4 clients; another is closed at once with close code **1013** ("Too many connections: try again later"). Text frames, one JSON object each, field `t` the type.

**Server → client**

| `t` | Fields | When |
|---|---|---|
| `hello` | `fw`, `rev` (as the `rev` provider) | On connect |
| `state` | `d: {<provider>: {...}}`; `full: true` on the first one after subscribing | Every 250 ms check, only the providers whose state changed |
| `log` | `lines` (as `/api/log`), `gap: true` if lines were skipped | Every 100 ms while there are new lines (frames under 8 KB). New lines only: fetch history with `GET /api/log`. |
| `cmdout` | `id`, `ok`, `text`; `busy: true` if no worker was free | Reply to `cmd` |
| `toast` | `level` (`info`, `error`), `text` | Events for the user: "Joined …"; a disk going in ("Disk 2 of 4 of dpaint is in.", or an error when its file can't be read); "Disk ejected." (only when no other disk follows); "Changes saved." (only when saving took more than 1 s); an error when a save fails. Drive toasts are raised from the drive's event log in the main loop, never in the USB task. |
| `job` | `id`, `kind`, `state`, `pct`, `msg` | Long jobs (uploads, OTA; later features) |
| `pong` | | Reply to `ping` |

**Client → server**

| `t` | Fields | |
|---|---|---|
| `sub` | `topics`: any of `state`, `log`, `job`, `toast`, `rfid` | Replaces the subscription. Nothing but `hello` and replies is sent before it. |
| `cmd` | `id` (number), `line` | Runs a console line in a web worker (as `POST /api/console`) |
| `ping` | | |

**Flow control.** A client more than 64 KB behind skips log lines and then gets `{"t":"log","gap":true}`. A client that takes nothing for 2 s, or sends nothing (not even a pong) for 60 s, is closed; the server pings every 20 s (browsers answer automatically). Frames larger than 2 KB from a client close it.

**Liveness (the web UI).** `sys` changes every 2 s, so a subscribed client always hears from the drive within 2 s. The web UI sends `ping` after 2 s of silence, shows the Guru Meditation band after 3 s, and drops the socket and reconnects after 4.5 s: a restarting drive never closes its sockets, and TCP alone takes minutes to notice. When contact returns after the band, the page reloads itself: the drive may have new firmware with a new web UI.

**State providers** (`state::provide(name, fn, periodMs)` in the owning module; a new feature gets live data this way with no hub changes):

| Provider | Fields | Checked |
|---|---|---|
| `drive` | `set`, `disk` (1-based, 0 none), `pending`, `count`, `present`, `loading`, `writeProtected`, `hd`, `diskChange`, `unsavedSectors`, `gapMs` (time left before `pending` goes in; 0 when nothing is pending), `path`, `volume` (the disk's AmigaDOS volume name from its RAM copy, `""` for none or a non-DOS disk), `disks` (the loaded set's disk paths, disk 1..N; empty with no set), `motor`, `cyl`, `side`, `unit` (the selected drive unit, −1 none), `bus` (`none`, `ibmpc`, `shugart`), `reading`, `writing`, `usb: {mounted, dtr, emulator}`, `led` (`off`, `blue`, `green`, `red`, `saving`) | 250 ms |
| `net` | `state` (`setup`, `joining`, `connected`, `fallback`), `ssid`, `ip`, `mask`, `gw`, `dns`, `rssi`, `channel`, `host`, `lastError`, `timeValid`, `ap: {up, forced, clients, ssid, ip}` | 250 ms |
| `tracks` | `read`, `write`: 160 numbers each, one per track (cylinder × 2 + head): seconds since the track was last read / written, capped at 60 (60 = a minute or more, or never) | 1 s |
| `sys` | `fw`, `uptimeS`, `heapFree`, `heapMin` (internal RAM, bytes), `psramFree`, `psramMin`, `tempC` (chip, or null), `timeValid` | 2 s |
| `rev` | `settings` (bumps on every settings change), `ui` (bumps when the manifest changes) | 250 ms |

## 6. Drive (DF0)

Plain requests in the server task: none of these waits for file I/O (an inserted file is read by the storage task; the drive reports "loading" meanwhile).

### `POST /api/drive/insert` `{"set": "dpaint", "disk": 2}`
Ejects any disk and puts disk `disk` (1-based; 0 or absent = disk 1) of the collection in, after the eject gap if a disk was in (at once if the drive was empty). The console's `insert <set> [disk]` does the same. → `{"ok": true, "message": "Changing disks."}`. Unknown collection: `400 {"error":"invalid","message":"There's no collection called 'xyz'."}`; a disk past the end: `400 … "The collection 'dpaint' has 4 disks."`.

### `POST /api/drive/next`
As pressing BOOT: the next disk of the collection, after the gap (a press during the gap moves on again). → `{"ok": true, …}`; with no collection in the drive `409 {"error":"no_set"}`.

### `POST /api/drive/eject`
As holding BOOT: eject, and the drive stays empty with no collection. → `{"ok": true, "message": "The drive is empty."}`.

### `POST /api/drive/sync` (async, up to 30 s)
Saves the Amiga's changes now instead of after the idle delay. → `{"saved": true|false, "message": "..."}`.

### `GET /api/drive/dir`
The disk's AmigaDOS volume and root directory, read from its RAM copy (so it includes changes not yet saved).
```json
{"present": true, "loading": false, "path": "/images/test_a.adf", "hd": false, "unsaved": 0,
 "dos": "OFS", "ok": true, "volume": "TEST_A", "totalBlocks": 1760, "bitmapValid": true, "freeBlocks": 1754,
 "badBlocks": 0, "entries": [{"name": "README", "kind": "file", "size": 100, "bad": false}]}
```
Without a disk only the first five fields. `ok: false` with `error` for a disk without a readable AmigaDOS root (many games); `dos` is `""` when the boot block isn't "DOS". `kind`: `file`, `dir`, `link`, `other`; `bad`: the entry's header checksum is wrong. Free space counts blocks 2..N−1 (`totalBlocks − 2` usable).

### `GET /api/drive/stats`
The drive's counters since boot (console `stats`): `events`, `inserts`, `ejects`, `buttonPresses`, `dskchgSets`, `dskchgClears`, `cylinder`, `head`, `seeks`, `steps`, `stepsIn`, `stepsOut`, `directionChanges`, `stepsPerSecond`, `seekTimeMs`, `noClickSteps`, `motorOn`, `motorStarts`, `motorRunS`, `reads`, `readKB`, `readTimeMs`, `writes`, `sectorsWritten`, `erases`, `resets`, `commsResets`, `watchdogs`, `abandoned`, `loads`, `loadMsMax`, `flushes`, `flushedSectors`, `flushMsMax`, `flushMsTotal`, `flushFailures`.

### `GET /api/sets`
The collections the drive knows (from `/disks.txt` or the built-in list).
```json
{"source": "disks.txt", "current": "dpaint",
 "sets": [{"name": "dpaint", "disks": [{"path": "/images/dp5.2_1.adf", "readOnly": false}]}], "warnings": []}
```
`readOnly` is true for a `!` entry and for `builtin:`/`embedded:` images. `warnings`: problems found in `disks.txt`, one per line.

## 7. Network

### `GET /api/net`
The `net` provider's fields, plus the allowlist and the caller's own address (so the page can warn before an allowlist change would lock this browser out):
```json
{"state": "connected", "ssid": "HomeNetwork", "ip": "192.168.1.50", "...": "...",
 "allow": ["10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"], "always": ["1.2.3.0/24"], "callerIp": "192.168.1.20"}
```
Change the allowlist with `PATCH /api/settings {"net.allow": [...]}`.

### `GET /api/wifi/scan` (async, 2–4 s)
→ `{"networks": [{"ssid": "HomeNetwork", "rssi": -41, "secure": true, "channel": 1}]}`, strongest first, one entry per name. `503 {"error":"scan_failed"}` while the drive is busy connecting.

### `POST /api/wifi/join` `{"ssid": "HomeNetwork", "pass": "..."}` (async, up to 30 s)
Saves the network and joins it, keeping the setup network up meanwhile (it turns off 60 s after a successful join made from it). → `{"ok": true, "ip": "192.168.1.50", "host": "amigadrive.local"}` or `{"ok": false, "error": "Wrong password"}`; after 30 s without an outcome `{"ok": false, "pending": true}`. The outcome is also sent as a `toast` and a `net` state change, since a browser on the setup network may lose the connection. The password is never logged or returned.

### `POST /api/wifi/forget`
Clears the saved network and starts the setup network. → `{"ok": true, "message": "..."}`
