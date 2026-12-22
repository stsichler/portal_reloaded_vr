<#
.SYNOPSIS
Assembles the release ZIP and the setup of the Portal Reloaded VR mod.

.DESCRIPTION
Combines the build output of the solution with everything else a release needs. The ZIP root is
the Portal Reloaded game folder, so players extract it there:

  bin\d3d9.dll, bin\openvr_api.dll               build output, thirdparty\openvr
  VR\                                            L4D2VR\config.txt (as config.default.txt), manifest, capsule, SteamVRActionManifest\
  VR\licenses\                                   license texts of MinHook and OpenVR (both in d3d9.dll / bin\)
  Uninstall_Portal_Reloaded_VR_Mod.cmd           package-files\

Everything is taken from the repository; the DLL must be built first (players get Release; Debug and
RelWithDebInfo carry diagnostics).
*.cmd files and config.default.txt are converted to CRLF, whatever the checkout looks like.

The setup (tools\installer.iss) installs the same files, without the .cmd. It needs Inno Setup 6.

.PARAMETER Configuration
Build configuration to package (default Release).

.PARAMETER Version
Used in the ZIP name (default: git describe).

.PARAMETER IncludePdb
Also put bin\d3d9.pdb into the ZIP.

.EXAMPLE
tools\package-release.ps1 -Configuration Release -Version 0.2.0p1-reloaded.4
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'RelWithDebInfo', 'Debug')][string]$Configuration = 'Release',
    [string]$Version = '',
    [switch]$IncludePdb
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not $Version) {
    $Version = (git -C $root describe --tags --always --dirty 2>$null)
    if (-not $Version) { $Version = 'dev' }
}

$dll = Join-Path $root "$Configuration\d3d9.dll"
if (-not (Test-Path $dll)) {
    throw "$dll not found. Build the $Configuration configuration first (x86)."
}

$name = "PortalReloadedVR-$Version"
if ($Configuration -ne 'Release') { $name += "-$Configuration" }
$stage = Join-Path $root "dist\$name"
$zip = Join-Path $root "dist\$name.zip"

if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
if (Test-Path $zip) { Remove-Item -Force $zip }
New-Item -ItemType Directory -Force (Join-Path $stage 'bin'), (Join-Path $stage 'VR') | Out-Null

Copy-Item $dll (Join-Path $stage 'bin')
if ($IncludePdb) { Copy-Item (Join-Path $root "$Configuration\d3d9.pdb") (Join-Path $stage 'bin') }
Copy-Item (Join-Path $root 'thirdparty\openvr\bin\win32\openvr_api.dll') (Join-Path $stage 'bin')

foreach ($f in 'manifest.vrmanifest', 'portal_reloaded_vr_capsule_main.png') {
    Copy-Item (Join-Path $root "L4D2VR\$f") (Join-Path $stage 'VR')
}
# Not config.txt: extracting an update would overwrite the player's settings. The mod makes and
# completes config.txt from it.
Copy-Item (Join-Path $root 'L4D2VR\config.txt') (Join-Path $stage 'VR\config.default.txt')
Copy-Item -Recurse (Join-Path $root 'L4D2VR\SteamVRActionManifest') (Join-Path $stage 'VR')

# Their BSD licenses require the license text with binary redistributions
$licenses = Join-Path $stage 'VR\licenses'
New-Item -ItemType Directory -Force $licenses | Out-Null
Copy-Item (Join-Path $root 'thirdparty\minhook\LICENSE.txt') (Join-Path $licenses 'MinHook-LICENSE.txt')
Copy-Item (Join-Path $root 'thirdparty\openvr\LICENSE') (Join-Path $licenses 'OpenVR-LICENSE.txt')

Copy-Item -Recurse (Join-Path $root 'package-files\*') $stage

# cmd.exe breaks on LF-only scripts and players edit config.txt (made from config.default.txt) with Notepad
Get-ChildItem $stage -Recurse -File | Where-Object { $_.Extension -eq '.cmd' -or $_.Name -eq 'config.default.txt' } | ForEach-Object {
    $text = [IO.File]::ReadAllText($_.FullName)
    [IO.File]::WriteAllText($_.FullName, ($text -replace "`r?`n", "`r`n"))
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)

$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try { $archive.Entries | Where-Object { $_.Length -gt 0 } | ForEach-Object { '{0,10}  {1}' -f $_.Length, $_.FullName } }
finally { $archive.Dispose() }
"-> $zip"

$setup = "$stage-Setup.exe"
if (Test-Path $setup) { Remove-Item -Force $setup }
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
if (-not $iscc) {
    $iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" |
        Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
}
if (-not $iscc) { Write-Warning 'Inno Setup 6 not found: no setup.'; return }
& $iscc /Q "/DStage=$stage" "/DVersion=$Version" "/O$(Split-Path -Parent $stage)" "/F$name-Setup" (Join-Path $PSScriptRoot 'installer.iss')
if ($LASTEXITCODE -ne 0) { throw "ISCC failed ($LASTEXITCODE)" }
"-> $setup"
