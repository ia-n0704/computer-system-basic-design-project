# ESP32 serial monitor (stop with Ctrl+C)
# usage: powershell -ExecutionPolicy Bypass -File serial_monitor.ps1 [-Port COM3] [-Baud 921600]
param([string]$Port = "COM3", [int]$Baud = 921600)

$p = New-Object System.IO.Ports.SerialPort $Port, $Baud
$p.DtrEnable = $true
$p.RtsEnable = $false
$p.ReadTimeout = 200
try {
    $p.Open()
    Write-Host "[$Port @ $Baud] connected. Ctrl+C to quit." -ForegroundColor Cyan
    while ($true) {
        $s = $p.ReadExisting()
        if ($s) { [Console]::Write($s) }
        Start-Sleep -Milliseconds 20
    }
}
catch {
    Write-Host "error: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host "Another program (e.g. Arduino IDE Serial Monitor, upload) may already be using $Port."
}
finally {
    if ($p.IsOpen) { $p.Close() }
}
