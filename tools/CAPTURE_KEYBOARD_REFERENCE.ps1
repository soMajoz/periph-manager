<#
.SYNOPSIS
Captures a reference Windows USB/HID session for a physical keyboard.

.DESCRIPTION
Starts USBPcap on every root hub before the keyboard is connected, records the
enumeration, waits for a newly connected USB VID/PID (or an explicitly supplied
VID/PID), collects Windows PnP properties, and guides the operator through four
timed phases: idle, typing, lock-key toggling, and typing while toggling lock
keys.  It preserves raw PCAP data, a target-only verbose decode, and a JSON
timeline so firmware behaviour can be compared with Windows exactly.

Run this script from an elevated PowerShell.  Wireshark and its USBPcap optional
component must already be installed.  The script never installs drivers.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\tools\CAPTURE_KEYBOARD_REFERENCE.ps1

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\tools\CAPTURE_KEYBOARD_REFERENCE.ps1 -Vid 09DA -ProductId FA10
#>

[CmdletBinding()]
param(
    [ValidatePattern('^[0-9A-Fa-f]{4}$')]
    [string]$Vid,

    [ValidatePattern('^[0-9A-Fa-f]{4}$')]
    [string]$ProductId,

    [ValidateRange(15, 900)]
    [int]$ConnectionTimeoutSeconds = 180,

    [ValidateRange(2, 60)]
    [int]$IdleSeconds = 5,

    [ValidateRange(5, 120)]
    [int]$TypingSeconds = 12,

    [ValidateRange(5, 120)]
    [int]$LockKeysSeconds = 12,

    [ValidateRange(5, 120)]
    [int]$CombinedSeconds = 20,

    [string]$OutputDirectory
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $scriptDirectory = Split-Path -Parent $MyInvocation.MyCommand.Path
    $OutputDirectory = Join-Path $scriptDirectory '..\captures\keyboard-reference'
}

if (($Vid -and -not $ProductId) -or ($ProductId -and -not $Vid)) {
    throw 'Specify both -Vid and -ProductId, or omit both to detect a newly connected keyboard.'
}

