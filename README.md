# motorola-moto-e32-root

> Large, non-reproducible inputs (SDK, firmware, build outputs) are kept
> outside the repository - see **Paths** below.

Runtime root on the **Motorola Moto E32 (XT2227-1, "hawaii", Unisoc T606)**
via the ARM Mali GPU use-after-free **CVE-2021-28663 / CVE-2021-28664**, and
persistent **Magisk** root on the same device.

The exploit turns the Mali `kbase` UAF into kernel physical read/write, then
patches its own `cred` (uid/gid/capabilities) and `selinux_state.enforcing`.
Root survives until reboot and is inherited by the parent adb shell.

> **Status (2026-11-29): persistent Magisk root is active on the daily driver.**
>
> 1. **Persistent root (Magisk 31.1)** - `boot_b` carries the custom 4.14
>    kernel with a Magisk-patched ramdisk (`boot_perf_magisk.img`, SHA-256
>    `49d74b20…`); slot `_b` is active, `su` gives `u:r:magisk:s0` and
>    SELinux is **Enforcing**. Zygisk is enabled and the backed-up module set
>    is restored. After `/data/system` corruption a factory reset was done;
>    the non-destructive repair chain and the pre-format backup are in
>    `docs/33` and `artifacts/pre-format-backup-20261128/`. Custom kernel
>    images are written to `boot_b` through BootROM/FDL2 and boot normally
>    while the bootloader is unlocked (`docs/34`); fastboot flashing stays
>    signature-gated. See also `docs/16`.
> 2. **Runtime root (the exploit)** - CVE-2021-28663/28664 UAF turned into
>    kernel physical read/write; hardened and verified **5/5 fresh boots and
>    3/3 same-boot reruns**, first attempt, 2-5 s, no panic. It needs no unlock
>    and no pre-existing root, but elevation is **lost on reboot** and it
>    works on the **stock** kernel only (it needs the vendor Mali module's
>    memory layout). **Careful:** it clears `selinux_state.enforcing`, leaving
>    SELinux Permissive until reboot - on any boot where an integrity verdict
>    matters, use Magisk `su` instead.
> 3. **Custom kernel** - the 4.14 kernel built from source boots Android
>    fully (`sys.boot_completed=1`), with the vendor module stack (Mali,
>    Wi-Fi, camera, BT, FM, SAR) loading via Magisk modules. Kernel history:
>    [motorola-moto-e32-kernel](https://github.com/CreitinGameplays/motorola-moto-e32-kernel);
>    bring-up evidence: `docs/evidence/2026-11-02-mali-autoload-success.txt`.
> 4. **KVM** - Windows 11 IoT Enterprise LTSC 24H2 ARM64 and Debian 13 arm64
>    were verified under KVM (screenshots in
>    `screenshots/kvm_win11_screenshots/`, evidence
>    `docs/evidence/2026-11-02-kvm-verified.txt`).
> 5. **Overclocking research: closed as fused-capped.** The GPU (650 MHz)
>    and CPU (1612 MHz, both clusters) ceilings are enforced by fused
>    per-product tables inside the DVFS engines: `docs/20-gpu-clock-dvfs.md`
>    (section 3d) and `docs/21-cpu-dvfs-hwdvfs.md` (sections 6-7).
>
> **Bootloader** unlocked in software (`miscdata` marker);
> `docs/07-bootloader-unlock-how-to.md` and `docs/06-secure-world-unlock-path.md`.
> **Proof:** an Android 15 GSI with no Motorola signature boots on the device
> (`verifiedbootstate=orange`) - see `docs/09-gsi-proof.md`.

## Target

| | |
|---|---|
| Device | Motorola Moto E32, XT2227-1, codename `hawaii` |
| SoC / GPU | Unisoc UMS9230 / T606, ARM64, Mali-G57 (Valhall, JM), kbase DDK r28p0 |
| OS | Android 11, build `RORS31.335-58-1`, security patch 2024-02-05 |
| Kernel | stock `4.14.199+-ab612c2` (`#1 SMP PREEMPT`); the daily driver is the custom 4.14 build with a Magisk-patched ramdisk (`boot_perf_magisk.img`, see status #1) |
| Bootloader | unlocked in software (`ro.boot.flash.locked=0`, `verifiedbootstate=orange`) |
| Current root | Magisk 31.1 on `boot_b` (slot `_b`), Zygisk enabled with the restored modules; the exploit is kept as an independent stock-kernel path |
| Access needed | USB debugging, `adb` shell (uid 2000); the exploit needs **no** unlock and **no** pre-existing root |

Kernel addresses and struct offsets in the exploit are hardcoded for this
firmware. Other builds need their symbols re-derived - see
`docs/02-kallsyms-and-kernel-image.md`.

## Requirements

**Host (exploit + unlock paths)**
- `git`
- `adb` (Android platform-tools) with the device authorized
- Android **NDK** with the LLVM toolchain (tested with r27c; any recent NDK is
  expected to work); `ANDROID_NDK_HOME` must point at it
- Windows PowerShell 5.1+ or Linux/macOS with `bash`
- Optional: Python 3 + `vmlinux-to-elf` (only to re-derive symbols/offsets)

**Host (boot-image tooling: pack/sign/flash)**
- Python 3 (the `scripts/host/` helpers: `pack_and_sign_boot.py`,
  `build_rescue.py`, `build_avb_boot.py`, `misc_ab.py`, ...)
- `avbtool` (Android Verified Boot; a checkout of `platform/external/avb`)
  - used to add the `AVB0`/`AVBf` hash footers and to verify images;
  set `AVBTOOL` to its path if it is not on `PATH`
- `openssl` - `build_avb_boot.py` generates the throwaway RSA4096 AVB key
- **Magisk apk** (only for the initial patched image; the repo then works
  from the known-good patched base) - see
  [16](docs/16-magisk-root-how-to.md)
- the stock partition backups (boot images, misc) under your `$TOOLS`
  backups dir - the packers refuse to run without the exact stock base

**Host (kernel build)**
- a Linux machine/VM: `clang`/`lld` **11.0.1** (same toolchain as the
  shipped kernel - keeps vermagic/CRCs stable for the prebuilt Magisk
  modules), flex, bison, bc, libssl-dev; full how-to:
  [18](docs/18-kernel-build-flash-howto.md)

**Host (BootROM/FDL recovery, optional)**
- `spd_dump` (Unisoc BROM tool, LibUSB build) - on `PATH` or under
  `$TOOLS/spd/`
- the UMS9230 FDL images under `$TOOLS/firmware/hawaii_xt2227_fdl/`
  (fdl1/fdl2 + the patched fdl2)
- runbook: [14](docs/14-brom-recovery-runbook.md)

**Host (reverse engineering, optional)**
- `capstone` (python module) - the uboot/trustx scripts
- `pycryptodome` (python module) - `unisoc_unlock_variants.py`

**Device**
- Moto E32 XT2227-1 on the firmware above (`adb shell getprop ro.build.fingerprint`)
- USB debugging enabled, host key authorized
- Bootloader: the exploit works whether it is locked or unlocked (this unit has
  since been unlocked in software - see `docs/07-bootloader-unlock-how-to.md`)

Paths: this project keeps large binary dependencies out of the repo.
Docs use **`$TOOLS`** for the directory holding adb/platform-tools,
avbtool, firmware/FDL images, `spd_dump`, backups and sideload zips, and
**`<build-host>`** for any Linux machine that builds kernels. Set the
environment variables named in each script (for example
`HAWAII_FIRMWARE_DIR`, `HAWAII_SPD_DIR`, `KERNEL_TREE`, `OUT`) or pass the
equivalent CLI parameter. Resolution order: explicit parameter >
environment variable > `PATH`. Build outputs land in `artifacts/`
(gitignored). Kernel-research docs additionally use `$KERNEL_TREE`,
`$KERNEL_TREE_414`, `$KERNEL_TREE_71`, `$OUT`, `$OUT_54`, `$OUT_71` and
`<build-host>` as placeholders for directories on the build machine - set
them to match your own checkout.

## Repository layout

```
README.md
LICENSE                     MIT
docs/
  README.md                 index of all research docs
  00-device-profile.md      hardware, security posture, access restrictions
  01-mali-cve-2021-28663.md vulnerability, trigger order, primitives
  02-kallsyms-and-kernel-image.md  symbol/offset recovery
  03-root-exploit.md        full exploit write-up
  04-reliability-hardening.md  failure modes, fixes, measurements
  05-bootloader-unlock-research.md  initial unlock research: why the key/legacy routes fail
  06-secure-world-unlock-path.md  secure-world SMC signing oracle -> unlock
  07-bootloader-unlock-how-to.md       step-by-step software bootloader unlock
  08-debloat.md             Motorola/OOBE/Facebook bloat removal
  09-gsi-proof.md           a GSI boots = independent proof of the unlock
  10-kernel-source.md       the full kernel source: where it is, how it was
                            verified against the phone, and the measured gap
                            to the shipped build (closed by patches/kernel-sprd)
  11-flash-gate.md          the fastboot download gate and how it was decoded
  12-slot-b-testing-channel.md  boot_a rescue image + slot_b as the test channel
  13-recovery-bootrom.md    bootROM/FDL route analysis
  14-brom-recovery-runbook.md  bootROM recovery runbook
  15-play-integrity.md      Magisk root + Play Integrity work log (BASIC pass)
  16-magisk-root-how-to.md step-by-step persistent Magisk root on this device
  17-vendor-module-rebuilds.md  WiFi/camera/incrementalfs on the custom
                            kernel: which vendor modules fail, source
                            availability, and the rebuild plan
  18-kernel-build-flash-howto.md  build the custom kernel from source and
                            flash it: toolchain, config, build, pack/sign,
                            dd flash, Magisk module staging, verification
  19-rescue-image-howto.md  the boot_a rescue image: build it, dd it to
                            boot_a, verify, and use it to recover a hung
                            test kernel (plus the A/B steady state)
  20-gpu-clock-dvfs.md      GPU clock tree + DVFS analysis, the 650 MHz
                            fused ceiling and the closed OC verdict
  21-cpu-dvfs-hwdvfs.md     CPU hwdvfs engine: register map, decode,
                            experiments - the 1612 MHz fused ceiling,
                            proven at the deepest software-reachable level
  22-ums9230-modern-kernel.md  newer SPRD kernel options
  23-7.1-flash-bringup.md   Linux 7.1 port: DTB, initramfs, serial
  24-kexec-hang-research.md kexec experiments and hang analysis
  25-wifi-poweroff-panic.md Wi-Fi power-off panic investigation
  26-kernel-performance-config.md  performance config changes
  27-motorola-newer-sprd-kernels.md  5.4/5.15 vendor branches compared
  28-7.1-self-contained-dts-port.md  porting the board DTB to 7.1
  29-7.1-dtbl-boot-failure.md  DT_TABLE/U-Boot boot failure analysis
  30-7.1-host-adb-over-rndis.md  ADB over RNDIS on the 7.1 kernel
  31-7.1-trusty-port.md     Trusty/TEE port and dm-default-key fix
  32-alternative-root-route-research.md  non-GPU root routes
  33-nondestructive-pm-state-repair.md  /data repair and factory reset
  34-flash-custom-kernel-via-brom.md  writing boot_b through BROM
  evidence/                 captured run/repro logs (raw transcripts)
patches/
  kernel-sprd/              the measured header delta, config fragments and
                            branch-hawaii-diag/ (the patch series)
  kernel-5.4/, kernel-7.1/  DTS/UFS/WDT/Trusty port patches
modules/                    Magisk module sources (Mali autoload, Wi-Fi,
                            GPU DVFS, arm-wdt, ...)
benchmarks/                 GPU/CPU benchmark captures
screenshots/                device and KVM screenshots (device-panics/ ...)
scripts/
  mali/                     target-side C: exploit + primitive probes
  host/                     host-side Python/PowerShell helpers
                            (kernel build/pack/flash, Mali module probe,
                            boot_b test flow, BootROM recovery, ...)
  device/                   on-device helper scripts (unlock, DT dump,
                            slot helpers, flash crumb writer, ...)
  build.ps1 / build.sh      build the exploit with the NDK
  run_matrix.ps1            reliability matrix (N boot + run cycles)
artifacts/                  local build output, images and backups; gitignored
tools/, apks/, decompiles/, dumps/  local working data; gitignored
```

## Shell conventions (Windows host)

Every code block in this repo and in `docs/` is labeled with the shell it
runs in - do not mix them:

| label | where | used for |
|---|---|---|
| ```bash / ```sh | **Git Bash (MSYS2)** on the Windows host, or any Linux box | adb / fastboot / ssh / python one-liners / heredocs |
| ```powershell | **Windows PowerShell** | the repo's helper scripts (`scripts/host/*.ps1`, `scripts/run_matrix.ps1`) |
| unlabeled blocks | command *output* dumps, not commands | - |

Gotchas that otherwise break the bash blocks on Windows:

* `adb.exe` is a native Windows binary and MSYS2 silently rewrites
  arguments that look like POSIX paths
  (`/data/local/tmp/x` becomes `C:/Program Files/Git/data/local/tmp/x`).
  Set this **once per shell** (or in `~/.bashrc`) - every bash block in the
  docs assumes it is set:

  ```bash
  export MSYS2_ARG_CONV_EXCL="*"
  ```

  (`MSYS_NO_PATHCONV=1` - used in a few older doc snippets - is the
  Git-for-Windows equivalent and works too.)

* Use forward-slash Windows paths in bash blocks (`C:/dir/...` style),
  never backslashes; for `adb push`/`adb pull` local paths use a real
  drive-letter path (for example `<tools-dir>/adb/adb.exe`), not MSYS
  `/c/...` paths (adb.exe does not understand them).
* `adb` below means whatever `adb` resolves to on your machine
  (`$TOOLS/adb/adb.exe` when platform-tools live in `$TOOLS`).
* The build VM / any Linux box: plain bash, no Windows paths, no MSYS
  variables.

## Step-by-step

### 1. Get the source and toolchain

```bash
git clone git@github.com:CreitinGameplays/motorola-moto-e32-root.git
cd motorola-moto-e32-root

# Android NDK: download from developer.android.com/ndk and set the path
export ANDROID_NDK_HOME=/path/to/android-ndk     # PowerShell: $env:ANDROID_NDK_HOME = "..."
```

### 2. Build

```bash
# Linux / macOS
./scripts/build.sh

# Windows PowerShell
.\scripts\build.ps1
```

Output: `artifacts/mali_kroot` (static aarch64 binary). To build another probe:

```bash
SOURCE=scripts/mali/mali_rwtest3.c OUT=artifacts/mali_rwtest3 ./scripts/build.sh
.\scripts\build.ps1 -Source .\scripts\mali\mali_rwtest3.c -Out .\artifacts\mali_rwtest3
```

### 3. Connect the device

```bash
adb devices                       # device must be listed as "device"
adb shell getprop ro.build.fingerprint
adb shell id                      # uid=2000(shell)
```

### 4. Run the exploit

```bash
adb push artifacts/mali_kroot /data/local/tmp/mali_kroot
adb shell chmod 755 /data/local/tmp/mali_kroot
adb shell /data/local/tmp/mali_kroot
```

Do **not** pipe the output through `head`/`Select-Object -First N`: closing the
stream kills the process mid-run and skips the mandatory PTE teardown. If that
happens, reboot the device.

Expected key lines:

```
[+] validated pg=0x... probe=9 pte=... (live PTE page confirmed)
[+] cand pg=0x... i=... slots=.../... high=0xe8000000000000 low=0xf53
[+] cred patched (readback uid=0 gid=0 cap_eff=3fffffffff)
[+] selinux enforcing now: 00 00 00 01
uid=0(root) gid=0(root) groups=0(root),... context=u:r:shell:s0
Permissive
```

A run takes about 2–5 s. If no live PTE page is found, the tool re-arms the
Mali context and retries (up to 4 attempts).

### 5. Verify

The adb shell session (and its children) is now root:

```bash
adb shell "id; getenforce; id -u"
# uid=0(root) ... Permissive ... 0
```

Reboot to remove **this** root - the `cred`/`selinux_state` patches live in
RAM only. (The device's *persistent* root comes from Magisk and is unaffected;
see `docs/15-play-integrity.md`.) Note that running the exploit leaves SELinux
Permissive until the reboot, which is a tamper signal for Play Integrity.

### 6. (Optional) reliability matrix

Starts from a fresh boot each cycle and reports success:

```powershell
.\scripts\run_matrix.ps1                 # 5 cycles, reboot each
.\scripts\run_matrix.ps1 -Cycles 3 -NoReboot
```

### 7. (Optional) software bootloader unlock

With root, the bootloader's verified-boot policy can be changed permanently:
the secure world signs `"VerifiedBoot-UNLOCK"` with a chip-unique HUK-derived
key, and that 64-byte marker is what U-Boot validates against `miscdata`
offset `0x2000` on every boot. The signing SMC is not gated on lock state, so
a rooted kernel can mint the marker itself.

```bash
adb push artifacts/sip_page   /data/local/tmp/sip_page
adb push artifacts/mali_kroot /data/local/tmp/mali_kroot
python scripts/host/unlock_marker.py            # dry run
python scripts/host/unlock_marker.py --flash    # writes miscdata 0x2000
```

Then wipe `/data` once from stock recovery (same as a normal unlock) and
reboot: `ro.boot.flash.locked=0`, `verifiedbootstate=orange`, and U-Boot logs
`WARNNING: LOCK FLAG IS : UNLOCK, SKIP VERIFY!!!`. The full mechanism,
constraints and the step-by-step are in `docs/06-secure-world-unlock-path.md`
and `docs/07-bootloader-unlock-how-to.md`. Only the boot-time AVB policy changes - the
fastboot *download* gate is a separate mechanism and was still refusing
unsigned requests when last probed.

The functional proof: with the marker in place an **Android 15 GSI boots**
(a system image with no Motorola signature), installed with
[DSU-Sideloader](https://github.com/VegaBobo/DSU-Sideloader) - see
`docs/09-gsi-proof.md`.

## How it works (short version)

1. **CVE-2021-28663 UAF** - a 32 MB native Mali region is aliased, then marked
   `BASE_MEM_DONT_NEED`. While the kernel reclaims memory, the kbase shrinker
   frees the native pages but the alias (CPU + GPU mappings) keeps using them.
2. **Page-table spray** - 15360 x 2 MB anonymous chunks, tagged with markers at
   two pages per chunk, reclaim the freed pages as the *page-table pages* of
   those chunks.
3. **Validated PTE hijack** - the candidate PTE page is proven live by faulting
   one untouched page through our own mapping (*read-only*, before any write),
   then a GPU `WRITE_VALUE` job rewrites a PTE. That maps any physical page into
   our address space with user RW permissions: **arbitrary kernel physical
   read/write**.
4. **Privilege escalation** - walk `init_task.tasks`, find our task via `comm`,
   patch `cred` (uid/gid = 0, caps `0x3fffffffff`) and the parent shell's cred,
   then clear `selinux_state.enforcing`.

The full chain, offsets and reasoning are in `docs/03-root-exploit.md`;
hardening and measured reliability are in `docs/04-reliability-hardening.md`.

### Hardening highlights

- candidates are **validated read-only** before the first write (no writes into
  stale/reclaimed pages),
- physical/kernel addresses are range-checked (`MemFree`-independent, correct
  4 GiB linear-map span),
- memory pressure is driven to the watermark so the kbase shrinker actually
  evicts the pages (`pressure_fill`),
- the alias is re-scanned every spray round (early pages often become live
  candidates only later),
- every hijacked PTE line is GPU-zeroed and cache-thrashed on exit.

## Troubleshooting

| symptom | meaning / fix |
|---|---|
| `validated pg=... probe entry absent` repeatedly | system memory pressure was not reached; the tool retries with fresh pressure. If all attempts fail, reboot and rerun |
| `all attempts failed` | same as above - reboot is the reliable reset (kbase pool/shrinker state) |
| `already root` / `enforcing byte != 1` | the session (or SELinux) was already elevated - normal on reruns; reboot to test the full chain |
| exploit killed mid-run | PTE teardown did not run - **reboot** before continuing |
| `getenforce` still `Enforcing` | SELinux byte at `selinux_state+1` was not 1; check the build/firmware matches |
| device panic | only seen with older, unhardened builds; the final build is validated |

## Limits / notes

- The **exploit**'s root is **in RAM only**: `cred` and `selinux_state`
  changes are lost on reboot. The **Magisk** root on this unit is persistent
  (patched `boot_b`) - the two paths are independent.
- The exploit shell keeps the `u:r:shell:s0` SELinux context; permissive mode
  makes that sufficient for DAC/capability access, not a policy come domain.
  Magisk's `su` does give a policy-correct `u:r:magisk:s0` shell.
- `CONFIG_STATIC_USERMODEHELPER=y` makes the classic `modprobe_path` trick
  unusable (not needed here).
- The runtime exploit does not need an unlocked bootloader and no boot image is
  flashed by it. This unit's bootloader was later unlocked **in software**
  (`miscdata` marker - see `docs/07-bootloader-unlock-how-to.md`) and a Magisk-patched
  `boot_b` was flashed afterwards (see `docs/12-slot-b-testing-channel.md`);
  `boot_a` holds the proven rescue/restore image. The key/legacy unlock routes
  are dead ends (`docs/05-bootloader-unlock-research.md`), and the separate
  fastboot *download* gate still rejects unsigned images, so "unlocked" here
  means the verified-boot/AVB policy is skipped, not that arbitrary fastboot
  flashing works.
- The device boots Android with the bootloader unlocked, so Play Integrity
  cannot reach MEETS_DEVICE_INTEGRITY without spoofing; the current stack
  reaches **MEETS_BASIC_INTEGRITY** (`docs/15-play-integrity.md`).

## Documentation

- `docs/00-device-profile.md` - device, firmware, security posture, limits
- `docs/01-mali-cve-2021-28663.md` - vulnerability and proven primitives
- `docs/02-kallsyms-and-kernel-image.md` - kallsyms/Image recovery
- `docs/03-root-exploit.md` - the complete exploit chain and offsets
- `docs/04-reliability-hardening.md` - failure analysis and hardening
- `docs/05-bootloader-unlock-research.md` - bootloader unlock feasibility
- `docs/07-bootloader-unlock-how-to.md` - step-by-step software bootloader unlock
- `docs/10-kernel-source.md` - the full kernel source: Motorola/Unisoc
  `kernel-sprd` @ `R-11-release-RORS`, verified against the phone (config,
  Kconfig, headers, device tree) plus the measured gap to the shipped build
- `docs/11-flash-gate.md` - the fastboot download gate and how it was decoded
- `docs/12-slot-b-testing-channel.md` - the `boot_a` rescue image and using
  `boot_b` as the kernel-testing channel
- `docs/13-recovery-bootrom.md` / `docs/14-brom-recovery-runbook.md` - the
  bootROM/FDL route and its runbook
- `docs/15-play-integrity.md` - Magisk root on the unlocked device: module
  stack, Play Integrity verdicts (BASIC passes, DEVICE still open)
- `docs/16-magisk-root-how-to.md` - step-by-step persistent Magisk root on
  this device (patch, AVB re-sign, `dd` to `boot_b`, verify)
- `docs/17-vendor-module-rebuilds.md` - WiFi/camera on the custom kernel:
  which vendor modules fail to load (`module_layout` CRC mismatch), where
  their sources might come from, and the rebuild order
- `docs/18-kernel-build-flash-howto.md` - build the custom kernel from
  source and flash it end to end (toolchain, config, build, pack/sign,
  dd flash via boot_b, Magisk module staging, verification, recovery)
- `docs/19-rescue-image-howto.md` - the `boot_a` rescue image: build it
  (`scripts/rescue/rescue_init.c` + `build_rescue.py`), dd it to
  `boot_a`, verify the read-back, and use it when a test kernel hangs
- `docs/20-gpu-clock-dvfs.md` - the GPU clock/DVFS tree, the GPLL trim
  and the runtime untrim experiments; the 650 MHz ceiling is fused
  (section 3d)
- `docs/21-cpu-dvfs-hwdvfs.md` - the CPU hardware-DVFS engine: register
  map and column decode, the OC experiments and the direct blocker
  inspection (section 7); the 1612 MHz ceiling is fused
- `docs/evidence/` - captured successful-run logs, fastboot recon and the
  kernel bring-up evidence (Mali abort root-cause, fix, autoload success)

## Kernel source

The device runs the Motorola/Unisoc **4.14.199 "Petit Gorille"** kernel
(qogirl6 / UMS9230 = T606). The GPL source is public:

```powershell
.\scripts\host\get_kernel_source.ps1     # -> .\kernel-sprd (or pass -Dest)
```

It is verified against the phone on five axes (build config, Kconfig symbol
coverage, 4,852/4,852 header match, device tree, version string). The delta
between the published 2022-10 snapshot and the shipped Feb-2024 build was
measured and is closed: `patches/kernel-sprd/` holds the 7-header backport and
the reconstructed production config fragment. Full write-up:
`docs/10-kernel-source.md`.

On the build VM the working tree is a git branch, `hawaii-diag` (17 commits on
`c4e610cd`): the build/ABI fixes, the non-LTO boot fix, the diag
instrumentation, and the in-tree Mali Bifrost r28p0 driver (DDK import +
qogirl6 glue + the `power_control_init` abort fix that made custom kernels
bootable). It is
exported as `patches/kernel-sprd/branch-hawaii-diag/` so it can be re-applied
to a pristine checkout (`git am 0001..0017` reproduces the branch tree
exactly). The same history is published as
[motorola-moto-e32-kernel](https://github.com/CreitinGameplays/motorola-moto-e32-kernel):
an import commit holding the vendor tree verbatim, followed by the 17 real
commits, so every change is reviewable as a normal diff (the 738k-commit
vendor history itself cannot be pushed).

## License

[MIT](LICENSE). The vulnerability research is provided for education and
security testing on devices you own; use it only on hardware you are allowed
to modify.
