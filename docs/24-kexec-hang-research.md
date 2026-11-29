# 24 - Kexec hang research (2026-11-05)

Deep-research notes behind the kexec iteration strategy for booting the
mainline (7.1-rc1) kernel on the Moto E32 from the running 4.14. Companion
evidence: `docs/evidence/2026-11-05-kexec-idle-boot-discriminator.txt` and
the other `2026-11-05-kexec-*` files in that directory.

## 1. The question

Every kexec jump launched from a boot older than ~5 minutes dies silently
(black panel, no USB, no pstore); the single success (the 4.14 self-test)
launched from a 96 s-old boot. Why?

## 2. Test matrix (2026-11-05)

| # | target | launch boot age | extra | result |
|---|--------|-----------------|-------|--------|
| 9 | 7.1 + SMC at entry | ~5 min | PSCI reset probe | hang |
| 10 | 4.14 + SMC at stext | ~10 min | PSCI reset probe | hang |
| 11 | 7.1 plain | ~33 min | ADI reset via selfreset | hang |
| 12 | 7.1 + kexecback initramfs | ~35 min | self-recovery via kexec back | hang (before init) |
| 13 | **4.14 known-good self-test combo** | **~13 min** | panic knobs instrumented | **hang, no panic** |

Test 10 proved the SMC alone kills a known-good 4.14 kexec boot, so tests
9/10 say nothing about their images. Test 13 removed all confounders: a
proven image/DTB/cmdline hangs purely because the loading boot is aged and
idle. **The 7.1 image is exonerated.**

## 3. Web research findings

### arm64 kexec mechanics and the CPU-state bug class

- LKML thread "arm64: kexec: Use smp_send_stop in machine_shutdown"
  (Henry Willard, lists.openwall.net/linux-kernel/2020/11/11/1137):
  arm64 stops secondary CPUs at kexec via the CPU-hotplug infrastructure
  (PSCI CPU_OFF) or, on the panic path, an IPI park loop. Quote: "For
  kexec we must wait for the CPU to exit the current kernel... we can't
  overwrite the code it was running." PSCI CPU_OFF is *required* for a
  clean handoff.
- powerpc "kexec: Fix orphaned offline CPUs across kexec" (2010, still the
  canonical example): CPUs in an unexpected state at kexec time (offline,
  cede) break the *next* kernel's bring-up; the state must be normalized
  before the jump. Same disease class, different architecture.
- LWN 788306 ("hierarchical CPU arrangement for PSCI"): in deep cluster
  idle the GIC "may no longer be functional" and last-man/restore work is
  firmware-managed - i.e. the state the cores are in when they get
  CPU_OFF'd genuinely differs between a fresh boot and an idle one, and
  the secure monitor is in charge of it.

Consequence for us: the standard workaround - offline the secondary CPUs
from userspace before the jump - is exactly the normalization the powerpc
patch does, and it is available here (`CONFIG_HOTPLUG_CPU=y` in the kexec
4.14 build). Implemented in `scripts/host/kexec_jump_offline.sh`.

### What the UMS9230 mainline community does (important context)

