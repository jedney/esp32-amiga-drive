#!/usr/bin/env python3
"""build_amigadb.py - builds the drive's software catalogue (amigadb.bin) from amiga_min.json.

The catalogue is read-only data: built here on the PC, flashed into its own partition
(`idf.py -p COMx amigadb-flash`) and read in place by lib/AmigaDb. The byte layout is in
docs/DESIGN.md ("Catalogue"). Python 3 standard library only.

    python tools/build_amigadb.py [--in catalogue/amiga_min.json] [--out build/amigadb.bin]
                                  [--summary] [--date SECONDS] [--expect-sha256 HEX] [--max-size N]
    python tools/build_amigadb.py --verify build/amigadb.bin [--in ...]
    python tools/build_amigadb.py --fold-vectors catalogue/fold-vectors.json

Everything in the input is validated; anything unknown stops the build with the record's ID.
The output is deterministic: sorted sections, no dict-order dependence, and a fixed build date
(the JSON file's git commit time, else --date, else 0; never "now").
"""
import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import unicodedata
import zlib

MAGIC = b"AMDB"
VERSION = 1
HEADER_SIZE = 64
WIKI_PREFIX = "https://en.wikipedia.org/wiki/"
IMAGE_BASE_URL = "https://images.launchbox-app.com/"

TYPES = ["Application", "Game", "Demo", "Educational", "CoverDisk", "System", "Other"]
# Index = the region number stored in an image's flags (0 = no region recorded).
REGIONS = [None, "EU", "WW", "NA", "UK", "DE", "FR", "US", "ES", "IT", "AU", "SE", "OC", "FI", "NO", "BR"]
REGION_NAMES = ["No region recorded", "Europe", "World", "North America", "United Kingdom", "Germany",
                "France", "United States", "Spain", "Italy", "Australia", "Sweden", "Oceania", "Finland",
                "Norway", "Brazil"]
IMAGE_KINDS = ["Logo", "Disc", "Fanart", "Screenshot"]

# Section ids (DESIGN "Catalogue").
S_RECORDS, S_NAMES, S_KEYS, S_PUBLISHERS, S_DISKS, S_CRC_INDEX, S_NAME_INDEX, S_IDS, S_ID_INDEX, \
    S_IMAGES_IDX, S_IMAGES, S_URLS = range(1, 13)
SECTION_NAMES = {S_RECORDS: "RECORDS", S_NAMES: "NAMES", S_KEYS: "KEYS", S_PUBLISHERS: "PUBLISHERS",
                 S_DISKS: "DISKS", S_CRC_INDEX: "CRC_INDEX", S_NAME_INDEX: "NAME_INDEX", S_IDS: "IDS",
                 S_ID_INDEX: "ID_INDEX", S_IMAGES_IDX: "IMAGES_IDX", S_IMAGES: "IMAGES", S_URLS: "URLS"}

# The counts the real data must give (they are fixed: no new Amiga disks are being released).
EXPECTED = {
    "records": 38846,
    "disk entries": 50843,
    "distinct CRCs": 50610,
    "CRCs on more than one record": 178,
    "records with disks": 34099,
    "images": 18612,
    "records with images": 8956,
    "URLs": 1357,
    "distinct publishers": 8933,
    "longest name (bytes)": 119,
}

MAX_NAME_BYTES = 255
MAX_ID_BYTES = 128
FILE_RE = re.compile(r"^(r\d+_)?([0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12})"
                     r"\.(png|jpg)$")
CRC_RE = re.compile(r"^[0-9a-f]{8}$")
YEAR_RE = re.compile(r"^[0-9]{4}$")
RECORD_KEYS = {"Name", "ID", "Type", "ReleaseYear", "Publisher", "URL", "ImageURLs", "Disc"}


class BuildError(Exception):
    pass


def search_key(name):
    """NFKD, drop combining marks, lower-case, each run outside a-z0-9 -> one space, trim."""
    s = unicodedata.normalize("NFKD", name)
    s = "".join(c for c in s if not unicodedata.combining(c)).lower()
    out, space = [], False
    for c in s:
        if "a" <= c <= "z" or "0" <= c <= "9":
            if space and out:
                out.append(" ")
            space = False
            out.append(c)
        else:
            space = True
    return "".join(out)


