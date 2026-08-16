param(
    [string]$ComPort = 'COM11',
    [string]$RawInputTarget = 'VID_046D&PID_C08B&MI_00',
    [ValidateRange(5, 180)]
    [int]$Seconds = 60,
    [string]$OutputDirectory = ''
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $OutputDirectory = Join-Path (Get-Location) "debug-recoil-$stamp"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null

$rawLog = Join-Path $OutputDirectory 'windows-raw-input.csv'
$rawConsole = Join-Path $OutputDirectory 'windows-raw-input-console.log'
$rawError = Join-Path $OutputDirectory 'windows-raw-input-error.log'
$traceLog = Join-Path $OutputDirectory 'controller-trace.log'
$metaLog = Join-Path $OutputDirectory 'session.txt'

$serial = $null
$rawProcess = $null

function Read-AvailableSerialLines([int]$Milliseconds) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($Milliseconds)
    $lines = New-Object System.Collections.Generic.List[string]
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            while ($serial.BytesToRead -gt 0) {
                $line = $serial.ReadLine()
                if ($null -ne $line) { $lines.Add($line.Trim()) }
            }
        } catch [TimeoutException] {
        }
        Start-Sleep -Milliseconds 20
    }
    return $lines
}

function Send-SerialCommand([string]$Command, [int]$WaitMilliseconds = 1200) {
    $serial.Write($Command + "`n")
    $lines = Read-AvailableSerialLines $WaitMilliseconds
    foreach ($line in $lines) {
        if ($line.StartsWith('PM1 ')) { Write-Host "  $line" }
    }
    return $lines
}

try {
    $serial = [System.IO.Ports.SerialPort]::new(
        $ComPort, 115200, [System.IO.Ports.Parity]::None, 8,
        [System.IO.Ports.StopBits]::One)
    $serial.DtrEnable = $false
    $serial.RtsEnable = $false
    $serial.ReadTimeout = 100
    $serial.WriteTimeout = 1000
    $serial.Open()

    # Opening the ESP32 COM port resets it on this board.  Wait for USB host,
    # LittleFS and the profile runtime before enabling the trace.
    Write-Host "Waiting for ESP32 startup on $ComPort..." -ForegroundColor Cyan
    Start-Sleep -Seconds 12
    $serial.DiscardInBuffer()

    Write-Host 'Enable controller trace (TR ON).' -ForegroundColor Cyan
    $onLines = Send-SerialCommand 'TR ON' 1500
    if (-not ($onLines | Where-Object { $_ -eq 'PM1 TRACE OK enabled=1' })) {
        throw 'ESP32 did not confirm TR ON. Check the COM port and close any program that already owns it.'
    }

    # MOUSE_PROBE uses WinForms/NativeWindow. Prefer the Windows PowerShell
    # host when present; pwsh 7 may not ship System.Windows.Forms.Primitives.
    $powershellExe = (Get-Command powershell -ErrorAction SilentlyContinue).Source
    if ([string]::IsNullOrWhiteSpace($powershellExe)) {
        $powershellExe = (Get-Command pwsh -ErrorAction Stop).Source
    }
    $probeScript = Join-Path $PSScriptRoot 'MOUSE_PROBE.ps1'
    $probeArgs = @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $probeScript,
        '-RawInput', '-RawInputTarget', $RawInputTarget,
        '-LogPath', $rawLog, '-Seconds', $Seconds,
        '-UntilComboReleased'
    )
    Write-Host "Waiting for RMB+LMB, then capturing until both buttons are released (safety timeout: $Seconds seconds). Filter: $RawInputTarget" -ForegroundColor Green
    Write-Host 'Release both buttons before starting; hold RMB+LMB for one short, repeatable Rust spray, then release both.' -ForegroundColor Yellow
    $startParameters = @{
        FilePath = $powershellExe
        ArgumentList = $probeArgs
        RedirectStandardOutput = $rawConsole
        RedirectStandardError = $rawError
        PassThru = $true
        WindowStyle = 'Hidden'
    }
    $rawProcess = Start-Process @startParameters
    $rawProcess.WaitForExit()

    Write-Host 'Stopping trace and downloading calculated points.' -ForegroundColor Cyan
    [void](Send-SerialCommand 'TR OFF' 1000)
    $serial.Write("TR DUMP`n")
    $dump = New-Object System.Collections.Generic.List[string]
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            while ($serial.BytesToRead -gt 0) {
                $line = $serial.ReadLine().Trim()
                if ($line.StartsWith('PM1 TRACE')) {
                    $dump.Add($line)
                    if ($line -eq 'PM1 TRACE END') { break }
                }
            }
        } catch [TimeoutException] {
        }
        if ($dump.Count -gt 0 -and $dump[$dump.Count - 1] -eq 'PM1 TRACE END') { break }
        Start-Sleep -Milliseconds 20
    }
    $dump | Set-Content -LiteralPath $traceLog -Encoding UTF8

    @(
        "created_local=$([DateTime]::Now.ToString('o'))"
        "com_port=$ComPort"
        "raw_input_target=$RawInputTarget"
        "seconds=$Seconds"
        "capture_window=RMB+LMB down through both buttons released"
        "windows_raw_input=$rawLog"
        "controller_trace=$traceLog"
    ) | Set-Content -LiteralPath $metaLog -Encoding UTF8

    Write-Host "Completed. Results: $OutputDirectory" -ForegroundColor Green
    $summary = $dump | Where-Object { $_ -like 'PM1 TRACE BEGIN*' }
    if ($summary) { Write-Host $summary }
    if (-not ($dump -contains 'PM1 TRACE END')) {
        Write-Warning 'Controller did not finish TRACE DUMP; the file contains the partial response received.'
    }
} finally {
    if ($null -ne $rawProcess -and -not $rawProcess.HasExited) {
        Stop-Process -Id $rawProcess.Id -Force -ErrorAction SilentlyContinue
    }
    if ($null -ne $serial) {
        if ($serial.IsOpen) { $serial.Close() }
        $serial.Dispose()
    }
}
