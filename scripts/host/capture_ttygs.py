#!/usr/bin/env python3
"""Capture the Linux gadget-serial kernel console over USB CDC-ACM.

Waits for a CDC-ACM serial gadget to enumerate (default vendor/product
id 0x0525:0xa4a7 - the Linux "Gadget Serial" CDC-ACM ids that
CONFIG_USB_G_SERIAL registers), then streams everything it sends to
stdout and to a log file.  Useful for booting kernels on phones with no
wired UART: the kernel console (console=ttyGS0) appears on the PC as a
plain COM port the moment the USB gadget binds.

Usage:
    python capture_ttygs.py [--out FILE] [--vid 0x0525] [--pid 0xa4a7]
                             [--baud 115200] [--timeout 600]

--timeout bounds how long to wait for the port to appear (the phone may
still be booting); once attached it streams until the port disappears
(e.g. the phone resets) or Ctrl+C.
"""
import argparse
import datetime
import pathlib
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is required:  python -m pip install pyserial")


def find_port(vid, pid, exclude=()):
    for p in list_ports.comports():
        if (p.vid, p.pid) == (vid, pid) and p.device not in exclude:
            return p.device
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=None,
                    help="tee the stream to this file")
    ap.add_argument("--vid", type=lambda x: int(x, 0), default=0x0525,
                    help="gadget vendor id (default 0x0525)")
    ap.add_argument("--pid", type=lambda x: int(x, 0), default=0xA4A7,
                    help="gadget product id (default 0xa4a7)")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--timeout", type=int, default=600,
                    help="seconds to wait for the port to appear")
    args = ap.parse_args()

    out = None
    if args.out:
        out = pathlib.Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text("", encoding="utf-8")

    deadline = time.time() + args.timeout
    port = None
    print("waiting for USB gadget %04x:%04x (Ctrl+C to stop)..."
          % (args.vid, args.pid))
    while port is None:
        port = find_port(args.vid, args.pid)
        if port is None:
            if time.time() > deadline:
                sys.exit("no gadget serial port appeared within %ds"
                         % args.timeout)
            time.sleep(1)
    print("%s: attached, streaming (baud %d)" % (port, args.baud))
    print("%s  <- capture start" % datetime.datetime.now().isoformat())

    seen = set()
    while True:
        try:
            ser = serial.Serial(port, args.baud, timeout=1)
        except serial.SerialException:
            time.sleep(1)
            continue
        try:
            while True:
                data = ser.read(4096)
                if not data:
                    # port may have vanished (phone reset); re-scan
                    if find_port(args.vid, args.pid, seen) is None:
                        raise serial.SerialException("detached")
                    continue
                text = data.decode("utf-8", "replace")
                sys.stdout.write(text)
                sys.stdout.flush()
                if out:
                    with out.open("a", encoding="utf-8") as f:
                        f.write(text)
        except serial.SerialException as e:
            print("\n[%s] port detached (%s); waiting for re-attach..."
                  % (datetime.datetime.now().isoformat(), e))
            seen = set()
            time.sleep(2)
            deadline = time.time() + args.timeout
            while find_port(args.vid, args.pid) is None:
                if time.time() > deadline:
                    sys.exit("port did not come back; capture ended")
                time.sleep(1)


if __name__ == "__main__":
    main()
