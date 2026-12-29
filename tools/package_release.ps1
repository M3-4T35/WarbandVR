# Construit l'archive de release dans dist\ : binaires Release, README, licence et mentions des bibliothèques
# tierces. Même résultat que package_release.py, sans Python.
# Usage : powershell -ExecutionPolicy Bypass -File tools\package_release.ps1   (après cmake --build build --config Release)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'build\Release'
$share = Join-Path $root 'build\vcpkg_installed\x64-windows-static\share'
$utf8 = New-Object System.Text.UTF8Encoding($false)

if ([IO.File]::ReadAllText("$root\CMakeLists.txt") -notmatch 'project\(WarbandVR VERSION ([0-9.]+)') { throw 'version introuvable dans CMakeLists.txt' }
$name = "WarbandVR-v$($Matches[1])"

# Bibliothèques liées dans les binaires : paquet vcpkg, nom affiché, site
$text = "WarbandVR includes the following third-party software.`n"
foreach ($lib in @(
        @('minhook', 'MinHook', 'https://github.com/TsudaKageyu/minhook'),
        @('openxr-loader', 'OpenXR SDK (loader)', 'https://github.com/KhronosGroup/OpenXR-SDK'),
        @('jsoncpp', 'JsonCpp (used by the OpenXR loader)', 'https://github.com/open-source-parsers/jsoncpp'))) {
    $line = '=' * 78
    $license = [IO.File]::ReadAllText("$share\$($lib[0])\copyright").Trim()
    $text += "`n$line`n$($lib[1])`n$($lib[2])`n$line`n`n$license`n"
}
[IO.File]::WriteAllText("$root\THIRD_PARTY_NOTICES.txt", $text.Replace("`r`n", "`n").Replace("`n", "`r`n"), $utf8)

Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
New-Item -ItemType Directory -Force "$root\dist" | Out-Null
$archive = "$root\dist\$name.zip"
if (Test-Path $archive) { Remove-Item $archive }
$zip = [IO.Compression.ZipFile]::Open($archive, 'Create')
try {
    $files = @('warband_vr_injector.exe', 'warband_vr.dll', 'warband_vr_config.exe' | ForEach-Object { "$bin\$_" })
    $files += @('README.md', 'README.fr.md', 'LICENSE', 'THIRD_PARTY_NOTICES.txt' | ForEach-Object { "$root\$_" })
    foreach ($f in $files) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f, "$name/$(Split-Path -Leaf $f)", 'Optimal')
    }
} finally { $zip.Dispose() }
$archive
$zip = [IO.Compression.ZipFile]::OpenRead($archive)
$zip.Entries | ForEach-Object { "  $($_.FullName)  $($_.Length) octets" }
$zip.Dispose()
"SHA-256 : $((Get-FileHash $archive).Hash)"
