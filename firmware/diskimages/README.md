# diskimages/

Every `*.adf` here is linked into the firmware and can be used in `disks.txt` as `embedded:<name>` (always write-protected). The naming rule is in `main/CMakeLists.txt`; e.g. `Lemmings (Disk 1).adf` becomes `embedded:lemmings_disk_1`. They share the 3 MB app slot with the firmware.

ADF files here are **not committed** (see `.gitignore`): the repository is public, so add your own copies locally. For writable disks, use `data/images/` instead.
