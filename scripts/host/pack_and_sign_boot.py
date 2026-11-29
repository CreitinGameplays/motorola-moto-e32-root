"""Pack a kernel Image into the stock boot-image container and AVB-sign it.

Same layout as stock:
    [ ANDROID! header+kernel+ramdisk+dtb ][ vbmeta AVB0 ][ zero pad ][ AVBf ]

The header (cmdline, addresses, page size, dtb, ...) is copied from the stock
image verbatim; only kernel_size and the SHA-1 id are recomputed, so the only
variable in a boot experiment is the kernel payload.

Usage:
    python scripts/host/pack_and_sign_boot.py <kernel-Image> <out.img>
           [--base <stock boot img>] [--key <pem>] [--no-sign]

Default base is the stock boot_b backup (the kernel/ramdisk that the installed
system actually boots).
"""
import argparse
import hashlib
import os
import pathlib
import struct
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bootimg  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
BUILD = ROOT / "artifacts" / "kernel-build"
DEFAULT_BASE = pathlib.Path(os.environ.get(
    "HAWAII_STOCK_BOOT_B", str(BUILD / "stock_boot_b.img")))
DEFAULT_KEY = BUILD / "avb-test-key.pem"
AVBTOOL = pathlib.Path(os.environ.get("AVBTOOL", "avbtool"))

PARTITION_SIZE = 67108864
SALT = "f83b993601311bca149a573c1e737666ff011f6cf2aa2a5ae822f91b97af0991"
ALGORITHM = "SHA256_RSA4096"
ROLLBACK_INDEX = 2


def sha256(b):
    return hashlib.sha256(b).hexdigest()


# Unisoc boot images carry a 64-byte big-endian DT_TABLE in front of the
# raw .dtb inside the dtb slot, and dtb_size counts it too.  The table is
# (32-byte header + one 32-byte entry), verified against the dtbo partition:
#   header: [0] magic 0xd7b7ab1e  [1] total size  [2] header_size = 0x20
#           [3] entry_size = 0x20 [4] entry_count = 1
#           [5] entries_offset = 0x20 [6] page_size = 0x800 [7] version = 0
#   entry:  [8] dt_size          [9] dt_offset = 0x40
# A --dtb override must keep this table AND update entry dt_size ([8], byte
# offset 32) - patching byte 28 ([7], the version field) instead leaves the
# stock size (175402 on this device), so the bootloader reads a 60 KiB DTB as
# 175 KiB and fails with "No matching DTB could be found".
SPRD_DTB_MAGIC = bytes.fromhex("d7b7ab1e")
SPRD_DTB_PREHDR = 64


def wrap_sprd_dtb(buf, h, dtb):
    """Prepend the base's sprd dtb pre-header to an overriding .dtb."""
    if dtb[:4] == SPRD_DTB_MAGIC:
        return dtb  # already carries a pre-header
    off = bootimg.offsets(h)["dtb"][0]
    size = h.get("dtb_size") or 0
    if size < SPRD_DTB_PREHDR or buf[off:off + 4] != SPRD_DTB_MAGIC:
        return dtb  # base has no pre-header; emit the raw dtb
    pre = bytearray(buf[off:off + SPRD_DTB_PREHDR])
    import struct as _s
    _s.pack_into(">I", pre, 4, SPRD_DTB_PREHDR + len(dtb))   # table total size
    _s.pack_into(">I", pre, 28, 0)                           # [7] version
    _s.pack_into(">I", pre, 32, len(dtb))                    # [8] entry dt_size
    print("  sprd dtb table kept (entry dt_size = %d, total = %d + %d)"
          % (len(dtb), SPRD_DTB_PREHDR, len(dtb)))
    return bytes(pre) + dtb


