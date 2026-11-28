"""Checks for tools/build_amigadb.py (the catalogue converter). Standard library only.

    py -V:3.13 -m unittest tools/test_build_amigadb.py      (from firmware/)
"""
import copy
import json
import os
import struct
import sys
import tempfile
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import build_amigadb as b  # noqa: E402

JSON_PATH = os.path.join(os.path.dirname(HERE), "catalogue", "amiga_min.json")

_data = None
_records = None
_buf = None


def real():
    global _data, _records, _buf
    if _data is None:
        _data = b.load(JSON_PATH)
        _records = b.validate(copy.deepcopy(_data))
        _buf, _ = b.build(_records, 0)
    return _data, _records, _buf


def tiny():
    return {
        "Types": list(b.TYPES),
        "platform": "Commodore Amiga",
        "Game": [
            {"Name": "Worms", "ReleaseYear": "1995", "ID": "130819", "Type": 1, "Publisher": "Ocean Software",
             "URL": "https://en.wikipedia.org/wiki/Worms_(1995_video_game)",
             "ImageURLs": {"Fanart": [{"File": "f6f36eaa-d1bc-463c-a124-5aa898bd4c4c.png"}],
                           "Disc": [{"File": "r2_c088dd33-f92e-4e8a-a87d-880f3bb2d7de.jpg", "Region": "EU"}]},
             "Disc": [{"CRC": "d6da249d", "Disk": 1, "Of": 2}, {"CRC": "6c46e96b", "Disk": 2, "Of": 2}]},
            {"Name": "Svar På Tal", "ID": "svar-pa-tal", "Type": 3},
        ],
    }


