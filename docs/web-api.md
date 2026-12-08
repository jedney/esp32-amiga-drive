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
`detail` is optional. Codes used so far: `forbidden`, `wrong_host`, `not_found`, `method` (405), `too_large`, `unsupported_type`, `bad_json`, `incomplete`, `invalid`, `no_set` (409), `busy`, `unsaved`, `scan_failed`, `internal`; the library (§8): `conflict` (409: a name or file already used, already in or not in the Trashcan), `in_drive` (409: the disk is in the drive, or in the collection in the drive: eject it first), `system` (409: a firmware disk can't be deleted or unprotected), `blocked` (409: a collection with a disk in the Trashcan can't be inserted), `missing` (404: the disk's file isn't there), `storage` (500: the change couldn't be saved; nothing changed), `locked` (503: the library was saved by newer firmware and can't be changed); storage (§9): `no_card` (409: the SD card isn't in), `in_library` (409: the file is a disk in the library, or in the Trashcan), `not_empty` (409: a folder with files in it), `storage` (409 from a move or file operation that can't be done now, e.g. the card is out or full); the catalogue (§10): `catalogue_missing` (503), `bad_query`, `bad_limit`, `bad_crc`; adding disks (§8): `not_adf` (400: not 880 KB or 1.76 MB), `duplicate` (409, `detail` `{id, name}`: the library has this disk), `no_target` (409: the chosen storage can't be used now), `no_space` (507: not enough free space), `exists` (409: a file is already there).

**Unknown paths.** `/api/*` → `404 {"error":"not_found"}`; a known path with the wrong method → `405 {"error":"method"}`. Any other GET path serves the web UI's file of that name, or `index.html` (client-side routes).

**Long requests.** Routes marked *async* below run in one of three web workers, so the server keeps answering other requests meanwhile. With all three busy: `503 {"error":"busy","message":"The drive is busy with another transfer. Try again in a moment."}`. Retry after a moment.

**Caching.** API responses: `Cache-Control: no-store`. Web UI files: gzip (`Content-Encoding: gzip`), a strong `ETag`, `Cache-Control: no-cache` (`no-store` for `index.html`, so a firmware update shows at once); `If-None-Match` gets `304`.

**Text.** All JSON is UTF-8. Invalid byte sequences (a Latin-1 name, a log line from a driver) are replaced with U+FFFD.

**Numbers and names.** Times since boot are milliseconds (`ms`) or seconds (`uptimeS`). Wall-clock times are ISO 8601 UTC (`2026-11-27T03:59:40Z`), or `null` while the clock isn't set. Addresses are dotted IPv4 strings, `""` for none. Disk numbers in `drive` state are 1-based, `0` for none.

## 2. System

### `GET /api/info`
```json
{"name": "Retro Amiga Drive", "fw": "0.54", "idf": "v6.1", "chip": "ESP32-S3 rev 0.2, 2 cores",
 "mac": "02:00:00:00:00:01", "serial": "GW020000000001", "uptimeS": 17,
 "time": "2026-11-27T03:59:40Z", "timeValid": true, "buildDate": "Nov 27 2026 16:57:33",
 "partitions": {"running": "app0", "next": "app1"}, "ota": {…}}
```
`serial` is the USB serial number. `partitions.next` is where a firmware update would go. `ota`: the firmware slots, as `GET /api/ota` (§14).

### `GET /api/ui`
The menu manifest, the UI level and capabilities. A page appears only when the capability it needs is on.
```json
{"level": "clean",
 "pages": [{"id": "settings", "title": "Settings", "tip": "Wi-Fi, sound, drive behaviour and network access.",
            "icon": "prefs", "module": "pages/settings.js", "order": 80, "level": "clean"},
           {"id": "console", "title": "Console", "tip": "Live messages from the drive, and a command line for advanced use.",
            "icon": "console", "module": "pages/console.js", "order": 70, "level": "setup"}],
 "capabilities": {"console": true, "wifi": true}}
```
Sorted by `order`. `level`: the setting `ui.level` (`clean`, `setup` or `advanced`), the same for every browser; a page's `level` is the lowest UI level that shows it (`clean` or `setup`). The manifest lists every page whatever the level: the page filters the menu, and explains a hidden page opened by its address ([WEB_UI.md](WEB_UI.md) §6). A change of `ui.level` moves `rev.ui`, so open pages rebuild their menu. `icon` names a symbol in the theme's icon sheet (`img/icons*.svg`); `module` is the page's ES module, relative to the site root. Firmware: `webui::addPage({...})` in the owning module's `begin()` (a tip is required; the last field, `level`, is `"setup"` for a page the Clean level leaves out); `webui::setCapability(name, on)`. Pages are added by the features that own them; see [WEB_UI.md](WEB_UI.md).

### `GET /api/state`
Every state provider at once (as the WebSocket's `state` message, §5), for clients without a WebSocket.
```json
{"drive": {...}, "sys": {...}, "rev": {...}, "net": {...}}
```

### `POST /api/time` `{"epochMs": 1764215980000}`
Sets the clock from the browser's, only while it isn't set (no internet time on the setup network). → `{"set": true, "timeValid": true}`. `set` is false when the clock was already valid.

### `POST /api/system/restart` (async)
Saves disk changes first (up to 30 s), replies, and restarts 0.5 s later. → `{"ok": true, "message": "The drive is restarting."}`. If the changes couldn't be saved: `503 {"error":"unsaved"}` and no restart. While changes wait for an SD card that was taken out (§9, orphans): `409 {"error":"unsaved"}` (a restart would lose them).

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
| `state` | `d: {<provider>: {...}}`; `full: true` on the first one after subscribing | Every 250 ms check, only the providers whose state changed; a watched provider also at its fast rate, one provider a frame |
| `log` | `lines` (as `/api/log`), `gap: true` if lines were skipped | Every 100 ms while there are new lines (frames under 8 KB). New lines only: fetch history with `GET /api/log`. |
| `cmdout` | `id`, `ok`, `text`; `busy: true` if no worker was free | Reply to `cmd` |
| `toast` | `level` (`info`, `error`), `text` | Events for the user: "Joined …"; "Lemmings (disk 1) inserted from its tag." and the errors of a tag that can't put its collection in; a disk going in ("Disk 2 of 4 of dpaint is in.", or an error when its file can't be read); "Disk ejected." (only when no other disk follows); "Changes saved." (only when saving took more than 1 s); an error when a save fails. Drive toasts are raised from the drive's event log in the main loop, never in the USB task. |
| `job` | `id`, `kind`, `state` (`queued`, `running`, `done`, `failed`, `cancelled`), `pct`, `msg`; moves (`kind` `move`) add `what` (`disk`, or `label`: `diskId` is then the collection's id), `diskId`, `name`, `from`, `to` (`internal`/`sd`), `path` (the new file, when done), `done`, `total` (bytes), `batch`, `k`, `n` (k of n in a batch) | Long jobs: moving disk images (§9); `kind` `upload` (`name`; `running` while an uploaded or blank disk is written, then `done` or `failed`) and `rescan` (`done`, `total` files, `name` the file being read; `GET /api/storage/rescan` has the report) (§8); `label` (a label made with OpenAI, §12: `coll`, `name`, `stage` `contacting`/`drawing`/`downloading`/`saving` then the final state, `msg` "Drawing your label… 35 s", `elapsed` s; when `done`, `candidate` (its URL) and `notice` if the references were dropped); later OTA. Sent on every state change and at most every 250 ms while running. |
| `rfid` | `event` (`arrived`, `left`), `uid`; a linked tag adds `coll`, `collName`, `disk`; an unknown tag that arrived adds `unknown` (its UID) | A tag arrived on or left the reader (§11). The web UI offers to link an unknown one. |
| `pong` | | Reply to `ping` |

**Client → server**

| `t` | Fields | |
|---|---|---|
| `sub` | `topics`: any of `state`, `log`, `job`, `toast`, `rfid` | Replaces the subscription. Nothing but `hello` and replies is sent before it. |
| `cmd` | `id` (number), `line` | Runs a console line in a web worker (as `POST /api/console`) |
| `watch` | `names`: provider names | Sends those providers at their fast rate (`touch`, `leds`: every 100 ms while they change), to this client only; replaces the previous list, `[]` stops. Needs the `state` subscription. Other names are ignored. |
| `ping` | | |

**Flow control.** A client more than 64 KB behind skips log lines and then gets `{"t":"log","gap":true}`. A client that takes nothing for 2 s, or sends nothing (not even a pong) for 60 s, is closed; the server pings every 20 s (browsers answer automatically). Frames larger than 2 KB from a client close it.

**Liveness (the web UI).** `sys` changes every 2 s, so a subscribed client always hears from the drive within 2 s. The web UI sends `ping` after 2 s of silence, shows the Guru Meditation band after 3 s, and drops the socket and reconnects after 4.5 s: a restarting drive never closes its sockets, and TCP alone takes minutes to notice. When contact returns after the band, the page reloads itself: the drive may have new firmware with a new web UI.

**State providers** (`state::provide(name, fn, periodMs, watchedMs)` in the owning module; a new feature gets live data this way with no hub changes). They run only while a WebSocket client subscribes to `state` (and for `GET /api/state`), so a provider must only read state, with no side effects:

| Provider | Fields | Checked |
|---|---|---|
| `drive` | `set`, `setId` (the collection id; `"quick"` for a quick insert, `""` none), `quick`, `disk` (1-based, 0 none), `pending`, `count`, `present`, `loading`, `writeProtected`, `hd`, `diskChange`, `unsavedSectors`, `gapMs` (time left before `pending` goes in; 0 when nothing is pending), `path`, `volume` (the disk's AmigaDOS volume name from its RAM copy, `""` for none or a non-DOS disk), `disks` (the loaded set's disk paths, disk 1..N; empty with no set), `motor`, `cyl`, `side`, `unit` (the selected drive unit, −1 none), `bus` (`none`, `ibmpc`, `shugart`), `reading`, `writing`, `usb: {mounted, dtr, emulator}`, `led` (`off`, `blue`, `green`, `red`, `saving`) | 250 ms |
| `net` | `state` (`setup`, `joining`, `connected`, `fallback`), `ssid`, `ip`, `mask`, `gw`, `dns`, `rssi`, `channel`, `host`, `lastError`, `timeValid`, `ap: {up, forced, clients, ssid, ip}` | 250 ms |
| `tracks` | `read`, `write`: 160 numbers each, one per track (cylinder × 2 + head): seconds since the track was last read / written, capped at 60 (60 = a minute or more, or never) | 1 s |
| `sys` | `fw`, `uptimeS`, `heapFree`, `heapMin` (internal RAM, bytes), `psramFree`, `psramMin`, `tempC` (chip, or null), `timeValid` | 2 s |
| `rev` | `settings` (bumps on every settings change), `ui` (bumps when the manifest changes) | 250 ms |
| `library` | `rev` (bumps on every library change: refetch lists when it moves), `disks`, `collections` (not in the Trashcan), `trash` (disks + collections in the Trashcan) | 250 ms |
| `sd` | `present`, `mounted`, `ejected` (safely removed, still in), `type` (`SDSC`, `SDHC`, `SDXC`), `name`, `fs` (`FAT32`…), `sizeMB`, `freeMB`, `cardMB`, `mhz`, `bits` (the bus width: 4, or 1), `error` (why a card that's there can't be used, plain language) | 500 ms |
| `storage` | `orphans` (changes waiting for an SD card that was taken out), `orphanSectors`, `jobs` (a move is queued or running) | 500 ms |
| `catalogue` | `present`, `version`, `records`, `crcOk` (`null` until the boot-time check has run) | 1 s |
| `touch` | The touch logo (§13, `GET /api/touch`) | 1 s; 100 ms watched |
| `leds` | `front: {on, duty` (`leds.front`, %), `onCount` (times it came on since boot), `onMs` (time lit)`}` | 1 s; 100 ms watched |
| `sound` | The drive sounds (§15, `GET /api/sound`) | 250 ms |
| `rfid` | `enabled`, `reader: {found` (a reader answered since power-up), `ok`, `state` (`starting`, `ready`, `not_responding`, `off`), `version` (`"0x92"`), `chip`, `errors`, `collisions}`, `present` (`null`, or the tag on the reader: `{uid, bytes, atqa, sak, kind, sim, mapped}`; `mapped` is `null` for a tag that isn't linked, else `{coll, collName, disk, of, nickname, trashed}`), `sim` (a simulated tag is set) | 250 ms |

## 6. Drive (DF0)

Plain requests in the server task: none of these waits for file I/O (an inserted file is read by the storage task; the drive reports "loading" meanwhile).

### `POST /api/drive/insert` `{"set": "dpaint", "disk": 2}`
Ejects any disk and puts disk `disk` (1-based; 0 or absent = disk 1) of the collection (by name) in, after the eject gap if a disk was in (at once if the drive was empty). The console's `insert <set> [disk]` does the same; `POST /api/collections/{id}/insert` does it by id (§8). → `{"ok": true, "message": "Changing disks."}`. Unknown collection: `400 {"error":"invalid","message":"There's no collection called 'xyz'."}`; a disk past the end: `400 … "The collection 'dpaint' has 4 disks."`; a collection with a disk in the Trashcan: `400` with that reason.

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
The collections the drive can insert, as media sees them (from the library, in order; plus the quick-insert set while it is in the drive).
```json
{"source": "library", "current": "dpaint",
 "sets": [{"name": "dpaint", "id": "c1", "blocked": "", "disks": [{"path": "/images/dp5.2_1.adf", "readOnly": false}]}], "warnings": []}
```
`readOnly` is true for a write-protected disk and for `builtin:`/`embedded:` images. `blocked`: why it can't be inserted now (a disk in the Trashcan), `""` if it can. `warnings`: one line per blocked collection.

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

## 8. Library: disks, collections, Trashcan

The user's disks and collections (DESIGN §3), in `main/api_library.cpp`. Reads come from memory; every change is appended to the library's journal, so those routes are **async**, as are the ones that read files. After a change the `library` state's `rev` goes up (§5). Ids are strings: `d<n>` for disks, `c<n>` for collections.

**A disk** (lists leave out `notes`, `label` and `collections`):
```json
{"id": "d1", "name": "dp5.2_1", "title": "", "path": "sd:/amiga/images/dpaint/dp5.2_1.adf", "location": "sd",
 "bytes": 901120, "hd": false, "crc32": "62746b9f", "sha1": "b998…", "volume": "DPaintV_Install", "dos": "OFS",
 "readOnly": false, "system": false, "publisher": "", "year": null,
 "catalogue": {"id": "deluxe-paint-v-v5-2", "disk": 1, "of": 4}, "catalogueNone": false,
 "added": "2026-11-27T09:58:15Z", "updated": "…",
 "missing": false, "inserted": true, "inSets": 1, "keywords": [],
 "notes": "", "label": "", "collections": [{"id": "c1", "name": "dpaint"}]}
```
- `location`: `internal`, `sd` or `program` (`builtin:`/`embedded:`, the firmware's own: `system`, always `readOnly`).
- `bytes`, `crc32`, `sha1`, `volume`, `dos` are filled in by the drive in the background (`""`/0 until then; `dos` `""` for a non-DOS disk). `missing`: the file isn't there. `inserted`: it's the disk in the drive. `inSets`: how many collections use it. `trashed` (a time) only appears in the Trashcan.
- `catalogue`: the catalogue title this file is (§10, DESIGN §15), `{id, disk, of}` (`of` 0 = unknown), or `null`. Set automatically when the disk's CRC32 matches exactly one catalogue title, or by PATCH; kept when the Amiga's writes change the file. `catalogueNone`: the user cleared it, so the drive doesn't recognise the disk again. **`GET /api/disks/{id}`** resolves the link to the title while the catalogue is installed: `"catalogue": {"id", "name", "type", "year", "publisher", "disk", "of"}`; with no link it adds `"candidates": [{"id", "name", "type", "year", "publisher", "disk", "of"}]`, every title holding its CRC32 (several for a pack, `[]` for none). An ID the catalogue doesn't know stays as `{id, disk, of}`.

**A collection** (`GET /api/collections/{id}` adds `diskList`):
```json
{"id": "c1", "name": "dpaint", "title": "", "notes": "", "disks": ["d1", "d2", "d3", "d4"], "count": 4,
 "label": true, "labelEtag": "badf01ec-3a65882a-1", "order": 0, "catalogueId": "deluxe-paint-v-v5-2", "added": "…", "updated": "…", "lastInserted": "…", "blocked": "", "inserted": true, "missing": 0,
 "diskList": [{"id": "d1", "name": "dp5.2_1", "path": "/images/dp5.2_1.adf", "volume": "DPaintV_Install",
               "readOnly": false, "missing": false, "trashed": false}]}
```
`label`: the collection has a label picture (§12), `labelEtag` changes with it (`""` without one): lists show `GET /api/labels/{id}?thumb=1&v=<labelEtag>` only for collections that have one. `catalogueId`: the catalogue title the collection holds, or `null`; `GET /api/collections/{id}` adds `"catalogue": {"id", "name", "type", "year", "publisher"}` while the catalogue is installed and knows it. `blocked`: why it can't go into the drive now (a disk in the Trashcan), `""` if it can. `missing`: how many of its disks have no file. `order`: its place in the list; the first is the default at power-up (`drive.startup`).

**Validation** (`400 invalid` with a plain message unless noted): names 1–64 characters, no commas or control characters; collection names unique, case-insensitively (`409 conflict`: "There's already a collection called 'X'."); 1–10 disks, each known, none newly added from the Trashcan; one disk per file (`409 conflict`); titles ≤ 128 characters, notes ≤ 2000, ≤ 20 keywords of ≤ 32 characters, year 1970–2100 or null. Unknown fields in a PATCH are refused.

### `GET /api/disks` (async)
All disks not in the Trashcan, ranked by `q`, streamed in pieces. → `{"rev": 12, "count": 10, "disks": [...]}`. Each `catalogue` link also has the title's `name` while the catalogue is installed (`{"id", "disk", "of", "name"}`), so a list can show and search it. Query:
- `q`: every word must appear in the name, title, file name, volume, keywords, notes, publisher or the name of a collection that uses it (case-insensitive). Ranked: the whole name, then names starting with `q`, then the rest; by name within each.
- `crc32` (+ `bytes`): duplicate lookup (the background checks must have run).
- `location` (`internal`, `sd`, `program`), `hd`, `readOnly`, `missing` (`1`/`0`), `unassigned=1` (no collection uses it).

### `GET /api/disks/{id}`
The disk with `notes`, `label` and `collections`. Trashed disks too (with `trashed`). `404 not_found`.

### `PATCH /api/disks/{id}` `{"name": "Lemmings (Disk 1)", "readOnly": true}` (async)
Any of `name`, `title`, `notes`, `keywords` (list), `readOnly`, `publisher`, `year` (number or null), `catalogue` (`{"id": "deluxe-paint-v-v5-2", "disk": 2, "of": 4}`, or `null` to clear it: then `catalogueNone` is set and the drive won't recognise the disk again until a link is set). A catalogue ID is 1–128 characters with no control characters, `disk` 1–24, `of` 0–20; while the catalogue is installed the ID must be one of its titles (`400 invalid`). → the disk. A firmware disk can't be unprotected (`409 system`); a disk in the Trashcan can't be changed (`409 conflict`). Changing the write protection of the disk in the drive applies at once.

### `DELETE /api/disks/{id}` (async)
Moves the disk to the Trashcan: its file goes to `/trash/<id>-<file>`. `?permanent=1` deletes the record and its file for good (from the Trashcan or not). → `{"ok": true, "id": "d5", "message": "dp5.2_2 is in the Trashcan."}`. Refused: the disk in the drive, or in the collection in the drive (`409 in_drive`, "… Eject it first."), a firmware disk (`409 system`). Collections that use a trashed disk stay, `blocked` until it's back or removed from them.

### `GET /api/disks/{id}/dir` (async)
The disk's AmigaDOS volume and root directory, read from its file (or, for the disk in the drive, from its RAM copy: `fromDrive: true`). The fields of `GET /api/drive/dir` (§6) after `id`, `path`, `fromDrive`. `404 missing` when the file isn't there.

### `POST /api/disks/{id}/insert`
**Quick insert:** the disk goes in on its own, as a transient collection `(quick) <name>` (`drive.setId` `"quick"`), not saved and dropped by the next insert or eject. → `{"ok": true, "message": "Changing disks."}`.

### `POST /api/disks/upload?name=<file name>&location=auto|internal|sd` (async, raw body)
Adds a disk image: the body is the ADF itself (`Content-Type: application/octet-stream`, `Content-Length` required). Optional query: `collection=<id>` and `disk=<n>` (also put it into that collection, at place n, 1-based; at the end without), `catalogueId=<id>&catalogueDisk=<n>&catalogueOf=<N>` (the user's choice of catalogue title; checked as a PATCH's), `title=` (the disk's title), `allowDuplicate=1`.
- Before reading the body: the size must be 901,120 or 1,802,240 bytes (`400 not_adf`, "This isn't an Amiga disk image: ADF files are 880 KB or 1.76 MB."); a usable name (`400 invalid`); where it goes (`location`, default `auto` = `storage.images`; `409 no_target` when that is the SD card and it's out); free space (`507 no_space`); one upload at a time (`503 busy`). A refused body up to 2 MB is read and dropped so the answer arrives; a bigger one closes the connection.
- The body is received into PSRAM with its CRC32 and SHA-1. A live disk with the same SHA-1: `409 duplicate` with `detail: {id, name}` ("This disk is already in your library, as X."), unless `allowDuplicate=1`.
- The file: the given name made safe (no `/ \ : * ? " < > |`, commas or control characters; spaces collapsed; `.adf` forced; at most 120 bytes; `name (2).adf` when taken) in `/images/` or `sd:<sd.root>/images/`, written as `.part`, `fsync`ed and renamed.
- The record: name = the file's stem; title = `title`, else the catalogue title, else the name's title (TOSEC and "Disk n of N" names, DESIGN §3); year and publisher from the name or the catalogue; the checks (size, CRC32, SHA-1, volume, DOS type) filled in; `catalogue` = the choice, else the one title holding this CRC32.
→ `201` with the disk (as `GET /api/disks/{id}`) plus `suggest: {base, n, of, year, publisher}` (what the name says), `writeMs` (the time the file took to write) and, if the collection couldn't take it, `collectionError`. A `job` message (`kind` `upload`) covers the write.

### `POST /api/disks/blank` `{"name": "Saves", "volume": "Saves", "fs": "OFS", "hd": false, "location": "auto"}` (async)
Makes an empty, formatted AmigaDOS disk and adds it as an upload is. `name` (required) is the disk's name and file name; `volume` the AmigaDOS name (1–30 Latin-1 characters, no `:` or `/`; default: the name, cut to fit); `fs` `OFS` (default), `FFS`, `OFS-INTL`, `FFS-INTL`; `hd` (default false); `location`; optional `collection`, `disk`. Not bootable. → `201` with the disk. `400 invalid` for a bad volume name or file system.

### `GET /api/disks/{id}/image` (async)
Downloads the disk image (`Content-Disposition: attachment; filename="<name>.adf"`, plus `filename*` in UTF-8). The disk in the drive is read from its RAM copy, so it includes the Amiga's latest writes (header `X-ARD-Source: drive`); a disk change during the download ends it early. `404 missing`, `409 no_card`.

### `POST /api/disks/import` `{"paths": ["sd:/amiga/images/Lemmings (Disk 1 of 2).adf"]}` (async)
Adds image files already on storage (found by a rescan) as disks without a collection, named after their files (title, year and publisher from the name); the files stay where they are. At most 500. → `{"ok": true, "added": [{"path", "id", "name"}], "failed": [{"path", "message"}], "message": "Added 2 disks to the library."}`.

### `POST /api/storage/rescan`, `GET /api/storage/rescan` (async), `POST /api/storage/rescan/cancel`
The drive looks for image files nobody added by itself (at power-up and whenever the SD card goes in, DESIGN §3 "Where files live"); POST asks for that scan now and answers at once (`202`, `state` `queued` until the storage task starts it). The scan walks `/images` and `sd:<sd.root>/images` (4 folders deep) for `.adf` files no disk uses, reads each in the storage task's spare time, and **imports them**: a missing disk's file found again is relinked; a file in `images/` becomes a disk without a collection; a folder's files go to the collection whose folder it is, or make a new collection named after the folder, in disk order. Progress comes as `job` messages (`kind` `rescan`); new disks also bring a `toast`. GET gives the progress and the last report:
```json
{"id": 3, "state": "done", "done": 3, "total": 3, "current": "", "message": "Added 2 disks, and the collection Lemmings. 1 disk is missing.", "started": "…",
 "report": {"finished": "…", "sd": true, "cancelled": false, "added": 2, "relinked": 0,
   "madeCollections": ["Lemmings"], "grewCollections": [],
   "found": [{"path": "sd:/amiga/images/Lemmings/Lemmings (Disk 1 of 2).adf", "location": "sd", "bytes": 901120, "image": true, "readable": true,
              "crc32": "1a2b3c4d", "volume": "Lemmings", "dos": "OFS", "outcome": "added", "diskId": "d42",
              "collection": {"id": "c9", "name": "Lemmings"}, "why": "",
              "suggest": {"base": "Lemmings", "n": 1, "of": 2, "year": null, "publisher": ""},
              "catalogue": [{"id": "…", "name": "Lemmings", "disk": 1, "of": 2}]}],
   "missing": [{"id": "d9", "name": "old game", "path": "sd:/amiga/images/old game.adf", "location": "sd"}]}}
```
`state`: `none`, `queued`, `running`, `done`, `cancelled`. `outcome`: `added`, `relinked` (`diskId`: the disk found again), `not_image` (not the size of an ADF), `unreadable`, `skipped` (`why`). `collection`: where an added disk went (`null`: none; `why` says when a collection was full). `catalogue`: every title holding that CRC32. `missing`: disks whose files are still gone. `report` is `null` before the first scan. Cancel stops reading; what was read is imported.

### `PUT /api/storage/{vol}/file?path=/amiga/images/x.adf` (async, raw body)
Writes a file of at most 2 MB onto a volume (folders made as needed), e.g. an image to find with a rescan. Never over an existing file (`409 exists`) or into the library's folder `/db` (`409 system`). → `201 {"ok": true, "path": "sd:/amiga/images/x.adf", "bytes": 901120, "message": "x.adf is saved."}`.

### `GET /api/collections`
→ `{"rev": 12, "current": "c1", "collections": [...]}` (not in the Trashcan, in order). `?q=`: every word in the name, title, notes or a disk's name or volume. `current`: the collection id in the drive (`"quick"`, or `""`).

### `POST /api/collections` `{"name": "lemmings", "title": "Lemmings", "disks": ["d42", "d43"]}` (async)
→ `201` with the collection (with `diskList`), plus `copied`. It goes at the end of the list. **A disk's file belongs to one collection** (its folder, DESIGN §3): a file disk another collection already holds is copied for this one (a new disk with the same details; seconds on the SD card, ~11 s in the drive's memory each), the copy goes in instead, and `copied` counts them. Built-in disks are never copied.

### `GET /api/collections/{id}`, `PATCH /api/collections/{id}` (async), `DELETE /api/collections/{id}` (async)
PATCH (and POST) any of `name`, `title`, `notes`, `disks` (the new list, in order), `cover` (accepted, no longer used), `order`, `catalogueId` (a catalogue title's ID, or `null`; checked as a disk's) → the collection. If it is in the drive: renamed or reordered, the disk stays in (renumbered, no disk change); removing the disk in the drive ejects it. DELETE moves it to the Trashcan (only the record: its disks stay); `?permanent=1` deletes it and its RFID tags for good. → `{"ok": true, "id": "c7", "ejected": false, "message": "..."}`; a collection in the drive is ejected (`ejected: true`). PATCH answers with `copied` too: disks newly put into it that another collection holds are copied, as for POST.

### `POST /api/collections/{id}/insert` `{"disk": 2}`
Inserts disk `disk` (1-based; 0, absent or no body = disk 1). → `{"ok": true, "message": "Changing disks."}`; `409 blocked` with the reason; `404 not_found` (also for one in the Trashcan).

### `POST /api/collections/reorder` `{"ids": ["c3", "c1"]}` (async)
These first, in this order; the rest keep theirs after them. → as `GET /api/collections`.

### `GET /api/trash` (async)
→ `{"disks": [...], "collections": [...], "count": 2, "bytes": 901120}`: each with `trashed` (when); `bytes`: the space their files take.

### `POST /api/trash/{kind}/{id}/restore` (async)
`kind` `disk` or `coll`. A disk's file moves back, as `<name> (restored).adf` if the name is now taken; a collection whose name is taken comes back as `<name> (restored)`. → `{"ok": true, "id": "d5", "message": "dp5.2_2 is back."}`.

### `POST /api/trash/empty` (async)
Deletes everything in the Trashcan for good. → `{"ok": true, "message": "Emptied the Trashcan: 1 disk and 1 collection, 880 KB freed.", "disks": 1, "collections": 1, "bytes": 901120, "problems": []}`.

### `GET /api/library/export`
The collections as `disks.txt` (`text/plain`, `Content-Disposition: attachment; filename="disks.txt"`): one line per collection, `!` before a write-protected disk; disks in the Trashcan are left out.

### `POST /api/library/import` `{"text": "lemmings,/images/Lemmings1.adf,/images/Lemmings2.adf\n"}` (async)
Merges a `disks.txt`: a disk per new file (write-protected for `!`), a collection per line; a line whose name exists replaces that collection's disks. → `{"ok": true, "collectionsAdded": 1, "collectionsUpdated": 0, "collectionsUnchanged": 7, "disksAdded": 2, "warnings": ["line 3: bad path …"], "message": "Imported: …"}`.

### `GET /api/library/stats`
```json
{"rev": 12, "disks": 10, "collections": 7, "tags": 0, "trash": {"disks": 0, "collections": 0},
 "journal": {"bytes": 3289, "liveBytes": 2490, "linesAtBoot": 21, "skippedAtBoot": 0, "compactions": 0, "lastCompaction": null},
 "saved": true, "problem": "", "pendingChecks": 0}
```
`skippedAtBoot`: damaged journal lines skipped at the last start (a torn last line after a power cut). `saved: false` with `problem` when changes only last until a restart (no storage, or a journal from newer firmware). `pendingChecks`: disks whose size, CRC32, SHA-1 and volume aren't known yet.

## 9. Storage and the SD card

The drive's own memory (`internal`, paths `/…`) and the microSD card (`sd`, paths `sd:/…`), in `main/api_storage.cpp` (DESIGN §6, §14). Every route that touches files is **async**. Paths given in `dir` and `path` are within the volume: they start with `/`, with no `.` or `..` parts (`400 invalid` otherwise).

### `GET /api/storage` (async)
```json
{"internal": {"totalB": 10354688, "usedB": 5754880, "freeB": 4599808},
 "sd": {"present": true, "mounted": true, "ejected": false, "type": "SDHC", "name": "SL16G", "fs": "FAT32",
        "totalB": 15913648128, "freeB": 15908634624, "usedB": 5013504, "cardB": 15931539456, "mhz": 40, "bits": 4,
        "error": "", "root": "sd:/amiga"},
 "targets": {"images": "auto", "labels": "auto", "imagesNow": "sd", "imagesError": ""},
 "orphans": [{"id": 1, "path": "sd:/amiga/images/savegame.adf", "name": "savegame.adf", "sectors": 12, "bytes": 901120,
              "sinceS": 95, "otherCard": false}],
 "trashBytes": 901120, "jobsBusy": false}
```
- `sd`: as the `sd` provider (§5) in bytes, plus `root` (the drive's folder on the card, setting `sd.root`). `ejected`: safely removed and still in. `error`: why a card that answers can't be used ("This card uses exFAT. The drive needs FAT32: …").
- `targets`: the settings `storage.images` and `storage.labels` (`auto`, `internal`, `sd`; change them with `PATCH /api/settings`), where a new image would go now (`imagesNow`: `internal`, `sd`, or `""` with `imagesError` when the chosen card is out).
- `orphans`: changes to disks whose SD card was taken out before they were saved. `otherCard`: a different card is in now. They last until power-off.

### `GET /api/storage/{vol}/files?dir=/images` (async)
`vol` is `internal` or `sd`; `dir` defaults to `/`. Folders first, then files, by name; at most 1000 (`more: true` beyond).
```json
{"vol": "internal", "dir": "/images", "more": false, "count": 6,
 "entries": [{"name": "test_a.adf", "dir": false, "bytes": 901120, "mtime": "2026-11-28T09:12:40Z",
              "inLibrary": "d9", "inDrive": false, "system": false}]}
```
`inLibrary`: the id of the library disk that uses the file, or `null`; `inTrash` (only when set): the id of a disk in the Trashcan the file belongs to; `inDrive`: it's the disk in the drive; `system`: the library's own data (`/db`), never deleted here. `mtime`: `null` when unknown. `409 no_card` for `sd` with the card out; `404 not_found` for a missing folder.

### `GET /api/storage/{vol}/file?path=/images/x.adf` (async)
Downloads any file (`application/octet-stream`, `Content-Disposition: attachment`), streamed.

### `DELETE /api/storage/{vol}/files?path=…` (async)
Deletes a file, or an empty folder, for good (not to the Trashcan). Refused: the library's data (`409 system`), a disk in the library or in the Trashcan (`409 in_library`: "Delete it from the Library instead."), the disk in the drive (`409 in_drive`), a folder with files (`409 not_empty`). → `{"ok": true, "message": "x.adf is deleted."}`.

### `POST /api/storage/sd/format` `{"confirm": "FORMAT"}` (async, up to a few minutes)
Erases the card and formats it as FAT32 (32 KB clusters), then makes the drive's folders again. Disks in the library whose files were on it show as missing. Refused without `confirm` (`400`), with a disk from the card in the drive (`409 in_drive`), while changes wait for a card (`409 unsaved`), while images are being moved (`409 busy`). Works on a card that can't be mounted (exFAT, NTFS, damaged) too. → `{"ok": true, "message": "The SD card is formatted (FAT32, 15.9 GB free) in 4 s."}`.

### `POST /api/storage/sd/eject` (async)
**Safely remove:** a disk from the card in the drive leaves it (its changes are saved), everything on the card is saved and its files closed, then it's unmounted. The drive doesn't use it again until it has been taken out and put back, or `…/mount`. → `{"ok": true, "ejectedDisk": false, "message": "You can take the SD card out now."}`. `409 no_card`.

### `POST /api/storage/sd/mount` (async)
Uses a safely removed card again without taking it out. → `{"ok": true, "message": "The SD card is ready."}`; `409 no_card` with the reason.

### `POST /api/storage/sd/speedtest` (async)
Writes 4 MB to `<root>/.speedtest`, reads it back comparing each block, deletes it. → `{"ok": true, "bytes": 4194304, "writeMBs": 0.98, "readMBs": 1.92, "message": "…"}`.

### `POST /api/disks/{id}/move` `{"to": "sd" | "internal"}` (async)
Queues the move of the disk's file to the other volume (DESIGN §6: copied, read back and compared with its CRC32, the record pointed at the copy, then the original deleted). → `202 {"ok": true, "job": 4, "message": "Moving the disk."}`; follow it with `job` messages (§5) or `GET /api/jobs`. Refused at once: a system disk (`409 system`), one in the Trashcan or already there (`409 conflict`), in the drive or in the collection in the drive (`409 in_drive`, "… Eject it first."), the card out (`409 storage`), the file missing (`404 not_found`), a bad `to` (`400`).

### `POST /api/storage/move-all` `{"from": "internal", "to": "sd", "kind": "images"}` (async)
Queues one move per disk on `from`, as one batch (`k` of `n` in the `job` messages). Disks that can't move are listed and stay. `kind: "labels"` moves every collection's label picture (and thumbnail) on `from` instead: copied, read back, the record pointed at the copy, the original deleted; its jobs say `what: "label"` and carry the collection's id in `diskId`. → `202 {"ok": true, "batch": 2, "queued": 6, "jobs": [5, 6, …], "skipped": [{"id": "d1", "name": "dp5.2_1", "why": "… Eject it first."}], "message": "…"}` (`200` when nothing was queued).

### `GET /api/jobs`
The queued and running jobs, then the 16 most recent finished ones: `{"jobs": [{"id", "kind", "what", "state", "diskId", "name", "from", "to", "path", "done", "total", "pct", "batch", "k", "n", "msg"}]}`.

### `POST /api/jobs/{id}/cancel`
Stops a running move (the original stays, the part file is deleted) or drops a queued one. → `{"ok": true, "message": "Stopping."}`; `404` when it has already finished.

### `POST /api/storage/orphans/{id}/save` (async)
Writes the whole disk, with the waiting changes, to `/images/<name>-recovered.adf` (a free name) in the drive's memory and adds it to the library. → `{"ok": true, "path": "/images/test_b-recovered.adf", "message": "…"}`; `409 storage` without space.

### `POST /api/storage/orphans/{id}/discard`
Throws the waiting changes away. → `{"ok": true, "message": "The changes were discarded."}`; `404` if they aren't waiting any more.

**Toasts** (§5): "The SD card is ready: 15.9 GB free." on mounting; "The SD card was taken out."; "The SD card was removed before the Amiga's changes to 'X' were saved. Put the same card back to save them." (error); "The changes to 'X' were saved to the SD card." when the same card comes back.

**Console:** `sd …` and `storage …` (DESIGN §8).

## 10. Catalogue

The read-only Amiga software catalogue (DESIGN §15), in `main/api_catalogue.cpp`. **Reads only**: no `X-ARD` header needed. A lookup takes a few ms and a search under 100 ms, so they run in the server task (not async). While the catalogue isn't installed every endpoint but the first answers `503 {"error": "catalogue_missing", "message": "The Amiga software catalogue isn't installed on this drive."}`. Strings are UTF-8 ("Svar På Tal"). IDs are strings, even all-digit ones.

### `GET /api/catalogue`
```json
{"present": true, "version": 1, "records": 38846, "disks": 50843, "images": 18612, "publishers": 8933,
 "buildDate": "2026-11-28T04:00:00Z", "bytes": 4739268, "crcOk": true,
 "attribution": [{"role": "Software catalogue", "name": "LaunchBox Games Database", "url": "https://gamesdb.launchbox-app.com/"},
                 {"role": "Disk checksums", "name": "TOSEC", "url": "https://www.tosecdev.org/"}]}
```
Not installed: `present: false`, `reason` (`not flashed`, `bad header`, `unsupported version N`, `bad CRC`, `no amigadb partition`), the counts 0. `buildDate` is `null` when the file has none. `crcOk`: `null` until the boot-time check has run.

### `GET /api/catalogue/search?q=space%20harrier&limit=20`
Titles whose name matches, best first: names starting with `q`, then a word starting with it, then `q` anywhere; by search key within each. → `[{"id": "123176", "name": "Space Harrier", "year": 1989, "publisher": "Sega", "type": "Game", "disks": 2}, …]`. `year`, `publisher`: `null` when unknown; `type`: `Application`, `Game`, `Demo`, `Educational`, `CoverDisk`, `System` or `Other`; `disks`: how many disk entries it has. Send `q` folded (NFKD, no accents, lower case, runs of other characters as one space: DESIGN §15); the drive folds it again in ASCII. `limit` 1–50 (default 20; else `400 bad_limit`). A `q` with no letter or digit → `400 bad_query`.

### `GET /api/catalogue/lookup?crc=c826cbe4`
The titles holding a disk image with this CRC32 (8 hex digits, either case; else `400 bad_crc`). → `[{"id": "deluxe-paint-v-v5-2", "name": "Deluxe Paint V v5.2", "disk": 2, "of": 4}]`; several for a pack (one disk with several titles); `[]` when unknown. `of` 0: not recorded (a single-disk release).

### `GET /api/catalogue/entry/{id}`
One title (the id URL-encoded). → 
```json
{"id": "130819", "name": "Worms", "year": 1995, "publisher": "Ocean Software", "type": "Game",
 "url": "https://en.wikipedia.org/wiki/Worms_(1995_video_game)",
 "disks": [{"crc": "0e294467", "disk": 1, "of": 0}, …, {"crc": "6c46e96b", "disk": 2, "of": 2}],
 "images": [{"kind": "Disc", "region": "EU", "regionName": "Europe", "file": "c088dd33-f92e-4e8a-a87d-880f3bb2d7de.png",
             "url": "https://images.launchbox-app.com/c088dd33-f92e-4e8a-a87d-880f3bb2d7de.png"}, …]}
```
`url`: `null` when it has none. Disks by disk number, then CRC. Images by kind (`Logo`, `Disc`, `Fanart`, `Screenshot`); `region` `""` with `regionName` "No region recorded" when none. Unknown id → `404 not_found`.

## 11. RFID

Tags in printed floppies (DESIGN §16). A tag's ID is its UID in hex, 8, 14 or 20 digits (4, 7 or 10 bytes); the API accepts either case, and `:`, `-` or spaces between bytes in `/api/rfid/sim`.

### `GET /api/rfid`
The `rfid` state provider (§5):
```json
{"enabled": true, "sim": false,
 "reader": {"found": true, "ok": true, "state": "ready", "version": "0x92", "chip": "MFRC522 v2.0", "errors": 0, "collisions": 0},
 "present": {"uid": "04A1B2C3D4E580", "bytes": 7, "atqa": 68, "sak": 0, "sim": false, "kind": "NTAG / MIFARE Ultralight",
             "mapped": {"coll": "c5", "collName": "fourdisk", "disk": 2, "of": 4, "nickname": "fourdisk disk 2", "trashed": false}}}
```

### `GET /api/tags[?coll=<collection id>]`
Every linked tag (or one collection's). → `{"tags": [{"uid": "E992B029", "coll": "c7", "collName": "lemmings", "of": 2, "trashed": false, "disk": 1, "nickname": "Lemmings disk 1", "lastSeen": "2026-11-29T09:12:00Z"}]}`. `lastSeen` is `""` until the tag was on the drive with the clock set; it's saved at most once an hour per tag. `trashed`: the collection is in the Trashcan (the tag does nothing until it's put back).

### `PUT /api/tags/{uid}` `{"coll": "c7", "disk": 1, "nickname": "Lemmings disk 1"}` (async)
Links the tag, or changes its link. `coll`: a collection id, or a name. `disk` defaults to 1. An empty or missing `nickname` keeps the tag's own, or becomes "<collection> disk <n>" (the collection's name for a one-disk collection). → `{"ok": true, "tag": {…as in GET}, "message": "The tag now puts lemmings, disk 1, in the drive."}`. Refused with `400 invalid`: a bad UID ("A tag's ID is 4, 7 or 10 bytes: 8, 14 or 20 hex digits."), no `coll` ("Choose the collection the tag puts in the drive."), no such collection or one in the Trashcan, a disk outside 1..its disk count ("Disk 3 isn't in lemmings: it has 2 disks."), a nickname over 40 characters. When a collection later loses disks, its tags past the end move to its last disk; deleting a collection for good deletes its tags.

### `DELETE /api/tags/{uid}` (async)
Forgets the tag. → `{"ok": true, "message": "The drive forgot the tag. It can be linked again at any time."}`; `404 not_found` for a tag that isn't linked.

### `POST /api/rfid/sim` `{"uid": "E992B029"}` / `{"uid": null}`
Advanced, for tests and for working without a reader: a simulated tag is on the reader until `{"uid": null}`. It arrives and leaves as a real one would (the drive inserts and ejects). → `{"ok": true, "sim": true, "message": "…"}`; `400 invalid` for a bad UID or with RFID turned off (`rfid.enabled`).

**Settings** (group `rfid`): `rfid.enabled`, `rfid.onArrive` (`insert`, `nothing`), `rfid.onLeave` (`eject`, `keep`), `rfid.removeMs` (500–5000), `rfid.gain` (`18`, `23`, `33`, `38`, `43`, `48` dB).

**Console:** `rfid`, `rfid tags`, `rfid assign <uid> <collection> [disk]`, `rfid forget <uid>`, `rfid sim <uid>|off`.

## 12. Labels

One label picture per collection (DESIGN §17), in `main/api_labels.cpp`. Collections carry `label` and `labelEtag` (§8). Pictures are read and written in web workers (async).

### `GET /api/labels/{collectionId}[?thumb=1 | ?candidate=1]` (async)
The label (`image/jpeg`, or `image/png`/`image/webp` for one copied in on a PC), its thumbnail (`?thumb=1`), or the candidate a generation left (`?candidate=1`, `Cache-Control: no-store`). The label and thumbnail carry an `ETag` (`If-None-Match` → `304`) and `Cache-Control: no-cache`; lists add `?v=<labelEtag>`. `404 no_label`, `404 no_thumb` (the page draws one and `PUT`s it), `404 no_candidate`, `404 missing` (the file is gone), `409 no_card` (it's on the SD card and the card is out).

### `PUT /api/labels/{collectionId}[?thumb=1]` (async, raw body)
The body is the picture, with `Content-Type` `image/jpeg`, `image/png` or `image/webp` (a thumbnail: JPEG only). Its first bytes must agree (`415 bad_type`). At most 6 MB (a thumbnail 512 KB; `413 too_large`). Replaces the label (saved as `<folder>-label.<ext>` on the label's volume, or where `storage.labels` says for a first one; the old thumbnail is deleted) or the thumbnail (`409 conflict` without a label). → `{"ok": true, "path": "sd:/amiga/labels/dpaint/dpaint-label.jpg", "etag": "…", "message": "…"}`; `500 storage` (no room, a write failed), `409 conflict` (the collection is in the Trashcan).

### `DELETE /api/labels/{collectionId}` (async)
Deletes the label, its thumbnail and any candidate. → `{"ok": true, "message": "The label is deleted."}`; `404 not_found` without one.

### `GET /api/labels/{collectionId}/prompt` (async)
The label's description, built from the collection, its disks and its catalogue title:
```json
{"id": "c1", "name": "dpaint", "prompt": "Create the artwork for a printed adhesive label …",
 "contentSection": "Title: Deluxe Paint V v5.2\nThe original came on 4 disks.\n…",
 "generateSection": "Title: …", "before": "Create the artwork … LABEL CONTENT AND STYLE\n", "after": "\n",
 "fields": {"title": "Deluxe Paint V v5.2", "name": "dpaint", "publisher": "Electronic Arts", "year": 1995, "of": 4, "style": "…"},
 "catalogueId": "deluxe-paint-v-v5-2", "refsOn": true, "candidate": false,
 "references": [{"kind": "Logo", "region": "EU", "url": "https://images.launchbox-app.com/….png"}]}
```
`prompt` = `before` + `contentSection` (its trailing newlines dropped) + `after` (with a final newline): the page rebuilds it live as the user edits the details. `contentSection` lists the reference URLs (copy-the-prompt); `generateSection` says they're attached (with `labels.refs` on). `candidate`: a generated label waits. `404 not_found` (also for a collection in the Trashcan).

### `POST /api/labels/{collectionId}/generate` `{"content": "…", "skipRefs": ["https://…"]}` (async)
Starts making the label with OpenAI (one job at a time). `content`: the edited details (default `generateSection`; at most 8000 characters); `skipRefs`: reference URLs to leave out. → `202 {"ok": true, "jobId": 7, "message": "…"}`; progress and the result come as WebSocket `job` messages (`kind` `label`, §5) and in `GET /api/labels/status`. Refused at once: `409 no_key` ("Add your OpenAI API key in Settings → Labels first."), `409 no_internet` (not joined to a Wi-Fi network), `409 busy` (a job runs), `404 not_found`. The job's own failures are plain messages in its `msg` (DESIGN §17).

### `POST /api/labels/{collectionId}/accept`, `POST /api/labels/{collectionId}/discard` (async)
The candidate becomes the label (`<folder>-label.jpg`; the old label and thumbnail go) → `{"ok", "etag", "message"}`; or is deleted. `404 not_found` without one.

### `POST /api/labels/cancel`
Stops the running job (the request to OpenAI is closed; nothing is kept). → `{"ok": true, "message": "Stopping."}`; `409 idle`.

### `GET /api/labels/status`
`{"keySet": false, "model": "gpt-image-2.5-flare", "quality": "high", "internetOk": true, "why": "", "busy": false, "refsOn": true, "job": {"id", "coll", "state", "stage", "msg", "elapsed"} | null, "unmatched": ["sd:/amiga/labels/Old Game"]}`. `job`: the running or last job. `unmatched`: folders of pictures (from the last scan) that belong to no collection.

**Settings** (group `labels`): `labels.key` (secret), `labels.model`, `labels.quality` (`low`, `medium`, `high`, `auto`), `labels.refs`, `labels.style`, `labels.endpoint` (advanced), `labels.brief`, `labels.content` (advanced, text).

**Console:** `labels`, `labels make <coll>`, `labels cancel`, `labels prompt <coll>` (the fields and references; not the prompt itself).

## 13. Front panel: touch logo and drive light

DESIGN §18. Settings: group `touch` (`touch.enabled`, `touch.hold` `nothing`/`eject`, and advanced `touch.thresh`, `touch.calThresh`, `touch.quality`, `touch.tapMs`, `touch.lockMs`, `touch.cycles`, `touch.calCycles`, `touch.smooth`) and `leds.front` (0–100 %). Console: `touch`, `led`.

### `GET /api/touch`
The `touch` provider:
`{"ok": true, "enabled": true, "calibrated": true, "delta": 3, "benchmark": 15797, "smooth": 15800, "thresh": 160, "release": 112, "touched": false, "test": false, "sim": false, "last": {"kind": "tap", "at": 123456} | null, "cal": {"step": "touch", "progress": 100, "result": {…} | null} | null}`
- `ok`: the touch sensor started. `delta` = `smooth` − `benchmark`, raw counts, a touch positive. `thresh`, `release`: the touch level in use and its release level, in counts at the current measurement length (`touch.thresh × touch.cycles ÷ touch.calCycles`; DESIGN §18).
- `last`: the last event (`tap`, `hold`, `stuck`, `ignored` for one during a tag's lockout) and when, in ms since boot. Not updated during a calibration, or with `touch.enabled` off outside test mode.
- `cal`: `null` unless a calibration is open or has a result. `step` `idle` or `touch`, `progress` 0–100. `result` (after the touch step): `{"grade": "good" | "weak" | "too_weak" | "unsteady", "usable": true, "signal": 400, "noise": 10, "quality": 40, "thresh": 160, "message": "<plain language>"}`.

### `POST /api/touch/calibrate` `{"step": "idle" | "touch" | "cancel"}`
Starts 3 s of sampling for the step and returns at once; follow `cal` in the provider. `400 invalid`: another step name, `touch` before `idle`, or no sensor (and no simulation).

### `POST /api/touch/calibrate/save`
Saves `touch.thresh`, `touch.calThresh` and `touch.quality` from the last result → `{"ok", "message"}`. `400 invalid` without a result, or for a `too_weak` or `unsteady` one (the message says what to do).

### `POST /api/touch/test` `{"on": true}`
Test mode: touches are reported (provider, toast "Logo: tap" / "Logo: hold") and do nothing else. Ends after 5 minutes.

### `POST /api/touch/sim` `{"delta": 500, "noise": 10, "ms": 200}` / `{"delta": null}`
For tests: replaces the sensor's reading with `delta` plus `noise` counts peak to peak (default 0). `ms` (up to 60000): it ends by itself after that long, timed on the drive. `delta: null` ends it. Never saved.

### `POST /api/leds/test`
Flashes the drive light 3 times → `{"ok", "message"}`; `409 off` when `leds.front` is 0.

## 14. Maintenance: backups, restores, factory reset, firmware updates

DESIGN §19. `main/api_maint.cpp` (the work in `main/backup.*` and `main/ota.*`). The Maintenance page (`pages/maintenance.js`). **One maintenance job at a time** (a backup to the SD card, a restore, an update, a reset, going back to the other firmware): another gets `409 {"error":"busy"}` naming the one running. Every route that changes the drive first saves the Amiga's unsaved disk changes (up to 30 s; `409 {"error":"unsaved"}` "still saving" if that fails) and refuses while changes wait for an SD card that was taken out (`409 unsaved`: the restart afterwards would lose them).

**Parts** (`parts=` / `"parts"`, comma-separated): `settings`, `secrets` (the Wi-Fi password and OpenAI key, inside `settings.json`; implies `settings`), `library`, `labels`, `images-internal`, `images-sd`, or `all`. A backup's default: `settings,library,labels`; a restore's: every part the backup holds. An unknown part: `400 invalid`.

**The backup file** (a tar): `manifest.json` first (`{"format": 1, "fw", "created" | null, "host", "serial", "parts": […], "counts": {"disks", "collections", "tags", "trashDisks", "trashCollections", "labels", "images"}, "bytes": {"settings", "library", "labelsInternal", "labelsSd", "imagesInternal", "imagesSd"}, "catalogue": {"buildDate", "records"} | null, "missing": [paths]}`), then `settings.json` (`{"key": value}` as `PATCH /api/settings` takes them; session settings left out; secrets only with `secrets`), `library.jsonl` (the journal, compacted), then the files at their paths on each volume: `internal/<path>` and `sd/<path>` (`sd/amiga/labels/Lemmings/Lemmings-label.jpg`, `internal/images/filea/test_a.adf`): label pictures and thumbnails, then disk images (the Trashcan's too, under `…/trash/`). `missing`: files the library names that weren't there (an SD card that's out). The catalogue is never in a backup.

### `GET /api/backup?parts=…&now=<epoch ms>` (async)
Streams the backup (`application/x-tar`, chunked) as `Content-Disposition: attachment; filename="ard-backup-<host>-<YYYYMMDD-HHMM>.tar"` (UTC; the drive's clock, else `now` from the browser). `X-ARD-Parts`: the parts. The disk in the drive comes from its RAM copy. A failure after the reply has started closes the connection (a failed download).

### `GET /api/backup/estimate[?parts=…]` (async)
`{"bytes": {"settings", "secrets": 0, "library", "labels", "images-internal", "images-sd"}, "files": {"labels", "images-internal", "images-sd"}, "sdIn": true, "parts": "settings,library,labels", "total": 9221}`: each part's size (files measured now), and the total for `parts`.

### `POST /api/backup/to-sd` `{"parts": "settings,library,labels,images-internal", "now": 1764892800000}` (async)
Writes the backup to `<sd.root>/backups/<name>.tar` (as `.part`, renamed when complete) in a background job → `202 {"id", "name", "message"}`. `409 refused`: the card isn't in, there isn't room (the estimate plus headers, with 64 KB to spare), or the disk changes couldn't be saved. Progress: WebSocket `job` messages with `"kind": "backup"` (`state` `running` / `done` / `failed` / `cancelled`, `done`, `total`, `pct`, `msg`, `name`).

### `GET /api/backup/job` · `POST /api/backup/cancel`
The last (or running) backup job: `{"id", "kind": "backup", "state": "none" | "running" | "done" | "failed" | "cancelled", "name", "message", "done", "total"}`. Cancel stops it (the part file is deleted).

### `GET /api/backup/list` (async)
`{"sd": true, "backups": [{"name", "bytes", "manifest": {…} | null}]}`, newest first. `sd: false` with `message` when the card isn't in.

### `GET /api/backup/sd/{name}` · `DELETE /api/backup/sd/{name}` (async)
Downloads / deletes a backup on the card. `400 invalid` for a name that isn't `x.tar` (no folders), `404 not_found`, `409 no_card`.

### `POST /api/restore?mode=merge|replace&parts=…` (async, raw body: the tar)
The backup is read as it arrives and nothing changes until all of it is there (DESIGN §19). Then the disk is ejected, the files put in place, the settings applied, the report saved, and the reply sent; **the drive restarts 1 s later**.
- **`merge`** ("Add to what's here"): the backup's disks, collections and tags are added; a disk whose file (path, size and CRC32) is already here is that disk; ids, collection names and file paths that clash get new ones (`Library::merge`); a tag linked here already is left out.
- **`replace`** ("Replace everything here"): the library becomes the backup's; its files overwrite those at the same paths (a file here already, the same, isn't written again); settings the backup doesn't hold go back to their defaults.
- Either way, **a backup without `secrets` leaves this drive's Wi-Fi settings (`wifi.*`) and secrets as they are**: a network name without its password would cut the drive off.
- Files the library doesn't name, already on the drive: replaced (`replace`), or kept beside as `<name> (restored).<ext>` (`merge`). Files for an SD card that isn't in are left out and listed. Nothing is ever written in `/db` but the library.
- → `200` the report: `{"ok": true, "message", "mode", "parts", "finished", "source": {"host", "fw", "created"}, "applied": {"settings", "disks", "collections", "tags", "labels", "images"}, "alreadyHere": {"disks", "collections", "images"}, "skipped": [{"path", "reason"}], "warnings": […], "remapped": ["disk d3 (Lemmings 1) is now d14", …], "renamed": [...]}`.
- Refused (nothing changed, every `.restore` file deleted; the error's `detail` is the report): `400 not_backup` (not starting with `manifest.json`), `400 bad_backup` (a damaged header: "The backup file is damaged…"; a name outside its folders, `../x` or absolute: "The backup holds a file outside its own folders…"), `400 incomplete` (the upload stopped), `409 newer_backup` (a manifest `format` above 1), `409 bad_backup` (a library from newer firmware), `507 no_space` (the manifest's bytes for the chosen parts don't fit), `409 refused` (disk moves running, changes waiting).
- WebSocket `job` messages with `"kind": "restore"` while it runs.

### `POST /api/restore/from-sd` `{"name": "ard-backup-….tar", "mode": "merge", "parts": "…"}` (async)
The same from a backup on the SD card.

### `GET /api/restore/report` (async)
`{"report": {…} | null}`: the last restore's report (saved in `/db/restore-report.json` before the restart), **once**: reading it deletes it.

### `POST /api/system/factory-reset` `{"confirm": "RESET", "scope": "settings" | "library" | "everything", "eraseSd": false}` (async)
Ejects (saving changes), erases, replies, restarts 1 s later. `settings`: every setting (NVS namespace `ard`: Wi-Fi, allowlist, keys…); `library`: also `/db` (image and label files stay, and are found again at the next start); `everything`: also formats the drive's own storage (the test disks come back); with `eraseSd`, also deletes `<sd.root>` on the card. The catalogue is never erased. `400 confirm` without `"RESET"`, `400 invalid` scope, `409 refused`.

### `GET /api/ota`
`{"running": "app0", "version": "0.174", "state": "confirmed" | "checking" | "flashed" | "new", "check": null | "waiting" | "passed" | "failed: <why>", "other": {"slot": "app1", "valid": true, "version": "0.173" | null, "state": "confirmed" | "invalid" | "aborted" | "empty" | …}, "rolledBack": {"slot", "version"} | null, "maxBytes": 3145728}`. `state`: `flashed` = written over USB (nothing to confirm); `checking` = a new update's first 30 s. `rolledBack`: the last update didn't start properly and the drive went back (until dismissed).

### `POST /api/ota[?force=1][&allowDowngrade=1]` (async, raw body: the `.bin`)
Writes the firmware to the other slot as it arrives, checks it (SHA-256, the project), makes it the one to start → `200 {"ok": true, "from", "to", "message"}`, and **restarts 1 s later**. The new firmware confirms itself after 30 s (DESIGN §19) or the drive goes back.
- `400 not_firmware`: not an ESP32-S3 app image of project `esp32-amiga-drive` (checked from its first 288 bytes before anything is written).
- `409 emulator`: an emulator is using the drive (DTR and a command within 5 s): "Close the emulator first — the drive restarts after the update." `force=1` goes ahead.
- `409 downgrade` (`detail: {"from", "to"}`): an older version; `allowDowngrade=1` goes ahead.
- `400 update_failed` "The file is damaged…" (the checksum after the whole file), `400 incomplete`, `409 update_failed` (the running firmware is still being checked), `413 update_failed` (bigger than the slot), `409 busy`.
- WebSocket `job` messages with `"kind": "update"`.

### `POST /api/ota/dismiss` (async)
Hides `rolledBack` (remembered in NVS, until another update goes wrong) → the `GET /api/ota` reply.

### `POST /api/ota/rollback` (async)
Starts the other slot's firmware: makes it the boot slot (if it holds a valid image of this project), replies, restarts 1 s later. `409 refused` "The other firmware slot is empty."

### `GET /api/settings/unattend.ini[?example=1]` (async)
The drive's settings as an INI file for unattended setup (DESIGN §20): `text/plain; charset=utf-8`, CRLF, `Content-Disposition: attachment; filename="unattend.ini"`. Header comments (instructions, the warning that the card is formatted afterwards), `[secrets]` first with every secret as `key = {PASSWORD}` (commented out when not set; never a real value), then a section per settings group in the Settings page's order, each setting with its label, tip and choices in comments and written commented out while at its default. `example=1`: every setting at its default and no details of this drive (`firmware/unattend-example.ini`).

### `GET /api/unattend` (async)
`{"ignored": false, "report": {"ok": true, "message": "Set up from unattend.ini: 6 settings applied. The SD card was formatted.", "fw": "0.176", "applied": ["wifi.ssid", …], "errors": [], "formatted": true} | null}`. `ignored`: at this start a drive that is already set up found `unattend.ini` on its card and left it alone. `report`: what the last unattended setup did (or why it applied nothing: `ok: false`, `errors` with line numbers, as in `unattend.log` on the card), **once**: reading it deletes it. The web page shows both as toasts at start-up.

**Console:** `unattend [report|example]` (state and the last report; print the example file), `backup` (sizes), `backup sd [parts]`, `backup list`, `restore <name.tar> [merge|replace] [parts]` (from the SD card, in a background task; the UART's way back after a factory reset), `factory-reset <settings|library|everything> [sd]`, `ota`, `ota rollback`.

## 15. Drive sounds

DESIGN §21. Settings: group `sound` (`sound.volume`, `sound.mute`, `sound.motor`, `sound.spinWhen` `motor`/`inserted`, `sound.spinVol`, `sound.step`, `sound.insert`, `sound.eject`). Console: `sound`, `sound test …`.

### `GET /api/sound`
The `sound` provider:
`{"ok": true, "audible": true, "volume": 60, "muted": false, "amp": false, "spin": "off", "disk": true, "motor": false, "counts": {"steps": 1840, "inserts": 3, "ejects": 2, "dropped": 0, "underruns": 0}, "lastEjectMs": 512340, "lastInsertMs": 513290}`
- `ok`: the sound hardware (I2S) started. `audible`: `ok`, not muted and the volume above 0. `volume` (0–100) and `muted`: the settings `sound.volume` and `sound.mute` (for the screen bar's volume button).
- `amp`: the amplifier is on (it sleeps 2 s after the last sound, and at once when muted).
- `spin`: what the spin should be now, from the disk, the motor and the settings: `off`, `idle` (a disk in, no motor, `sound.spinWhen` `inserted`) or `running`. Reported whether or not anything is audible.
- `disk`, `motor`: the drive as the sounds see it (a disk in; any unit's motor on).
- `counts` (since boot, test sounds included, also when silent): `steps` (head steps, the same count as `stats`), `inserts`, `ejects`, `dropped` (sounds lost to a full queue), `underruns` (times the amplifier ran out of samples).
- `lastEjectMs`, `lastInsertMs`: ms since boot when the last eject and insert **sounds** start (the insert is delayed to at least 350 ms after the eject sound ends; DESIGN §21). 0 = none yet.

### `POST /api/sound/test` `{"what": "spin" | "step" | "seek" | "insert" | "eject" | "swap", "steps": 40}`
Plays one sound now at the current settings, whatever is in the drive: `spin` (3 s of spinning), `step` (one), `seek` (`steps` 1–80, default 40, 3 ms apart), `insert`, `eject`, `swap` (an eject, then an insert 100 ms later: the pause is the sequencer's) → `{"ok": true, "audible": true, "message": "Playing it now."}`. Muted or volume 0: `audible: false` and a plain message; the sound is still counted. `400 invalid`: another `what`, `steps` outside 1–80 or not a whole number. `503 unavailable`: the sound hardware isn't answering.
