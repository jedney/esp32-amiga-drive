# The software catalogue's data

`amiga_min.json` (7.5 MB, through Git LFS) is the source of the drive's read-only Amiga software catalogue (docs/DESIGN.md §15): **38,846 titles** of every type (games, applications, demos, educational, cover disks, system disks, others) and **50,843 disk-image CRC32s**.

- **Titles** (name, year, publisher, type, artwork file names, links) come from the **LaunchBox Games Database** (https://gamesdb.launchbox-app.com/).
- **Disk CRC32s** come from the **TOSEC** 2025-03-13 pack (https://www.tosecdev.org/). Cracked, trained and hacked variants aren't in it, so a user's own copy may not be recognised.
- The file is frozen: no new Amiga disks are being released. It is never parsed on the drive.

## Building and flashing

From `firmware/`:
```
python tools/build_amigadb.py --summary          # -> build/amigadb.bin (idf.py build does this too)
python tools/build_amigadb.py --verify build/amigadb.bin
py -V:3.13 -m unittest tools/test_build_amigadb.py
idf.py -p COMx amigadb-flash                     # about 3.5 minutes; not part of idf.py flash
```
The build checks every field and the known counts, and fails (writing nothing) on anything else. Two builds of the same input are byte-identical; the build date is the JSON's git commit time.

`fold-vectors.json` lists every name with a non-ASCII character, plus 50 others, with its search key. The browser's fold of a query must give the same keys (`python tools/build_amigadb.py --fold-vectors catalogue/fold-vectors.json` regenerates it).

## Attribution

The About page shows: "Software catalogue: LaunchBox Games Database. Disk checksums: TOSEC." with links to both.

## Artwork

An image's address is `https://images.launchbox-app.com/` + its file name (`amigadb::IMAGE_BASE_URL`). Five sample addresses (PNG and JPEG, with and without the `r2_` prefix) answered HTTP 200 with an image type on 28 Nov 2026.

**Allowed (the owner's answer, 28 Nov 2026):** LaunchBox's terms allow the web page to load these images directly from `images.launchbox-app.com`, and OpenAI to fetch them as reference images for labels. The drive itself never downloads them. The web UI may show artwork (lazy-loaded, hidden on error; the setup network has no internet, so none appears there).