def _text(rec_id, field, v, max_bytes=None):
    if not isinstance(v, str) or not v:
        raise BuildError(f"record {rec_id}: {field} must be a non-empty string")
    if any(ord(c) < 32 or ord(c) == 127 for c in v):
        raise BuildError(f"record {rec_id}: {field} contains a control character")
    if max_bytes is not None and len(v.encode("utf-8")) > max_bytes:
        raise BuildError(f"record {rec_id}: {field} is longer than {max_bytes} bytes")
    return v


def _int(rec_id, field, v, lo, hi):
    if not isinstance(v, int) or isinstance(v, bool) or not lo <= v <= hi:
        raise BuildError(f"record {rec_id}: {field} must be a whole number from {lo} to {hi} (got {v!r})")
    return v


def validate(data):
    """Checks the whole input (brief §2) and returns the records as plain dicts, in output order:
    {name, id, type, year, publisher, url, images:[(kind, region, r2, jpg, uuid16)], discs:[(crc, disk, of)]}"""
    if not isinstance(data, dict):
        raise BuildError("the top level must be an object")
    unknown = set(data) - {"Types", "platform", "Game"}
    if unknown:
        raise BuildError(f"unknown top-level field(s): {', '.join(sorted(unknown))}")
    if data.get("Types") != TYPES:
        raise BuildError(f"Types must be exactly {TYPES}")
    if data.get("platform") != "Commodore Amiga":
        raise BuildError("platform must be \"Commodore Amiga\"")
    games = data.get("Game")
    if not isinstance(games, list) or not games:
        raise BuildError("Game must be a non-empty list")
    if len(games) > 65535:
        raise BuildError("more than 65,535 records: record numbers are 16-bit")

    out, ids, names = [], set(), set()
    for i, g in enumerate(games):
        if not isinstance(g, dict):
            raise BuildError(f"record #{i}: not an object")
        if "ID" not in g:
            raise BuildError(f"record #{i} ({g.get('Name', '?')!r}): missing ID")
        rid = g["ID"]
        if not isinstance(rid, str):
            raise BuildError(f"record #{i}: ID must be a string (got {rid!r})")
        _text(rid or f"#{i}", "ID", rid, MAX_ID_BYTES)
        unknown = set(g) - RECORD_KEYS
        if unknown:
            raise BuildError(f"record {rid}: unknown field(s): {', '.join(sorted(unknown))}")
        if rid in ids:
            raise BuildError(f"record {rid}: duplicate ID")
        ids.add(rid)
        if "Name" not in g:
            raise BuildError(f"record {rid}: missing Name")
        name = _text(rid, "Name", g["Name"], MAX_NAME_BYTES)
        if name in names:
            raise BuildError(f"record {rid}: duplicate Name {name!r}")
        names.add(name)
        if "Type" not in g:
            raise BuildError(f"record {rid}: missing Type")
        rtype = _int(rid, "Type", g["Type"], 0, len(TYPES) - 1)
        year = 0
        if "ReleaseYear" in g:
            y = g["ReleaseYear"]
            if not isinstance(y, str) or not YEAR_RE.match(y) or int(y) == 0:
                raise BuildError(f"record {rid}: ReleaseYear must be four digits (got {y!r})")
            year = int(y)
        pub = _text(rid, "Publisher", g["Publisher"]) if "Publisher" in g else None
        url = _text(rid, "URL", g["URL"]) if "URL" in g else None

        images = []
        if "ImageURLs" in g:
            iu = g["ImageURLs"]
            if not isinstance(iu, dict) or not iu:
                raise BuildError(f"record {rid}: ImageURLs must be a non-empty object")
            for k in iu:
                if k not in IMAGE_KINDS:
                    raise BuildError(f"record {rid}: unknown image kind {k!r}")
            for kind, kname in enumerate(IMAGE_KINDS):
                if kname not in iu:
                    continue
                lst = iu[kname]
                if not isinstance(lst, list) or not lst:
                    raise BuildError(f"record {rid}: ImageURLs.{kname} must be a non-empty list")
                for j, im in enumerate(lst):
                    where = f"ImageURLs.{kname}[{j}]"
                    if not isinstance(im, dict) or "File" not in im:
                        raise BuildError(f"record {rid}: {where} needs a File")
                    if set(im) - {"File", "Region"}:
                        raise BuildError(f"record {rid}: {where} has unknown field(s): "
                                         f"{', '.join(sorted(set(im) - {'File', 'Region'}))}")
                    f = im["File"]
                    m = FILE_RE.match(f) if isinstance(f, str) else None
                    if not m:
                        raise BuildError(f"record {rid}: {where}: unknown filename pattern {f!r}")
                    prefix, uuid, ext = m.group(1), m.group(2), m.group(3)
                    if prefix not in (None, "r2_"):
                        raise BuildError(f"record {rid}: {where}: unknown filename prefix {prefix!r} in {f!r}")
                    if uuid != uuid.lower():
                        raise BuildError(f"record {rid}: {where}: filename {f!r} isn't lower-case")
                    region = 0
                    if "Region" in im:
                        if im["Region"] not in REGIONS[1:]:
                            raise BuildError(f"record {rid}: {where}: unknown region {im['Region']!r}")
                        region = REGIONS.index(im["Region"])
                    images.append((kind, region, prefix == "r2_", ext == "jpg", bytes.fromhex(uuid.replace("-", ""))))
            if len(images) > 255:
                raise BuildError(f"record {rid}: more than 255 images")

        discs = []
        if "Disc" in g:
            dl = g["Disc"]
            if not isinstance(dl, list) or not dl:
                raise BuildError(f"record {rid}: Disc must be a non-empty list")
            for j, dd in enumerate(dl):
                where = f"Disc[{j}]"
                if not isinstance(dd, dict) or "CRC" not in dd or "Disk" not in dd:
                    raise BuildError(f"record {rid}: {where} needs CRC and Disk")
                if set(dd) - {"CRC", "Disk", "Of"}:
                    raise BuildError(f"record {rid}: {where} has unknown field(s): "
                                     f"{', '.join(sorted(set(dd) - {'CRC', 'Disk', 'Of'}))}")
                crc = dd["CRC"]
                if not isinstance(crc, str) or not CRC_RE.match(crc):
                    raise BuildError(f"record {rid}: {where}: CRC must be 8 lower-case hex digits (got {crc!r})")
                disk = _int(rid, f"{where}.Disk", dd["Disk"], 1, 24)
                of = _int(rid, f"{where}.Of", dd["Of"], 1, 20) if "Of" in dd else 0
                discs.append((int(crc, 16), disk, of))
            if len(discs) > 255:
                raise BuildError(f"record {rid}: more than 255 disk entries")
            discs.sort(key=lambda t: (t[1], t[0], t[2]))

        out.append({"name": name, "id": rid, "type": rtype, "year": year, "publisher": pub, "url": url,
                    "images": images, "discs": discs, "key": search_key(name)})

    # Record order: the original LaunchBox records first, in their existing order (the input's
    # leading run of numeric IDs), then the rest sorted by key (then name, then ID, as bytes).
    n = 0
    while n < len(out) and out[n]["id"].isdigit() and out[n]["id"].isascii():
        n += 1
    rest = sorted(out[n:], key=lambda r: (r["key"].encode(), r["name"].encode(), r["id"].encode()))
    return out[:n] + rest


