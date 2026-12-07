# Builds "AirVita-<version>-Windows-Setup.exe" (GitHub Actions, windows-latest).
#
#   pwsh AirVita/installer-windows/build.ps1 -Payload <folder> [-Out <folder>]
#
# <folder> holds the files of the macOS build of the same version:
#   AirVita.vpk                (required)
#   Installer-AirVita-*.zip    (optional: the adapter firmware is taken from it,
#                               as built by make_release.sh with ESP-IDF)
#   airvita_pad.bin            (optional, else the zip, else esp32-pad/adapter/prebuilt)
# Needs the .NET 8 SDK and NSIS (installed with Chocolatey when missing).

param(
    [Parameter(Mandatory = $true)][string]$Payload,
    [string]$Out = "$PSScriptRoot/dist"
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$EsptoolVersion = 'v4.8.1'   # same as make_release.sh
$Here = $PSScriptRoot
$AirVita = Split-Path $Here -Parent
$Repo = Split-Path $AirVita -Parent

# ---- version: AirVita/CMakeLists.txt (VITA_VERSION "01.07" -> 1.07)
$m = Select-String -Path "$AirVita/CMakeLists.txt" -Pattern 'VITA_VERSION\s+"0*([0-9]+)\.([0-9]+)"' | Select-Object -First 1
if (-not $m) { throw 'VITA_VERSION not found in AirVita/CMakeLists.txt' }
$Version = "$($m.Matches[0].Groups[1].Value).$($m.Matches[0].Groups[2].Value)"
Write-Host "AirVita $Version for Windows"

$Work = Join-Path ([IO.Path]::GetTempPath()) ("airvita-win-" + [guid]::NewGuid().ToString('N'))
$Stage = Join-Path $Work 'stage'
New-Item -ItemType Directory -Force -Path $Stage, $Out | Out-Null

# ---- 1/5 the assistant (one self-contained .exe)
Write-Host '== 1/5 Assistant'
dotnet publish "$Here/AirVitaAssistant.csproj" -c Release -r win-x64 --self-contained `
    -p:PublishSingleFile=true -p:Version=$Version -o "$Work/publish"
if ($LASTEXITCODE -ne 0) { throw 'dotnet publish failed' }
Copy-Item "$Work/publish/AirVitaAssistant.exe" $Stage

# ---- 2/5 AirVita.vpk
Write-Host '== 2/5 AirVita.vpk'
$vpk = Join-Path $Payload 'AirVita.vpk'
if (-not (Test-Path $vpk)) { throw "AirVita.vpk not found in $Payload" }
Copy-Item $vpk $Stage

# ---- 3/5 adapter firmware: the macOS build's one, else the prebuilt image
Write-Host '== 3/5 Adapter firmware'
$fw = Join-Path $Payload 'airvita_pad.bin'
if (-not (Test-Path $fw)) {
    $zip = Get-ChildItem -Path $Payload -Filter 'Installer-AirVita-*.zip' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($zip) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $z = [IO.Compression.ZipFile]::OpenRead($zip.FullName)
        try {
            $entry = $z.Entries | Where-Object { $_.FullName -like '*Contents/Resources/airvita_pad.bin' } | Select-Object -First 1
            if ($entry) {
                $fw = Join-Path $Work 'airvita_pad.bin'
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $fw, $true)
                Write-Host "  from $($zip.Name)"
            }
        } finally { $z.Dispose() }
    }
}
if (-not (Test-Path $fw)) {
    $fw = "$AirVita/esp32-pad/adapter/prebuilt/airvita_pad.bin"
    Write-Host '  prebuilt image (esp32-pad/adapter/prebuilt)'
}
Copy-Item $fw "$Stage/airvita_pad.bin"

# ---- 4/5 esptool (standalone, no Python needed), from Espressif
Write-Host "== 4/5 esptool $EsptoolVersion"
$ezip = Join-Path $Work 'esptool.zip'
Invoke-WebRequest -Uri "https://github.com/espressif/esptool/releases/download/$EsptoolVersion/esptool-$EsptoolVersion-win64.zip" -OutFile $ezip
Expand-Archive $ezip -DestinationPath "$Work/esptool-zip"
$exe = Get-ChildItem -Path "$Work/esptool-zip" -Recurse -Filter 'esptool.exe' | Select-Object -First 1
if (-not $exe) { throw 'esptool.exe not found in the archive' }
New-Item -ItemType Directory -Force -Path "$Stage/esptool" | Out-Null
# esptool.exe only (with its licence): espefuse / espsecure are not used
foreach ($f in @('esptool.exe', 'LICENSE', 'README.md')) {
    $src = Join-Path $exe.DirectoryName $f
    if (Test-Path $src) { Copy-Item $src "$Stage/esptool" }
}

# ---- 5/5 setup program (NSIS)
Write-Host '== 5/5 Setup'
Copy-Item "$Repo/LICENSE" "$Stage/LICENSE.txt"
@"
AirVita $Version for Windows
https://github.com/hide1983/air-vita

FR : lance « Assistant AirVita » (menu Démarrer ou Bureau) et suis les étapes.
EN: start "AirVita Assistant" (Start menu or desktop) and follow the steps.

esptool $EsptoolVersion (GPL-2.0): https://github.com/espressif/esptool
Support: https://buymeacoffee.com/hide1983
"@ | Set-Content -Encoding UTF8 "$Stage/README.txt"

$makensis = (Get-Command makensis -ErrorAction SilentlyContinue).Source
if (-not $makensis) {
    foreach ($p in @("${env:ProgramFiles(x86)}\NSIS\makensis.exe", "$env:ProgramFiles\NSIS\makensis.exe")) {
        if (Test-Path $p) { $makensis = $p; break }
    }
}
if (-not $makensis) {
    choco install nsis -y --no-progress | Out-Host
    $makensis = "${env:ProgramFiles(x86)}\NSIS\makensis.exe"
}
$setup = Join-Path (Resolve-Path $Out) "AirVita-$Version-Windows-Setup.exe"
& $makensis -V2 "-DVERSION=$Version" "-DSTAGE=$Stage" "-DOUTFILE=$setup" "$Here/setup.nsi"
if ($LASTEXITCODE -ne 0) { throw 'makensis failed' }

$hash = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
"$hash  $(Split-Path $setup -Leaf)" | Set-Content -Encoding ascii (Join-Path $Out 'SHA256SUMS-windows.txt')
Remove-Item $Work -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "Done: $setup"
Write-Host "SHA-256: $hash"
