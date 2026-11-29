#!/system/bin/sh
# Set the A/B block so the bootloader picks slot A on the next boot:
#   slot a = priority 15, tries 6, successful 0 (0x006f)
#   slot b = priority 14, tries 0, successful 1 (0x008e)
# crc32_le(bytes[0..27]) = 0x202b6c68
#
# Used to boot the boot_a rescue image (the dry-run variant writes the
# known-good _b block back and reboots, so this is a one-shot flip).
# The encoding is verified against the proven steady-state block:
# byte = succ<<7 | tries<<4 | prio (0x8e = prio14 tries0 succ1).
#
# Prints AB_SLOTA_OK only after reading the block back and matching it
# byte-for-byte.
#
# Usage: su -c 'sh /data/local/tmp/set_slot_a_active.sh'
B64="X2EAAEJDQUIBAgAAbwCOAAAAAAAAAAAAAAAAAGhsKyA="
EXPECT="5f61000042434142010200006f008e00000000000000000000000000686c2b20"

if [ "$(id -u)" != "0" ]; then
    echo "AB_SLOTA_FAIL not root (uid=$(id -u))"
    exit 1
fi
echo "uid=$(id -u)"

echo "before:"
dd if=/dev/block/by-name/misc bs=1 skip=2048 count=32 2>/dev/null | od -An -tx1

echo "$B64" | base64 -d > /data/local/tmp/ab_sla.bin
SIZE=$(wc -c < /data/local/tmp/ab_sla.bin)
echo "block $SIZE bytes"
if [ "$SIZE" != "32" ]; then
    echo "AB_SLOTA_FAIL bad block size"
    exit 1
fi

dd if=/data/local/tmp/ab_sla.bin of=/dev/block/by-name/misc bs=1 seek=2048 conv=notrunc 2>/dev/null
sync

echo "after:"
dd if=/dev/block/by-name/misc bs=1 skip=2048 count=32 2>/dev/null | od -An -tx1

GOT=$(dd if=/dev/block/by-name/misc bs=1 skip=2048 count=32 2>/dev/null | od -An -tx1 | tr -d ' \n')
if [ "$GOT" != "$EXPECT" ]; then
    echo "AB_SLOTA_FAIL read-back $GOT"
    exit 1
fi
echo "AB_SLOTA_OK"
