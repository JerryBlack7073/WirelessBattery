# Builds dist\WirelessBattery-Setup-<version>.exe and dist\WirelessBattery-<version>-portable.zip.
# Needs: both Windows executables, MinGW-w64 (g++ and windres on PATH), and Inno Setup 6 or 7.
param([ValidatePattern('^[0-9][0-9A-Za-z.+-]*$')][string]$Version = "1.0.0")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root

# Bundled HeadsetControl: pinned release, verified against the SHA-256 GitHub publishes for it.
$hscVersion = "4.3.0"
$hscSha256  = "e371da043710ddb8fc70af77f2ccad1cd03f8c6f49ba423e08764ad7a94a3c40"
$hscDir = Join-Path $root "third_party\headsetcontrol"
$hscExe = Join-Path $hscDir "headsetcontrol.exe"
New-Item -ItemType Directory -Force $hscDir | Out-Null
if (-not (Test-Path $hscExe) -or (Get-FileHash $hscExe -Algorithm SHA256).Hash -ne $hscSha256) {
    Write-Host "Downloading HeadsetControl $hscVersion..."
    Invoke-WebRequest "https://github.com/Sapd/HeadsetControl/releases/download/$hscVersion/headsetcontrol-windows-x86_64.exe" -OutFile $hscExe
}
if ((Get-FileHash $hscExe -Algorithm SHA256).Hash -ne $hscSha256) {
    Remove-Item $hscExe
    throw "HeadsetControl checksum mismatch - refusing to bundle it."
}

foreach ($binary in "WirelessBattery.exe", "WirelessBatteryCleanup.exe") {
    if (-not (Test-Path -LiteralPath (Join-Path $root $binary) -PathType Leaf)) {
        throw "Build $binary first (make or build.bat)."
    }
}

$iscc = foreach ($v in 7, 6) {
    foreach ($base in ${env:ProgramFiles(x86)}, $env:ProgramFiles, "$env:LOCALAPPDATA\Programs") { "$base\Inno Setup $v\ISCC.exe" }
}
$iscc = $iscc | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { $iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source }
if (-not $iscc) { throw "Inno Setup not found (https://jrsoftware.org/isdl.php)." }
$cxx = (Get-Command g++.exe).Source
$windres = (Get-Command windres.exe).Source

$buildDir = New-Item -ItemType Directory -Path (Join-Path $root "build") -Force
if ($buildDir.Attributes -band [System.IO.FileAttributes]::ReparsePoint) {
    throw "The build directory must be a local folder in the source tree."
}
$stageName = "installer-" + [Guid]::NewGuid().ToString("N")
$stage = (New-Item -ItemType Directory -Path (Join-Path $buildDir.FullName $stageName)).FullName
try {
    & $iscc "/O$stage" "/FWirelessBatteryPayload" "/DAppVersion=$Version" (Join-Path $PSScriptRoot "WirelessBattery.iss")
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed." }

    $rc = Join-Path $stage "setup-launcher.rc"
    $object = Join-Path $stage "setup-launcher.o"
    $template = Get-Content -LiteralPath (Join-Path $PSScriptRoot "setup-launcher.rc") -Raw
    Set-Content -LiteralPath $rc -Value $template.Replace("@VERSION@", $Version) -Encoding Ascii
    & $windres -i $rc -o $object --include-dir (Join-Path $root "res") --include-dir $stage
    if ($LASTEXITCODE -ne 0) { throw "Could not compile the installer resources." }

    $setup = Join-Path $stage "WirelessBattery-Setup-$Version.exe"
    $flags = @("-std=c++17", "-Os", "-municode", "-mwindows", "-static", "-s", "-Wall", "-Wextra",
               "-D_WIN32_WINNT=0x0A00", "-DUNICODE", "-D_UNICODE")
    & $cxx @flags (Join-Path $PSScriptRoot "setup-launcher.cpp") $object -o $setup -lole32 -lshell32 -ladvapi32
    if ($LASTEXITCODE -ne 0) { throw "Could not build the installer launcher." }

    $portable = Join-Path $stage "portable"
    New-Item -ItemType Directory -Path $portable | Out-Null
    Copy-Item -LiteralPath "WirelessBattery.exe", $hscExe, "installer\THIRD_PARTY_NOTICES.txt" -Destination $portable
    Copy-Item -LiteralPath "LICENSE" -Destination (Join-Path $portable "LICENSE.txt")
    $zip = Join-Path $stage "WirelessBattery-$Version-portable.zip"
    Compress-Archive -Path "$portable\*" -DestinationPath $zip

    $dist = New-Item -ItemType Directory -Path (Join-Path $root "dist") -Force
    Copy-Item -LiteralPath $setup, $zip -Destination $dist.FullName -Force
} finally {
    $folder = Get-Item -LiteralPath $stage -ErrorAction SilentlyContinue
    if ($folder -and $folder.Parent.FullName -eq $buildDir.FullName -and $folder.Name -eq $stageName -and
        -not ($folder.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $folder.FullName -Recurse -Force
    }
}
Write-Host "Done: dist\WirelessBattery-Setup-$Version.exe and dist\WirelessBattery-$Version-portable.zip"
