#!/usr/bin/env python3
"""Decode the append-only PID-1 heartbeat log the hybrid /init writes at
sysdumpdb + 9 MiB.

Record (512 B, big-endian):
    0   8  magic "H71P1H01"
    8   4  sequence number
   12   4  uptime in ms
   16   4  text length (<= 492)
   20   n  text: "t=<s>.<ms> st=<R|S|D|Z|X> comm=... sysc=... wchan=..."

The saver wraps inside the free 9..10 MiB region, so this prints the
records in sequence order, which is the order they were written.

Usage:
    python scripts/host/read_pid1_log.py [sysdumpdb dump] [--pull]
    --pull   read sysdumpdb +9 MiB over adb instead of a local file
"""
import argparse
import os
import pathlib
import struct
import subprocess
import sys

MAGIC = b"H71P1H01"
OFF = 0x900000
REC = 512
SPAN = 0x100000


def from_adb():
    env = dict(os.environ)
    env["MSYS2_ARG_CONV_EXCL"] = "*"
    cmd = "dd if=/dev/block/by-name/sysdumpdb bs=1M skip=9 count=1 2>/dev/null"
    p = subprocess.run(["adb", "exec-out", "su -c '%s'" % cmd],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    if p.returncode != 0 or len(p.stdout) < REC:
        raise SystemExit("adb read failed (%d bytes): %s"
                         % (len(p.stdout), p.stderr.decode("utf-8", "replace")))
    return p.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump", nargs="?", help="sysdumpdb partition dump")
    ap.add_argument("--pull", action="store_true", help="read +9 MiB over adb")
    a = ap.parse_args()

    if a.pull:
        blob = from_adb()
    elif a.dump:
        blob = pathlib.Path(a.dump).read_bytes()[OFF:OFF + SPAN]
    else:
        ap.error("pass a dump file or --pull")

    recs = {}
    for off in range(0, len(blob) - REC + 1, REC):
        r = blob[off:off + REC]
        if r[:8] != MAGIC:
            continue
        seq, ms, n = struct.unpack_from(">III", r, 8)
        if n > REC - 20:
            continue
        text = r[20:20 + n].split(b"\0", 1)[0].decode("utf-8", "replace")
        recs[seq] = (ms, text)

    if not recs:
        raise SystemExit("no %s records at +0x%x" % (MAGIC.decode(), OFF))

    seqs = sorted(recs)
    print("%d heartbeat record(s), seq %d..%d" % (len(recs), seqs[0], seqs[-1]))
    last = None
    for s in seqs:
        ms, text = recs[s]
        # mark gaps so a missing tick is visible
        if last is not None and s != last + 1:
            print("  ... %d record(s) missing ..." % (s - last - 1))
        print("  %s" % text)
        last = s


if __name__ == "__main__":
    main()