function Resolve-FirstExecutable {
    param(
        [Parameter(Mandatory)] [string[]]$Candidates,
        [Parameter(Mandatory)] [string]$CommandName
    )

    $command = Get-Command $CommandName -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    foreach ($candidate in $Candidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    return $null
}

function Get-PresentUsbIdentities {
    $devices = Get-PnpDevice -PresentOnly -ErrorAction Stop |
        Where-Object { $_.InstanceId -match '^(USB|HID)\\VID_[0-9A-F]{4}&PID_[0-9A-F]{4}' }

    foreach ($device in $devices) {
        $match = [regex]::Match($device.InstanceId, 'VID_([0-9A-F]{4})&PID_([0-9A-F]{4})',
            [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
        if (-not $match.Success) { continue }
        [pscustomobject]@{
            Key          = ('{0}:{1}' -f $match.Groups[1].Value.ToUpperInvariant(), $match.Groups[2].Value.ToUpperInvariant())
            Vid          = $match.Groups[1].Value.ToUpperInvariant()
            Pid          = $match.Groups[2].Value.ToUpperInvariant()
            InstanceId   = $device.InstanceId
            FriendlyName = $device.FriendlyName
            Class        = $device.Class
            Status       = $device.Status
        }
    }
}

function Get-UsbPcapInterfaces {
    param([Parameter(Mandatory)] [string]$UsbPcapPath)

    $text = (& $UsbPcapPath --extcap-interfaces 2>&1 | Out-String)
    $matches = [regex]::Matches($text, 'value=(\\\\\.\\USBPcap[0-9]+)',
        [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
    @($matches | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
}

function Add-TimelineEvent {
    param(
        [Parameter(Mandatory)] [AllowEmptyCollection()] [System.Collections.Generic.List[object]]$Timeline,
        [Parameter(Mandatory)] [string]$Name,
        [hashtable]$Extra = @{}
    )

    $entry = [ordered]@{
        name       = $Name
        utc        = [DateTime]::UtcNow.ToString('o')
        epoch_ms   = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    }
    foreach ($key in $Extra.Keys) { $entry[$key] = $Extra[$key] }
    $Timeline.Add([pscustomobject]$entry)
}

function Invoke-TimedPhase {
    param(
        [Parameter(Mandatory)] [AllowEmptyCollection()] [System.Collections.Generic.List[object]]$Timeline,
        [Parameter(Mandatory)] [string]$Name,
        [Parameter(Mandatory)] [string]$Instruction,
        [Parameter(Mandatory)] [int]$Seconds
    )

    Write-Host ''
    Write-Host ("[{0}] {1}" -f $Name, $Instruction) -ForegroundColor Cyan
    Add-TimelineEvent -Timeline $Timeline -Name ("phase_{0}_start" -f $Name) -Extra @{ duration_seconds = $Seconds }
    try { [Console]::Beep(900, 150) } catch {}
    for ($remaining = $Seconds; $remaining -gt 0; $remaining--) {
        Write-Progress -Activity 'Keyboard USB reference capture' -Status $Instruction -SecondsRemaining $remaining
        Start-Sleep -Seconds 1
    }
    Write-Progress -Activity 'Keyboard USB reference capture' -Completed
    Add-TimelineEvent -Timeline $Timeline -Name ("phase_{0}_end" -f $Name)
    try { [Console]::Beep(1200, 150) } catch {}
}

$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'USBPcap requires an elevated terminal. Start PowerShell as Administrator and run this script again.'
}

$usbPcap = Resolve-FirstExecutable -CommandName 'USBPcapCMD.exe' -Candidates @(
    "$env:ProgramFiles\Wireshark\extcap\USBPcapCMD.exe",
    "$env:ProgramFiles\USBPcap\USBPcapCMD.exe",
    "${env:ProgramFiles(x86)}\USBPcap\USBPcapCMD.exe"
)
$tshark = Resolve-FirstExecutable -CommandName 'tshark.exe' -Candidates @(
    "$env:ProgramFiles\Wireshark\tshark.exe"
)
$mergecap = Resolve-FirstExecutable -CommandName 'mergecap.exe' -Candidates @(
    "$env:ProgramFiles\Wireshark\mergecap.exe"
)

if (-not $usbPcap -or -not $tshark -or -not $mergecap) {
    throw @'
Wireshark with the optional USBPcap component is required but was not found.
Install Wireshark, explicitly enable USBPcap in its installer, reboot if the
installer requests it, then rerun this script as Administrator.  The script
does not install a kernel filter driver automatically.
'@
}

$interfaces = @(Get-UsbPcapInterfaces -UsbPcapPath $usbPcap)
if ($interfaces.Count -eq 0) {
    throw 'USBPcap is installed but exposes no capture interfaces. A reboot may be required after driver installation.'
}

$timestamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$runDirectory = Join-Path ([IO.Path]::GetFullPath($OutputDirectory)) $timestamp
New-Item -ItemType Directory -Path $runDirectory -Force | Out-Null
$timeline = [System.Collections.Generic.List[object]]::new()
$captures = [System.Collections.Generic.List[string]]::new()
$captureProcesses = [System.Collections.Generic.List[System.Diagnostics.Process]]::new()

$baseline = @(Get-PresentUsbIdentities)
$baselineKeys = @{}
foreach ($identity in $baseline) { $baselineKeys[$identity.Key] = $true }

Write-Host ("Starting USBPcap on {0} root hub(s) before connection..." -f $interfaces.Count)
Add-TimelineEvent -Timeline $timeline -Name 'capture_start' -Extra @{ interfaces = $interfaces }

try {
    for ($index = 0; $index -lt $interfaces.Count; $index++) {
        $capturePath = Join-Path $runDirectory ("root-{0}.pcap" -f ($index + 1))
        $stdoutPath = Join-Path $runDirectory ("usbpcap-{0}.stdout.txt" -f ($index + 1))
        $stderrPath = Join-Path $runDirectory ("usbpcap-{0}.stderr.txt" -f ($index + 1))
        $process = Start-Process -FilePath $usbPcap -ArgumentList @(
            '-d', $interfaces[$index], '-A', '-o', $capturePath
        ) -PassThru -WindowStyle Hidden -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
        $captures.Add($capturePath)
        $captureProcesses.Add($process)
    }

    Start-Sleep -Milliseconds 800
    $failed = @($captureProcesses | Where-Object { $_.HasExited })
    if ($failed.Count -gt 0) {
        throw 'At least one USBPcap process exited immediately. Inspect usbpcap-*.stderr.txt in the run directory.'
    }

    Write-Host ''
    if ($Vid) {
        $targetKey = ('{0}:{1}' -f $Vid.ToUpperInvariant(), $ProductId.ToUpperInvariant())
        Write-Host ("Waiting up to {0}s for USB keyboard {1}. Connect it directly to Windows now." -f $ConnectionTimeoutSeconds, $targetKey) -ForegroundColor Yellow
    } else {
        Write-Host ("Waiting up to {0}s for a newly connected USB keyboard. Connect Bloody directly to Windows now." -f $ConnectionTimeoutSeconds) -ForegroundColor Yellow
    }

    $deadline = [DateTime]::UtcNow.AddSeconds($ConnectionTimeoutSeconds)
    $target = $null
    while ([DateTime]::UtcNow -lt $deadline -and -not $target) {
        $present = @(Get-PresentUsbIdentities)
        $groups = @($present | Group-Object Key)
        if ($Vid) {
            $candidate = $groups | Where-Object Name -EQ $targetKey | Select-Object -First 1
        } else {
            $candidate = $groups | Where-Object { -not $baselineKeys.ContainsKey($_.Name) } |
                Sort-Object Name | Select-Object -First 1
        }
        if ($candidate) {
            Start-Sleep -Seconds 2
            $stable = @(Get-PresentUsbIdentities | Where-Object Key -EQ $candidate.Name)
            if ($stable.Count -gt 0) {
                $target = $stable[0]
            }
        }
        if (-not $target) { Start-Sleep -Milliseconds 250 }
    }
    if (-not $target) {
        throw 'No matching newly connected USB device appeared before the timeout.'
    }

    $Vid = $target.Vid
    $ProductId = $target.Pid
    $targetKey = $target.Key
    Add-TimelineEvent -Timeline $timeline -Name 'target_detected' -Extra @{ vid = $Vid; pid = $ProductId; instance_id = $target.InstanceId }
    Write-Host ("Detected target VID:PID {0}:{1}. Capturing Windows HID behaviour." -f $Vid, $ProductId) -ForegroundColor Green

    $matchingDevices = @(Get-PnpDevice -PresentOnly | Where-Object {
        $_.InstanceId -match ("VID_{0}&PID_{1}" -f $Vid, $ProductId)
    })
    $deviceDetails = foreach ($device in $matchingDevices) {
        $properties = @(Get-PnpDeviceProperty -InstanceId $device.InstanceId -ErrorAction SilentlyContinue |
            Select-Object KeyName, Type, Data)
        [pscustomobject]@{
            instance_id   = $device.InstanceId
            friendly_name = $device.FriendlyName
            class         = $device.Class
            status        = $device.Status
            problem       = $device.Problem
            properties    = $properties
        }
    }
    $deviceDetails | ConvertTo-Json -Depth 8 |
        Set-Content -LiteralPath (Join-Path $runDirectory 'windows-pnp.json') -Encoding UTF8

    Invoke-TimedPhase -Timeline $timeline -Name 'idle' `
        -Instruction 'Do not touch the Bloody keyboard.' -Seconds $IdleSeconds
    Invoke-TimedPhase -Timeline $timeline -Name 'typing' `
        -Instruction 'Type continuously on Bloody, but do not press Num/Caps/Scroll Lock.' -Seconds $TypingSeconds
    Invoke-TimedPhase -Timeline $timeline -Name 'lock_keys' `
        -Instruction 'Repeatedly toggle Num Lock, Caps Lock and Scroll Lock; do not type other keys.' -Seconds $LockKeysSeconds
    Invoke-TimedPhase -Timeline $timeline -Name 'combined' `
        -Instruction 'Type continuously while repeatedly toggling Num/Caps/Scroll Lock.' -Seconds $CombinedSeconds
    Invoke-TimedPhase -Timeline $timeline -Name 'final_idle' `
        -Instruction 'Release every key and leave the keyboard untouched.' -Seconds $IdleSeconds
} finally {
    Add-TimelineEvent -Timeline $timeline -Name 'capture_stop'
    foreach ($process in $captureProcesses) {
        if (-not $process.HasExited) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            $process.WaitForExit(3000) | Out-Null
        }
    }
    $timeline | ConvertTo-Json -Depth 6 |
        Set-Content -LiteralPath (Join-Path $runDirectory 'timeline.json') -Encoding UTF8
}

$validCaptures = @($captures | Where-Object {
    (Test-Path -LiteralPath $_ -PathType Leaf) -and (Get-Item -LiteralPath $_).Length -gt 24
})
if ($validCaptures.Count -eq 0) {
    throw 'USBPcap produced no packet data. The raw process diagnostics remain in the run directory.'
}

$mergedCapture = Join-Path $runDirectory 'keyboard-windows-reference.pcapng'
& $mergecap -w $mergedCapture @validCaptures
if ($LASTEXITCODE -ne 0) { throw "mergecap failed with exit code $LASTEXITCODE" }

$addressRows = @(& $tshark -r $mergedCapture `
    -Y ("usb.idVendor == 0x{0} && usb.idProduct == 0x{1}" -f $Vid, $ProductId) `
    -T fields -e usb.bus_id -e usb.device_address 2>$null)
$addressPairs = @($addressRows | ForEach-Object {
    $parts = $_ -split "`t"
    if ($parts.Count -ge 2 -and $parts[0] -match '^\d+$' -and $parts[1] -match '^\d+$') {
        [pscustomobject]@{ Bus = $parts[0]; Address = $parts[1] }
    }
} | Sort-Object Bus, Address -Unique)

$targetDecode = Join-Path $runDirectory 'keyboard-target-verbose.txt'
if ($addressPairs.Count -gt 0) {
    $filter = ($addressPairs | ForEach-Object {
        '(usb.bus_id == {0} && usb.device_address == {1})' -f $_.Bus, $_.Address
    }) -join ' || '
    & $tshark -r $mergedCapture -Y $filter -V -x 2>&1 |
        Set-Content -LiteralPath $targetDecode -Encoding UTF8
} else {
    @(
        'TShark did not expose a VID/PID-to-address mapping.',
        'Use the raw PCAPNG and windows-pnp.json; enumeration is still captured.'
    ) | Set-Content -LiteralPath $targetDecode -Encoding UTF8
}

$manifest = [ordered]@{
    schema             = 1
    created_utc        = [DateTime]::UtcNow.ToString('o')
    target_vid         = $Vid
    target_pid         = $ProductId
    target_key         = $targetKey
    usbpcap_path       = $usbPcap
    tshark_path        = $tshark
    root_interfaces    = $interfaces
    raw_captures       = $validCaptures | ForEach-Object { [IO.Path]::GetFileName($_) }
    merged_capture     = [IO.Path]::GetFileName($mergedCapture)
    verbose_decode     = [IO.Path]::GetFileName($targetDecode)
    pnp_snapshot       = 'windows-pnp.json'
    timeline           = 'timeline.json'
}
$manifest | ConvertTo-Json -Depth 6 |
    Set-Content -LiteralPath (Join-Path $runDirectory 'manifest.json') -Encoding UTF8

Write-Host ''
Write-Host 'Reference capture completed:' -ForegroundColor Green
Write-Host $runDirectory
Write-Host 'Send the entire run directory for firmware analysis.'
