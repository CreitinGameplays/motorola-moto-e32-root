<#
.SYNOPSIS
    Run one custom-kernel image in `boot_b` and classify the result as
    RESET or HANG, unattended.

.DESCRIPTION
    Flashes a boot image into `boot_b` over adb as root (this bootloader's
    `fastboot boot` is a no-op, so boot_b is the only channel), forces slot b
    to exactly one boot attempt, reboots, and then watches adb.

    Why waiting for adb is the verdict:
      - a RESET (PSCI SYSTEM_RESET from a stage hook, or any watchdog reset)
        is followed by the SPL falling back to slot a because slot b's single
        try is spent; the boot_a rescue rewrites stock boot_b and Android
        comes back in ~2.5 min.  adb therefore reappears.
      - a HANG means the CPU is stalled: no adb, no fastboot, no reset.  adb
        never reappears and the phone sits on the Motorola logo.
    So: adb back within the window => RESET (the stage was reached);
        nothing within the window => HANG (the kernel died before it).

    On success the script also prints the misc block, so the post-reset
    state is on the record.

.PARAMETER Image
    The 64 MiB boot image to test (e.g. artifacts\kernel-build\boot_p0a0s1.img).

.PARAMETER WaitSeconds
    How long to wait for adb after the reboot.  Measured recovery after a
    hang is ~12 min (the SPL falls back to the slot-a rescue, which restores
    boot_b and reboots), so the default is 900 s - with the old 330 s the
    recovery was misreported as a HANG.

.PARAMETER Out
    Evidence file to append to.  Default: docs\evidence\<date>-boot_b-tests.txt

.EXAMPLE
    .\scripts\host\run_boot_b_test.ps1 -Image artifacts\kernel-build\boot_p0a0s1.img
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Image,
    # adb from $ADB / PATH / $TOOLS
    [string]$Adb = $(if ($env:ADB) { $env:ADB } elseif (Get-Command adb -ErrorAction SilentlyContinue) { 'adb' } elseif ($env:TOOLS) { Join-Path $env:TOOLS 'adb\adb.exe' } else { 'adb' }),
    [int]$WaitSeconds = 900,
    [string]$Out,
    [string]$CheckpointLabel,
    [switch]$RequireReset,
    [switch]$RequireCheckpointBreadcrumb,
    [switch]$SkipWait,
    # power the phone OFF after flashing instead of rebooting: the next
    # boot is a cold boot from the power button. Use this when the test
    # kernel must not inherit warm-boot state (e.g. USB/PHY state left by
    # a BROM/FDL session, which the fork's maintainer says breaks USB).
    [switch]$ColdBoot,
    # no Magisk su available: elevate each adb session with the mali_kroot
    # CVE-2021-28663 exploit instead (stock-kernel recovery path)
    [switch]$RuntimeRoot
)

$ErrorActionPreference = 'Continue'
if (-not (Test-Path $Image)) { throw "image not found: $Image" }
if (-not $Out) { $Out = "docs\evidence\$((Get-Date -Format yyyy-MM-dd))-boot_b-tests.txt" }
$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

$imageStream = [System.IO.File]::OpenRead((Resolve-Path $Image).Path)
try {
    $imageMagic = New-Object byte[] 8
    if ($imageStream.Read($imageMagic, 0, 8) -ne 8 -or
        [System.Text.Encoding]::ASCII.GetString($imageMagic) -ne 'ANDROID!') {
        throw 'refusing to flash a raw kernel Image: expected an Android boot image with ANDROID! magic'
    }
} finally {
    $imageStream.Dispose()
}

$lines = New-Object System.Collections.Generic.List[string]
function Log([string]$s) { $lines.Add($s); Write-Host $s }
function Sh([string]$cmd) {
    if ($RuntimeRoot) {
        # no Magisk su on this boot: strip the su -c '...' wrapper and
        # elevate the session with the mali_kroot exploit instead
        $cmd = $cmd -replace "^su -c '(.*)'\s*$", '$1'
        $cmd = '/data/local/tmp/mali_kroot >/dev/null 2>&1; ' + $cmd
    }
    (& $Adb shell $cmd 2>&1 | Out-String).Trim()
}

$imgBytes = (Get-Item $Image).Length
$imgHash = (Get-FileHash $Image -Algorithm SHA256).Hash
if ($imgBytes -gt 67108864) { throw "image is larger than boot_b (64 MiB)" }

Log ""
Log ("=" * 72)
Log "boot_b test, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
Log "image : $Image"
Log "        $imgBytes bytes, sha256 $imgHash"
if ($CheckpointLabel) { Log "checkpoint label : $CheckpointLabel" }
Log ("=" * 72)

