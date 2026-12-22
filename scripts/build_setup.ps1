[CmdletBinding()]
param([switch]$Test, [switch]$SignUpdate)
$ErrorActionPreference = 'Stop'
$version = '1.1.0'
$buildNumber = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
$publicKey = 'RUNTMSAAAABIWuvhfgJCQUDIJE3xP/cxdN1GNgsM0+2ZdWqyMo/hoxNj3xe8Z/2rcyMBldy0GGllliIC8VBI4hLl5YqdS/ne'
$root = Split-Path -Parent $PSScriptRoot
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (!(Test-Path -LiteralPath $compiler)) { throw 'Microsoft .NET Framework 4.x x64 is required.' }
Push-Location -LiteralPath $root
try {
    New-Item -ItemType Directory -Path build\setup -Force | Out-Null
    $work = Join-Path $root 'build\setup'
    @"
namespace EasyChangerSetup {
    internal static class ReleaseInfo {
        internal const string Version = "$version";
        internal const long Build = $($buildNumber)L;
        internal const string PublicKey = "$publicKey";
    }
}
"@ | Set-Content -LiteralPath "$work\ReleaseInfo.cs" -Encoding ASCII
    $fileMap = [ordered]@{}
    foreach ($name in 'skinmod_boot.exe','skinmod.dll','assets/heroes.json','assets/portraits.json',
                     'assets/easychanger.png','assets/Phosphor-LICENSE.txt','tools/7z.exe','tools/7z.dll') {
        $fileMap[$name] = "dist\$name"
    }
    foreach ($name in '7zip-License.txt','7zip-LGPL.txt') {
        $fileMap["tools/$name"] = "installer\$name"
    }
    $notices = @(
        '7-Zip 24.09 (7z.dll, 7z.exe) by Igor Pavlov. GNU LGPL with unRAR restrictions.'
        'Licenses in tools/. Source: https://github.com/ip7z/7zip/tree/24.09'
        'Phosphor icons: see assets/Phosphor-LICENSE.txt'
        'MinHook'
        ((Get-Content -Raw third_party\minhook\hook.cpp) -split '\*/',2)[0] + '*/'
        ((Get-Content -Raw third_party\minhook\hde\hde64.cpp) -split '\*/',2)[0] + '*/'
        'nlohmann/json'
        (Get-Content -Raw third_party\nlohmann\LICENSE.MIT)
        'stb_image'
        ((Get-Content -Raw third_party\stb\stb_image.h) -split 'ALTERNATIVE A - ',2)[1]
    )
    Set-Content -LiteralPath "$work\notices.txt" -Value $notices -Encoding UTF8
    $fileMap['ThirdPartyNotices.txt']='build\setup\notices.txt'

    # Keep an explicit allowlist. dist/data can contain account settings and downloaded skins.
    $options = @('/nologo','/platform:x64','/optimize+','/codepage:65001','/win32manifest:installer\app.manifest',
                 '/reference:System.Windows.Forms.dll','/reference:System.Drawing.dll','/reference:System.Net.Http.dll')
    $manifest = foreach ($item in $fileMap.GetEnumerator()) {
        $file = $item.Value.Replace('/','\')
        if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing $file. Build Release and run fetch_7z.ps1 first." }
        $options += "/resource:$file,$($item.Key)"
        "$($item.Key)|$((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash)"
    }
    Set-Content -LiteralPath "$work\payload.list" -Encoding ASCII -Value $manifest
    $options += '/resource:build\setup\payload.list,payload.list'

    # Render the same stacked layers used in the title bar at native Windows icon sizes.
    Add-Type -AssemblyName System.Drawing
    $icons = @{}
    $sizes = @(16,24,32,48,64,128,256)
    foreach ($size in $sizes) {
        $bitmap = [Drawing.Bitmap]::new($size,$size)
        $canvas = [Drawing.Graphics]::FromImage($bitmap)
        $canvas.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $canvas.ScaleTransform(($size/44.0),($size/44.0))
        $canvas.Clear([Drawing.Color]::FromArgb(12,30,22))
        $pen = [Drawing.Pen]::new([Drawing.Color]::FromArgb(25,206,132),2.6)
        $pen.LineJoin = [Drawing.Drawing2D.LineJoin]::Round
        $canvas.DrawPolygon($pen,[Drawing.Point[]]@('22,6','38,15','22,24','6,15'))
        foreach ($y in 22,29) {
            $canvas.DrawLines($pen,[Drawing.Point[]]@("6,$y","22,$($y+9)","38,$y"))
        }
        $stream = [IO.MemoryStream]::new()
        $bitmap.Save($stream,[Drawing.Imaging.ImageFormat]::Png)
        $icons[$size] = $stream.ToArray()
        $stream.Dispose(); $pen.Dispose(); $canvas.Dispose(); $bitmap.Dispose()
    }
    $out = [IO.BinaryWriter]::new([IO.File]::Create("$work\easychanger.ico"))
    try {
        $out.Write([int16]0); $out.Write([int16]1); $out.Write([int16]$sizes.Count)
        $offset = 6 + 16 * $sizes.Count
        foreach ($size in $sizes) {
            $out.Write([byte]($size % 256)); $out.Write([byte]($size % 256)); $out.Write([int16]0)
            $out.Write([int16]1); $out.Write([int16]32)
            $out.Write([int]$icons[$size].Length); $out.Write([int]$offset)
            $offset += $icons[$size].Length
        }
        foreach ($size in $sizes) { $out.Write([byte[]]$icons[$size]) }
    } finally { $out.Dispose() }
    $options += @('/win32icon:build\setup\easychanger.ico','installer\SteamConfig.cs','installer\Setup.cs','installer\Window.cs',
                  'installer\Updates.cs','build\setup\ReleaseInfo.cs')
    & $compiler /target:winexe /out:build\setup\EasyChanger-Setup.exe @options
    if ($LASTEXITCODE) { throw 'Setup build failed.' }
    if ($SignUpdate) {
        $exe = Get-Item -LiteralPath "$work\EasyChanger-Setup.exe"
        $hash = (Get-FileHash -LiteralPath $exe.FullName -Algorithm SHA256).Hash
        $message = ('EasyChanger-v1', $version, $buildNumber, $exe.Length, $hash) -join [char]10
        $key = [Security.Cryptography.CngKey]::Open('EasyChanger.GitHub.Releases.v1')
        try {
            $blob = $key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
            if ([Convert]::ToBase64String($blob) -cne $publicKey) { throw 'Release key mismatch.' }
            $signer = [Security.Cryptography.ECDsaCng]::new($key)
            try {
                $digest = [Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes($message))
                $signature = [Convert]::ToBase64String($signer.SignHash($digest))
            } finally { $signer.Dispose() }
        } finally { $key.Dispose() }
        $message + [char]10 + $signature | Set-Content -LiteralPath "$work\EasyChanger-Update.txt" -Encoding ASCII -NoNewline
    }
    if ($Test) {
        & $compiler /target:exe /main:SetupTests /out:build\setup\SetupTests.exe @options tests\SetupTests.cs
        if ($LASTEXITCODE) { throw 'Setup test build failed.' }
        if ($SignUpdate) { & "$work\SetupTests.exe" --signed }
        else { & "$work\SetupTests.exe" }
        if ($LASTEXITCODE) { throw 'Setup tests failed.' }
    }
    Copy-Item -LiteralPath "$work\EasyChanger-Setup.exe" -Destination 'dist\EasyChanger-Setup.exe' -Force
    if ($SignUpdate) {
        Copy-Item -LiteralPath "$work\EasyChanger-Update.txt" -Destination 'dist\EasyChanger-Update.txt' -Force
    } elseif (Test-Path -LiteralPath 'dist\EasyChanger-Update.txt') {
        Remove-Item -LiteralPath 'dist\EasyChanger-Update.txt'
    }
    Get-Item -LiteralPath 'dist\EasyChanger-Setup.exe' | Select-Object FullName,Length
} finally {
    Pop-Location
}
