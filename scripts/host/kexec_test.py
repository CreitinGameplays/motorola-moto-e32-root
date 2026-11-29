#!/usr/bin/env python3
"""Boot a test kernel from the running kernel with kexec (no flash, no BROM).

Why this exists
---------------
Flashing a test kernel to ``boot_b`` costs a one-attempt arming, a bootloader
AVB decision and, when it hangs, a BootROM recovery - and it produces no log.
With kexec the *working* kernel (slot ``_b``, adb up) loads another ``Image``
and jumps into it:

  * the boot slot and its metadata are never touched, so a hang can only
    cost a power cycle;
  * the device tree comes from userspace, so DT experiments (USB/phy/pinmux
    compatibles, ramoops sizes, ...) do not need a reflash either;
  * the dead kernel's console log is left in the ramoops zone at
    0xfff80000 and the next normal boot shows it in
    ``/sys/fs/pstore/console-ramoops-0`` (pstore registers its own console,
    so no UART is needed).

Requirements on the device: a kernel with ``CONFIG_KEXEC=y`` (the 4.14
build.sh enables it) and the static aarch64 ``kexec`` binary from
``scripts/host/build_kexec.sh`` in ``/data/local/tmp``.

Usage
-----
    # load only (default): prints the exact kexec -e command to run
    python scripts/host/kexec_test.py --image artifacts/kernel-build/Image_71

    # load and jump now
    python scripts/host/kexec_test.py --image ... --execute

    # 4.14 self-test: re-boot the stock kernel + its ramdisk from userspace
    python scripts/host/kexec_test.py --image <4.14 Image> \\
        --initrd <ramdisk.bin> --cmdline-file <stock-cmdline.txt> --execute

    # after the power cycle: collect the dead kernel's log
    python scripts/host/kexec_test.py --collect docs/evidence/2026-11-05-pstore.txt

The adb binary is taken from $ADB, then PATH.
"""
import argparse
import os
import pathlib
import subprocess
import sys
import tempfile

ADB = os.environ.get("ADB", "adb")
REMOTE_DIR = "/data/local/tmp"

# Default for a modern-kernel (7.1) test: verbose, timestamped, every console
# we might plausibly have.  None of them need to work for the log to reach
# pstore - console registration alone is enough (CON_PRINTBUFFER replays the
# whole log_buf once ramoops probes).
DEFAULT_CMDLINE = (
    "ignore_loglevel printk.time=1 "
    "console=ttyS0,115200n8 console=ttyS1,115200n8 console=ttyGS0,115200n8 "
    "panic=10"
)


def run(cmd, stdin=None, check=True, quiet=False):
    """Run a command; on Windows keep adb from mangling /device/paths."""
    env = dict(os.environ)
    env["MSYS2_ARG_CONV_EXCL"] = "*"
    p = subprocess.run(cmd, input=stdin, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, env=env)
    out = p.stdout.decode("utf-8", "replace")
    if not quiet:
        sys.stdout.write(out)
    if check and p.returncode != 0:
        raise SystemExit("FAILED (%d): %s" % (p.returncode, " ".join(cmd)))
    return out


def adb(*args, check=True, quiet=False):
    return run([ADB] + list(args), check=check, quiet=quiet)


def su(cmd, check=True, quiet=False):
    return adb("shell", "su -c '%s'" % cmd, check=check, quiet=quiet)


def device_up():
    out = adb("shell", "getprop sys.boot_completed", check=False, quiet=True)
    return out.strip() == "1"


def pull_live_dtb(dest):
    """Dump the bootloader-provided (runtime) device tree from the device."""
    env = dict(os.environ)
    env["MSYS2_ARG_CONV_EXCL"] = "*"
    with open(dest, "wb") as f:
        p = subprocess.run([ADB, "exec-out", "su -c 'cat /sys/firmware/fdt'"],
                           stdout=f, stderr=subprocess.PIPE, env=env)
    size = pathlib.Path(dest).stat().st_size
    if p.returncode != 0 or size < 4096:
        raise SystemExit("could not dump /sys/firmware/fdt (size %d)" % size)
    print("live dtb: %s (%d bytes)" % (dest, size))
    return dest


def push(local, remote_name):
    remote = "%s/%s" % (REMOTE_DIR, remote_name)
    adb("push", str(local), remote)
    return remote


