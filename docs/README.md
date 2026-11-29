# Documentation index

Numbered research reports for the Moto E32 (`hawaii`, Unisoc T606, Android 11).
Every doc is self-contained and states its date and the device state it refers
to; older entries are historical records, not current instructions. Path
variables (`$TOOLS`, `$KERNEL_TREE`, `$OUT`, ...) are explained in the
[repository README](../README.md#paths).

## Start here

| Doc | Topic |
| --- | --- |
| [00](00-device-profile.md) | Hardware, security posture and access restrictions |
| [16](16-magisk-root-how-to.md) | Persistent Magisk root: patch, sign, BROM write, verify |
| [34](34-flash-custom-kernel-via-brom.md) | Writing a custom kernel through BootROM (proven to boot on an unlocked bootloader) |
| [33](33-nondestructive-pm-state-repair.md) | `/data/system` repair chain, factory reset and backup |

## Root paths

| Doc | Topic |
| --- | --- |
| [01](01-mali-cve-2021-28663.md) | Mali GPU UAF (CVE-2021-28663/28664) and its primitives |
| [02](02-kallsyms-and-kernel-image.md) | Symbol/offset recovery from the live kernel Image |
| [03](03-root-exploit.md) | Full runtime-root exploit write-up |
| [04](04-reliability-hardening.md) | Failure modes, hardening and reliability measurements |
| [32](32-alternative-root-route-research.md) | Non-GPU root routes, including the BootROM FDL2 bypass |

## Bootloader, slots and recovery

| Doc | Topic |
| --- | --- |
| [05](05-bootloader-unlock-research.md) | Why the key/legacy unlock routes are dead ends |
| [06](06-secure-world-unlock-path.md) | Secure-world SMC signing oracle for the `miscdata` marker |
| [07](07-bootloader-unlock-how-to.md) | Step-by-step software bootloader unlock |
| [09](09-gsi-proof.md) | GSI boot as independent proof of the unlock |
| [11](11-flash-gate.md) | The fastboot download gate, decoded |
| [12](12-slot-b-testing-channel.md) | `boot_a` rescue and `boot_b` as the test channel |
| [13](13-recovery-bootrom.md) | Recovering the phone when no logo appears |
| [14](14-brom-recovery-runbook.md) | BootROM/FDL recovery runbook |
| [19](19-rescue-image-howto.md) | Building and using the `boot_a` rescue image |

## Kernel source, build and modules

| Doc | Topic |
| --- | --- |
| [10](10-kernel-source.md) | Exact kernel source, verification and header delta |
| [17](17-vendor-module-rebuilds.md) | Vendor Wi-Fi/camera module rebuild plan |
| [18](18-kernel-build-flash-howto.md) | Toolchain, config, build, pack/sign, flash, verification |
| [22](22-ums9230-modern-kernel.md) | Newer mainline/community kernel options (6.x / 7.x) |
| [27](27-motorola-newer-sprd-kernels.md) | Motorola's own 5.4 and 5.15 SPRD branches compared |
| [28](28-7.1-self-contained-dts-port.md) | Porting the board DTB into the 7.1 tree |

## Linux 7.1 experiments

| Doc | Topic |
| --- | --- |
| [23](23-7.1-flash-bringup.md) | Flash-based bring-up plan and serial console |
| [24](24-kexec-hang-research.md) | kexec attempts and hang analysis |
| [29](29-7.1-dtbl-boot-failure.md) | DT_TABLE/U-Boot rejection of the self-contained DTB |
| [30](30-7.1-host-adb-over-rndis.md) | ADB over RNDIS on the 7.1 test kernel |
| [31](31-7.1-trusty-port.md) | Trusty/TEE port and the dm-default-key EIO fix |

## Daily-driver work

| Doc | Topic |
| --- | --- |
| [08](08-debloat.md) | Motorola/OOBE/Facebook bloat removal |
| [15](15-play-integrity.md) | Play Integrity work log (dated 2026-10-31) |
| [20](20-gpu-clock-dvfs.md) | GPU clock tree and the fused 650 MHz ceiling |
| [21](21-cpu-dvfs-hwdvfs.md) | CPU hwdvfs engine and the fused 1612 MHz ceiling |
| [25](25-wifi-poweroff-panic.md) | Wi-Fi power-off panic from the in-tree driver |
| [26](26-kernel-performance-config.md) | Performance config defaults and measurements |

Raw captures and transcripts live in [evidence/](evidence/) and are left
verbatim: they record the machine paths and hashes of the runs they came from.
