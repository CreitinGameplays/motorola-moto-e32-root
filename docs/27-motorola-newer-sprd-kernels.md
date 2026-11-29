# 27 - Motorola's own newer SPRD kernels for UMS9230/T606 (5.4 and 5.15)

Date: 2026-11-22. **Inspection only: nothing built, nothing flashed.**

This looks for a kernel *newer than 4.14.199* published by **Motorola** that this
device (Moto E32 / "hawaii", UMS9230/T606 / `qogirl6`, board `ums9230-4h10`) can
use with **minimal device-tree porting** - as opposed to the community mainline
6.x/7.x trees in [docs/22](22-ums9230-modern-kernel.md), which need a new SoC
DTS, GPU/panel/touch work and a new userspace.

## TL;DR

| question | answer |
|---|---|
| Is there a newer *Motorola* kernel with our device tree? | **Yes.** `https://github.com/MotorolaMobilityLLC/kernel-sprd`, branch **`android-13-release-tlb33`** (and its sibling `...tla33`): Linux **5.4.210**, for the Moto E13 (`sabahlite`, same T606/qogirl6). It still ships `qogirl6.dtsi`, `ums9230.dtsi`, `ums9230-4h10-overlay.dts`, `sprd_qogirl6_defconfig` and all vendor drivers. |
| Is it "mostly work out of the box"? | **Largely yes.** 144/183 of the live DT's `compatible`/`model` strings are already in its DTS; of the 39 differences, 14 are just the `sprd,` -> `unisoc,` rebrand and most of the rest are alternative touch/charger/DVFS nodes. The **board DTS needs a real but small edit**: re-add our panel DTSI and our charger/camera/touch node settings. Boot-critical bindings (UFS, PMIC/ADI, MUSB, pinctrl, Novatek touch, Mali) are all still present. |
| Bonus? | The 5.4 branch publishes the **full Mali DDK source** in `modules/kernel5.4/gpu/{midgard,natt}/mali` (`natt` = `MALI_RELEASE_NAME "r40p0-01eac0"`), which the 4.14 GPL drop never had. |
| What about the Moto G04s? | Found: branch **`android-14-release-ulas34.89-208-3`** (tag `MMI-ULAS34.89-208-3`), Linux **5.15.178 GKI**, board **`lion`** (`ums9230-6h10`), source request closed as published in [issue #15](https://github.com/MotorolaMobilityLLC/kernel-sprd/issues/15). It is **not close enough** for a small DT port: a GKI 2.0 tree with restructured DTS, no `sprd_qogirl6_defconfig`, no GPU source, and it dropped the vendor `sprd,ufshc` / `sprd,qogirl6-adi` / `sprd,sc2730` bindings our DT relies on. Useful as a reference only. |
| Recommendation | Start from **5.4.210 `tlb33`** if a "newer than 4.14 with few DT changes" base is wanted. Keep the 4.14 tree as the proven daily driver; no device action is implied by this research. |

## How the branches were found

GitHub API, not web search:

```sh
curl -s https://api.github.com/repos/MotorolaMobilityLLC/kernel-sprd/branches?per_page=100
```

`kernel-sprd` is the same repo the 4.14 source came from ([docs/10](10-kernel-source.md));
Motorola kept publishing new branches in it after the `R-11-release-RORS` snapshot.

### Branch / version inventory (2026-11-22)

| branch | Makefile version | tree style / note |
|---|---|---|
| `Q-10-release-qoh` | 4.14.133 | old Android 10 |
| `R-11-release-*` / `android-11-release-*` | 4.14.193 / 4.14.199 | our current family |
| **`android-13-release-tla33`** | **5.4.210** | Moto E13 (`sabahlite`), README names the build config; tip 2023-09-12 |
| **`android-13-release-tlb33`** | **5.4.210** | same family, newer (tip 2024-07-15), extra `modules/`; best candidate |
| `android-14-release-ula34*` | 5.15.119 / 5.15.149 | GKI, restructured DTS |
| `android-14-release-ulb34.66-55` | 5.15.149 | GKI |
| `android-14-release-utlb34.102-34` | 5.15.123 | GKI |
| **`android-14-release-ulas34.89-208-3`** | **5.15.178** | **Moto G04s (`lion`)**, GKI; tip 2025-05-28 |
| `andriod-14-release-uoa34` | 5.15.149 | GKI |
| `andriod-15-release-vuoa35` | 5.15.178 | GKI |

The 5.15 branches kept an `ums9230-4h10-overlay.dts` file but lost
`qogirl6.dtsi` and `sprd_qogirl6_defconfig` (the SoC was restructured into
`ums9230-base.dts` + `ums9230/` and GKI fragments).

## Method: measure "how much of our device tree is already there"

The live DT dump in `artifacts/dt-live/` (943 nodes, extracted from the phone in
2026-10) contains 183 unique `compatible`/`model` strings. For each tree:

```sh
# on the VPS, with a copy of the live strings in /tmp/live_sorted.txt
export LC_ALL=C                     # sort AND comm must use the same collation
grep -rhoE '"[A-Za-z0-9,._+*-]+"' "$TREE/arch/arm64/boot/dts/sprd" \
  --include='*.dts' --include='*.dtsi' | tr -d '"' | sort -u > /tmp/dts.txt
comm -23 /tmp/live_sorted.txt /tmp/dts.txt    # live strings absent from the tree
```

Results (DTS only; adding all `.c`/`.h` sources changes nothing for 4.14/5.4 and
only 1 string for 5.15):

| tree | live strings found in DTS | missing |
|---|---|---|
| 4.14.199 `R-11-release-RORS` (current) | **183 / 183** | 0 |
| 5.4.210 `android-13-release-tlb33` | **144 / 183** | 39 |
| 5.15.178 `android-14-release-ulas34.89-208-3` (G04s) | 139 / 183 (140 with sources) | 44 / 43 |

And the boot-critical subset:

| live compatible | 4.14 | 5.4 (E13) | 5.15 (G04s) |
|---|---|---|---|
| `sprd,ufshc` (UFS storage) | yes | yes | **no** (moved to `cdns,ufshc`-style GKI driver) |
| `sprd,qogirl6-adi` (PMIC/restart) | yes | yes | **no** |
| `sprd,sc2730` / `sprd,sc27xx-regulator` | yes | yes | **no** |
| `sprd,qogirl6-musb` / `sprd,qogirl6-phy` (USB) | yes | yes | **no** |
| `sprd,qogirl6-pinctrl` / `sprd,qogirl6-gpio` | yes | yes | **no** |
| `sprd,mali-natt` | yes | yes | **no** (no GPU source at all) |
| `novatek,NVT-ts-spi` (our touch) | yes | yes | yes |
| `arm,psci-0.2`, `arm,gic-v3`, `ramoops` | yes | yes | yes |

## Candidate A in detail: Linux 5.4.210, Moto E13 branch `tlb33`

Cloned for inspection to a VPS scratch tree (`~/kernel-sprd-5.4` in this
investigation), shallow + blobless, ~1.2 GiB worktree, 72,016 tracked files:

```sh
git clone --depth 1 --filter=blob:none --single-branch \
    --branch android-13-release-tlb33 \
    https://github.com/MotorolaMobilityLLC/kernel-sprd.git <local-dir>
```

What is already there:

* the whole vendor SoC/board DTS family: `qogirl6.dtsi`, `ums9230.dtsi`,
  `ums9230-mach.dtsi`, `sc2730.dtsi`, `ums9230-4h10-overlay.dts`,
  `ums9230-overlay-novatek-nt36xxx-spi.dtsi`,
  `arch/arm64/boot/dts/sprd/tp/nvt-touchscreen-novatek-nt36xxx-spi.dtsi`;
* the vendor drivers: `drivers/scsi/ufs`, `drivers/usb/musb`,
  `drivers/soc/sprd`, `drivers/mfd/sprd-sc27xx-spi.c`, etc.;
* out-of-tree vendor modules: `modules/kernel5.4/{gpu,display,input,video,wcn}`,
  `modules/common/{camera,io}` - including the **Mali DDK source**
  (`gpu/midgard/mali` = Midgard, `gpu/natt/mali` = r40p0 Valhall/G57);
* `arch/arm64/configs/sprd_qogirl6_defconfig` with `CONFIG_KVM=y`, `CONFIG_VHOST=y`,
  UFS, MUSB, `CONFIG_CFI_CLANG=y`/LTO, binder/binderfs, F2FS/EROFS/overlayfs,
  `CONFIG_PSTORE_RAM=y` - i.e. the same feature set our 4.14 kernel was tuned for.

What would need porting (the 39 differing strings):

* **14 are pure rebrands**: `sprd,agdsp-access`, `sprd,apipe`, `sprd,headset`,
  `sprd,pcm-routing`, `sprd,pdm`, `sprd,qogirl6-topdvfs`, `sprd,qogirl6-vbc`,
  `sprd,sc2730-audio-codec`, `sprd,mcdt-r2p0`, ... now carry `unisoc,`
  (and `sprd,qogirl6-topdvfs-dev`);
* 25 are genuinely absent, but most are *alternatives* rather than hardware we
  use: `chipone-tddi`, `himax,hxcommon`, `sprd,tddi-ilitek` (other touch
  controllers), `sy,sy6970_chg` / `richtek,rt9467_chg` (other chargers),
  six `sprd,iommuvau-*` camera/codec IOMMUs, `sprd,dfs`, `sprd,qogirl6-cpudvfs`,
  `sprd,sharkl5-*` legacy SoC nodes.
* The `ums9230-4h10-overlay.dts` in this branch is still `sprd,ums9230-4h10`
  but is the **E13 variant**: its LCD includes changed from
  `lcd_nt36525c_boe_mipi_fhd.dtsi` (ours) to `lcd_g40396_truly_mipi_fhd.dtsi`
  + `lcd_nt36672e_truly_mipi_fhd_nodsc.dtsi`, the charger/camera/Wi-Fi nodes
  differ, and `lcd_nt36525c_boe_mipi_fhd.dtsi` is no longer in the tree. So the
  practical board work is: restore our panel DTSI + panel node, and re-apply our
  charger/camera/gpio-key node settings to the 5.4 binding style. That is a
  one-board port, not a from-scratch SoC port.

Build recipe published in that branch's `README.md` uses clang-r416183b,
`sprd_qogirl6_defconfig`, `CONFIG_TARGET_BOARD=sabahlite`,
`CONFIG_MALI_PLATFORM_NAME=qogirl6` (the board name would be changed for our
device).

## Candidate B in detail: Moto G04s, Linux 5.15.178 GKI branch `ulas34.89-208-3`

How it was identified:

* Motorola issue [#15](https://github.com/MotorolaMobilityLLC/kernel-sprd/issues/15)
  "Kernel source request for Moto G04s build ULAS34.89-208-3" - closed
  `published`, comment points at tag `MMI-ULAS34.89-208-3`;
* the branch tip is `819f7f59e` (2025-05-28), Makefile 5.15.178;
* the board file is `arch/arm64/boot/dts/sprd/lion-overlay.dts`, which declares
  `model = "Spreadtrum UMS9230 6H10 Board"` / `compatible = "sprd,ums9230-6h10"`
  (the G04s codename is `lion`; its bootloader banner also says `lion-...`).

Cloned for inspection to `~/kernel-sprd-g04s` (shallow/blobless, ~1.3 GiB,
75,777 files). It is a **GKI 2.0** tree: `gki_defconfig`, `build.config.gki.*`,
`sprd_gki.fragment`, no `sprd_qogirl6_defconfig`, no `modules/` directory, no
`drivers/gpu/arm` and no `drivers/gpu/drm/sprd`. Vendor pieces are modular
(`CONFIG_SCSI_UFS_SPRD=m`, `CONFIG_USB_MUSB_SPRD=m`, `CONFIG_REGULATOR_SC2730=m`).

Why it is *not* close enough:

* the SoC DTS was restructured (`ums9230-base.dts`, `ums9230/`); the 4h10 file
  that remains describes a different chip (`Qogirn6lite`) and is much smaller;
* our vendor-specific DT bindings were dropped in favour of GKI/mainline ones
  (`sprd,ufshc` -> `cdns,ufshc`, ADI and SC2730 bindings gone, qogirl6 pinctrl
  gone) - 43 live strings are absent even after scanning all C sources;
* no Mali source is published here (the G04s GPU driver is a vendor prebuilt);
* using it would mean re-binding our storage/PMIC/USB/pinctrl DTS to GKI
  drivers, obtaining G04s's vendor modules, and solving the Android 11
  userspace + GKI KMI mismatch - i.e. a real port, comparable in effort to the
  mainline 7.1 path.

## What this changes (and what it does not)

* It adds a **third** base option between the proven 4.14 tree and the 7.1
  branch: "vendor 5.4, same SoC/board family, small DT delta".
* It does **not** change the current device state (4.14 daily driver on `boot_b`,
  rescue on `boot_a`) or any flashing plan. No build or flash was performed.
* Two follow-ups worth doing later, if this base is pursued:
  1. diff `ums9230-4h10-overlay.dts` 4.14 vs 5.4 and port exactly the panel,
     charger and camera overlays (plus the one missing panel DTSI);
  2. check that the 5.4 UFS/MUSB modules (`=m` in the defconfig) are either
     built-in or bundled in the initramfs, since the bootloader hands a single
     `Image` to the kernel and our boot flow has no separate module staging
     before the root filesystem is mounted.

## References / reproduction

* `https://github.com/MotorolaMobilityLLC/kernel-sprd` - branches
  `R-11-release-RORS` (4.14), `android-13-release-tlb33` (5.4),
  `android-14-release-ulas34.89-208-3` (5.15/G04s)
* `https://github.com/MotorolaMobilityLLC/kernel-sprd/issues/15` - G04s source
  request, closed as published
* `https://github.com/MotorolaMobilityLLC/kernel-sprd/issues/174` - example of
  the GKI build confusion in the newer branches
* live DT strings source: `artifacts/dt-live/` in this repository
* earlier source identity work: [docs/10](10-kernel-source.md); community
  mainline comparison: [docs/22](22-ums9230-modern-kernel.md)

## Porting the board DTS and building with the 4.14 config (2026-11-22)

VPS scratch tree: `~/kernel-sprd-5.4` (branch `android-13-release-tlb33`),
out-of-tree build in `~/l54out`. **Nothing was flashed.**

### The DTS port

`arch/arm64/boot/dts/sprd/ums9230-4h10-overlay.dts` in the 5.4 tree was edited
(in place in the VPS clone) to describe *our* board instead of the E13 variant.
The portable result is saved in
`patches/kernel-5.4/0001-hawaii-4h10-dts-port.patch` (board DTS + new panel DTSI).
Ported, from the 4.14 board file:

* panel: added `lcd/lcd_nt36525c_boe_mipi_fhd.dtsi` (copied verbatim from the
  4.14 tree) and its `&lcd_nt36525c_boe_mipi_fhd` 720x1600 override; removed
  the E13-only `g40396` / `nt36672e` panel includes; `&panel` avdd/avee GPIOs
  changed from 135/136 to our 154/155;
* input: `fps_fpsensor` + `fingerprint_egis`, `pwm_flash` (OCP8135B), the
  Google key, `gpio-keys-alter`, and `usb_cable` (USB cable EINT);
* power: 4850 mAh battery parameters (OCV, temperature and charge-current
  tables), `sy,sy6970_chg` and `richtek,rt9467_chg` chargers (the E13-only
  bq2597x node was commented out because it wants GPIO126, which is our
  Google key); `&pmic_fchg` PD limit;
* board: NFC clocks/GPIOs on CLK_AUX1, `aw9610x_sar` on i2c3, `&ufs` enabled,
  and the `gpio_32` / `rfctl_32` / `gpio_121` pinctrl states for the flashlight
  and keys.

The 5.4 tree already ships an equivalent Novatek SPI touch DTSI (same GPIOs
144/145 and the same `swrst-n8-addr` as our 4.14 node), so the touch include
was kept as-is. One syntax delta: `KEY_GOOGLE` no longer exists in 5.4's
`dt-bindings/input`, so the keycode is the numeric `<249>`.

Build commands (all on the VPS, `clang 19` / `ld.lld` from Debian):

```sh
K=~/kernel-sprd-5.4; OUT=~/l54out
mkdir -p "$OUT"
cp ~/kernel-out/kernel.config "$OUT/.config"      # the 4.14 daily-driver config
cd "$K"
make O="$OUT" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
     LLVM=1 LLVM_IAS=1 olddefconfig
make -j"$(nproc)" O="$OUT" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
     LLVM=1 LLVM_IAS=1 dtbs
make -j"$(nproc)" O="$OUT" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
     LLVM=1 LLVM_IAS=1 Image
```

`CROSS_COMPILE=aarch64-linux-gnu-` is required: with plain `LLVM=1` on this
host clang compiles the target code for x86 and fails in `atomic_lse.h`
("unknown register name 'x0' in asm").

### Config deltas forced by the 5.4 vendor tree

The 4.14 config cannot be used *literally*; these changes were needed on top
of it (all applied with `scripts/config` + `olddefconfig`):

| option | change | why |
|---|---|---|
| `CONFIG_UCLAMP_TASK`, `CONFIG_UCLAMP_TASK_GROUP` | off -> **y** | vendor `sched_events.h` otherwise defines invalid no-op tracepoint macros |
| `CONFIG_DRM_SPRD`, `CONFIG_DRM_SPRD_GSP`, `CONFIG_DRM_SPRD_GSP_IPC_TRUSTY` | y -> **off** | 5.4 ships display/GSP as out-of-tree modules (`modules/kernel5.4/display`); the in-tree copy has a missing struct field (`hdr_regamma_lut_table`) |
| `CONFIG_ANDROID_VENDOR_HOOKS` | off -> **y** | UFS driver calls `register_trace_android_vh_ufs_prepare_command` |
| `CONFIG_SPRD_TYPEC_TCPM`, `CONFIG_SPRD_USBPINMUX_QOGIRL6` | off -> **y** | providers for Type-C PD and USB pinmux used by the built-in USB stack |
| `CONFIG_UNISOC_MAILBOX`, `CONFIG_UNISOC_MAILBOX_R2`, `CONFIG_SPRD_SIPC` | off -> **y** | providers for `sbuf_*` / `shmem_ram_*` (CP DVFS + IQ) |
| `CONFIG_KEXEC` | y -> **off** | 5.4's `SPRD_SYSDUMP` depends on `!KEXEC_CORE`; sysdump is needed for `sysdump_ipi` used by the WDH hang monitor, whose entry points are referenced unconditionally from `arch/arm64/kernel/entry.S` |
| `CONFIG_SPRD_SYSDUMP`, `CONFIG_SPRD_HANG_WDH`, `CONFIG_SPRD_CP_DUMP` | restored to **y** | see above; all three were briefly disabled while isolating the link errors |
| `CONFIG_SPRD_MINI_SYSDUMP` | off -> **y** | defines `ylog_buffer`, used by `last_kmsg.c` (also from the vendor defconfig) |

Everything else - KVM, UFS (`CONFIG_SCSI_UFS_SPRD_QOGIRL6=y`), MUSB, binder,
F2FS/EROFS/overlayfs, ramoops/pstore, CFI/LTO where applicable - came straight
from the 4.14 config.

### Verification

* `make ... dtbs` succeeds; `ums9230-4h10-overlay.dtbo` (119,835 B) was decoded
  back to DTS and confirmed to contain `lcd_nt36525c_boe_mipi_fhd`,
  `sprd,pwm-ocp8135b`, `sprd,fingerprint-fpsensor`, `egis,fingerprint`,
  `sprd,usb_cable_eint`, `sy,sy6970_chg`, `richtek,rt9467_chg`,
  `awinic,aw9610x_sar` and the 4850000 uAh battery capacity.
* **Full kernel build succeeds.** `~/l54out/arch/arm64/boot/Image` =
  18,778,128 B, SHA256 `2a764350cd05e447b4af4b28735749420e9c4c892bdf40f5bf285228229789fa`,
  banner `Linux version 5.4.210+ ... Debian clang 19.1.7 / LLD 19.1.7`.
  `System.map` and the two DTBs are in the same output tree. The base DTB is
  `ums9230.dtb` (122,493 B); the board overlay is the 119,835-B `.dtbo` above
  (SHA256 `0dab82b114d856d14d7c64055265882656d0e1dfdbff0814fd437f58af2bc85b`).
  Originally this was a compile-only result; the flash attempt below was made
  later the same day at the user's request.

## First boot attempt on the device (2026-11-22) - FAILED, rescued

At the user's request the Image was packaged and flashed once:

```sh
python scripts/host/pack_and_sign_boot.py artifacts/kernel-build/Image.54 \
    artifacts/kernel-build/boot_54_hawaii.img
# stock boot_b backup as base (stock ramdisk + stock vendor DTB), self-signed AVB
```

`boot_54_hawaii.img`: 64 MiB, SHA256
`0b77342ed3ea366173390cda2453bdda785b89cfc1bd6247b030c52783ce68e0`.
The Image's own `text_offset` is already `0x80000`, so no `--text-offset`
rewrite was needed. The **stock vendor DTB** was kept in the boot image (the
ported overlay was compile-verified but not used here): the bootloader merges
the `dtbo` partition onto the container DTB, and a non-vendor DTB makes that
merge abort before the kernel starts (docs/23, 7.1 attempt 17).

Flash via `run_boot_b_test.ps1 -WaitSeconds 600`: pre-flight passed (`_b`,
Magisk root, Enforcing, rescue `46519e13...` in `boot_a`), image read back
byte-identical, staging copy removed, slot b set to one attempt, reboot issued.

**Result: early boot hang.** The user reported a blank screen with only the
backlight on. No adb appeared for 408 s; after a manual power cycle the slot-b
try was spent, the SPL fell back to the `boot_a` rescue, which restored stock
`boot_b` and Android returned. The harness therefore logged `VERDICT: RESET`
at t+425 s, but that is misleading: adb came back only because of the manual
power cycle - the real outcome is a **HANG before panel/kernel init**.

Evidence: `docs/evidence/2026-11-22-boot_b-tests.txt` and
`artifacts/kernel-build/pstore-20261122-115508/`. The 575-byte
`console-ramoops-0` contains only the **rescue** kernel's lines (`run init`,
`reboot: Restarting system`); the cold power cycle wiped the 5.4 kernel's
ramoops record, so there is no 5.4 dmesg from this attempt.
The device came back with stock `boot_b` (no Magisk); the documented
`restore_magisk_after_rescue.ps1` path was used to put the known-good Magisk
image and persistent root back.

**Why this was expected to be risky**: this 5.4 tree has no in-tree GPU/display
modules for Android (they live in `modules/kernel5.4/display` and were not
built), and its DTB/drivers were tuned for the E13 board. Getting it to a live
Android shell would require building the out-of-tree modules and/or using the
ported board DTB - both are follow-up work, not something to retry blindly.

**Final device state**: the rescue was followed with
`restore_magisk_after_rescue.ps1`, and then the exact pre-test
`boot_perf_magisk.img` (SHA256 `49d74b204d6e...`, custom 4.14 perf kernel +
Magisk) was reflashed to `boot_b`. Verified afterwards: slot `_b`,
`sys.boot_completed=1`, `4.14.199+-ab612c2` custom kernel, `su` uid 0, SELinux
Enforcing, `boot_a` rescue unchanged (`46519e13...`), `boot_b` back to
`49d74b20...`, and no staging images left in `/data/local/tmp`.

## Out-of-tree module port and build (2026-11-22, build-only)

The 5.4 tree publishes its vendor modules under `modules/{kernel5.4,common}`,
but the Android device-tree files that supply the `BSP_*` board flags were not
published. Those flags were reconstructed for `qogirl6` / board 4h10:

```sh
export BSP_KERNEL_PATH=$K BSP_MODULES_OUT=$OUT/modules_out BSP_KERNEL_OUT=$OUT \
  BSP_BOARD_NAME=4h10 BSP_BOARD_ARCH=arm64 BSP_ROOT_DIR=$HOME \
  BSP_KERNEL_VERSION=kernel5.4 MALI_PLATFORM_NAME=qogirl6 \
  TARGET_BOARD_PLATFORM=qogirl6 \
  BSP_BOARD_UNISOC_WCN_SOCKET=sdio BSP_MODULE_DISP_VERSION=ums9230 \
  BSP_BOARD_CAMERA_MODULE_DVFS=qogirl6 \
  BSP_BOARD_CAMERA_MODULE_CPP_VERSION=lite_r6p0 \
  BSP_BOARD_CAMERA_MODULE_ISP_ADAPT_VERSION=qogirl6 \
  BSP_BOARD_CAMERA_MODULE_ISP_VERSION=dcam_r6p0_isp_r6p91 \
  BSP_BOARD_CAMERA_MODULE_CSI_VERSION=receiver_r3p2 \
  BSP_MODULE_ION_VERSION=ums9230 BSP_BOARD_PRODUCT_USING_VDSP=qogirn6pro \
  KBUILD_EXTRA_SYMBOLS="$OUT/Module.symvers <other modules' Module.symvers>"
make -C <module-dir> ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
     LLVM=1 LLVM_IAS=1 O=$OUT modules
```

Additional kernel-side porting needed for the modules to build:

* `CONFIG_UNISOC_WCN_BSP=m`, `CONFIG_WCN_INTEG=y`, `CONFIG_SPRD_WLAN=m`,
  `CONFIG_SPRD_WLAN_VENDOR_SPECIFIC=y`, `CONFIG_SC2355_SDIO_WLAN=m`,
  `CONFIG_SC2355_SIPC_WLAN=m` -> supply the WiFi/BT/FM symbols;
  `CONFIG_CONFIG_FPC1020_SUPPORT` off and the unconditional
  `drivers/input/Makefile` `obj-m += fpc/` line commented out (vendor `fpc.c`
  does not build with clang 19);
* `CONFIG_DRM_MIPI_DSI=y` and `CONFIG_VIDEOMODE_HELPERS=y` (both hidden booleans
  in upstream Kconfig; given prompts in the VPS tree) for `sprd-gsp`/`sprd-drm`;
* backported `#define FB_EARLY_EVENT_BLANK 0x10` into `include/linux/fb.h`
  (removed after 4.14, still used by every vendor touch module);
* camera/Ilitek source fixes for clang 19: 4 `uint32_t -> void *` casts now go
  via `uintptr_t` in `isp_k_nlm.c` / `isp_k_hsv.c`, one empty parameter list
  became `(void)`, and the QCOM-only Ilitek source was filtered out of the
  build.

**Result: 58 out-of-tree `.ko` modules built** (71.9 MB total) in
`~/l54out/modules_out/` on the VPS, including every module the stock device
loads that is available in this tree:

| module | size | purpose |
|---|---|---|
| `mali_kbase.ko` | 15.7 MB | GPU (DDK r40p0) |
| `sprd_wlan_combo.ko` | 23.4 MB | WiFi |
| `sprdbt_tty.ko` | 630 KB | Bluetooth |
| `sprd_fm.ko` | 743 KB | FM |
| `sprd-gsp.ko` | 4.2 MB | display GSP |
| `mmdvfs.ko` | 3.5 MB | camera/ISP DVFS |
| `sprd_cpp.ko`, `sprd_sensor.ko` | 1.3 / 0.9 MB | camera pipeline |
| `nvt_nt36xxx_spi_ts.ko` | 645 KB | Novatek SPI touch (our device) |
| `flash_ic_ocp8135b.ko`, `sprd_flash_drv.ko` | 228 / 216 KB | flashlight |
| `jpg.ko`, `vpu.ko`, `vsp.ko` + power domains | - | video codecs |

plus audio/ALS/sensor/NFC/other touch modules. Full list with SHA256s:
`artifacts/kernel-build/module54_manifest.txt`. The kernel Image was rebuilt
with the extra config: 18,778,128 B, SHA256
`4ee04316cecdbe90b9660598eccd47976d6a8333101058075c69e29750bfb5a0`.

**Follow-up: the two device-relevant failures were fixed** (same day, still
build-only):

* `sprd-drm`: added `__weak` fallbacks for `ili_get_tp_gesture_status` /
  `fts_get_tp_gesture_status` in `sprd_dsi_panel.c` (our board uses Novatek
  touch, which does not export them), and enabled `CONFIG_DRM_MIPI_DSI`,
  `CONFIG_DRM_GEM_CMA_HELPER` / `CONFIG_DRM_KMS_CMA_HELPER` (all hidden Kconfig
  booleans that were given prompts). **Builds: `sprd-drm.ko` 8.5 MB.**
* `sprd_camera`: fixed the remaining vendor pointer-to-int casts with `%p` /
  `uintptr_t`, switched the CSI version flag from `receiver_r3p2` to `r2p0`
  (rebuilding `sprd_sensor.ko` to export `csi_api_set_mode_size`), and enabled
  `CONFIG_IOMMU_SUPPORT` / `CONFIG_IOMMU_API` / `CONFIG_UNISOC_IOMMU=y` for
  `sprd_iommu_map_single_page`. **Builds: `sprd_camera.ko` 5.2 MB.**
* Enabled `CONFIG_AW9610X_SAR=y` in the kernel (in-tree SAR driver, loaded on
  the stock device).

**Final totals: 60 `.ko` modules** (85.4 MB) in `~/l54out/modules_out/`, full
list with SHA256s in `artifacts/kernel-build/module54_manifest.txt`. Final
kernel Image SHA256
`99c5f838b7cbaf67f3a4d237b525ac8ed50f234358f0bccec24d410eaea8258f`; DTBs
`ums9230.dtb` `5437cef1…` and the ported `ums9230-4h10-overlay.dtbo`
`0dab82b1…`.

Still failing but **not needed on this device**: `sprd_vdsp` (VDSP/NPU, absent
from stock `lsmod`), `sprd-ion` (collides with in-kernel ION), and ~50
sensors/chargers/fingerprint variants for other boards.

## Second boot attempt (2026-11-22) - also failed, rescued

After the module fixes, all 78 modules were rebuilt against the final kernel
and staged in a Magisk module (`/data/adb/modules/moto54mods`, `post-fs-data.sh`
`insmod`s display/GPU/touch/camera/WCN/audio modules). The boot image was
repacked with the **Magisk-patched** stock boot as base so the module loader
would run:

* `boot_54_hawaii_v2.img`: 64 MiB, SHA256
  `d8df8290e828bd0ffe4e67af05c6438446bf0c2da43a102a5c7cdd694b605f43`;
* flashed to `boot_b` with the one-attempt slot, readback verified, rescue
  `46519e13...` confirmed;
* **result: identical failure** - blank screen with backlight only, no adb for
  253 s; the user power-cycled, the rescue restored stock `boot_b`, Android
  returned. Harness again logged `VERDICT: RESET` at t+266 s only because of
  the manual power cycle; the real result is a HANG before panel init.
  pstore again contains only the rescue kernel's lines.

Since the kernel never emitted any log (the cold power cycle wipes ramoops),
the most likely interpretation is that the 5.4 kernel dies **before
`post-fs-data`** - i.e. the staged modules never get a chance to load. The
boot-critical difference from the 4.14 tree is the vendor DTB itself (5.4
expects `unisoc,`-prefixed bindings for several early blocks) and the
bootloader still merges the `dtbo` partition onto the **4.14 vendor DTB** we
kept in the container. A next attempt would need a warm-reset debug channel
(panel painter / earlycon) or a merged 5.4 DTB in the container to identify
the exact death point.

Recovery was completed as before: `restore_magisk_after_rescue.ps1`, removed
the 5.4-only Magisk module, then reflashed the exact pre-test
`boot_perf_magisk.img`. Verified final state: slot `_b`, `boot_completed=1`,
custom `4.14.199+-ab612c2` kernel, `su` uid 0, SELinux Enforcing,
`boot_a` rescue `46519e13...`, `boot_b` `49d74b20...`.
