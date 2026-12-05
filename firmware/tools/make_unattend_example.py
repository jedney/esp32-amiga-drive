#!/usr/bin/env python3
"""Writes firmware/unattend-example.ini: the drive's own unattend.ini with every setting at its default.

    .venv\\Scripts\\python tools/make_unattend_example.py --host amigadrive.local

The file comes from the drive (GET /api/settings/unattend.ini?example=1), so it lists exactly the
settings that firmware has, with their labels, tips and choices, every one commented out at its
default and the passwords as {PASSWORD}. It holds nothing of the drive's own (no network name or
address). Run it after adding or changing a setting, with the new firmware on the board:
tools/webtest.py W63 fails while the example differs from what the drive makes (docs/DESIGN.md §20).
"""
import argparse
import os
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "unattend-example.ini")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="amigadrive.local")
    ap.add_argument("--check", action="store_true", help="only compare: exit 1 if the file differs")
    a = ap.parse_args()
    with urllib.request.urlopen(f"http://{a.host}/api/settings/unattend.ini?example=1", timeout=30) as r:
        data = r.read()
    new = data.replace(b"\r\n", b"\n")
    old = open(OUT, "rb").read().replace(b"\r\n", b"\n") if os.path.exists(OUT) else b""
    if a.check:
        print("unattend-example.ini is up to date" if new == old else "unattend-example.ini differs from the drive's")
        sys.exit(0 if new == old else 1)
    with open(OUT, "wb") as f:
        f.write(data)
    keys = sum(1 for line in new.split(b"\n") if line.startswith(b"# ") and b" = " in line and b"." in line.split(b" = ")[0])
    print(f"{os.path.normpath(OUT)}: {len(data)} bytes, {keys} setting lines{'' if new != old else ' (unchanged)'}")


if __name__ == "__main__":
    main()
