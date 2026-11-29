#!/bin/sh
# Build the 7.1 test initramfs - the self-recovery ramfs for kexec test
# boots of the mainline kernel (see scripts/host/kexecback.c).
#
# Contents: /init (kexecback) + the static kexec + the proven 4.14 kernel,
# its live DTB and the Magisk ramdisk, i.e. everything needed to kexec
# *back* into a working Android after the test kernel did its thing.
#
# Run on the VPS (needs gcc-aarch64-linux-gnu + libc6-dev-arm64-cross,
# the kexec-tools static binary and the kernel builds):
#   ./scripts/host/build_71_testramfs.sh [workdir]
#
# Output: <workdir>/71_testramfs.cpio.gz
set -eu

WORK="${1:-$HOME/71ramfs}"
KEXEC_BIN="${KEXEC_BIN:-$(find "$HOME" -maxdepth 3 -path '*kexec-build*/kexec' -type f 2>/dev/null | head -1)}"
IMAGE_414="${IMAGE_414:-$HOME/kbuild-kexec/arch/arm64/boot/Image}"
DTB_LIVE="${DTB_LIVE:-$HOME/fdt_live.dtb}"
RAMDISK="${RAMDISK:-$WORK/ramdisk.bin}"
CMDLINE_FILE="${CMDLINE_FILE:-$WORK/stock_cmdline.txt}"
HERE="$(cd "$(dirname "$0")" && pwd)"

mkdir -p "$WORK"
cd "$WORK"

for f in "$KEXEC_BIN" "$IMAGE_414" "$DTB_LIVE" "$RAMDISK" "$CMDLINE_FILE" "$HERE/kexecback.c"; do
	[ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }
done

# gen_init_cpio: host build of the kernel's cpio generator (no root needed
# for device nodes)
if [ ! -x gen_init_cpio ]; then
	gcc -O2 -o gen_init_cpio "$HOME/linux-ums9230/usr/gen_init_cpio.c"
fi

# the stock cmdline as a C string literal (escape the embedded quotes)
CMDLINE="$(tr -d '\r\n' < "$CMDLINE_FILE")"
CMDLINE_C="$(printf '%s' "$CMDLINE" | sed 's/\\/\\\\/g; s/"/\\"/g')"
echo "cmdline: $CMDLINE_C"

aarch64-linux-gnu-gcc -static -Os -Wall \
	-DSTOCK_CMDLINE="\"$CMDLINE_C\"" \
	-o init "$HERE/kexecback.c"
aarch64-linux-gnu-strip init

ls -l init "$KEXEC_BIN" "$IMAGE_414" "$DTB_LIVE" "$RAMDISK"

cat > cpio.list <<EOF
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/kmsg 0600 0 0 c 1 11
file /init $PWD/init 0755 0 0
file /kexec $KEXEC_BIN 0755 0 0
file /Image_414 $IMAGE_414 0644 0 0
file /fdt_live.dtb $DTB_LIVE 0644 0 0
file /ramdisk.bin $RAMDISK 0644 0 0
EOF

./gen_init_cpio cpio.list > 71_testramfs.cpio
gzip -9 -c 71_testramfs.cpio > 71_testramfs.cpio.gz
rm -f 71_testramfs.cpio
sha256sum 71_testramfs.cpio.gz
ls -l 71_testramfs.cpio.gz
