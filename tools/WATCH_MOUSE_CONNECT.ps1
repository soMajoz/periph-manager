param(
    [ValidateRange(10, 180)]
    [int]$Seconds = 90
)

$ErrorActionPreference = 'Stop'
$subscription = Register-WmiEvent -Query "SELECT * FROM __InstanceCreationEvent WITHIN 1 WHERE TargetInstance ISA 'Win32_PnPEntity'" -SourceIdentifier 'PeriphMouseProbeArrival'

try {
    Write-Output "Mouse connection watcher started. Waiting $Seconds seconds."
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        $event = Wait-Event -SourceIdentifier 'PeriphMouseProbeArrival' -Timeout 1
        if ($null -eq $event) { continue }
        try {
            $device = $event.SourceEventArgs.NewEvent.TargetInstance
            if ($device.DeviceID -notmatch '^(USB|HID)\\') { continue }
            $isMouse = $device.Name -match '(?i)mouse|мыш' -or $device.DeviceID -match '(?i)&MI_00'
            $label = if ($isMouse) { 'MOUSE-CANDIDATE' } else { 'RELATED-HID' }
            Write-Output ("[{0:HH:mm:ss}] {1}: {2} | {3}" -f (Get-Date), $label, $device.Name, $device.DeviceID)
        } finally {
            Remove-Event -EventIdentifier $event.EventIdentifier -ErrorAction SilentlyContinue
        }
    }
    Write-Output 'Watcher finished.'
} finally {
    Unregister-Event -SourceIdentifier 'PeriphMouseProbeArrival' -ErrorAction SilentlyContinue
    Get-Job | Remove-Job -Force -ErrorAction SilentlyContinue
}
