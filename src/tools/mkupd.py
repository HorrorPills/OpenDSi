#!/usr/bin/env python3
"""mkupd.py KEY.pem VERSION OpenDSi.nds OUT.upd: the signed file of a release for the updater (format: src/updater/upd.h). Needs openssl."""
import sys, struct, subprocess, re
key, ver, nds, out = sys.argv[1:]
d = open(nds, 'rb').read(); assert ver.encode() in d, 'version %s is not in %s' % (ver, nds); assert re.fullmatch(r'\d+\.\d+\.\d+', ver) and len(ver) < 16
body = ver.encode().ljust(16, b'\0') + struct.pack('<I', len(d)) + d
sig = subprocess.run(['openssl', 'dgst', '-sha256', '-sign', key], input=body, capture_output=True, check=True).stdout; assert len(sig) == 256
open(out, 'wb').write(b'ODSIUPD1' + sig + body); print(out, len(d) + 284, 'bytes, version', ver)