Log "--- pre-flight ---"
$slot = Sh 'getprop ro.boot.slot_suffix'
$ver = Sh 'cat /proc/version'
$bak = (Get-Item $Image).BaseName
Log "slot            : $slot"
Log "running kernel  : $ver"
if ($slot -ne '_b') { Log "ABORT: not on slot _b (running $slot); the test channel needs _b"; $lines | Out-File -Append -Encoding utf8 $Out; throw "wrong slot" }
if ($RuntimeRoot) {
    # recovery path: no Magisk on boot_b, elevate each adb session with
    # the mali_kroot exploit instead (documented, user-requested flash)
    $rootUid = Sh "id -u"
    if ($rootUid -ne '0') {
        Log "ABORT: runtime root unavailable (mali_kroot uid=$rootUid)"
        $lines | Out-File -Append -Encoding utf8 $Out
        throw "runtime root required"
    }
    Log "note: using RUNTIME root (mali_kroot), not Magisk su"
} else {
    $rootUid = Sh "su -c 'id -u'"
    if ($rootUid -ne '0') {
        Log "ABORT: persistent root is unavailable (su uid=$rootUid); use -RuntimeRoot only for recovery flashes"
        $lines | Out-File -Append -Encoding utf8 $Out
        throw "persistent Magisk root required"
    }
}
$enforce = Sh 'getenforce'
if ($enforce -ne 'Enforcing' -and -not $RuntimeRoot) {
    Log "ABORT: SELinux is $enforce, expected Enforcing; refusing to run a test boot"
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "SELinux is not Enforcing"
}
$bootAInfo = Sh "su -c 'sha256sum /dev/block/by-name/boot_a'"
$bootAHash = (($bootAInfo -split '\s+')[0]).ToLower()
# The verified boot_a rescue image. v3 (2026-11-05): rescue_init.c gained
# save_pstore_ring() - it copies the PREVIOUS kernel's pstore console ring
# to sysdumpdb+4 MiB (magic H71RING1) before restoring boot_b, closing the
# last gap in the hung-boot evidence chain (the rescue kernel was the only
# reader of the ring and its own console used to flood it). Proven by the
# dry-run cycle of 2026-11-05 (markers + H71RING1 + boot_b unchanged).
$expectedRescue = '46519e13b79cf532880f6ee080cc69b3859ea32195c393dda7a9742170c23a87'
Log "root uid        : $rootUid"
Log "SELinux         : $enforce"
Log "boot_a rescue   : $bootAHash"
if ($bootAHash -ne $expectedRescue) {
    Log "ABORT: boot_a is not the verified rescue image"
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "unexpected boot_a hash"
}

$helperPath = Join-Path $repoRoot 'scripts\device\set_slot_b_tries1.sh'
if ((Get-Content $helperPath -Raw) -match 'mali_kroot') {
    throw "refusing unsafe one-attempt helper containing mali_kroot"
}
$helperHash = (Get-FileHash $helperPath -Algorithm SHA256).Hash.ToLower()
Log "--- stage one-attempt helper ---"
$helperPush = (& $Adb push $helperPath '/data/local/tmp/set_slot_b_tries1.sh' 2>&1 | Out-String).Trim()
Log $helperPush
Sh 'chmod 755 /data/local/tmp/set_slot_b_tries1.sh' | Out-Null
$helperSyntax = Sh 'sh -n /data/local/tmp/set_slot_b_tries1.sh && echo HELPER_SYNTAX_OK'
if ($helperSyntax -notmatch 'HELPER_SYNTAX_OK') {
    Log "ABORT: device shell rejected the one-attempt helper: $helperSyntax"
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "device helper syntax check failed"
}
$deviceHelperHash = Sh "sha256sum /data/local/tmp/set_slot_b_tries1.sh"
$deviceHelperHash = (($deviceHelperHash -split '\s+')[0]).ToLower()
Log "helper sha256   : $deviceHelperHash"
if ($deviceHelperHash -ne $helperHash) {
    Log "ABORT: one-attempt helper did not stage byte-identically"
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "helper push hash mismatch"
}

Log "--- push ---"
(& $Adb push $Image "/data/local/tmp/$bak.img" 2>&1 | Out-Null)
$devHash = Sh "sha256sum /data/local/tmp/$bak.img | awk '{print `$1}'"
Log "pushed sha256   : $devHash"
if ($devHash.ToLower() -ne $imgHash.ToLower()) { Log "ABORT: push hash mismatch"; $lines | Out-File -Append -Encoding utf8 $Out; throw "push hash mismatch" }

