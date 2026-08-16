[CmdletBinding()]
param(
    [ValidateRange(3, 300)]
    [int]$DurationSeconds = 20,

    [ValidateRange(5, 600)]
    [int]$StartTimeoutSeconds = 60,

    [string]$OutputDirectory = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class PhysicalClickRecorderNative
{
    [DllImport("user32.dll")]
    public static extern short GetAsyncKeyState(int virtualKey);
}
'@

$vkLeftButton = 0x01
$vkStop = 0x79 # F10

function Test-KeyDown {
    param([Parameter(Mandatory)][int]$VirtualKey)
    return ([PhysicalClickRecorderNative]::GetAsyncKeyState($VirtualKey) -band 0x8000) -ne 0
}

function Get-Percentile {
    param(
        [Parameter(Mandatory)][double[]]$Values,
        [Parameter(Mandatory)][ValidateRange(0.0, 1.0)][double]$Percentile
    )

    if ($Values.Count -eq 0) { return [double]::NaN }
    $ordered = @($Values | Sort-Object)
    $index = [Math]::Min(
        $ordered.Count - 1,
        [Math]::Max(0, [Math]::Round(($ordered.Count - 1) * $Percentile))
    )
    return [double]$ordered[$index]
}

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $PSScriptRoot 'click-recordings'
}
$outputRoot = [System.IO.Path]::GetFullPath($OutputDirectory)
if (-not (Test-Path -LiteralPath $outputRoot -PathType Container)) {
    New-Item -ItemType Directory -Path $outputRoot -Force | Out-Null
}

Write-Host "Waiting for the first physical LMB press (timeout: $StartTimeoutSeconds s)."
Write-Host 'Do not hold RMB while recording if the firmware autoclicker is enabled.'
Write-Host 'Press F10 to cancel or to finish the recording early.'

$wait = [System.Diagnostics.Stopwatch]::StartNew()
$previousLeftDown = Test-KeyDown -VirtualKey $vkLeftButton
while ($true) {
    if (Test-KeyDown -VirtualKey $vkStop) {
        throw 'Recording cancelled with F10.'
    }

    $leftDown = Test-KeyDown -VirtualKey $vkLeftButton
    if ($leftDown -and -not $previousLeftDown) { break }
    $previousLeftDown = $leftDown

    if ($wait.Elapsed.TotalSeconds -ge $StartTimeoutSeconds) {
        throw "No LMB press was detected within $StartTimeoutSeconds seconds."
    }
    Start-Sleep -Milliseconds 1
}

$clock = [System.Diagnostics.Stopwatch]::StartNew()
$events = [System.Collections.Generic.List[object]]::new()
$pressTimes = [System.Collections.Generic.List[double]]::new()
$holdTimes = [System.Collections.Generic.List[double]]::new()
$lastPressMs = 0.0
$currentPressMs = 0.0
$leftDown = $true

$events.Add([pscustomobject]@{
    sequence = 1
    transition = 'press'
    elapsed_ms = 0.0
    interval_ms = $null
    hold_ms = $null
})
$pressTimes.Add(0.0)

Write-Host "Recording for $DurationSeconds seconds. Click naturally; F10 stops early."

while ($clock.Elapsed.TotalSeconds -lt $DurationSeconds) {
    if (Test-KeyDown -VirtualKey $vkStop) { break }

    $nextLeftDown = Test-KeyDown -VirtualKey $vkLeftButton
    if ($nextLeftDown -ne $leftDown) {
        $elapsedMs = [Math]::Round($clock.Elapsed.TotalMilliseconds, 3)
        if ($nextLeftDown) {
            $intervalMs = $elapsedMs - [double]$lastPressMs
            $lastPressMs = $elapsedMs
            $currentPressMs = $elapsedMs
            $pressTimes.Add($elapsedMs)
            $events.Add([pscustomobject]@{
                sequence = $pressTimes.Count
                transition = 'press'
                elapsed_ms = $elapsedMs
                interval_ms = [Math]::Round($intervalMs, 3)
                hold_ms = $null
            })
        } else {
            $holdMs = $elapsedMs - $currentPressMs
            $holdTimes.Add($holdMs)
            $events.Add([pscustomobject]@{
                sequence = $pressTimes.Count
                transition = 'release'
                elapsed_ms = $elapsedMs
                interval_ms = $null
                hold_ms = [Math]::Round($holdMs, 3)
            })
        }
        $leftDown = $nextLeftDown
    }
    Start-Sleep -Milliseconds 1
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$csvPath = Join-Path $outputRoot "physical-clicks-$stamp.csv"
$summaryPath = Join-Path $outputRoot "physical-clicks-$stamp-summary.txt"
$events | Export-Csv -LiteralPath $csvPath -NoTypeInformation -Encoding UTF8

$intervals = @(
    $events |
        Where-Object { $_.transition -eq 'press' -and $null -ne $_.interval_ms } |
        ForEach-Object { [double]$_.interval_ms }
)
$holds = @($holdTimes | ForEach-Object { [double]$_ })

$durationMs = [Math]::Max(1.0, $clock.Elapsed.TotalMilliseconds)
$clickCount = $pressTimes.Count
$cps = $clickCount / ($durationMs / 1000.0)
$summary = @(
    "clicks=$clickCount"
    "duration_ms=$([Math]::Round($durationMs, 3))"
    "average_cps=$([Math]::Round($cps, 3))"
    "interval_min_ms=$([Math]::Round((Get-Percentile -Values $intervals -Percentile 0.0), 3))"
    "interval_p10_ms=$([Math]::Round((Get-Percentile -Values $intervals -Percentile 0.1), 3))"
    "interval_median_ms=$([Math]::Round((Get-Percentile -Values $intervals -Percentile 0.5), 3))"
    "interval_p90_ms=$([Math]::Round((Get-Percentile -Values $intervals -Percentile 0.9), 3))"
    "interval_max_ms=$([Math]::Round((Get-Percentile -Values $intervals -Percentile 1.0), 3))"
    "hold_median_ms=$([Math]::Round((Get-Percentile -Values $holds -Percentile 0.5), 3))"
)
$summary | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host ''
$summary | ForEach-Object { Write-Host $_ }
Write-Host "CSV: $csvPath"
Write-Host "Summary: $summaryPath"