def build(records, build_date):
    """Returns the file as bytes."""
    n = len(records)
    pubs = sorted({r["publisher"] for r in records if r["publisher"] is not None}, key=lambda s: s.encode())
    pub_index = {p: i for i, p in enumerate(pubs)}
    if len(pubs) >= 0xFFFF:
        raise BuildError("too many publishers for a 16-bit index")

    # Disks, grouped by record.
    disks, disc_start = [], []
    for ri, r in enumerate(records):
        disc_start.append(len(disks))
        for crc, disk, of in r["discs"]:
            disks.append((crc, ri, disk, of))
    crc_index = sorted(((d[0], i) for i, d in enumerate(disks)))

    # Images.
    images_idx, images = [], []
    for ri, r in enumerate(records):
        if r["images"]:
            images_idx.append((ri, len(r["images"]), len(images)))
            for kind, region, r2, jpg, uuid in r["images"]:
                images.append((uuid, kind | (4 if r2 else 0) | (8 if jpg else 0) | (region << 4)))

    # URLs.
    urls = []
    for ri, r in enumerate(records):
        if r["url"] is not None:
            u = r["url"]
            if u.startswith(WIKI_PREFIX) and len(u) > len(WIKI_PREFIX):
                urls.append((ri, 1, u[len(WIKI_PREFIX):]))
            else:
                urls.append((ri, 0, u))

    name_index = sorted(range(n), key=lambda i: (records[i]["key"].encode(), i))
    id_index = sorted(range(n), key=lambda i: records[i]["id"].encode())

    # Layout: header, section table, then the sections in id order. Each string-bearing section
    # needs its own file offset first, so lay out lengths before filling offsets.
    nsec = 12
    pos = HEADER_SIZE + nsec * 12
    _align = lambda p: (p + 3) & ~3

    def strings(lst):
        return [s.encode("utf-8") + b"\0" for s in lst]

    names_s = strings([r["name"] for r in records])
    keys_s = strings([r["key"] for r in records])
    pubs_s = strings(pubs)
    ids_s = strings([r["id"] for r in records])
    urls_s = strings([u[2] for u in urls])

    sec = {}
    order = list(range(1, 13))
    sizes = {
        S_RECORDS: 20 * n,
        S_NAMES: sum(map(len, names_s)),
        S_KEYS: sum(map(len, keys_s)),
        S_PUBLISHERS: 4 * (len(pubs) + 1) + sum(map(len, pubs_s)),
        S_DISKS: 8 * len(disks),
        S_CRC_INDEX: 8 * len(crc_index),
        S_NAME_INDEX: 2 * n,
        S_IDS: 4 * n + sum(map(len, ids_s)),
        S_ID_INDEX: 2 * n,
        S_IMAGES_IDX: 8 * len(images_idx),
        S_IMAGES: 20 * len(images),
        S_URLS: 8 * len(urls) + sum(map(len, urls_s)),
    }
    for sid in order:
        pos = _align(pos)
        sec[sid] = (pos, sizes[sid])
        pos += sizes[sid]
    total = _align(pos)

    def offsets(base, lst):
        o, out = base, []
        for s in lst:
            out.append(o)
            o += len(s)
        return out

    name_off = offsets(sec[S_NAMES][0], names_s)
    key_off = offsets(sec[S_KEYS][0], keys_s)
    pub_base = sec[S_PUBLISHERS][0] + 4 * (len(pubs) + 1)
    pub_off = offsets(pub_base, pubs_s) + [pub_base + sum(map(len, pubs_s))]
    id_off = offsets(sec[S_IDS][0] + 4 * n, ids_s)
    url_off = offsets(sec[S_URLS][0] + 8 * len(urls), urls_s)

    body = {}
    b = bytearray()
    for ri, r in enumerate(records):
        pi = pub_index[r["publisher"]] if r["publisher"] is not None else 0xFFFF
        b += struct.pack("<IIHHBBHI", name_off[ri], key_off[ri], pi, r["year"], r["type"], len(r["discs"]), 0,
                         disc_start[ri])
    body[S_RECORDS] = b
    body[S_NAMES] = b"".join(names_s)
    body[S_KEYS] = b"".join(keys_s)
    body[S_PUBLISHERS] = struct.pack(f"<{len(pub_off)}I", *pub_off) + b"".join(pubs_s)
    body[S_DISKS] = b"".join(struct.pack("<IHBB", *d) for d in disks)
    body[S_CRC_INDEX] = b"".join(struct.pack("<II", c, i) for c, i in crc_index)
    body[S_NAME_INDEX] = struct.pack(f"<{n}H", *name_index)
    body[S_IDS] = struct.pack(f"<{n}I", *id_off) + b"".join(ids_s)
    body[S_ID_INDEX] = struct.pack(f"<{n}H", *id_index)
    body[S_IMAGES_IDX] = b"".join(struct.pack("<HBBI", ri, c, 0, s) for ri, c, s in images_idx)
    body[S_IMAGES] = b"".join(uuid + bytes([flags, 0, 0, 0]) for uuid, flags in images)
    body[S_URLS] = b"".join(struct.pack("<HBBI", ri, fl, 0, url_off[k]) for k, (ri, fl, _) in enumerate(urls)) + \
        b"".join(urls_s)

    f = bytearray(total)
    table = bytearray()
    for sid in order:
        off, ln = sec[sid]
        assert len(body[sid]) == ln, SECTION_NAMES[sid]
        f[off:off + ln] = body[sid]
        table += struct.pack("<III", sid, off, ln)
    f[HEADER_SIZE:HEADER_SIZE + len(table)] = table
    crc = zlib.crc32(bytes(f[HEADER_SIZE:])) & 0xFFFFFFFF
    hdr = struct.pack("<4sHHIIIIIIII24s", MAGIC, VERSION, 0, total, crc, n, len(disks), len(images), len(pubs),
                      build_date & 0xFFFFFFFF, nsec, bytes(24))
    assert len(hdr) == HEADER_SIZE
    f[0:HEADER_SIZE] = hdr
    return bytes(f), {SECTION_NAMES[s]: sizes[s] for s in order}


