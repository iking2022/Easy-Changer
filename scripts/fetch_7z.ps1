[CmdletBinding()]
param(
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$ToolsDir = Join-Path $RepoRoot "dist\tools"
$ExePath = Join-Path $ToolsDir "7z.exe"
$DllPath = Join-Path $ToolsDir "7z.dll"
$MsiUrl = "https://www.7-zip.org/a/7z2409-x64.msi"

function Test-SevenZipCodecs {
    param([string]$SevenZipExe)
    $info = & $SevenZipExe i 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) {
        return $false
    }
    foreach ($codec in @("zip", "7z", "Rar", "Rar5")) {
        if ($info -notmatch "(?m)\b$codec\b") {
            return $false
        }
    }
    return $true
}

if (-not $Force -and (Test-Path $ExePath) -and (Test-Path $DllPath)) {
    if (Test-SevenZipCodecs -SevenZipExe $ExePath) {
        Write-Host "7-Zip tools already present and verified in $ToolsDir"
        exit 0
    }
}

New-Item -ItemType Directory -Force -Path $ToolsDir | Out-Null

$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("skinmod_fetch_7z_" + [Guid]::NewGuid().ToString("N"))
$MsiPath = Join-Path $TempDir "7z2409-x64.msi"
$ExtractDir = Join-Path $TempDir "extract"

try {
    New-Item -ItemType Directory -Force -Path $TempDir | Out-Null
    New-Item -ItemType Directory -Force -Path $ExtractDir | Out-Null

    Write-Host "Downloading $MsiUrl ..."
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 -bor [Net.ServicePointManager]::SecurityProtocol
    Invoke-WebRequest -Uri $MsiUrl -OutFile $MsiPath -UseBasicParsing -TimeoutSec 60

    Write-Host "Extracting 7z.exe and 7z.dll ..."
    $proc = Start-Process -FilePath "msiexec.exe" -ArgumentList @("/a", "`"$MsiPath`"", "/qn", "TARGETDIR=`"$ExtractDir`"") -Wait -PassThru -NoNewWindow
    if ($proc.ExitCode -ne 0) {
        throw "msiexec failed with exit code $($proc.ExitCode)"
    }

    $foundExe = Get-ChildItem -Path $ExtractDir -Recurse -Filter "7z.exe" | Select-Object -First 1
    $foundDll = Get-ChildItem -Path $ExtractDir -Recurse -Filter "7z.dll" | Select-Object -First 1
    if (-not $foundExe -or -not $foundDll) {
        throw "Failed to locate 7z.exe and 7z.dll in extracted MSI payload"
    }

    Copy-Item -Path $foundExe.FullName -Destination $ExePath -Force
    Copy-Item -Path $foundDll.FullName -Destination $DllPath -Force

    if (-not (Test-SevenZipCodecs -SevenZipExe $ExePath)) {
        throw "Extracted 7z.exe does not report required codecs (zip, 7z, Rar, Rar5)"
    }

    Write-Host "Fetched and verified 7-Zip x64 in $ToolsDir"
}
finally {
    if (Test-Path $TempDir) {
        Remove-Item -Path $TempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