Log "--- flash boot_b (root) ---"
# Use persistent Magisk su, not mali_kroot: the exploit temporarily leaves
# SELinux permissive and can spoil integrity measurements. Keep the privileged
# write and hash in one su invocation.
$rb = $null
for ($i = 1; $i -le 4; $i++) {
    $w = Sh ("su -c 'dd if=/data/local/tmp/$bak.img of=/dev/block/by-name/boot_b bs=1M && " +
             "sync && sha256sum /dev/block/by-name/boot_b | head -c 64'")
    Log "attempt $i : $($w -replace "`r?`n", ' | ')"
    $rb = ($w -split "`n" | Where-Object { $_ -match '^[0-9a-f]{64}$' } | Select-Object -Last 1)
    if ($rb) { break }
    Start-Sleep -Seconds 2
}
if (-not $rb -or $rb.ToLower() -ne $imgHash.ToLower()) {
    Log "ABORT: boot_b read-back does not match the image (read back: $rb)"
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "read-back mismatch"
}
Log "read-back match : YES"

# Do not leave the 64 MB staging copy (or the slot helper) on the phone: the
# device /data/local/tmp directory must stay small (rescue image + mali_kroot
# only). The image is always available on the host in artifacts/kernel-build/.
Sh "rm -f /data/local/tmp/$bak.img" | Out-Null
Log "cleaned staging : /data/local/tmp/$bak.img removed"

Log "--- one-attempt slot b ---"
# This step MUST succeed: it is what makes the SPL fall back to slot a when the
# kernel hangs, i.e. what makes a hang recoverable without BROM. Retry until
# the block really shows b.tries = 1.
$slotOk = $false
for ($i = 1; $i -le 5; $i++) {
    $s = Sh "su -c 'sh /data/local/tmp/set_slot_b_tries1.sh'"
    Log "attempt $i : $($s -replace "`r?`n", ' | ')"
    if ($s -match 'AB_TRIES1_OK') { $slotOk = $true; break }
    Start-Sleep -Seconds 2
}
if (-not $slotOk) {
    Log "ABORT: could not set slot b to one attempt (root failed); a hang would"
    Log "        not fall back to slot a. Nothing was rebooted."
    $lines | Out-File -Append -Encoding utf8 $Out
    throw "slot b one-attempt not set"
}
Sh "rm -f /data/local/tmp/set_slot_b_tries1.sh" | Out-Null

Log "--- reboot ---"
$t0 = Get-Date
if ($ColdBoot) {
    # `adb reboot -p` is not a thing: adb treats -p as its own option.
    # Power off on-device as root instead; the user then presses POWER.
    Sh "su -c 'reboot -p'" | Out-Null
    Log ("power-off issued at " + $t0.ToString('HH:mm:ss'))
    Log "cold-boot : boot_b has one attempt; PRESS POWER to start the test boot."
    Log "            recovery: power cycle -> slot b try spent -> slot a rescue."
    $lines | Out-File -Append -Encoding utf8 $Out
    Write-Host "appended to $Out"
    exit 0
}
# Reboot via the on-device root shell, NOT `adb reboot`: the framework
# reboot path leaves raw rst_mode = 0x30, which this bootloader classifies
# as "(4)-(fastboot)", so U-Boot enters fastboot and the test kernel is
# never started (measured 2026-11-05, test 17: avb + merge_dtbo ran, then
# 91 s in fastboot, kernel never booted). `su -c 'reboot'` yields raw
# rst_mode 0x40 -> "(2)-(normal)" (measured the same day). Root is
# available here anyway - the flash itself required it.
Sh "su -c 'reboot'" | Out-Null
Log ("reboot issued at " + $t0.ToString('HH:mm:ss'))

if ($SkipWait) {
    Log ""
    Log "skip-wait : image written, slot b has one attempt, reboot issued"
    Log "            not waiting: this is for images that boot to adb but never"
    Log "            reach boot_completed (e.g. a kernel without mali, where"
    Log "            surfaceflinger cannot start). Attach as soon as adb answers."
    $lines | Out-File -Append -Encoding utf8 $Out
    Write-Host "appended to $Out"
    exit 0
}

