# Send one command to the 7.1 hybrid init's root shell on the CDC-ACM console.
# The port is found by PnP VID/PID (COM number is not hard-coded).
# Example: powershell -File scripts/host/com6_cmd.ps1 -Cmd "getprop sys.boot_completed"
param(
  [string]$Cmd = "id",
  [int]$WaitMs = 1500,
  [string]$VidPid = 'VID_0525&PID_A4A4|VID_18D1&PID_4EE8'
)

$port = Get-PnpDevice -Class Ports -ErrorAction SilentlyContinue | Where-Object {
  $_.InstanceId -match $VidPid
} | Select-Object -First 1
if (-not $port) { Write-Output "NO_PORT"; exit 1 }

$friendly = (Get-PnpDeviceProperty -InstanceId $port.InstanceId -KeyName 'DEVPKEY_Device_FriendlyName' -ErrorAction SilentlyContinue).Data
if (-not $friendly -or $friendly -notmatch '(COM\d+)') { Write-Output "NO_NAME"; exit 1 }
$name = $Matches[1]

$sp = [System.IO.Ports.SerialPort]::new($name, 115200)
$sp.ReadTimeout = 1000
$sp.WriteTimeout = 1000
try {
  $sp.Open()
  Start-Sleep -Milliseconds 200
  $sp.DiscardInBuffer()
  $sp.WriteLine($Cmd)
  Start-Sleep -Milliseconds $WaitMs
  $buf = ""
  try { while ($sp.BytesToRead -gt 0) { $buf += $sp.ReadExisting(); Start-Sleep -Milliseconds 50 } } catch {}
  # Drop the kmsg relay's own traffic so only the interactive shell remains.
  $buf -split "`r?`n" | Where-Object {
    $_.Trim() -ne '' -and $_ -notmatch '^\d{1,2},\d+,' -and
    $_ -notmatch '-;' -and $_ -notmatch 'read descriptors' -and
    $_ -notmatch 'unused DT entry' -and $_ -notmatch 'WARNING: linker'
  } | ForEach-Object { Write-Output $_ }
} catch { Write-Output ("ERR " + $_.Exception.Message) } finally { $sp.Close(); $sp.Dispose() }
