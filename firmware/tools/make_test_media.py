#!/usr/bin/env python3
"""
make_test_media.py - builds the test disks and the default disk list for the Retro Amiga Drive.

Run from the project root (VS Code task "Generate test media" does this):
  python tools/make_test_media.py --header include/builtin_media.h --data data

Creates:
  testdisks/test_a.adf .. test_d.adf   OFS-formatted 880K disks named TEST_A..TEST_D, each
                                       containing a file "README" saying which disk it is
                                       (reference copies, e.g. to compare 'gw read' results)
  --header: include/builtin_media.h    the four disks compiled into the firmware (builtin:)
                                       plus BUILTIN_DISKS_TXT, the default disk list
  --data:   data/disks.txt, data/images/filea/test_a.adf, data/images/savetest/test_b.adf
                                       for the LittleFS image (idf.py spiffs-flash)

In the emulated Amiga shell:  info   (shows volume names)   type DF0:README
"""
import argparse
import datetime
import os
import re
import struct

BLOCK = 512
BLOCKS_DD = 1760
ROOT = 880
BITMAP = 881
HT_SIZE = 72
T_HEADER, T_DATA = 2, 8
ST_ROOT, ST_FILE = 1, -3


def amiga_date(dt):
    """(days since 1978-01-01, minutes, ticks)"""
    d = (dt.date() - datetime.date(1978, 1, 1)).days
    return d, dt.hour * 60 + dt.minute, dt.second * 50


def checksum(block, at=20):
    total = 0
    for i in range(0, BLOCK, 4):
        if i != at:
            total = (total + struct.unpack_from(">I", block, i)[0]) & 0xFFFFFFFF
    return (-total) & 0xFFFFFFFF


def name_hash(name):
    h = len(name)
    for c in name.upper():
        h = (h * 13 + ord(c)) & 0x7FF
    return h % HT_SIZE


def put_name(block, offset, name):
    raw = name.encode("latin-1")[:30]
    block[offset] = len(raw)
    block[offset + 1:offset + 1 + len(raw)] = raw


