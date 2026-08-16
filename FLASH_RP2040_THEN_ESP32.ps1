[CmdletBinding()]
param(
    [string]$EspPort,
    [ValidateRange(100, 5000)]
    [int]$PollMilliseconds = 500,
    [ValidateRange(0, 86400)]
    [int]$TimeoutSeconds = 0,
    [switch]$SkipEspFlash,
    [switch]$AllowUnverifiedEspPort
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$projectRoot = $PSScriptRoot
$rpUf2Path = Join-Path $projectRoot 'firmware\rp2040_mouse_bridge\build\rp2040_mouse_bridge.uf2'
$espProjectPath = Join-Path $projectRoot 'firmware\esp32s3_controller'
$idfExportPath = 'C:\Espressif\esp-idf-v5.5.5\export.ps1'
$expectedEspVidPid = 'VID_1A86&PID_55D3'

function Write-Step {
    param([Parameter(Mandatory)][string]$Message)

    $stamp = Get-Date -Format 'HH:mm:ss'
    Write-Host "[$stamp] $Message"
}

function Get-ConnectedComDevices {
    $devices = @(Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction Stop | Where-Object {
        $_.Name -match '\(COM\d+\)' -or $_.Name -match '^COM\d+$'
    })

    $result = foreach ($device in $devices) {
        $match = [regex]::Match([string]$device.Name, 'COM\d+', 'IgnoreCase')
        if ($match.Success) {
            [pscustomobject]@{
                Port        = $match.Value.ToUpperInvariant()
                Name        = [string]$device.Name
                PnpDeviceId = [string]$device.PNPDeviceID
            }
        }
    }

    @($result | Sort-Object -Property Port -Unique)
}

function Resolve-EspComPort {
    param(
        [string]$RequestedPort,
        [switch]$AllowUnverified
    )

    $connected = @(Get-ConnectedComDevices)

    if ($RequestedPort) {
        $normalized = $RequestedPort.Trim().ToUpperInvariant()
        if ($normalized -notmatch '^COM\d+$') {
            throw "Некорректный COM-порт '$RequestedPort'. Пример: COM11."
        }

        $selected = @($connected | Where-Object Port -eq $normalized)
        if ($selected.Count -ne 1) {
            $available = @($connected.Port) -join ', '
            if (-not $available) { $available = 'нет' }
            throw "Порт $normalized сейчас не найден. Доступные COM-порты: $available."
        }

        if (-not $AllowUnverified -and $selected[0].PnpDeviceId -notlike "*$expectedEspVidPid*") {
            throw "Порт $normalized не похож на ESP32-S3 через CH343 ($expectedEspVidPid): $($selected[0].Name). Для осознанного обхода проверки укажите -AllowUnverifiedEspPort."
        }

        return $normalized
    }

    $espCandidates = @($connected | Where-Object PnpDeviceId -like "*$expectedEspVidPid*")
    if ($espCandidates.Count -eq 1) {
        return $espCandidates[0].Port
    }

    if ($espCandidates.Count -gt 1) {
        throw "Найдено несколько ESP COM-портов: $($espCandidates.Port -join ', '). Укажите нужный через -EspPort."
    }

    $available = @($connected | ForEach-Object { "$($_.Port) — $($_.Name)" }) -join '; '
    if (-not $available) { $available = 'нет' }
    throw "ESP32-S3 через CH343 ($expectedEspVidPid) не найден. Доступные COM-устройства: $available."
}

function Get-BootselVolumes {
    @(
        Get-CimInstance -ClassName Win32_LogicalDisk -Filter "VolumeName='RPI-RP2'" -ErrorAction Stop |
            Where-Object { $_.DeviceID -match '^[A-Z]:$' }
    )
}

if (-not (Test-Path -LiteralPath $rpUf2Path -PathType Leaf)) {
    throw "Не найден UF2-файл: $rpUf2Path"
}

$uf2Info = Get-Item -LiteralPath $rpUf2Path
if ($uf2Info.Length -le 0) {
    throw "UF2-файл пуст: $rpUf2Path"
}

if (-not $SkipEspFlash) {
    if (-not (Test-Path -LiteralPath $espProjectPath -PathType Container)) {
        throw "Не найден проект ESP32-S3: $espProjectPath"
    }
    if (-not (Test-Path -LiteralPath $idfExportPath -PathType Leaf)) {
        throw "Не найден ESP-IDF: $idfExportPath"
    }

    $resolvedEspPort = Resolve-EspComPort -RequestedPort $EspPort -AllowUnverified:$AllowUnverifiedEspPort
    Write-Step "ESP32-S3 найден на $resolvedEspPort."
}

$uf2Hash = (Get-FileHash -LiteralPath $rpUf2Path -Algorithm SHA256).Hash
Write-Step "UF2 готов: $($uf2Info.Name), $($uf2Info.Length) байт, SHA256 $uf2Hash"
Write-Step 'Ожидаю единственный том BOOTSEL с меткой RPI-RP2...'

$stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
$bootselVolume = $null

while ($null -eq $bootselVolume) {
    $volumes = @(Get-BootselVolumes)
    if ($volumes.Count -gt 1) {
        throw "Найдено несколько томов RPI-RP2: $($volumes.DeviceID -join ', '). Оставьте подключённой только нужную плату."
    }

    if ($volumes.Count -eq 1) {
        $bootselVolume = $volumes[0]
        break
    }

    if ($TimeoutSeconds -gt 0 -and $stopwatch.Elapsed.TotalSeconds -ge $TimeoutSeconds) {
        throw "BOOTSEL (RPI-RP2) не появился за $TimeoutSeconds секунд."
    }

    $elapsedText = '{0:hh\:mm\:ss}' -f $stopwatch.Elapsed
    Write-Progress -Id 1 -Activity 'Ожидание RP2040 BOOTSEL' -Status "Прошло $elapsedText. Переведите плату в BOOTSEL..."
    Start-Sleep -Milliseconds $PollMilliseconds
}

Write-Progress -Id 1 -Activity 'Ожидание RP2040 BOOTSEL' -Completed

$bootDeviceId = [string]$bootselVolume.DeviceID
$bootRoot = "$bootDeviceId\"
$resolvedBootRoot = [System.IO.Path]::GetFullPath($bootRoot)
if ($resolvedBootRoot -notmatch '^[A-Z]:\\$') {
    throw "Отказ от копирования: неожиданно разрешённый путь BOOTSEL '$resolvedBootRoot'."
}

$confirmedVolume = @(
    Get-CimInstance -ClassName Win32_LogicalDisk -Filter "DeviceID='$bootDeviceId'" -ErrorAction Stop |
        Where-Object VolumeName -eq 'RPI-RP2'
)
if ($confirmedVolume.Count -ne 1) {
    throw "Том $bootDeviceId исчез или больше не имеет метку RPI-RP2."
}

$destinationUf2 = Join-Path $resolvedBootRoot $uf2Info.Name
Write-Step "BOOTSEL найден: $bootDeviceId (RPI-RP2). Копирую UF2..."
Copy-Item -LiteralPath $rpUf2Path -Destination $destinationUf2 -Force
Write-Step 'UF2 передан загрузчику RP2040.'

$unmountDeadline = [DateTime]::UtcNow.AddSeconds(20)
while ([DateTime]::UtcNow -lt $unmountDeadline) {
    $stillMounted = @(Get-BootselVolumes | Where-Object DeviceID -eq $bootDeviceId)
    if ($stillMounted.Count -eq 0) {
        break
    }
    Start-Sleep -Milliseconds 250
}

if (@(Get-BootselVolumes | Where-Object DeviceID -eq $bootDeviceId).Count -gt 0) {
    Write-Warning "Том $bootDeviceId всё ещё подключён через 20 секунд. UF2 скопирован, но автоматическая перезагрузка RP2040 не подтверждена."
} else {
    Write-Step 'RP2040 принял UF2 и вышел из BOOTSEL.'
}

if ($SkipEspFlash) {
    Write-Step 'Прошивка ESP32-S3 пропущена по параметру -SkipEspFlash.'
    exit 0
}

Write-Step "Подготавливаю ESP-IDF и прошиваю ESP32-S3 на $resolvedEspPort..."
& $idfExportPath
if (-not $?) {
    throw 'Не удалось подготовить окружение ESP-IDF.'
}

$idfCommand = Get-Command idf.py -ErrorAction Stop
& $idfCommand.Source -C $espProjectPath -p $resolvedEspPort flash
if ($LASTEXITCODE -ne 0) {
    throw "Прошивка ESP32-S3 завершилась с кодом $LASTEXITCODE. Проверьте, не занят ли $resolvedEspPort другим приложением."
}

Write-Step 'Готово: сначала прошит RP2040, затем ESP32-S3.'