- The fork we build (`codeberg.org/ums9230-mainline/linux`) is by Affe Null
  (Jolla C2 / Reeder S19 Max Pro S port; FOSDEM 2026 talk "Running
  mainline Linux on the Unisoc-based Jolla C2"). Slides:
  https://archive.fosdem.org/2026/events/attachments/9KYVGM-jolla-c2/slides/267073/c2_egt5x46.pdf
- Their bring-up iteration loop is **flash-based** (unlock + flash boot
  images), not kexec-based. Nobody in the ums9230-mainline community uses
  kexec for bring-up.
- Their no-UART debug channel is a **simple-framebuffer earlycon**: the
  bootloader leaves the display scanning `lcd_base` (our cmdline:
  `lcd_base=9e000000`), and a patched earlycon writes boot text into those
  pixels - readable straight off the panel. (We retired our diag-bar
  variant for rendering reasons; their method - text via simplefb at the
  *live* scanout address - is the community-proven variant of that idea
  and remains a candidate debug channel for the 7.1 kernel.)
- There is an active U-Boot port for UMS9230:
  `codeberg.org/ums9230-mainline/u-boot` (branch `ums9230`, defconfig for
  the Reeder S19 Max Pro S, "HACK: enumerate more partitions to allow
  booting from internal storage", June 2026). A U-Boot stage would give
  bootm/booti from UFS without flashing - the "fastboot boot" this
  phone's bootloader lacks. (Note: our own U-Boot has no USB console and
  `fastboot boot` is a stub - see todo.md 2026-10-30 closed-doors list.)
- postmarketOS packages the fork (`linux-postmarketos-unisoc-ums9230`),
  and the Nura wiki tracks UMS9230 device status; UART "Works", USB
  "Partial" (musb PHY/DMA quirks per the FOSDEM slides).

## 4. Local code findings (vendor 4.14 + fork 7.1)

- Vendor `machine_shutdown()` is `disable_nonboot_cpus()`
  (`arch/arm64/kernel/process.c:111`): hotplug/PSCI CPU_OFF per core, not
  the IPI park loop (that lives in `smp_send_stop()`, panic path only).
- Vendor `machine_kexec()` contains
  `BUG_ON(!in_kexec_crash && (stuck_cpus || (num_online_cpus() > 1)))`.
- Test 13 had `panic_on_oops=1`/`panic=5` set and **no panic fired**:
  the shutdown completed, all 7 secondaries CPU_OFF'd cleanly, purgatory
  verified and jumped. The known-good target died in its earliest boot.
- Leading suspects for the earliest-boot death:
  a) the new kernel's PSCI CPU_ON SMC wedges the monitor from a kexec'd
     context (mirrors the measured SMC hang: PSCI SYSTEM_RESET at entry
     is fatal from kexec'd context, tests 9/10);
  b) CPU_OFF from deep cluster idle leaves the monitor/GIC bookkeeping in
     a state the new kernel's CPU_ON path cannot recover from;
  c) CPU0-side state carried across the handoff.
- Discriminators (see the evidence file's "NEXT EXPERIMENTS"):
  test 14 = pre-jump CPU offlining; test 15 (if needed) = `maxcpus=1` on
  the target cmdline to skip SMP bring-up entirely.
- The successful 96 s self-test was never checked for how many CPUs it
  came back with - record `/sys/devices/system/cpu/online` after every
  successful jump from now on.

### The pstore ring vs kexec segment placement (side mystery - RESOLVED)

Suspected cause of the empty pstore after the *successful* self-test jump:
kexec-tools' legacy `locate_hole` only respects the `/memory` node (not
`reserved-memory`), and the ramoops zone (0xfff80000..0x100000000) sits
inside a memory bank - so loads could clobber the ring. **Disproven** with
the debug kexec-tools build (`-DDEBUG`, `$KEXEC_DEBUG_TREE` on the build host,
`kexec_dbg` on the phone): the 4-segment layout of the self-test combo is
placed bottom-up in the first bank and nothing comes near the ring -

    get_memory_ranges: [0] 0x80000000-0x853effff, [1] 0x85400000-0x17fffefff
    segment[0] (kernel)    0x80080000 + 0x1773000
    segment[1] (initrd)    0x817f3000 + 0x8f6000
    segment[2] (dtb)       0x820e9000 + 0x34000
    segment[3] (purgatory) 0x8211d000 + 0x4000

So the ring survives kexec segment placement (no DTB carve-out needed),
and whatever emptied pstore after the self-test jump has another cause
(candidates: the *new* kernel's ramoops probe zapping/invalidating the
inherited ring, or the old ring never being served by pstore). Decide it
empirically: collect pstore immediately after the next *successful* jump
(test 14).

## 5. Reset/recovery mechanisms - status (all measured 2026-11-05)

