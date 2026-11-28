# 32 - Alternative root-route research (second CVE for the Moto E32)

Goal: find a **second** root path for XT2227-1 / Android 11 / kernel
`4.14.199+-ab612c2` / Mali-G57 **Valhall r28p0**, independent of the working
CVE-2021-28663 exploit in `mali_kroot`.

Motivation: on 2026-11-29 the stock `/data` corruption left `system_server`
crash-looping; `mali_kroot` could not find a live PTE page in that state
(`[-] no live PTE page candidate found`, 8+ retries), and recovery adbd is not
root. A different primitive would let us recover without relying on the
DONT_NEED-UAF memory layout.

## Applicability matrix (web research, 2026-11-29)

| CVE / route | Affects r28p0 Valhall JM? | Usable from `adb shell` (uid 2000)? | Notes |
| --- | --- | --- | --- |
| **CVE-2021-28664 / CVE-2022-22706 / CVE-2021-39793** (Mali RO pages made writable) | **Yes** — Valhall r19p0–r35p0, Midgard r8p0–r30p0 | **Yes** (`/dev/mali` accessible from shell) | Best candidate. Different bug from the one `mali_kroot` uses: broken *permission* check, not a DONT_NEED UAF. CISA KEV; exploit details published by Project Zero / BlackHat. |
| CVE-2021-29256 (Mali freed-memory UAF) | Yes (Valhall r19p0–r29p0) | Yes | Another UAF; would need a new spray/priming chain similar to `mali_kroot`. |
| CVE-2025-0072 / CVE-2025-0073 (Mali CSF queue UAF) | **No** | No | Require the **CSF** architecture and r53; this GPU is **JM** r28p0. Public Pixel-8 exploits do not apply. |
| Dirty Pipe (CVE-2022-0847) | No | No | Requires Linux >= 5.8 pipe-buffer merge flag; kernel here is 4.14. |
| CVE-2022-38694 (Unisoc BootROM signature bypass) | n/a | No (needs BootROM window) | Already used by `scripts/host/brom_set_slot.ps1`, but it only does a 32-byte `misc` slot write. Writing a 64 MB `boot_b` through FDL2 has **no** proven runbook and is high risk. |
| `fastboot flash` / `fastboot boot` | n/a | No | Signature gate refuses even byte-identical stock images; see [05](05-bootloader-unlock-research.md) / [11](11-flash-gate.md). `fastboot set_active` *is* ungated. |

## Reverse-engineering evidence on the live source

Stock kernel tree on the VPS (`~/kernel-sprd`, branch `4.14`) contains the
vulnerable code verbatim:

1. `drivers/gpu/arm/midgard/mali_kbase_mem_linux.c:1640` and `:1650`
   (`kbase_mem_from_user_buffer()`):

   ```c
   faulted_pages = get_user_pages(address, *va_pages,
           reg->flags & KBASE_REG_GPU_WR ? FOLL_WRITE : 0,
           pages, NULL);
   ```

   Only `GPU_WR` is passed as `FOLL_WRITE`; `CPU_WR` is ignored. The patch
   in r29/r30 checks both.

2. `drivers/gpu/arm/midgard/mali_kbase_mem.c:4289`
   (`kbase_jd_user_buf_pin_pages()`), 4.14 branch:

   ```c
   pinned_pages = get_user_pages_remote(NULL, mm, address, nr_pages,
           reg->flags & KBASE_REG_GPU_WR ? FOLL_WRITE : 0,
           pages, NULL, NULL);
   ```

   Same flaw in the pin path used by KCPU `MAP_IMPORT` and job external
   resources — this is the variant described in Project Zero's RCA for
   CVE-2022-22706 / CVE-2021-39793.

Relevant constants from the same tree:

