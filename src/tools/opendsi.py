#!/usr/bin/env python3
"""OpenDSi Mac-side debug link. Clean-room code.

The DSi dials this Mac (see /OpenDSi/host.cfg on the SD card). This tool
listens, waits for the DSi, runs the commands, and prints mirrored logs.

Usage:
  opendsi.py [--port 7777] [--wait 120] CMD [CMD ...]
Commands (run in order on one connection):
  ping                       check the link
  ls:<path>                  list a folder
  push:<local>:<remote>      send a file (CRC32 is checked)
  pull:<remote>:<local>      get a file
  rm:<remote>                delete a file on the SD card
  mkdir:<remote>             make a folder on the SD card
  logs:<local_dir>           get BOOT.LOG, TRAP.LOG, CRASH.LOG, TESTAPP.LOG
  screen                     log display registers to TRAP.LOG
  run:<path>                 start a file on the DSi (link closes)
  reboot                     restart the console (Unlaunch starts boot.nds)
  crash:<arm9undef|arm9abort|arm7|hang>
  reconnect                  wait for the DSi to dial again
  wait:<seconds>             keep the link and print logs for N seconds
"""
import argparse
import os
import socket
import sys
import time
import zlib


class Link:
    def __init__(self, srv, wait):
        self.srv, self.wait = srv, wait
        self.sock = None
        self.buf = b""

    def accept(self):
        self.srv.settimeout(self.wait)
        t0 = time.time()
        try:
            self.sock, addr = self.srv.accept()
        except socket.timeout:
            sys.exit(f"FAIL: the DSi did not connect in {self.wait} s")
        self.sock.settimeout(30)
        self.buf = b""
        hello = self.line()
        print(f"[link] {addr[0]} after {time.time() - t0:.1f}s: {hello}")

    def line(self):
        while b"\n" not in self.buf:
            d = self.sock.recv(65536)
            if not d:
                raise ConnectionError("DSi closed the link")
            self.buf += d
        ln, self.buf = self.buf.split(b"\n", 1)
        return ln.decode(errors="replace")

    def reply(self):
        """Next non-LOG line. LOG lines are printed."""
        while True:
            ln = self.line()
            if ln.startswith("LOG "):
                print("  " + ln[4:])
                continue
            return ln

    def exact(self, n):
        while len(self.buf) < n:
            d = self.sock.recv(65536)
            if not d:
                raise ConnectionError("DSi closed the link")
            self.buf += d
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def send(self, s):
        self.sock.sendall((s + "\n").encode())

    def close(self):
        if self.sock:
            try:
                self.send("BYE")
            except OSError:
                pass
            self.sock.close()
            self.sock = None


def do(link, cmd):
    op, _, arg = cmd.partition(":")
    if op == "ping":
        link.send("PING")
        print(link.reply())
    elif op == "ls":
        link.send(f"LS {arg or '/'}")
        while (r := link.reply()) != "END":
            print("  " + r)
            if r.startswith("ERR"):
                break
    elif op == "push":
        local, remote = arg.split(":", 1)
        data = open(local, "rb").read()
        t0 = time.time()
        link.send(f"PUT {remote} {len(data)}")
        r = link.reply()
        if r != "READY":
            sys.exit(f"FAIL push: {r}")
        link.sock.settimeout(300)              # large files: the DSi can stall on SD writes
        link.sock.sendall(data)
        link.sock.settimeout(30)
        r = link.reply()
        want = f"{zlib.crc32(data):08x}"
        ok = r.startswith("OK") and f"crc={want}" in r
        dt = time.time() - t0
        print(f"push {local} -> {remote}: {len(data)} B, {dt:.1f}s, "
              f"{len(data) / 1024 / max(dt, 1e-3):.0f} KB/s, {'CRC OK' if ok else 'FAIL ' + r}")
        if not ok:
            sys.exit(1)
    elif op == "pull":
        remote, local = arg.split(":", 1)
        link.send(f"GET {remote}")
        r = link.reply()
        if not r.startswith("DATA "):
            print(f"pull {remote}: {r}")
            return
        data = link.exact(int(r.split()[1]))
        os.makedirs(os.path.dirname(os.path.abspath(local)), exist_ok=True)
        open(local, "wb").write(data)
        print(f"pull {remote} -> {local}: {len(data)} B")
    elif op == "rm":
        link.send(f"RM {arg}")
        print(link.reply())
    elif op == "logs":
        for n in ("BOOT.LOG", "TRAP.LOG", "CRASH.LOG", "TESTAPP.LOG"):
            do(link, f"pull:/OpenDSi/logs/{n}:{os.path.join(arg, n)}")
    elif op == "screen":
        link.send("SCREEN")
        print(link.reply())
    elif op == "run":
        link.send(f"RUN {arg}")
        print(link.reply())
        link.sock.close()
        link.sock = None
    elif op == "mkdir":
        link.send(f"MKDIR {arg}")
        print(link.reply())
    elif op == "reboot":
        link.send("REBOOT")
        print(link.reply())
        link.sock.close()
        link.sock = None
    elif op == "crash":
        link.send(f"CRASH {arg}")
        print(link.reply())
        link.sock.close()
        link.sock = None
    elif op == "reconnect":
        if link.sock:
            link.close()
        link.accept()
    elif op == "wait":
        end = time.time() + float(arg or 5)
        link.sock.settimeout(0.5)
        next_ping = time.time() + 20      # keep-alive: the DSi drops a link idle for 90 s
        while time.time() < end:
            if time.time() >= next_ping:
                link.send("PING")
                next_ping = time.time() + 20
            try:
                ln = link.line()
                print("  " + (ln[4:] if ln.startswith("LOG ") else ln))
            except socket.timeout:
                pass
        link.sock.settimeout(30)
    else:
        sys.exit(f"unknown command: {cmd}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=7777)
    ap.add_argument("--wait", type=int, default=120)
    ap.add_argument("cmds", nargs="+")
    a = ap.parse_args()
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", a.port))
    srv.listen(1)
    link = Link(srv, a.wait)
    link.accept()
    for c in a.cmds:
        if link.sock is None and c not in ("reconnect",):
            link.accept()
        try:
            do(link, c)
        except (socket.timeout, ConnectionError, OSError) as e:
            # One retry for commands that are safe to repeat: close, let the
            # DSi dial again, run the command again.
            if c.split(":")[0] not in ("ping", "ls", "pull", "logs", "push", "screen", "mkdir"):
                raise
            print(f"[link] {c.split(':')[0]}: {type(e).__name__}; reconnect and retry once")
            try:
                link.sock.close()
            except Exception:
                pass
            link.sock = None
            link.accept()
            do(link, c)
    link.close()


if __name__ == "__main__":
    main()