| mechanism | status |
|-----------|--------|
| PSCI SYSTEM_RESET from kexec'd context | **dead** - hangs the phone (tests 9/10) |
| AON watchdog (sprd,wdt-r2p0-fiq @ 0x64x) with RST_EN | **dead** - arms, counts down, never resets the SoC (`modules/arm-wdt/`, CTRL=0xf measured) |
| PMIC watchdog ("sprd-pmic-wdt") | **not usable** - a SIPC string command to a coprocessor, gated by `androidboot.wdten` |
| BROM/FDL (`read_mem` in spd_dump) | **not usable** for hang logs - FDL1 re-inits DDR before any read is possible; only good for flashing |
| 7 s power hold | works, but **wipes DRAM** (pstore gone) |
| `sync; reboot` warm reset (ADI/PMIC path) | works, preserves DRAM/pstore - but needs a running kernel |
| kernel panic -> vendor emergency_restart | warm, preserves DRAM - hence the `panic_on_oops=1`/`panic=5` instrumentation on every jump |
| kexecback initramfs (`scripts/host/kexecback.c`) | built + deployed; runs only if the target reaches init (test 12 hung earlier) |

## 7. Root cause found (test 14 trace, 2026-11-05)

Test 14's pstore record is complete (evidence
`docs/evidence/2026-11-05-kexec-test14-success.txt`). The jump did NOT
crash in the handoff at all - the LOADING kernel oopsed in kexec's own
device-shutdown path:

    [794.8] wlan0/WCN teardown, kvm exit, sensorhub reboot action
    [794.86] sd 0:0:0:0/1/2 [sda/b/c]: Synchronizing SCSI cache
    [794.98] ufshcd-sprd 20200000.ufs: ufshcd_eh_device_reset_handler:
             failed with err 5
    [794.98] ufshcd-sprd 20200000.ufs: ufs hardware reset!
    [795.00] paging request at ffffffffffffffe8  (complete() on a
             half-reinitialized request, data abort, oops in IRQ)
    [795.06] Kernel panic - not syncing: Fatal exception in interrupt
    [797.2] Rebooting in 5 seconds..   (our panic=5 -> warm reset)

The chain: `kexec -e` runs device_shutdown() -> SCSI cache sync ->
the UFS host, runtime-idle since ~10 min (auto-hibern8, screen off),
fails its device reset (err 5) -> scsi_eh escalates to
ufshcd_host_reset_and_restore/ufshcd_hba_enable -> the UFS IRQ fires
mid-reinit -> `ufshcd_intr` -> `complete()` into garbage -> data abort
-> oops in interrupt context -> `panic("Fatal exception in
interrupt")` -> default panic=0 hangs forever with console=null.

This explains EVERY data point:
- every aged idle boot hangs (UFS runtime-idle at jump time) - tests
  9-13, any target image, with or without the SMC;
- the 96 s self-test succeeded (UFS still active from the kexec -l
  image read);
- the panic knob converted the hang into a 5 s warm self-recovery
  (test 14's phone "returned" via the panic reset, not a handoff).

The fix (implemented in scripts/host/kexec_jump_offline.sh): pin the
UFS runtime PM on (`echo on > .../20200000.ufs/power/control`), run
real I/O (sync + a read) and jump while the host is active. The
offlining of CPUs 1-7 before the jump is kept as hygiene (removes any
secondary-state dependency from the handoff).

## 6. Plan (revised after the root cause)

1. Test 15 (aged idle boot, UFS awake, CPUs offlined, panic knobs):
   the known-good 4.14 combo. Success check: the post-jump boot's
   pstore ring shows the loading kernel's clean shutdown ("Bye!",
   no oops) and the target booted all 8 CPUs (CPU_ON via PSCI works
   from the kexec'd context).
2. Test 16: the real goal - 7.1 Image + kexecback initramfs + the
   same jump procedure. If 7.1 reaches /init, the phone returns into
   Android by itself with 7.1's boot log in pstore (PSTORE_CONSOLE=y).
3. If the UFS fault somehow persists: patch the loading 4.14's UFS
   driver (skip .shutdown / reset on kexec) - a rebuild+flash, last
   resort.