```c
BASE_MEM_PROT_CPU_RD = 1 << 0
BASE_MEM_PROT_CPU_WR = 1 << 1
BASE_MEM_PROT_GPU_RD = 1 << 2
BASE_MEM_PROT_GPU_WR = 1 << 3      /* deliberately NOT set in the exploit */
BASE_MEM_SAME_VA     = 1 << 13
BASE_MEM_NEED_MMAP   = 1 << 14
BASE_MEM_IMPORT_TYPE_USER_BUFFER = 3
struct base_mem_import_user_buffer { u64 ptr; u64 length; };
KBASE_IOCTL_MEM_IMPORT = _IOWR(KBASE_IOCTL_TYPE, 20, ...)
KBASE_IOCTL_MEM_ALIAS  = _IOWR(KBASE_IOCTL_TYPE, 21, ...)
```

## Exploit plan (RO -> RW primitive)

Project Zero's steps, mapped onto this device:

1. `mmap(PROT_READ)` a page from a readable read-only file mapping, e.g.
   `/system/lib64/libc.so` (shell can read it; page cache is shared).
2. `KBASE_IOCTL_MEM_IMPORT` with `BASE_MEM_IMPORT_TYPE_USER_BUFFER`,
   flags `CPU_RD | CPU_WR | GPU_RD` (no `GPU_WR`), handle =
   `{ptr, length}`. The driver's `get_user_pages()` call omits `FOLL_WRITE`,
   so pinning a RO page succeeds even though the region's flags say CPU_WR.
3. Trigger the pin through either:
   - `KBASE_IOCTL_KCPU_QUEUE_ENQUEUE` with `BASE_KCPU_COMMAND_TYPE_MAP_IMPORT`, or
   - a GPU atom with `BASE_JD_REQ_EXTERNAL_RESOURCES`.
4. `mmap(PROT_READ|PROT_WRITE)` the returned `gpu_va`. The VMA is created
   from `KBASE_REG_CPU_WR`, so we now have a **writable alias to the
   original read-only file page**.
5. Write side effects are immediately visible through the original RO
   mapping (same page cache page).

What this buys us here:

* **Direct repair of the current failure** if the corrupt XML can be mapped
  RO by shell — it cannot (`/data/system/packages.xml` is `0660 system:system`),
  but a privileged daemon can be redirected to fix it.
* **Code injection into a root daemon**: patch a frequently called libc
  page shared with `vold` (uid 0), then let the injected stub call
  `unlink("/data/system/packages.xml")` / `execve` with a controlled argv.
  SELinux label stays `u:r:vold:s0`, so this does not defeat MAC by itself,
  but it can repair `/data` and gives DAC-root file access.
* Full kernel root would additionally need a code-execution pivot. The
  usual `modprobe_path` trick is unavailable because
  `CONFIG_STATIC_USERMODEHELPER=y` on this firmware; a `cred` patch requires
  a kernel-memory write primitive, which the second Mali UAF route
  (CVE-2021-29256 / `MEM_ALIAS` UAF + `pipe_buffer` spray) may provide — see
  the public skeleton at `github.com/woaphone/CVE-2021-28664-PoC`, which
  stops deliberately at an arbitrary physical read/write primitive.

## Practical recovery note (unrelated to the CVE research)

The fastest way out of the current stuck state is *not* a new exploit:
`fastboot set_active b` is ungated ([05](05-bootloader-unlock-research.md)),
and the 7.1 hybrid ramdisk provides a COM6 **root shell** at ~8 s regardless
of Android userspace. From there `dd` the Magisk-patched boot image back to
`boot_b` (the standard one-way test channel,
[12](12-slot-b-testing-channel.md)); then stock boots with persistent `su`
and `packages.xml` can be repaired. Keep `boot_a` rescue intact.

## Next steps to implement route #2

1. Build a small C harness that opens `/dev/mali`, creates a kbase context,
   and exercises step 2-4 against an RO page of `/system/lib64/libc.so`;
   verify the second mapping is writable and that a write is visible in the
   first mapping.
2. Dump `kbase` ioctl struct layouts from the vendor headers in
   `~/kernel-sprd/drivers/gpu/arm/midgard/` (the kernel-side and userspace
   ABI must match the shipped `libGLES_mali.so` / r28p0 `mali.ko`).
3. Identify a root-owned process that maps libc and calls a chosen function
   with attacker-influenced data; validate injection in a throwaway boot.
