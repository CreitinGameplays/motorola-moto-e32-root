# 34 - Flashing a custom kernel image via BootROM (Moto E32 / UMS9230)

`fastboot flash boot_b` is signature-gated on this device, so every boot write
uses the Unisoc BootROM FDL2 path (CVE-2022-38694). `boot_a` is a rescue image
and must never be written during these experiments.

**Proven (2026-11-29):** custom kernel images written this way do boot on this
unit while the bootloader is unlocked - both the daily-driver
`boot_perf_magisk.img` and the temporary debug kernel were written and
readback-verified with `scripts/host/brom_write_boot_b.ps1`, then booted into
Android. This is now the primary way to install a custom kernel; the earlier
"locked bootloader" limitation no longer applies here. An image still needs a
valid AVB hash footer and the correct Unisoc DT_TABLE (sections 1 and 2).

## 1. Build / choose the image

A flashable image is a stock-shaped AOSP boot image with the custom arm64
`Image` in the kernel slot and a valid AVB hash footer:

```sh
# On the build host (kernel tree with the local patches):
scp <build-host>:<kernel-out>/Image ./debug_Image

# Locally, repack + sign (same header/cmdline/dtb/ramdisk as the base):
python scripts/host/pack_and_sign_boot.py ./debug_Image \
    artifacts/testimages/boot_custom.img \
    --base artifacts/kernel-build/boot_perf_magisk.img

sha256sum artifacts/testimages/boot_custom.img
```

`pack_and_sign_boot.py` keeps the base ramdisk (Magisk-patched on the daily
driver), copies the base DTB and cmdline, recomputes `kernel_size` and the
SHA-1 id, then runs `avbtool add_hash_footer`. Verify with
`python scripts/host/bootimg.py unpack <img> <dir>` that the kernel payload
starts with `ARMd` and that the DTB keeps the Unisoc `d7b7ab1e` pre-header.

Record the SHA-256 of the final image — the writer refuses to run if it does
not match.

## 2. Required host files

All paths can be overridden with environment variables so the docs work on
any machine:

| Purpose | Default / override |
| --- | --- |
| `spd_dump` executable | `spd_dump` on `PATH`, else `$HAWAII_SPD_DIR/spd_dump.exe` |
| FDL1 / exploit payload / FDL2 | `-FirmwareDir` or `$HAWAII_FIRMWARE_DIR` (e.g. `<tools-dir>/firmware/hawaii_xt2227_fdl/withcboot`) |
| extra read-only FDL2 | `$HAWAII_FDL2` |
| rollback dumps / logs | `$HAWAII_READ_DIR` |
| AVB key | `artifacts/kernel-build/avb-test-key.pem` |

Expected SHA-256 values are checked by the script:

- `custom_exec_no_verify_65015f08.bin` — `32D8B796…F3C62`
- `fdl1-dl.bin` — `153F3A33…C15`
- `fdl2-dl.bin` — `499F75FB…6BF`
- chosen FDL2 — `06ED520C…1D29C2`
- the boot image — pass as `-ExpectedHash`

## 3. Enter BootROM

1. Power the phone fully off.
2. Hold **Power + Volume Down**, plug in the USB cable, keep holding ~15–30 s.
3. In Windows Device Manager a `1782:4D00` node must appear (libusb driver).
   The script waits for this node; no timing guesswork is needed.

Do **not** use `adb reboot autodloader` as a shortcut: on Unisoc it erases
`splloader` and leaves the phone stuck in download mode until `splloader` and
`uboot` are reflashed.

## 4. Write boot_b

Always ask the user first. Then:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass \
  -File scripts/host/brom_write_boot_b.ps1 `
  -ConfirmWrite `
  -Image artifacts/testimages/boot_custom.img `
  -ExpectedHash <SHA256_OF_THAT_IMAGE>
```

The script:

1. verifies every input hash,
2. waits for a fresh BootROM node,
3. runs `exec_addr 0x65015f08` (CVE-2022-38694 signature bypass),
4. loads FDL1 at `0x65000800` and FDL2 at `0x9efffe00`, then `exec`,
5. dumps the current `boot_b` to `<readback>/boot_b_pre/boot_b.bin`,
6. `write_part boot_b <image>`, `set_active b`,
7. reads `boot_b` back and compares SHA-256 to `-ExpectedHash`,
8. `reset`.

A successful run ends with `READBACK_MATCH: boot_b is byte-identical to the
new image.` Without `-ConfirmWrite` it only prints the plan (dry run).

Useful switches: `-WaitMinutes`, `-MaxAttempts`, `-AllowPresent` (try the
already-enumerated node), `-FirmwareDir`, `-Fdl2Path`, `-ReadDir`.

## 5. Rollback

The pre-write `boot_b` dump is kept in `<readback>/boot_b_pre/boot_b.bin`.
To restore it, use the same FDL sequence with a plain one-line `spd_dump`
invocation:

```
spd_dump exec_addr 0x65015f08 \
  fdl <fdl1-dl.bin> 0x65000800 \
  fdl <fdl2.bin> 0x9efffe00 exec \
  write_part boot_b <readback>/boot_b_pre/boot_b.bin \
  set_active b reset
```

Known-good images in this repository:

- `artifacts/kernel-build/boot_perf_magisk.img` — daily driver, custom 4.14 +
  Magisk, SHA-256 `49D74B204D6E11D3FCC626DEF9CCF74AE9F73ABD40AFA48E832F7BD6FC1BB3C6`
- `artifacts/testimages/boot_414_rootkernel2.img` — debug/root-capable kernel,
  SHA-256 `830C0770F0F9A7C5E2DAC4E8931CCB2DCC03B76F77F97E68E39B23FE5BE97AD3`
- `boot_a` rescue — SHA-256 `46519E13B79CF532880F6EE080CC69B3859EA32195C393DDA7A9742170C23A87`

## 6. Safety rules

- Get explicit user confirmation before every `-ConfirmWrite` run.
- Never write `boot_a`; it holds the proven rescue image.
- Keep the rollback dump until the new boot is verified.
- After flashing, verify `getprop ro.boot.slot_suffix` is `_b` and
  `cat /proc/version` shows the expected kernel.
