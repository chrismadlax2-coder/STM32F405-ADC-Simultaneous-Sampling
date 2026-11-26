param(
    [string]$FirmwarePath = "$PSScriptRoot\..\build\Debug\weact_stm32f405_led.hex",
    [string]$Device = "STM32F405RG",
    [int]$SpeedKHz = 400
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $FirmwarePath)) {
    Write-Error "Firmware file not found: $FirmwarePath. Please build the project first."
    exit 1
}

$ResolvedFirmware = (Resolve-Path $FirmwarePath).Path

# Find JLink.exe
$JLinkExe = $null
$cmd = Get-Command "JLink.exe" -ErrorAction SilentlyContinue
if ($cmd) {
    $JLinkExe = $cmd.Source
} else {
    $candidates = @(
        "C:\Program Files\SEGGER\JLink*\JLink.exe",
        "C:\Program Files (x86)\SEGGER\JLink*\JLink.exe"
    )
    foreach ($pattern in $candidates) {
        $found = Get-Item $pattern -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -First 1
        if ($found) {
            $JLinkExe = $found.FullName
            break
        }
    }
}

if (-not $JLinkExe) {
    Write-Error @"
SEGGER J-Link Commander (JLink.exe) not found!
Please install SEGGER J-Link Software and Documentation Pack from:
  https://www.segger.com/downloads/jlink/
(This also installs the required J-Link USB driver for Windows.)
"@
    exit 1
}

Write-Host "Using J-Link: $JLinkExe" -ForegroundColor Cyan
Write-Host "Flashing:     $ResolvedFirmware" -ForegroundColor Cyan
Write-Host "Target:       $Device (SWD @ ${SpeedKHz} kHz)" -ForegroundColor Cyan

$TempScript = [System.IO.Path]::GetTempFileName()
$JLinkScript = @"
si SWD
speed $SpeedKHz
device $Device
connect
h
loadfile "$ResolvedFirmware"
r
g
qc
"@

try {
    Set-Content -Path $TempScript -Value $JLinkScript -Encoding ASCII
    & $JLinkExe -NoGui 1 -ExitOnError 1 -CommandFile $TempScript
    if ($LASTEXITCODE -ne 0) {
        Write-Error "J-Link flashing failed with exit code $LASTEXITCODE"
        exit $LASTEXITCODE
    }
    Write-Host "`nFlash & Verify succeeded! LED (PB2) should now be blinking." -ForegroundColor Green
} finally {
    Remove-Item -Path $TempScript -Force -ErrorAction SilentlyContinue
}
