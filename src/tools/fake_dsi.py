#!/usr/bin/env python3
"""Fake DSi for protocol tests of opendsi.py. Serves a local folder as the SD."""
import os, socket, sys, zlib
root, port = sys.argv[1], int(sys.argv[2])
s = socket.create_connection(("127.0.0.1", port))
f = s.makefile("rb")
def tx(t): s.sendall((t + "\n").encode())
P = lambda p: os.path.join(root, p.lstrip("/"))
tx("HELLO OpenDSi 0.1.0 mode=FAKE ip=127.0.0.1 ms=0")
tx("LOG BOOT.LOG T=1 BOOT version=fake")
while (ln := f.readline()):
    c, _, a = ln.decode().strip().partition(" ")
    if c == "PING": tx("PONG ms=1 beat=1")
    elif c == "LS":
        for n in sorted(os.listdir(P(a))):
            q = os.path.join(P(a), n)
            tx(f"D {n}" if os.path.isdir(q) else f"F {n} {os.path.getsize(q)}")
        tx("END")
    elif c == "GET":
        if not os.path.exists(P(a)): tx("ERR open errno=2"); continue
        d = open(P(a), "rb").read(); tx(f"DATA {len(d)}"); s.sendall(d)
    elif c == "PUT":
        path, n = a.rsplit(" ", 1); tx("READY"); d = f.read(int(n))
        open(P(path), "wb").write(d); tx(f"OK crc={zlib.crc32(d):08x} ms=1")
    elif c == "RUN": tx(f"OK run {a}"); break
    elif c == "BYE": tx("OK bye"); break
    else: tx(f"ERR unknown command '{c}'")
