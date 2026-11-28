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
