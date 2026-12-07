#!/usr/bin/env python3
"""Migrate a mounted SD card from the FastDSi layout to OpenDSi. Clean-room tool.
Usage: sd_migrate.py <sd_root> <project_root>
Keeps wifi.cfg (it holds the user's password). Installs dist/sd files.
"""
import os
import shutil
import sys

sd, proj = sys.argv[1], sys.argv[2]
dist = os.path.join(proj, "dist/sd")
log = []


def rm(rel):
    p = os.path.join(sd, rel)
    if os.path.isfile(p):
        os.remove(p)
        log.append(f"removed {rel}")


old, new = os.path.join(sd, "FastDSi"), os.path.join(sd, "OpenDSi")
if os.path.isdir(old) and not os.path.isdir(new):
    os.rename(old, new)
    log.append("renamed /FastDSi -> /OpenDSi")
os.makedirs(os.path.join(new, "logs"), exist_ok=True)
os.makedirs(os.path.join(new, "test"), exist_ok=True)

for rel in ("FastDSi.nds", "OpenDSi/test/wifitest_fastdsi.nds", "OpenDSi/test/t2.nds",
            "OpenDSi/autorun.txt", "_nds/akmenunext/lastsave.ini"):
    rm(rel)
for d in ("_nds/akmenunext", "_nds"):
    p = os.path.join(sd, d)
    if os.path.isdir(p) and not [f for f in os.listdir(p) if not f.startswith("._")]:
        shutil.rmtree(p)
        log.append(f"removed empty folder /{d}")
for f in os.listdir(os.path.join(new, "logs")):
    os.remove(os.path.join(new, "logs", f))

shutil.copyfile(os.path.join(dist, "OpenDSi.nds"), os.path.join(sd, "OpenDSi.nds"))
shutil.copyfile(os.path.join(dist, "OpenDSi.nds"), os.path.join(sd, "boot.nds"))
shutil.copyfile(os.path.join(dist, "OpenDSi/host.cfg"), os.path.join(new, "host.cfg"))
for f in os.listdir(os.path.join(dist, "OpenDSi/test")):
    shutil.copyfile(os.path.join(dist, "OpenDSi/test", f), os.path.join(new, "test", f))
wifi = os.path.join(new, "wifi.cfg")
if not os.path.exists(wifi):
    shutil.copyfile(os.path.join(proj, "secrets/wifi.cfg"), wifi)
    log.append("wifi.cfg installed from secrets/")
log.append("installed OpenDSi.nds, boot.nds, host.cfg, test apps")
print("\n".join(log))