def load(image, dtb, cmdline, initrd=None):
    """Load the image via a device-side script (avoids adb/su quoting hell)."""
    remote_img = push(image, pathlib.Path(image).name)
    remote_dtb = push(dtb, pathlib.Path(dtb).name)
    args = ['-l', '"%s"' % remote_img, '--dtb="%s"' % remote_dtb]
    if initrd:
        remote_rd = push(initrd, pathlib.Path(initrd).name)
        args.append('--initrd="%s"' % remote_rd)

    with tempfile.TemporaryDirectory() as tmp:
        cmdfile = pathlib.Path(tmp, "cmdline.txt")
        cmdfile.write_bytes(cmdline.encode("utf-8"))
        remote_cmd = push(cmdfile, "kexec_cmdline.txt")
        remote_arg = '--command-line="$(cat %s)"' % remote_cmd

    script = pathlib.Path(tempfile.gettempdir(), "kexec_load.sh")
    # Write bytes: a CRLF here would reach the device as "set -e\r" and the
    # shell would reject the script ("set: -: unknown option").
    script.write_bytes((
        "#!/system/bin/sh\n"
        "set -e\n"
        "chmod 755 %(dir)s/kexec\n"
        "cd %(dir)s\n"
        "%(dir)s/kexec %(args)s %(arg)s\n"
        "echo LOAD-OK\n"
        % {"dir": REMOTE_DIR, "args": " ".join(args), "arg": remote_arg}
    ).encode("utf-8"))
    remote_sh = push(script, "kexec_load.sh")

    out = su("sh %s" % remote_sh, check=False)
    if "LOAD-OK" not in out:
        raise SystemExit("kexec -l failed:\n" + out)
    print("\nloaded.  jump with:\n  adb shell \"su -c '%s/kexec -e'\""
          % REMOTE_DIR)
    print("after the hang: hold POWER, wait for adb, then run --collect")


def collect(dest, uboot_log=True):
    """Copy every /sys/fs/pstore file plus the last bootloader log block."""
    dest = pathlib.Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    listing = su("ls /sys/fs/pstore", check=False, quiet=True).split()
    with open(dest, "w", encoding="utf-8", errors="replace") as f:
        f.write("pstore at collection time (this boot's view of the "
                "previous boot):\n\n")
        for name in listing:
            f.write("===== %s =====\n" % name)
            f.write(su("cat /sys/fs/pstore/%s" % name, check=False,
                       quiet=True))
            f.write("\n")
        f.write("\n===== /proc/cmdline =====\n")
        f.write(su("cat /proc/cmdline", check=False, quiet=True))
        f.write("\n===== uptime =====\n")
        f.write(adb("shell", "cat /proc/uptime", check=False, quiet=True))

    if uboot_log:
        # The bootloader log records how the previous kernel ended
        # ("rst_mode 0x80" / "(c)-(kernel_crash)" = warm reset, versus a
        # cold power-on), i.e. it proves whether the test kernel reset the
        # SoC by itself.  Only the summary goes into the evidence file.
        with tempfile.TemporaryDirectory() as tmp:
            img = pathlib.Path(tmp, "uboot_log.bin")
            env = dict(os.environ)
            env["MSYS2_ARG_CONV_EXCL"] = "*"
            with open(img, "wb") as f:
                subprocess.run([ADB, "exec-out",
                                "su -c 'cat /dev/block/by-name/uboot_log'"],
                               stdout=f, stderr=subprocess.PIPE, env=env)
            summary = pathlib.Path(__file__).with_name("ulog_summary.py")
            out = run([sys.executable, str(summary), str(img)],
                      check=False, quiet=True)
        with open(dest, "a", encoding="utf-8") as f:
            f.write("\n===== bootloader log summary =====\n")
            f.write(out)

    print("wrote %s (%d bytes)" % (dest, dest.stat().st_size))
    text = dest.read_text(encoding="utf-8", errors="replace")
    if len(text) < 300:
        print("\nWARNING: pstore is (nearly) empty - either the test kernel "
              "never got as far as the ramoops probe, or DRAM did not "
              "survive the reset.")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--image", help="local Image to kexec")
    ap.add_argument("--dtb", help="device tree to pass (default: live "
                                  "/sys/firmware/fdt from the device)")
    ap.add_argument("--initrd", help="ramdisk to pass (only needed to "
                                     "self-boot the stock kernel)")
    ap.add_argument("--cmdline", default=None,
                    help="kernel command line (default: the 7.1 test one)")
    ap.add_argument("--cmdline-file", help="read the command line from this "
                                           "file instead of --cmdline")
    ap.add_argument("--execute", action="store_true",
                    help="jump immediately instead of only loading")
    ap.add_argument("--collect", metavar="OUT",
                    help="instead of loading: copy the dead kernel's "
                         "pstore log into OUT")
    args = ap.parse_args()

    if not device_up():
        raise SystemExit("device is not booted (sys.boot_completed != 1)")

    if args.collect:
        collect(args.collect)
        return

    if not args.image:
        raise SystemExit("--image is required (or use --collect)")

    if args.cmdline_file:
        cmdline = (pathlib.Path(args.cmdline_file).read_text(encoding="utf-8")
                   .replace("\r\n", "\n").strip())
    else:
        cmdline = args.cmdline or DEFAULT_CMDLINE

    with tempfile.TemporaryDirectory() as tmp:
        dtb = args.dtb or pull_live_dtb(os.path.join(tmp, "hawaii_live.dtb"))
        load(args.image, dtb, cmdline, args.initrd)
    if args.execute:
        su("%s/kexec -e" % REMOTE_DIR, check=False)


if __name__ == "__main__":
    main()