# ---------------------------------------------------------------------------- independent reader

def read_bin(buf):
    """Parses a built file back into JSON-shaped records (an independent reader: only struct and
    the format, no builder tables). Raises BuildError on anything malformed."""
    if len(buf) < HEADER_SIZE:
        raise BuildError("file too small")
    magic, ver, flags, size, crc, nrec, ndisk, nimg, npub, date, nsec = struct.unpack_from("<4sHHIIIIIIII", buf, 0)
    if magic != MAGIC:
        raise BuildError("bad magic")
    if ver != VERSION:
        raise BuildError(f"unsupported version {ver}")
    if size != len(buf):
        raise BuildError(f"size field {size} != file size {len(buf)}")
    if zlib.crc32(buf[HEADER_SIZE:]) & 0xFFFFFFFF != crc:
        raise BuildError("CRC32 mismatch")
    secs = {}
    for i in range(nsec):
        sid, off, ln = struct.unpack_from("<III", buf, HEADER_SIZE + 12 * i)
        if off % 4 or off + ln > len(buf):
            raise BuildError(f"section {sid} out of bounds")
        secs[sid] = (off, ln)

    def cstr(off):
        end = buf.index(b"\0", off)
        return buf[off:end].decode("utf-8")

    def section(sid):
        return secs[sid]

    ro, rl = section(S_RECORDS)
    if rl != 20 * nrec:
        raise BuildError("RECORDS length")
    po, pl = section(S_PUBLISHERS)
    pubs_off = struct.unpack_from(f"<{npub + 1}I", buf, po)
    pubs = [cstr(pubs_off[i]) for i in range(npub)]
    do, dl = section(S_DISKS)
    io_, il = section(S_IDS)
    ii_o, ii_l = section(S_IMAGES_IDX)
    im_o, im_l = section(S_IMAGES)
    uo, ul = section(S_URLS)

    images_by_rec = {}
    for k in range(ii_l // 8):
        rec, cnt, _pad, start = struct.unpack_from("<HBBI", buf, ii_o + 8 * k)
        images_by_rec[rec] = [buf[im_o + 20 * (start + j): im_o + 20 * (start + j) + 20] for j in range(cnt)]
    urls_by_rec = {}
    nurl = 0
    # URL entries come first, then strings: count entries by the first string offset.
    if ul:
        first_str = struct.unpack_from("<I", buf, uo + 4)[0]
        nurl = (first_str - uo) // 8
    for k in range(nurl):
        rec, fl, _pad, so = struct.unpack_from("<HBBI", buf, uo + 8 * k)
        s = cstr(so)
        urls_by_rec[rec] = (WIKI_PREFIX + s) if fl & 1 else s

    out = []
    for ri in range(nrec):
        name_off, key_off, pub_idx, year, rtype, dcount, _res, dstart = struct.unpack_from("<IIHHBBHI", buf, ro + 20 * ri)
        g = {"Name": cstr(name_off)}
        if year:
            g["ReleaseYear"] = "%04d" % year
        g["ID"] = cstr(struct.unpack_from("<I", buf, io_ + 4 * ri)[0])
        g["Type"] = rtype
        if ri in urls_by_rec:
            g["URL"] = urls_by_rec[ri]
        if pub_idx != 0xFFFF:
            g["Publisher"] = pubs[pub_idx]
        if ri in images_by_rec:
            iu = {}
            for e in images_by_rec[ri]:
                fl = e[16]
                h = e[:16].hex()
                fname = ("r2_" if fl & 4 else "") + f"{h[0:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:32]}" + \
                    (".jpg" if fl & 8 else ".png")
                im = {"File": fname}
                if fl >> 4:
                    im["Region"] = REGIONS[fl >> 4]
                iu.setdefault(IMAGE_KINDS[fl & 3], []).append(im)
            g["ImageURLs"] = iu
        if dcount:
            dl_ = []
            for j in range(dcount):
                crc_, rec, disk, of = struct.unpack_from("<IHBB", buf, do + 8 * (dstart + j))
                if rec != ri:
                    raise BuildError(f"DISKS entry {dstart + j} points at record {rec}, not {ri}")
                d = {"CRC": "%08x" % crc_, "Disk": disk}
                if of:
                    d["Of"] = of
                dl_.append(d)
            g["Disc"] = dl_
        g["_key"] = cstr(key_off)
        out.append(g)

    # Index checks.
    co, cl = section(S_CRC_INDEX)
    ci = [struct.unpack_from("<II", buf, co + 8 * k) for k in range(cl // 8)]
    if ci != sorted(ci) or len(ci) != ndisk:
        raise BuildError("CRC_INDEX isn't sorted or complete")
    for c, di in ci:
        if struct.unpack_from("<I", buf, do + 8 * di)[0] != c:
            raise BuildError("CRC_INDEX points at the wrong disk")
    no, nl = section(S_NAME_INDEX)
    ni = struct.unpack_from(f"<{nrec}H", buf, no)
    keys = [out[i]["_key"].encode() for i in ni]
    if keys != sorted(keys) or sorted(ni) != list(range(nrec)):
        raise BuildError("NAME_INDEX isn't sorted by key")
    xo, xl = section(S_ID_INDEX)
    xi = struct.unpack_from(f"<{nrec}H", buf, xo)
    ids = [out[i]["ID"].encode() for i in xi]
    if ids != sorted(ids) or sorted(xi) != list(range(nrec)):
        raise BuildError("ID_INDEX isn't sorted by ID")
    return out, {"date": date, "disks": ndisk, "images": nimg, "publishers": npub}


def _canonical(g):
    """A JSON record in a comparable form (Disc order is the file's: by disk, then CRC)."""
    c = {k: g[k] for k in g if k not in ("Disc", "ImageURLs", "_key")}
    if "Disc" in g:
        c["Disc"] = sorted(g["Disc"], key=lambda d: (d["Disk"], d["CRC"], d.get("Of", 0)))
    if "ImageURLs" in g:
        c["ImageURLs"] = {k: g["ImageURLs"][k] for k in IMAGE_KINDS if k in g["ImageURLs"]}
    return c


def verify(buf, data):
    """Compares every field of the built file with the JSON. Returns a list of differences."""
    recs, _meta = read_bin(buf)
    by_id = {g["ID"]: g for g in data["Game"]}
    problems = []
    if len(recs) != len(by_id):
        problems.append(f"{len(recs)} records in the file, {len(by_id)} in the JSON")
    for g in recs:
        src = by_id.get(g["ID"])
        if src is None:
            problems.append(f"record {g['ID']}: not in the JSON")
            continue
        if g["_key"] != search_key(src["Name"]):
            problems.append(f"record {g['ID']}: search key {g['_key']!r}")
        a, b = _canonical(g), _canonical(src)
        if a != b:
            problems.append(f"record {g['ID']}: differs\n  file: {a}\n  json: {b}")
        if len(problems) > 20:
            break
    return problems


# ---------------------------------------------------------------------------- summary

def counts(records):
    crc_recs = {}
    for ri, r in enumerate(records):
        for crc, _d, _o in r["discs"]:
            crc_recs.setdefault(crc, set()).add(ri)
    return {
        "records": len(records),
        "disk entries": sum(len(r["discs"]) for r in records),
        "distinct CRCs": len(crc_recs),
        "CRCs on more than one record": sum(1 for s in crc_recs.values() if len(s) > 1),
        "records with disks": sum(1 for r in records if r["discs"]),
        "images": sum(len(r["images"]) for r in records),
        "records with images": sum(1 for r in records if r["images"]),
        "URLs": sum(1 for r in records if r["url"] is not None),
        "distinct publishers": len({r["publisher"] for r in records if r["publisher"] is not None}),
        "longest name (bytes)": max(len(r["name"].encode()) for r in records),
    }


def pack_example(records):
    """A CRC on several records (for the tests): the first in CRC order, with its records' IDs."""
    crc_recs = {}
    for r in records:
        for crc, _d, _o in r["discs"]:
            crc_recs.setdefault(crc, [])
            if r["id"] not in crc_recs[crc]:
                crc_recs[crc].append(r["id"])
    for crc in sorted(crc_recs):
        if len(crc_recs[crc]) > 1:
            return crc, crc_recs[crc]
    return None, []


def git_date(path):
    try:
        r = subprocess.run(["git", "log", "-1", "--format=%ct", "--", os.path.basename(path)],
                           cwd=os.path.dirname(os.path.abspath(path)), capture_output=True, text=True, timeout=20)
        s = r.stdout.strip()
        return int(s) if r.returncode == 0 and s.isdigit() else None
    except (OSError, subprocess.SubprocessError):
        return None


def fold_vectors(data):
    """Every name with a non-ASCII character, plus 50 ASCII ones, as [name, key] pairs."""
    names = sorted((g["Name"] for g in data["Game"]), key=lambda s: s.encode())
    non_ascii = [n for n in names if not n.isascii()]
    ascii_names = [n for n in names if n.isascii()]
    step = max(1, len(ascii_names) // 50)
    picked = ascii_names[::step][:50]
    return [[n, search_key(n)] for n in non_ascii + picked]


def load(path):
    try:
        with open(path, "rb") as f:
            return json.loads(f.read().decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as e:
        raise BuildError(f"can't read {path}: {e}")


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    fw = os.path.dirname(here)
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--in", dest="inp", default=os.path.join(fw, "catalogue", "amiga_min.json"))
    ap.add_argument("--out", default=os.path.join(fw, "build", "amigadb.bin"))
    ap.add_argument("--summary", action="store_true", help="print counts and sizes; fail if a count is off")
    ap.add_argument("--date", type=int, help="build date (Unix seconds) when git has none")
    ap.add_argument("--expect-sha256", help="fail unless the output has this SHA-256")
    ap.add_argument("--max-size", type=lambda v: int(v, 0), help="fail if the file is larger (the partition size)")
    ap.add_argument("--verify", metavar="BIN", help="parse BIN back and compare it with the JSON")
    ap.add_argument("--fold-vectors", metavar="JSON", help="write [name, key] pairs for the browser's fold")
    a = ap.parse_args(argv)
    try:
        data = load(a.inp)
        if a.verify:
            with open(a.verify, "rb") as f:
                buf = f.read()
            problems = verify(buf, data)
            for p in problems:
                print("DIFF", p)
            print("verify:", "FAIL" if problems else f"PASS ({len(data['Game'])} records identical)")
            return 1 if problems else 0
        if a.fold_vectors:
            vec = fold_vectors(data)
            with open(a.fold_vectors, "w", encoding="utf-8", newline="\n") as f:
                f.write("[\n" + ",\n".join(json.dumps(v, ensure_ascii=False) for v in vec) + "\n]\n")
            print(f"{len(vec)} fold vectors -> {a.fold_vectors} (Unicode {unicodedata.unidata_version})")
            return 0
        records = validate(data)
        date = git_date(a.inp)
        date_src = "git"
        if date is None:
            date, date_src = (a.date, "--date") if a.date is not None else (0, "none")
        buf, sizes = build(records, date)
        sha = hashlib.sha256(buf).hexdigest()
        ok = True
        if a.summary:
            c = counts(records)
            print(f"amigadb.bin: {len(buf):,} bytes ({len(buf) / 1048576:.2f} MB), SHA-256 {sha}")
            print(f"  Python {sys.version.split()[0]}, Unicode {unicodedata.unidata_version}, "
                  f"build date {date} ({date_src})")
            for k, v in c.items():
                exp = EXPECTED[k]
                mark = "ok" if v == exp else f"EXPECTED {exp:,}"
                ok &= v == exp
                print(f"  {k:30} {v:>8,}  {mark}")
            crc, ids = pack_example(records)
            if crc is not None:
                print(f"  pack example: CRC {crc:08x} on records {', '.join(ids)}")
            for k, v in sizes.items():
                print(f"  section {k:12} {v:>9,} bytes")
        else:
            print(f"amigadb.bin: {len(buf):,} bytes, SHA-256 {sha}")
        if a.max_size is not None and len(buf) > a.max_size:
            print(f"amigadb.bin is {len(buf):,} bytes: it doesn't fit the {a.max_size:,}-byte partition",
                  file=sys.stderr)
            ok = False
        if a.expect_sha256 and a.expect_sha256.lower() != sha:
            print(f"SHA-256 {sha} isn't the expected {a.expect_sha256}", file=sys.stderr)
            ok = False
        if not ok:
            print("build_amigadb: the output doesn't match the expected counts or hash; not written",
                  file=sys.stderr)
            return 1
        # Written only once it passes, so a failed build never leaves a file CMake thinks is current.
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        tmp = a.out + ".tmp"
        with open(tmp, "wb") as f:
            f.write(buf)
        os.replace(tmp, a.out)
        return 0
    except BuildError as e:
        print(f"build_amigadb: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