4. Only then consider a kernel-memory primitive / `cred` patch. Document
   each step with offsets derived on this firmware, never hardcoded from
   another device.

## Verification on 2026-11-29 (current device state)

### RO→RW probe: built, tested, NOT usable as-is here

`scripts/mali/mali_rorw_probe.c` (built with the VPS NDK r30, pushed as
`artifacts/mali_rorw_probe`) exercised the CVE-2022-22706 flow against a
0444 scratch file in `/data/local/tmp` (safe: one byte, restored, file
unlinked). Result on the stock kernel in the current crash-looping state:

```
[i] import: gpu_va=0x41000 va_pages=1 flags=0x4007
[i] pin job event=0x4003          # BASE_JD_EVENT_JOB_INVALID
[i] cookie-offset: SIGBUS on write
[i] cpuva-offset: mmap failed (Out of memory)
[-] RO->RW NOT CONFIRMED
```

Cause: on 64-bit JM contexts every import is forced into the SAME_VA zone,
so `gpu_va` is a **cookie**, not a real GPU VA. The external-resource atom
(`BASE_JD_REQ_EXTERNAL_RESOURCES`) needs a real VA for
`kbase_region_tracker_find_region_enclosing_address()`, so it returns
`JOB_INVALID` and never calls `kbase_jd_user_buf_pin_pages()`; the alias VMA
then faults with SIGBUS. `BASE_MEM_IMPORT_SHARED` pins at import but maps in
the SAME_VA zone and the cookie/VA mmap offsets did not produce a usable
alias either. Turning this into a working primitive needs additional
reasoning (e.g. obtaining the region's real VA via a MEM_ALIAS into a
same-VA allocation) — **not a quick win for the current recovery**.

### BROM FDL2 `write_part`: verified tooling, most likely to work

Static verification of the Windows tool (no flash performed):

```
D:\AndroidSDKTools\spd\spd_dump_LibUSB_Release\spd_dump.exe
  write_part
  write_part part_name/part_id FILE       <- write a whole partition
  write_parts|write_parts_a|write_parts_b save_location
  w_mem_to_part_offset                    <- used by brom_set_slot.ps1 for misc
```

`scripts/host/brom_set_slot.ps1` already proves the chain
`exec_addr 0x65015f08` (CVE-2022-38694) → `fdl fdl1` → `fdl fdl2` → `exec`
→ partition write works on this exact device (it rewrites the 1 MB `misc`
partition and reads it back). The fastboot signature gate lives in U-Boot
and does not apply to FDL2 writes after the bypass. Therefore writing the
Magisk-patched boot image directly from BROM:

```text
exec_addr 0x65015f08, fdl fdl1 0x65000800, fdl fdl2 0x9efffe00, exec,
write_part boot_b artifacts\kernel-build\boot_perf_magisk.img, reset
```

is the **highest-confidence alternative root route** in the current state:
it needs no Android userspace, no `mali_kroot`, and no fastboot flash. It
still needs a fresh BootROM window (Power+Vol Down + cable, per
[14](14-brom-recovery-runbook.md)) and explicit user confirmation before
writing `boot_b`; `boot_a` rescue stays untouched.

### VERIFIED 2026-11-29: BROM boot_b write succeeded

`scripts/host/brom_write_boot_b.ps1 -ConfirmWrite` was run with the phone in
a fresh BootROM window. It checked all payload hashes, loaded FDL2 through
the CVE-2022-38694 bypass, dumped the old `boot_b` for rollback, wrote
`boot_perf_magisk.img`, set slot b active and read the partition back:

```
Read Part Done: boot_b+0x0, target: 0x4000000, read: 0x4000000
Read Part Done: misc+0x0,   target: 0x100000,  read: 0x100000
spd_dump exit code: 0
Rollback dump: ...\boot_b_pre\boot_b.bin  SHA256 CCD0FAFF51AB...
Readback boot_b: SHA256 49D74B204D6E11D3FCC626DEF9CCF74AE9F73ABD40AFA48E832F7BD6FC1BB3C6
READBACK_MATCH: boot_b is byte-identical to the new image.
```