class RealData(unittest.TestCase):
    def test_counts(self):
        _, records, _ = real()
        self.assertEqual(b.counts(records), b.EXPECTED)

    def test_verify_round_trip(self):
        data, _, buf = real()
        self.assertEqual(b.verify(buf, data), [])

    def test_deterministic(self):
        data, _, buf = real()
        again, _ = b.build(b.validate(copy.deepcopy(data)), 0)
        self.assertEqual(buf, again)

    def test_flipped_bit_fails_crc(self):
        _, _, buf = real()
        bad = bytearray(buf)
        bad[len(bad) // 2] ^= 0x10
        with self.assertRaisesRegex(b.BuildError, "CRC32"):
            b.read_bin(bytes(bad))

    def test_header(self):
        _, records, buf = real()
        magic, ver, flags, size, crc, n = struct.unpack_from("<4sHHIII", buf, 0)
        self.assertEqual((magic, ver, flags, size, n), (b"AMDB", 1, 0, len(buf), 38846))
        self.assertEqual(crc, zlib.crc32(buf[64:]) & 0xFFFFFFFF)
        self.assertEqual(len(buf) % 4, 0)

    def test_known_records(self):
        _, records, _ = real()
        by_id = {r["id"]: r for r in records}
        dp = by_id["deluxe-paint-v-v5-2"]
        self.assertEqual([(d[1], d[2]) for d in dp["discs"]], [(1, 4), (2, 4), (3, 4), (4, 4)])
        self.assertEqual(by_id["424712"]["key"], "svar pa tal")
        crc, ids = b.pack_example(records)
        self.assertGreater(len(ids), 1)

    def test_fold_vectors_current(self):
        data, _, _ = real()
        with open(os.path.join(os.path.dirname(HERE), "catalogue", "fold-vectors.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), b.fold_vectors(data))


class Tiny(unittest.TestCase):
    def build(self, data):
        return b.build(b.validate(data), 1234)[0]

    def test_tiny_round_trip(self):
        d = tiny()
        buf = self.build(copy.deepcopy(d))
        self.assertEqual(b.verify(buf, d), [])
        recs, meta = b.read_bin(buf)
        self.assertEqual(meta["date"], 1234)
        self.assertEqual(recs[0]["ImageURLs"]["Disc"][0]["File"], "r2_c088dd33-f92e-4e8a-a87d-880f3bb2d7de.jpg")

    def test_search_key(self):
        self.assertEqual(b.search_key("Space Harrier: Return to the Fantasy Zone"),
                         "space harrier return to the fantasy zone")
        self.assertEqual(b.search_key("  Atoms!  "), "atoms")
        self.assertEqual(b.search_key("Pelé"), "pele")
        self.assertEqual(b.search_key("10×10"), "10 10")

    def bad(self, mutate, message):
        d = tiny()
        mutate(d)
        with self.assertRaisesRegex(b.BuildError, message):
            b.validate(d)

    def test_unknown_region(self):
        self.bad(lambda d: d["Game"][0]["ImageURLs"]["Disc"][0].update(Region="XX"), r"130819.*unknown region 'XX'")

    def test_bad_filename(self):
        self.bad(lambda d: d["Game"][0]["ImageURLs"]["Fanart"][0].update(File="worms.gif"),
                 r"130819.*unknown filename pattern")

    def test_unknown_prefix(self):
        self.bad(lambda d: d["Game"][0]["ImageURLs"]["Fanart"][0].update(
            File="r3_f6f36eaa-d1bc-463c-a124-5aa898bd4c4c.png"), r"130819.*prefix 'r3_'")

    def test_upper_case_uuid(self):
        self.bad(lambda d: d["Game"][0]["ImageURLs"]["Fanart"][0].update(
            File="F6F36EAA-d1bc-463c-a124-5aa898bd4c4c.png"), r"130819.*lower-case")

    def test_missing_id(self):
        self.bad(lambda d: d["Game"][1].pop("ID"), r"missing ID")

    def test_missing_name(self):
        self.bad(lambda d: d["Game"][1].pop("Name"), r"svar-pa-tal: missing Name")

    def test_disk_25(self):
        self.bad(lambda d: d["Game"][0]["Disc"][0].update(Disk=25), r"130819: Disc\[0\]\.Disk must be .* 1 to 24")

    def test_of_21(self):
        self.bad(lambda d: d["Game"][0]["Disc"][0].update(Of=21), r"130819: Disc\[0\]\.Of must be .* 1 to 20")

    def test_type_7(self):
        self.bad(lambda d: d["Game"][1].update(Type=7), r"svar-pa-tal: Type must be .* 0 to 6")

    def test_type_string(self):
        self.bad(lambda d: d["Game"][1].update(Type="1"), r"svar-pa-tal: Type must be")

    def test_bad_crc(self):
        self.bad(lambda d: d["Game"][0]["Disc"][0].update(CRC="D6DA249D"), r"130819: Disc\[0\]: CRC must be")

    def test_bad_year(self):
        self.bad(lambda d: d["Game"][0].update(ReleaseYear=1995), r"130819: ReleaseYear must be")

    def test_duplicate_id(self):
        self.bad(lambda d: d["Game"][1].update(ID="130819"), r"130819: duplicate ID")

    def test_duplicate_name(self):
        self.bad(lambda d: d["Game"][1].update(Name="Worms"), r"svar-pa-tal: duplicate Name")

    def test_unknown_field(self):
        self.bad(lambda d: d["Game"][1].update(Genre="Puzzle"), r"svar-pa-tal: unknown field\(s\): Genre")

    def test_unknown_image_kind(self):
        self.bad(lambda d: d["Game"][0]["ImageURLs"].update(Box=[]), r"130819: unknown image kind 'Box'")

    def test_unknown_types(self):
        self.bad(lambda d: d["Types"].append("Music"), r"Types must be exactly")

    def test_control_character(self):
        self.bad(lambda d: d["Game"][1].update(Name="Svar\tPå Tal"), r"svar-pa-tal: Name contains a control")

    def test_main_writes_only_on_success(self):
        with tempfile.TemporaryDirectory() as t:
            src = os.path.join(t, "in.json")
            out = os.path.join(t, "out.bin")
            with open(src, "w", encoding="utf-8") as f:
                json.dump(tiny(), f, ensure_ascii=False)
            self.assertEqual(b.main(["--in", src, "--out", out, "--date", "5"]), 0)
            self.assertTrue(os.path.exists(out))
            os.remove(out)
            # The tiny file doesn't have the real counts: --summary refuses it and writes nothing.
            self.assertEqual(b.main(["--in", src, "--out", out, "--summary"]), 1)
            self.assertFalse(os.path.exists(out))


if __name__ == "__main__":
    unittest.main()