$verdict = 'HANG'
$last = ''
while (((Get-Date) - $t0).TotalSeconds -lt $WaitSeconds) {
    $raw = (& $Adb devices 2>&1 | Out-String)
    $line = ($raw -split "`r?`n" | Where-Object { $_ -match '\sdevice\s*$' } | Select-Object -First 1)
    $state = if ($null -eq $line) { 'absent' } else { 'device' }
    $el = [int]((Get-Date) - $t0).TotalSeconds
    if ($state -ne $last) { Log ("t+{0,4}s  {1}" -f $el, $state); $last = $state }
    if ($state -eq 'device') {
        $r = Sh 'getprop sys.boot_completed; getprop ro.boot.slot_suffix; cat /proc/uptime'
        Log ("t+{0,4}s  {1}" -f $el, ($r -replace "`r?`n", ' '))
        if ($r -match '^\s*1') { $verdict = 'RESET'; break }
    }
    Start-Sleep -Seconds 3
}

$elapsed = [int]((Get-Date) - $t0).TotalSeconds
Log ""
Log "VERDICT: $verdict  (adb back after ${elapsed}s)" 
if ($verdict -eq 'RESET') {
    Log "  => the device reset and Android returned"
} else {
    Log "  => no adb and no reset observed; the watchdog may not have armed or fired"
    Log "     recover with a power cycle (slot b's try is spent, the SPL takes slot a"
    Log "     and the rescue restores Android), or brom_set_slot.ps1 -Slot a -ConfirmWrite"
}

# Preserve the warm-reset ramoops records immediately. A manual cold power
# cycle clears DRAM and loses these; the rescue boot can continue Android, but
# capture before doing any more diagnosis/reboots.
$checkpointCaptured = $false
$pstoreCaptured = $false
if ($verdict -eq 'RESET') {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $pstoreDir = Join-Path (Join-Path $repoRoot 'artifacts\kernel-build') ('pstore-' + $stamp)
    New-Item -ItemType Directory -Force -Path $pstoreDir | Out-Null
    foreach ($name in @('console-ramoops-0', 'dmesg-ramoops-0', 'pmsg-ramoops-0')) {
        $remote = "/data/local/tmp/diag-$stamp-$name"
        $local = Join-Path $pstoreDir $name
        # The rescue restores stock boot_b, so Magisk su may no longer exist.
        # Try shell-readable pstore first, then fall back to su on rooted boots.
        Sh "cat /sys/fs/pstore/$name > $remote 2>/dev/null" | Out-Null
        $remoteSize = Sh "wc -c < $remote 2>/dev/null"
        if ($remoteSize -notmatch '^\s*[1-9][0-9]*\s*$') {
            Sh ("su -c 'cat /sys/fs/pstore/$name > $remote 2>/dev/null'") | Out-Null
        }
        $pull = (& $Adb pull $remote $local 2>&1 | Out-String).Trim()
        if (Test-Path $local) {
            $size = (Get-Item $local).Length
            Log "pstore capture  : $name ($size bytes) -> $local"
            if ($size -gt 0) { $pstoreCaptured = $true }
            Sh "rm -f $remote" | Out-Null
        } else {
            Log "pstore missing : $name ($pull)"
        }
    }
    if ($CheckpointLabel) {
        $needle = "DIAG: CHECKPOINT reached: $CheckpointLabel"
        foreach ($name in @('console-ramoops-0', 'dmesg-ramoops-0', 'pmsg-ramoops-0')) {
            $local = Join-Path $pstoreDir $name
            if ((Test-Path $local) -and
                (Select-String -Path $local -SimpleMatch -Pattern $needle -Quiet `
                    -ErrorAction SilentlyContinue)) {
                $checkpointCaptured = $true
                break
            }
        }
        Log ("checkpoint breadcrumb captured: " +
             $(if ($checkpointCaptured) { 'YES' } else { 'NO' }) +
             " (absence can mean the checkpoint preceded ramoops initialization)")
    }
    Log ("nonempty pstore record captured: " +
         $(if ($pstoreCaptured) { 'YES' } else { 'NO' }))
}
Log "post-reset state:"
$postUid = Sh "su -c 'id -u'"
if ($postUid -eq '0') {
    Log (Sh "su -c 'dd if=/dev/block/by-name/misc bs=1 skip=2048 count=32 2>/dev/null | od -An -tx1'")
} else {
    Log 'Magisk root unavailable after reset; rescue may have restored stock boot_b.'
}

$lines | Out-File -Append -Encoding utf8 $Out
Write-Host "appended to $Out"
if ($RequireReset -and $verdict -ne 'RESET') {
    throw "no reset/recovered-Android verdict; refusing to continue checkpoint workflow"
}
if ($RequireCheckpointBreadcrumb -and -not $checkpointCaptured) {
    throw "expected checkpoint breadcrumb was not found in captured pstore"
}