The phone then booted the custom 4.14 kernel with Magisk (persistent `su`).
This is a **non-GPU root route verified end-to-end on this exact device**;
`boot_a` rescue was never touched.

## Non-GPU alternatives available online (2026-11-29 search)

| Route | Public material | Verdict for this unit |
| --- | --- | --- |
| **CVE-2022-38694 — Unisoc BootROM unchecked write / FDL signature bypass** | `TomKing062/CVE-2022-38694_unlock_bootloader` (explicit `ums9230` = T606/T612/T616 support, addresses `0x65015f08` / `0x65000800` / `0x9efffe00`), `nethgraves/Unisoc_UBL`, `DiegoPtit/unisoc_tools`, SailfishOS UMS9230 flashing wiki. The wiki documents exactly: `spd_dump exec_addr ... fdl ... fdl2 ... exec w <partition> <image> reset`. | **Best non-GPU route.** OS patch level cannot fix a BootROM bug; our `brom_set_slot.ps1` already proves the exact bypass + FDL2 + partition-write chain on this device. `spd_dump.exe` in `D:\AndroidSDKTools\spd\spd_dump_LibUSB_Release` exposes `write_part part_name/part_id FILE`. Writing the Magisk boot image to `boot_b` gives persistent root with no Android userspace, no GPU and no `mali_kroot`. Needs a fresh BootROM window and user confirmation. |
| CVE-2019-2215 (Binder `binder_thread` UAF) | Public 4.14 PoCs (`ashfaq` Android kernel exploitation workshop, BlueFrost) run from `adb shell`, no GPU. | **Patched here.** The stock source has the fix: `BINDER_LOOPER_STATE_POLL` and `binder_inner_proc_lock()` in `binder_poll()` (`drivers/android/binder.c:4744`), so the exploit's freed-thread wait-queue trick no longer applies. |
| CVE-2020-0041 (Binder OOB write) | Public exploit with Sony Xperia 1/5 (kernel 4.14, Android 11) hardcoded offsets. | Security patch level 2024-02-05; would need full port of offsets and is almost certainly patched. Not worth pursuing. |
| CVE-2023-20938 (Binder UAF, Android Red Team) | Detailed public write-up + exploit. | Affects **GKI 5.4/5.10 only**; this device is non-GKI 4.14. |
| CVE-2023-32832 / CVE-2023-32837 (MediaTek JPEG/GED drivers) | Project Zero write-up with public PoC. | **MediaTek only**; Unisoc T606 has neither driver. |
| CVE-2024-23380 (Qualcomm VBO IOMMU UAF) | Public write-up/exploit. | GPU + Qualcomm-only; not applicable. |
| Dirty Pipe (CVE-2022-0847) | Trivial public PoCs. | Needs kernel >= 5.8; this is 4.14. |

Conclusion: **the only high-confidence, non-GPU root route available for this
exact device in its current state is the BROM/FDL2 CVE-2022-38694 chain with
`w`/`write_part` on `boot_b`** — everything else is either patched, tied to
another SoC/GPU, or needs kernel 5.x.

## Sources

* Arm Mali GPU kernel driver security bulletin (2021-2023 disclosures)
* NVD: CVE-2021-28664, CVE-2022-22706, CVE-2021-29256
* Google Project Zero, "CVE-2022-22706 / CVE-2021-39793: Mali GPU driver
  makes read-only imported pages host-writable" —
  <https://googleprojectzero.github.io/0days-in-the-wild/0day-RCAs/2021/CVE-2021-39793.html>
* BlackHat Asia 2023, "Two bugs with one PoC: Rooting Pixel 6 from Android
  12 to Android 13" (CVE-2021-28664 + CVE-2022-22706)
* `github.com/woaphone/CVE-2021-28664-PoC` (methodology skeleton, no device
  constants or weaponized payload)
* GitHub Security Lab: CVE-2025-0072 / CVE-2025-0073 (CSF only — not applicable)