def build(base, kernel, cmdline_extra=None, ramdisk=None, dtb=None):
    buf = base.read_bytes()
    h = bootimg.parse(buf)
    ps = h["page_size"]

    parts = []
    hashed = []

    def emit(data):
        parts.append(data)
        pad = (-len(data)) % ps
        if pad:
            parts.append(b"\0" * pad)

    emit(kernel)
    hashed.append(kernel)

    for name in ("ramdisk", "second", "recovery_dtbo", "dtb"):
        if name == "ramdisk" and ramdisk is not None:
            emit(ramdisk)
            hashed.append(ramdisk)
            print("  %-14s %10d bytes (override)" % (name, len(ramdisk)))
            continue
        if name == "dtb" and dtb is not None:
            dtb = wrap_sprd_dtb(buf, h, dtb)
            emit(dtb)
            hashed.append(dtb)
            print("  %-14s %10d bytes (override)" % (name, len(dtb)))
            continue
        size = h.get(f"{name}_size")
        if not size:
            continue
        off = bootimg.offsets(h)[name][0]
        data = buf[off:off + size]
        emit(data)
        hashed.append(data)
        print("  %-14s %10d bytes from base at 0x%x" % (name, size, off))

    hdr = bytearray(buf[:ps])
    struct.pack_into("<I", hdr, 0x08, len(kernel))
    if ramdisk is not None:
        struct.pack_into("<I", hdr, 0x10, len(ramdisk))
        h["ramdisk_size"] = len(ramdisk)
    if dtb is not None:
        if h["header_version"] < 2:
            sys.exit("dtb override needs a v2+ boot header (base has dtb_size)")
        struct.pack_into("<I", hdr, 0x670, len(dtb))  # dtb_size (v2+)
        h["dtb_size"] = len(dtb)
    if cmdline_extra:
        cur = hdr[0x40:0x40 + 512].split(b"\0", 1)[0]
        new = (cur + b" " + cmdline_extra.encode()).ljust(512, b"\0")
        if len(cur) + 1 + len(cmdline_extra) > 512:
            sys.exit("cmdline would exceed the 512-byte header field")
        hdr[0x40:0x40 + 512] = new
        h["cmdline"] = new.split(b"\0", 1)[0].decode()
    digest = hashlib.sha1()
    for part in hashed:
        digest.update(part)
    hdr[0x240:0x260] = digest.digest() + bytes(12)

    return bytes(hdr) + b"".join(parts), h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kernel")
    ap.add_argument("output")
    ap.add_argument("--base", default=str(DEFAULT_BASE))
    ap.add_argument("--key", default=str(DEFAULT_KEY))
    ap.add_argument("--no-sign", action="store_true")
    ap.add_argument("--cmdline-extra", default=None,
                    help="append this token to the boot image cmdline")
    ap.add_argument("--ramdisk", default=None,
                    help="replace the base ramdisk (e.g. rescue initramfs cpio)")
    ap.add_argument("--dtb", default=None,
                    help="replace the base dtb (raw .dtb, e.g. a freshly built one; "
                         "the base's 64-byte Unisoc pre-header is kept)")
    ap.add_argument("--text-offset", default=None,
                    help="rewrite the arm64 Image header's text_offset field "
                         "(hex or decimal), e.g. 0x80000 to match the vendor "
                         "convention (mainline builds emit 0)")
    ap.add_argument("--entry-paint", action="store_true",
                    help="append the framebuffer-fill stub after the Image and "
                         "retarget the entry branch to it, leaving the arm64 "
                         "header intact; fills the whole panel before head.S")
    ap.add_argument("--entry-hang", action="store_true",
                    help="like --entry-paint, but the stub ends with `b .` "
                         "instead of stext: fills the panel and stops dead, "
                         "to calibrate whether the panel keeps our image")
    ap.add_argument("--entry-colour", default="0xffffffff",
                    help="fill colour for --entry-paint/--entry-hang "
                         "(0xRRGGBB, default white 0xffffffff)")
    args = ap.parse_args()

    kernel = pathlib.Path(args.kernel).read_bytes()
    ramdisk = pathlib.Path(args.ramdisk).read_bytes() if args.ramdisk else None
    dtb = pathlib.Path(args.dtb).read_bytes() if args.dtb else None
    base = pathlib.Path(args.base)
    out = pathlib.Path(args.output)

    if kernel[0x38:0x3c] != b"ARMd":
        sys.exit("%s is not an arm64 Image" % args.kernel)

    if args.text_offset is not None:
        to = int(args.text_offset, 0)
        old = struct.unpack_from("<Q", kernel, 8)[0]
        kernel = bytearray(kernel)
        struct.pack_into("<Q", kernel, 8, to)
        kernel = bytes(kernel)
        print("text_offset: 0x%x -> 0x%x" % (old, to))

    entry_info = None
    if args.entry_paint or args.entry_hang:
        import entry_paint  # noqa: E402  (sibling module)
        # Append the stub after the Image and retarget only the `b stext` word,
        # so text_offset/image_size/flags/ARMd stay valid in the loaded copy.
        kernel, entry_info = entry_paint.attach(
            kernel, halt=args.entry_hang, colour=int(args.entry_colour, 0))
        print("\nentry-%s stub appended at payload offset 0x%x:"
              % ("hang" if args.entry_hang else "paint", entry_info["stub_at"]))
        print("  code0 0x%08x -> 0x%08x" % (entry_info["original_code0"],
                                            entry_info["code0"]))
        print("  stub at 0x%x re-branches to stext 0x%x"
              % (entry_info["stub_at"], entry_info["stext"]))
        print("  %s" % entry_info["stub"].hex())
        print("  fills %d bytes (%dx%d) at 0x%08x"
              % (entry_info["paint_bytes"], entry_paint.PANEL_W,
                 entry_paint.PANEL_H, entry_paint.LCD_BASE))

    img, h = build(base, kernel, args.cmdline_extra, ramdisk, dtb)
    ps = h["page_size"]
    if entry_info is not None and img[ps + 0x38:ps + 0x3c] != b"ARMd":
        sys.exit("packed payload lost the arm64 header magic")
    out.write_bytes(img)
    print("\nbase %s (%d bytes)" % (base.name, base.stat().st_size))
    print("wrote %s: %d bytes  sha256 %s" % (out.name, len(img), sha256(img)))
    print("  kernel_size %d (0x%x)  page_size %d  header_version %d"
          % (len(kernel), len(kernel), h["page_size"], h["header_version"]))
    print("  cmdline %r" % h["cmdline"])
    print("  dtb_size %s" % h.get("dtb_size"))

    # the payload prefix must be byte-identical to what we intended to write
    # (img = [header page][kernel][...], so compare from the first payload page)
    ps = h["page_size"]
    if entry_info is not None:
        print("  payload prefix matches kernel: %s (stub appended at 0x%x)"
              % (img[ps:ps + len(kernel)] == kernel, entry_info["stub_at"]))
        print("  arm64 header intact: %s"
              % (img[ps + 0x38:ps + 0x3c] == b"ARMd"))
    else:
        print("  payload prefix matches kernel: %s" % (img[ps:ps + len(kernel)] == kernel))

    if args.no_sign:
        print("\nunsigned (--no-sign); not bootable past TrustOS")
        return

    print("\nrunning avbtool add_hash_footer ...")
    subprocess.run([
        sys.executable, str(AVBTOOL), "add_hash_footer",
        "--image", str(out),
        "--partition_name", "boot",
        "--partition_size", str(PARTITION_SIZE),
        "--key", args.key,
        "--algorithm", ALGORITHM,
        "--rollback_index", str(ROLLBACK_INDEX),
        "--salt", SALT,
    ], check=True)

    signed = out.read_bytes()
    print("\nsigned %s: %d bytes  sha256 %s" % (out.name, len(signed), sha256(signed)))
    print("  payload prefix still matches: %s" % (signed[:len(img)] == img))


if __name__ == "__main__":
    main()