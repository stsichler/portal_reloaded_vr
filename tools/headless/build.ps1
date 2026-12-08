# Builds the mod (d3d9.dll, MSBuild) and the headless OpenVR runtime (openvr_api.dll) on Windows
# with Visual Studio 2022 (found with vswhere). Windows counterpart of build.sh.
# Usage: tools\headless\build.ps1 [Configuration]   (default RelWithDebInfo)
param([string]$Configuration = 'RelWithDebInfo')
$ErrorActionPreference = 'Stop'

$Root = (Resolve-Path "$PSScriptRoot\..\..").Path
Set-Location $Root

# dxvk is compiled into d3d9.dll; its working copy must carry dxvk-patches\ (CI step "Apply dxvk
# patches" or dxvk-apply-patches.bat), headless tests need 0090 as well.
if (-not (Select-String -Quiet -Path dxvk\src\d3d9\d3d9_swapchain.cpp -Pattern 'L4D2VR_HEADLESS')) {
    throw 'dxvk lacks dxvk-patches\0090 (L4D2VR_HEADLESS): apply dxvk-patches\*.patch with git am in dxvk'
}

# VS 2022 (v143, as the project); -latest alone could pick a newer VS.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -version '[17.0,18.0)' -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath
if (-not $vs) { throw 'Visual Studio 2022 with the C++ tools not found (vswhere)' }
$msbuild = "$vs\MSBuild\Current\Bin\MSBuild.exe"

# Hidden window of its own and output into a file, not into this shell: mspdbsrv.exe, started by
# the compiler, would keep a pipe of the caller open for minutes after the build (as in build.sh).
New-Item -ItemType Directory -Force $Configuration | Out-Null
$log = "$Configuration\msbuild.log"
$psi = New-Object System.Diagnostics.ProcessStartInfo $msbuild
$psi.Arguments = "l4d2vr.sln /nologo /m /nr:false /p:Configuration=$Configuration /p:Platform=x86 " +
    "/p:PostBuildEventUseInBuild=false /noconsolelogger /fl `"/flp:logfile=$log;verbosity=minimal`""
$psi.WorkingDirectory = $Root
$psi.UseShellExecute = $true
$psi.WindowStyle = 'Hidden'
$build = [System.Diagnostics.Process]::Start($psi)
$build.WaitForExit()
Select-String -Path $log -Pattern ' error |error MSB|-> ' | ForEach-Object { $_.Line }
$dll = Get-Item "$Configuration\d3d9.dll" -ErrorAction SilentlyContinue
if ($build.ExitCode -ne 0 -or -not $dll -or $dll.LastWriteTime -lt (Get-Item L4D2VR\vr.cpp).LastWriteTime) {
    throw "d3d9.dll not built, see $log"
}

# The headless runtime: one file, compiler options as in build.sh.
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x86 -host_arch=amd64 -no_logo' | Out-Null
Set-Location $Root
$out = "$Configuration/headless"
New-Item -ItemType Directory -Force $out | Out-Null
Remove-Item -Force "$out/openvr_api.dll" -ErrorAction SilentlyContinue
& cl /nologo /EHsc /O2 /MT /std:c++17 /W3 /LD /D_CRT_SECURE_NO_WARNINGS `
    /I thirdparty/openvr/include /I dxvk/include `
    tools/headless/openvr_headless/openvr_headless.cpp ws2_32.lib `
    "/Fo$out/" "/Fe$out/openvr_api.dll" | Where-Object { $_ -notmatch '^openvr_headless.cpp$|Creating library' }
if (-not (Test-Path "$out/openvr_api.dll")) { throw 'openvr_api.dll not built' }
"built $Configuration\d3d9.dll and $out/openvr_api.dll"