def make_adf(volume, files):
    """files: list of (name, bytes). Returns an 880K OFS ADF image."""
    disk = bytearray(BLOCK * BLOCKS_DD)
    used = {0, 1, ROOT, BITMAP}
    now = amiga_date(datetime.datetime(2026, 11, 22, 12, 0, 0))

    # Boot block: "DOS\0" = OFS, not bootable (checksum left 0), root at 880
    disk[0:4] = b"DOS\x00"
    struct.pack_into(">I", disk, 8, ROOT)

    root = bytearray(BLOCK)
    struct.pack_into(">iiii", root, 0, T_HEADER, 0, 0, HT_SIZE)
    struct.pack_into(">i", root, 312, -1)            # bitmap valid
    struct.pack_into(">I", root, 316, BITMAP)        # bm_pages[0]
    struct.pack_into(">III", root, 420, *now)        # root alteration
    put_name(root, 432, volume)
    struct.pack_into(">III", root, 472, *now)        # disk alteration
    struct.pack_into(">III", root, 484, *now)        # creation
    struct.pack_into(">i", root, 508, ST_ROOT)

    next_free = 882
    for fname, data in files:
        header = next_free
        next_free += 1
        used.add(header)
        chunks = [data[i:i + 488] for i in range(0, len(data), 488)] or [b""]
        if len(chunks) > HT_SIZE:
            raise ValueError("test files must be < 35 KB (no extension blocks)")
        data_blocks = list(range(next_free, next_free + len(chunks)))
        next_free += len(chunks)
        used.update(data_blocks)

        fh = bytearray(BLOCK)
        struct.pack_into(">iiiii", fh, 0, T_HEADER, header, len(chunks), 0, data_blocks[0])
        for n, b in enumerate(data_blocks):                     # stored in reverse order
            struct.pack_into(">I", fh, 24 + (HT_SIZE - 1 - n) * 4, b)
        struct.pack_into(">I", fh, 324, len(data))               # byte size
        struct.pack_into(">III", fh, 420, *now)
        put_name(fh, 432, fname)
        struct.pack_into(">i", fh, 500, ROOT)                    # parent
        struct.pack_into(">i", fh, 508, ST_FILE)
        h = name_hash(fname)
        old = struct.unpack_from(">I", root, 24 + h * 4)[0]
        struct.pack_into(">I", fh, 496, old)                     # hash chain
        struct.pack_into(">I", root, 24 + h * 4, header)
        struct.pack_into(">I", fh, 20, checksum(fh))
        disk[header * BLOCK:(header + 1) * BLOCK] = fh

        for n, (b, chunk) in enumerate(zip(data_blocks, chunks)):
            db = bytearray(BLOCK)
            nxt = data_blocks[n + 1] if n + 1 < len(data_blocks) else 0
            struct.pack_into(">iiiii", db, 0, T_DATA, header, n + 1, len(chunk), nxt)
            db[24:24 + len(chunk)] = chunk
            struct.pack_into(">I", db, 20, checksum(db))
            disk[b * BLOCK:(b + 1) * BLOCK] = db

    struct.pack_into(">I", root, 20, checksum(root))
    disk[ROOT * BLOCK:(ROOT + 1) * BLOCK] = root

    # Bitmap: bit set = free. Bit (blk-2) lives in long 1 + (blk-2)//32.
    bm = bytearray(BLOCK)
    longs = [0] * 127
    for blk in range(2, BLOCKS_DD):
        if blk not in used:
            longs[(blk - 2) // 32] |= 1 << ((blk - 2) % 32)
    for i, v in enumerate(longs):
        struct.pack_into(">I", bm, 4 + i * 4, v)
    struct.pack_into(">I", bm, 0, checksum(bm, at=0))
    disk[BITMAP * BLOCK:(BITMAP + 1) * BLOCK] = bm
    return bytes(disk)


def read_adf(img):
    """Minimal reader used for self-test: returns (volume, {name: bytes})."""
    root = img[ROOT * BLOCK:(ROOT + 1) * BLOCK]
    assert checksum(root) == struct.unpack_from(">I", root, 20)[0], "root checksum"
    vol = root[433:433 + root[432]].decode("latin-1")
    files = {}
    for h in range(HT_SIZE):
        blk = struct.unpack_from(">I", root, 24 + h * 4)[0]
        while blk:
            fh = img[blk * BLOCK:(blk + 1) * BLOCK]
            assert checksum(fh) == struct.unpack_from(">I", fh, 20)[0], "header checksum"
            name = fh[433:433 + fh[432]].decode("latin-1")
            size = struct.unpack_from(">I", fh, 324)[0]
            out, d = b"", struct.unpack_from(">I", fh, 16)[0]
            while d:
                db = img[d * BLOCK:(d + 1) * BLOCK]
                assert checksum(db) == struct.unpack_from(">I", db, 20)[0], "data checksum"
                n, d = struct.unpack_from(">II", db, 12)
                out += db[24:24 + n]
            assert len(out) == size
            files[name] = out
            blk = struct.unpack_from(">I", fh, 496)[0]
    return vol, files


DISKS_TXT = """# Collections (disk sets) for a fresh Retro Amiga Drive: the drive imports this list into its
# library the first time it starts without one (afterwards the library is kept in /db and this
# file is renamed disks.txt.imported). `insert <name>` on the console inserts disk 1 of a set;
# the BOOT button then cycles through the set's disks. The first is inserted at power-up.
# name,disk1[,disk2...]     up to 10 disks, numbered 1..N
# path = builtin:<name>     compiled into the firmware (always write-protected)
#        embedded:<name>    diskimages/<name>.adf linked into the firmware (always write-protected)
#        /images/<file>     onboard flash (LittleFS, from data/images/); prefix ! = read-only
#        sd:/<path>         the SD card (FAT32); firmware/sdcard/ mirrors what goes on a fresh card
# Image files live in images/<collection>/<file> (a disk in no collection: in images/); the
# drive moves them there itself, and imports new folders it finds as collections.
#
# Deluxe Paint 5.2 on the SD card (sdcard/amiga/images/dpaint/dp5.2_*.adf). At power-up the drive
# inserts the first collection whose disks are all there, so without the card it's skipped.
dpaint,sd:/amiga/images/dpaint/dp5.2_1.adf,sd:/amiga/images/dpaint/dp5.2_2.adf,sd:/amiga/images/dpaint/dp5.2_3.adf,sd:/amiga/images/dpaint/dp5.2_4.adf
gamea,builtin:test_a.adf
gameb,builtin:test_b.adf
twodisk,builtin:test_c.adf,builtin:test_d.adf
fourdisk,builtin:test_a.adf,builtin:test_b.adf,builtin:test_c.adf,builtin:test_d.adf
# Writable copies in flash (the firmware creates them from the built-in disks if missing):
filea,/images/filea/test_a.adf
savetest,/images/savetest/test_b.adf
# More examples:
# lemmings,/images/lemmings/Lemmings.adf
# monkey,/images/monkey/MI1_1.adf,/images/monkey/MI1_2.adf,/images/monkey/MI1_3.adf,/images/monkey/MI1_4.adf
"""

def write_header(images, path):
    """Embed images as sparse 512-byte blocks (all-zero blocks omitted)."""
    out = ["// Generated by tools/make_test_media.py - do not edit.",
           "// Built-in test media: sparse 512-byte blocks, all-zero blocks omitted.",
           "#pragma once", "#include \"BuiltinMedia.h\"", ""]
    entries = []
    for name, data in images:
        ident = re.sub(r"[^a-z0-9]", "_", name.lower())
        blocks = [(i, data[i * 512:(i + 1) * 512]) for i in range((len(data) + 511) // 512)]
        blocks = [(i, b.ljust(512, b"\0")) for i, b in blocks if any(b)]
        out.append(f"static const uint16_t {ident}_idx[] = {{{', '.join(str(i) for i, _ in blocks)}}};")
        out.append(f"static const uint8_t {ident}_data[] = {{")
        raw = b"".join(b for _, b in blocks)
        for j in range(0, len(raw), 32):
            out.append("  " + ",".join(f"0x{x:02x}" for x in raw[j:j + 32]) + ",")
        out.append("};")
        entries.append(f'  {{"{name}", {len(data)}u, {len(blocks)}, {ident}_idx, {ident}_data}},')
    out += ["", "static const BuiltinImage BUILTIN_IMAGES[] = {"] + entries + ["};",
            f"static const int BUILTIN_COUNT = {len(images)};", "",
            "// Default disk sets, used when there is no /disks.txt in storage.",
            "static const char BUILTIN_DISKS_TXT[] ="]
    out += ["  \"" + line.replace("\\", "\\\\").replace('"', '\\"') + "\\n\""
            for line in DISKS_TXT.splitlines()]
    out[-1] += ";"
    out.append("")
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(out))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--out", default="testdisks", help="folder for test_a..d.adf (default ./testdisks)")
    ap.add_argument("--header", help="also write firmware builtin_media.h to this path")
    ap.add_argument("--data", help="also fill this LittleFS data folder (disks.txt + images/filea/test_a.adf, images/savetest/test_b.adf)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    builtin = []
    for letter in "abcd":
        vol = f"TEST_{letter.upper()}"
        text = (f"This is disk {vol}.\n"
                f"If you can read this after swapping, the Retro Amiga Drive disk change worked.\n")
        img = make_adf(vol, [("README", text.encode("latin-1"))])
        assert read_adf(img) == (vol, {"README": text.encode("latin-1")})
        path = os.path.join(args.out, f"test_{letter}.adf")
        with open(path, "wb") as f:
            f.write(img)
        builtin.append((f"test_{letter}.adf", img))
        print(f"  {path}  ({vol})")

    if args.data:
        with open(os.path.join(args.data, "disks.txt"), "w", newline="\n") as f:
            f.write(DISKS_TXT)
        # The writable copies, in their collections' folders (images/<collection>/<file>).
        for name, img in builtin:
            folder = {"test_a.adf": "filea", "test_b.adf": "savetest"}.get(name)
            if folder:
                os.makedirs(os.path.join(args.data, "images", folder), exist_ok=True)
                with open(os.path.join(args.data, "images", folder, name), "wb") as f:
                    f.write(img)
        print(f"  {args.data}/disks.txt + images/filea/test_a.adf, images/savetest/test_b.adf  (flash with: idf.py -p COMx spiffs-flash)")
    if args.header:
        write_header(builtin, args.header)
        print(f"  {args.header}  ({len(builtin)} built-in images)")


if __name__ == "__main__":
    main()