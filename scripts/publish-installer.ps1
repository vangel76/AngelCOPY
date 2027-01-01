# Run after compiling the release installer with Inno Setup.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Get-Item -LiteralPath (Join-Path $root 'dist\AngelCOPY-Setup.exe')
$spec = Get-Content -LiteralPath (Join-Path $root 'installer\AngelCOPY.iss') -Raw
if ($spec -notmatch '(?m)^#define AppVersion\s+"([\d.]+)"' -or
    $source.VersionInfo.ProductVersion.Trim() -ne $Matches[1]) {
    throw 'Rebuild the installer to match AppVersion.'
}
$version = [version]$Matches[1]
$hash = (Get-FileHash -LiteralPath $source.FullName -Algorithm SHA256).Hash
$failed = @()
foreach ($folder in 'S:\tools\Valentin', 'G:\Meine Ablage\Vali-Software') {
    try {
        if (!(Test-Path -LiteralPath $folder -PathType Container)) {
            throw "Destination unavailable: $folder"
        }
        $target = Join-Path $folder $source.Name
        if (Test-Path -LiteralPath $target) {
            $current = Get-Item -LiteralPath $target
            if ([version]$current.VersionInfo.ProductVersion.Trim() -gt $version) {
                throw "Newer installer already present: $target"
            }
            if ((Get-FileHash -LiteralPath $target).Hash -eq $hash) {
                Write-Output "Verified $version  $target"
                continue
            }
        }
        Copy-Item -LiteralPath $source.FullName -Destination $target
        if ((Get-FileHash -LiteralPath $target).Hash -ne $hash) {
            throw "SHA-256 mismatch: $target"
        }
        Write-Output "Updated and verified $version  $target"
    } catch {
        $failed += "$folder - $_"
    }
}
if ($failed) { throw ($failed -join [Environment]::NewLine) }
