#!/usr/bin/env python3
"""Clean the DSi SD card down to OpenDSi + test ROMs. Clean-room tool.

Safety: a file is deleted only if the backup holds a file with the same
relative path and the same size. Other files are kept and reported.
Usage: sd_clean.py <sd_root> <backup_root> [--apply]
"""
import os
import shutil
import sys

KEEP = {
    "OpenDSi.nds",
    "boot.nds",                 # replaced with OpenDSi after the clean
    "roms/nds/03. Mario Kart DS (USA) (En,Fr,De,Es,It).nds",
    "roms/gba/Pokemon - FireRed Version (USA).gba",
    "roms/gba/Pokemon Seaglass.gba",
}
KEEP_DIRS = ("OpenDSi/",)
SYSTEM = (".Spotlight-V100", ".fseventsd", ".Trashes")


def main():
    sd, backup = sys.argv[1], sys.argv[2]
    apply = "--apply" in sys.argv
    deleted, kept, refused = [], [], []
    for dirpath, dirnames, files in os.walk(sd):
        rel_dir = os.path.relpath(dirpath, sd)
        if rel_dir.split(os.sep)[0] in SYSTEM:
            continue
        for f in files:
            rel = os.path.normpath(os.path.join(rel_dir, f)).replace(os.sep, "/")
            if rel in KEEP or rel.startswith(KEEP_DIRS):
                kept.append(rel)
                continue
            full = os.path.join(sd, rel)
            b = os.path.join(backup, rel)
            if f.startswith("._") or (os.path.exists(b) and
                                      os.path.getsize(b) == os.path.getsize(full)):
                deleted.append(rel)
                if apply:
                    try:
                        os.remove(full)
                    except FileNotFoundError:
                        pass   # macOS removed the "._" partner with its file
            else:
                refused.append(rel)
    if apply:
        # Remove folders that are now empty (deepest first).
        for dirpath, dirnames, files in sorted(os.walk(sd), key=lambda x: -x[0].count(os.sep)):
            rel = os.path.relpath(dirpath, sd)
            if rel == "." or rel.split(os.sep)[0] in SYSTEM or rel.startswith("OpenDSi"):
                continue
            if not os.listdir(dirpath):
                os.rmdir(dirpath)
        src = os.path.join(sd, "OpenDSi.nds")
        if os.path.exists(src):
            shutil.copyfile(src, os.path.join(sd, "boot.nds"))
    print(f"{'DELETED' if apply else 'WOULD DELETE'}: {len(deleted)} files")
    print(f"KEPT: {len(kept)} files")
    for k in sorted(kept):
        print(f"  keep {k}")
    print(f"REFUSED (not in backup): {len(refused)}")
    for r in refused:
        print(f"  refused {r}")


if __name__ == "__main__":
    main()
