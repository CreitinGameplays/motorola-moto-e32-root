param(
    [int]$WaitMinutes = 45,
    [int]$MaxAttempts = 20,
    [switch]$AllowPresent,
    # Nothing is written unless this switch is passed.
    [switch]$ConfirmWrite,
    [string]$FirmwareDir = $env:HAWAII_FIRMWARE_DIR,
    [string]$Fdl2Path = $env:HAWAII_FDL2,
    [string]$ReadDir = $env:HAWAII_READ_DIR
)

# BROM (CVE-2022-38694) factory reset: load FDL2 with the signature bypass,
# erase userdata and metadata, then reset. Boot partitions are NOT touched.
# Use only with explicit user confirmation; all recoverable data should be
# backed up first (see artifacts/pre-format-backup-20261128/).
$ErrorActionPreference = "Stop"
# Tools live outside the repo: set TOOLS (or the HAWAII_* vars) for your host.
$T = if ($env:TOOLS) { $env:TOOLS } else { Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) "tools" }
if (-not $FirmwareDir) { $FirmwareDir = Join-Path $T "firmware\hawaii_xt2227_fdl\withcboot" }
if (-not $Fdl2Path) { $Fdl2Path = Join-Path $T "firmware\hawaii_xt2227_fdl\candidate_fdl2_readonly.bin" }
if (-not $ReadDir) { $ReadDir = Join-Path $T "firmware\hawaii_xt2227_fdl\readback_write" }
# spd_dump runs with the firmware directory as CWD; always hand it an absolute
# image path (a relative repo path would silently fail to open).
$spdDir = $(if ($env:HAWAII_SPD_DIR) { $env:HAWAII_SPD_DIR } else { Join-Path $T "spd\spd_dump_LibUSB_Release" })
$spdCmd = $(Get-Command spd_dump -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source)
$exe = if ($spdCmd) { $spdCmd } else { Join-Path $spdDir "spd_dump.exe" }
if (-not (Test-Path -LiteralPath $exe)) { throw "spd_dump not found at $exe - put it on PATH or set HAWAII_SPD_DIR / TOOLS." }
$payload = Join-Path $FirmwareDir "custom_exec_no_verify_65015f08.bin"
$fdl1 = Join-Path $FirmwareDir "fdl1-dl.bin"

$expected = @{
    $payload = "32D8B796FF484C168D7FC63D9ED75D056D0833B55C7D65FBDAF2C548474F3C62"
    $fdl1 = "153F3A33074D6EE9AE22EBD9580ADDCBBA6970B45C5D6A6E6D5B23723C259C15"
    (Join-Path $FirmwareDir "fdl2-dl.bin") = "499F75FBC911CFFD8E44ED8E8F23F83C8090F677F79E3885FFD011FDCBA2F6BF"
    $Fdl2Path = "06ED520CB4B273782649B1481BC3860DB790BFFAC1594A6DC8180882A61D29C2"
}
foreach ($path in $expected.Keys) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Required file missing: $path" }
    $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    if ($actual -ne $expected[$path]) { throw "Hash mismatch for $path ($actual)" }
}
if (-not (Test-Path -LiteralPath $exe)) { throw "spd_dump missing: $exe" }

$preDir = Join-Path $ReadDir "boot_b_pre"
$postDir = Join-Path $ReadDir "boot_b_post"
New-Item -ItemType Directory -Force -Path $preDir, $postDir | Out-Null
$log = Join-Path $ReadDir "brom_factory_reset.log"

function Write-Log {
    param([string]$Text)
    $Text | Out-File -Append -Encoding utf8 $log
    Write-Host $Text
}
function NodePresent {
    return [bool](Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like "*VID_1782&PID_4D00*" -or $_.InstanceId -like "*VID_0000&PID_0002*" })
}
function RealBromPresent {
    return [bool](Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like "*VID_1782&PID_4D00*" -and $_.Status -eq "OK" })
}

Write-Log "=== start $(Get-Date -Format o) === (FACTORY RESET)"
Write-Log "All inputs passed SHA-256 verification. Factory reset via BROM."
Write-Log "Rollback dump will be saved to $preDir\boot_b.bin"

if (-not $ConfirmWrite) {
    Write-Log "DRY RUN (no -ConfirmWrite). Planned: exec_addr, fdl1, fdl2, exec, partition list, erase userdata, erase metadata, reset"
    Write-Log "=== end $(Get-Date -Format o) ==="
    return
}

$sequence = @(
    "exec_addr 0x65015f08",
    "fdl $fdl1 0x65000800",
    "fdl $Fdl2Path 0x9efffe00",
    "exec",
    "path $ReadDir",
    "p",
    "e userdata",
    "e metadata",
    "p",
    "reset"
) -join " "
$argv = @("--wait", "30") + @($sequence -split '\s+')

function Invoke-Attempt {
    param([int]$Number)
    foreach ($f in @((Join-Path $preDir "boot_b.bin"), (Join-Path $postDir "boot_b.bin"))) {
        if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force }
    }
    Write-Log ("--- attempt {0} at {1} ---" -f $Number, (Get-Date -Format o))
    $oldPreference = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    Push-Location -LiteralPath $FirmwareDir
    try {
        $output = & $exe @argv 2>&1 | ForEach-Object { "$_" }
        $exitCode = $LASTEXITCODE
    } finally {
        Pop-Location
        $ErrorActionPreference = $oldPreference
    }
    foreach ($line in $output) { Write-Log $line }
    Write-Log "spd_dump exit code: $exitCode"
    $text = ($output -join "`n")
    if ($text -match 'does not exist' -or $text -match 'current exec_addr is 0x0') {
        throw "exec_addr payload was not found; CVE-2022-38694 bypass did not run"
    }
    return [pscustomobject]@{
        Fdl2Reached = ($text -match 'FDL2')
        Wrote       = ($text -match 'Write Part Done' -or $text -match 'Force Write')
        ExitCode    = $exitCode
    }
}

$attempt = 0
$result = $null
while ($true) {
    $attempt++
    if ($attempt -eq 1 -and $AllowPresent) {
        Write-Log "AllowPresent: trying the node that is already enumerated."
        $until = (Get-Date).AddMinutes($WaitMinutes)
        while ((-not (RealBromPresent)) -and ((Get-Date) -lt $until)) { Start-Sleep -Milliseconds 150 }
        if (-not (RealBromPresent)) { throw "No node present within $WaitMinutes minutes." }
    } else {
        if (NodePresent) {
            Write-Log "Waiting for the current USB node to disappear."
            $until = (Get-Date).AddMinutes($WaitMinutes)
            while ((NodePresent) -and ((Get-Date) -lt $until)) { Start-Sleep -Milliseconds 200 }
        }
        Write-Log "Waiting for a fresh 1782:4D00 BootROM (Power + Vol Down + cable)."
        $until = (Get-Date).AddMinutes($WaitMinutes)
        while ((-not (RealBromPresent)) -and ((Get-Date) -lt $until)) { Start-Sleep -Milliseconds 100 }
        if (-not (RealBromPresent)) { Write-Log "No fresh BootROM within $WaitMinutes min."; break }
        Write-Log "Fresh BootROM at $(Get-Date -Format o)."
    }

    $result = Invoke-Attempt -Number $attempt
    if ($result.Fdl2Reached) { break }
    Write-Log "Attempt did not reach FDL2; retrying on the next fresh window."
    if (($MaxAttempts -gt 0) -and ($attempt -ge $MaxAttempts)) { Write-Log "MaxAttempts reached."; break }
}

Write-Log "=== end $(Get-Date -Format o) ==="
