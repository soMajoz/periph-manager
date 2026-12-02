param(
    [string]$ExpectedChipId
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$root = Split-Path -Parent $PSScriptRoot
$payload = Join-Path $PSScriptRoot "provisioner_payload"
$release = Join-Path $root "release\2026-09-18"
$dist = Join-Path $root "release\2026-09-18"

if (Test-Path -LiteralPath $payload) {
    Remove-Item -LiteralPath $payload -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $payload | Out-Null

$files = @(
    "bootloader.bin",
    "partition-table.bin",
    "ota_data_initial.bin",
    "esp32s3_controller.bin",
    "spiffs.bin",
    "rp2040_mouse_bridge.uf2"
)
foreach ($name in $files) {
    Copy-Item -LiteralPath (Join-Path $release $name) -Destination (Join-Path $payload $name)
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "provisioner_public_key.pem") `
    -Destination (Join-Path $payload "report_public_key.pem")

$manifestArgs = @("--generate-manifest", $payload)
if ($ExpectedChipId) {
    $manifestArgs += @("--expected-chip-id", $ExpectedChipId)
}
python (Join-Path $PSScriptRoot "provisioner.py") @manifestArgs

pyinstaller --noconfirm --clean --onefile --windowed `
    --name PeriphProvisioner `
    --add-data "$payload;payload" `
    (Join-Path $PSScriptRoot "provisioner.py")

Copy-Item -LiteralPath (Join-Path $root "dist\PeriphProvisioner.exe") `
    -Destination (Join-Path $dist "PeriphProvisioner.exe") -Force

Write-Host "Created $dist\PeriphProvisioner.exe"
