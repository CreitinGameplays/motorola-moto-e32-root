#!/bin/sh
# Jump into the loaded kexec image with the secondary CPUs offlined first.
#
# Why: test 13 (docs/evidence/2026-11-05-kexec-idle-boot-discriminator.txt)
# proved that the known-good 4.14 self-test image hangs when kexeced from an
# aged, idle boot (>= ~5 min old), while the identical combo booted from a
# 96 s-old boot. The old kernel's shutdown itself succeeds (all secondaries
# go through PSCI CPU_OFF; the instrumented panic knobs never fired), so
# the failure is in the handoff/earliest-boot state of the *new* kernel.
# Offlining the secondary CPUs from userspace *before* the jump moves the
# CPU_OFF transitions into the standard hotplug path (with time to settle)
# and leaves machine_shutdown()/disable_nonboot_cpus() nothing to do at
# jump time - the standard workaround for this class of kexec bug
# (see docs/22-kexec-hang-research.md, LKML arm64 kexec threads).
#
# Also re-arms the cheap instrumentation on the loading kernel
# (panic_on_oops=1, panic=5): if the OLD kernel dies (e.g. a BUG_ON in
# machine_kexec), it warm-resets after 5 s with a trace in pstore instead
# of hanging forever with console=null. These knobs reset at every boot.
#
# Usage (after kexec_test.py has loaded an image):
#   scripts/host/kexec_jump_offline.sh [settle_seconds]   # default 20 s
#
# The adb binary is taken from $ADB, then PATH (same convention as
# scripts/host/kexec_test.py). Expects the static kexec binary in
# /data/local/tmp/kexec.
set -u

ADB="${ADB:-adb}"
SETTLE="${1:-20}"

# Keep MSYS-based hosts (Git Bash on Windows) from rewriting the
# /proc/... and /sys/... paths inside adb arguments. Harmless elsewhere.
export MSYS2_ARG_CONV_EXCL='*'

say() { printf '%s %s\n' "$(date +%T)" "$*"; }

say "setting panic instrumentation on the loading kernel"
"$ADB" shell "su -c 'echo 1 > /proc/sys/kernel/panic_on_oops; echo 5 > /proc/sys/kernel/panic'"
"$ADB" shell "su -c 'cat /proc/sys/kernel/panic /proc/sys/kernel/panic_on_oops'"

# Root cause of every previous hang (test 14 trace, see
# docs/22-kexec-hang-research.md section 7): kexec's device_shutdown()
# syncs the SCSI cache, and if the UFS host went runtime-idle
# (auto-hibern8 after ~10 min screen-off) its device reset fails
# (err 5), the error handler escalates to a host reset, and the UFS
# interrupt completing mid-hba_enable oopses -> panic in interrupt.
# Keep the UFS awake through the jump: runtime PM "on" + real I/O.
say "waking the UFS storage and pinning it active"
for d in $("$ADB" shell "su -c 'ls -d /sys/bus/platform/devices/*ufs*'" \
           2>/dev/null | tr -d '\r'); do
	if "$ADB" shell "su -c 'echo on > $d/power/control'" 2>/dev/null; then
		say "runtime PM pinned on: $d"
	else
		say "could not pin runtime PM on $d"
	fi
done
"$ADB" shell "su -c 'sync'"
"$ADB" shell "su -c 'dd if=/data/local/tmp/ramdisk.bin of=/dev/null bs=1048576 count=8 >/dev/null 2>&1'"
say "UFS active (read-back done)"

say "offlining secondary CPUs"
for c in 1 2 3 4 5 6 7; do
	if "$ADB" shell "su -c 'echo 0 > /sys/devices/system/cpu/cpu$c/online'" 2>/dev/null; then
		say "cpu$c offlined"
	else
		say "cpu$c: offline failed (not present?)"
	fi
done
echo -n "online CPUs now: "
"$ADB" shell "su -c 'cat /sys/devices/system/cpu/online'"

say "settling ${SETTLE}s"
sleep "$SETTLE"
echo -n "online CPUs after settle: "
"$ADB" shell "su -c 'cat /sys/devices/system/cpu/online'"

say "jumping (kexec -e); if the target hangs, the phone needs a power hold"
"$ADB" shell "su -c '/data/local/tmp/kexec -e'"
