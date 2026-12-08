# Runs Portal Reloaded with the mod headless on Windows: no SteamVR, the game on a desktop of its
# own that nobody sees (no window, no focus taken). Windows counterpart of run.sh, see
# tools/headless/README.md.
#
#   run.ps1 install [Configuration]   copy the build into the game folder (default RelWithDebInfo)
#   run.ps1 start [game options...]   save Stefan's files ($Keep), start the game headless, wait
#                                     for the control connection
#   run.ps1 stop                      end the game started by start, put the saved files back
#   run.ps1 log                       show the mod's and the headless runtime's logs
#   run.ps1 screen [file.png]         picture of the game's windows (message boxes of the game)
#   run.ps1 uninstall                 the plain openvr_api.dll back into the game folder
#
# Options anywhere: -GameDir DIR (else $env:GAME, else found through Steam's libraries),
# -Visible (start on the user's desktop, minimized), -AllowSteamCloud (start although Steam Cloud
# may be on for the game: only if Stefan agreed).
#
# The game folder keeps working the usual way: started from Steam (without L4D2VR_HEADLESS), the
# headless openvr_api.dll passes everything on to the real one and dxvk presents as usual.
$ErrorActionPreference = 'Stop'

$Command = $null
$GameDir = $env:GAME
$Visible = $false
$AllowSteamCloud = $false
$Rest = @()
for ($i = 0; $i -lt $args.Count; $i++) {
    $arg = [string]$args[$i]
    if ($arg -eq '-GameDir') { $i++; $GameDir = [string]$args[$i] }
    elseif ($arg -eq '-Visible') { $Visible = $true }
    elseif ($arg -eq '-AllowSteamCloud') { $AllowSteamCloud = $true }
    elseif (-not $Command) { $Command = $arg }
    else { $Rest += $arg }
}

$Root = (Resolve-Path "$PSScriptRoot\..\..").Path
$AppId = 1255980
$Port = if ($env:L4D2VR_HEADLESS_PORT) { [int]$env:L4D2VR_HEADLESS_PORT } else { 29540 }
$NetconPort = if ($env:NETCON_PORT) { [int]$env:NETCON_PORT } else { 29541 }
$Private = if ($env:PRIVATE) { $env:PRIVATE } else { "$Root\..\portal_reloaded_vr_private" }
$DesktopName = 'portal_reloaded_vr-headless'
# Stefan plays from this folder: what a test changes there is saved by start, put back by stop.
$Keep = 'VR\config.txt', 'portalreloaded\cfg\config.cfg', 'portalreloaded\cfg\video.txt', 'portalreloaded\SAVE'

function Find-Game {
    if ($GameDir) { return $GameDir.TrimEnd('\') }
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { throw 'Steam not found (HKCU\Software\Valve\Steam SteamPath), give -GameDir' }
    $steam = $steam -replace '/', '\'
    $libraries = @($steam)
    $folders = "$steam\steamapps\libraryfolders.vdf"
    if (Test-Path $folders) {
        $libraries += Select-String -Path $folders -Pattern '"path"\s+"([^"]+)"' |
            ForEach-Object { $_.Matches[0].Groups[1].Value -replace '\\\\', '\' }
    }
    foreach ($library in $libraries) {
        $manifest = "$library\steamapps\appmanifest_$AppId.acf"
        if (Test-Path $manifest) {
            $dir = (Select-String -Path $manifest -Pattern '"installdir"\s+"([^"]+)"').Matches[0].Groups[1].Value
            return "$library\steamapps\common\$dir"
        }
    }
    throw "Portal Reloaded (app $AppId) not in Steam's libraries, give -GameDir"
}

$Game = Find-Game
$State = "$Game\headless"
$Backup = "$State\backup"

# Starting the game on a desktop of its own, and pictures of its windows from there.
$Native = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class HeadlessWindows
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO
    {
        public int cb;
        public string lpReserved, lpDesktop, lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2;
        public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }

    [StructLayout(LayoutKind.Sequential)]
    struct RECT { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    struct BITMAPINFOHEADER
    {
        public int biSize, biWidth, biHeight;
        public short biPlanes, biBitCount;
        public int biCompression, biSizeImage, biXPelsPerMeter, biYPelsPerMeter, biClrUsed, biClrImportant;
    }

    delegate bool EnumWindowsProc(IntPtr window, IntPtr param);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcess(string application, StringBuilder commandLine, IntPtr processAttributes,
        IntPtr threadAttributes, bool inheritHandles, uint flags, IntPtr environment, string directory,
        ref STARTUPINFO startupInfo, out PROCESS_INFORMATION processInformation);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateDesktop(string name, IntPtr device, IntPtr devMode, uint flags, uint access, IntPtr attributes);
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr OpenDesktop(string name, uint flags, bool inherit, uint access);
    [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr desktop);
    [DllImport("user32.dll")] static extern bool SetThreadDesktop(IntPtr desktop);
    [DllImport("user32.dll")] static extern bool EnumDesktopWindows(IntPtr desktop, EnumWindowsProc callback, IntPtr param);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr window);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern IntPtr SelectObject(IntPtr dc, IntPtr gdiObject);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr gdiObject);
    [DllImport("gdi32.dll")] static extern bool GdiFlush();
    [DllImport("gdi32.dll")]
    static extern IntPtr CreateDIBSection(IntPtr dc, ref BITMAPINFOHEADER header, uint usage, out IntPtr bits, IntPtr section, uint offset);
    [DllImport("gdi32.dll")]
    static extern bool BitBlt(IntPtr dest, int x, int y, int width, int height, IntPtr source, int sourceX, int sourceY, uint rop);

    const uint GenericAll = 0x10000000, MaximumAllowed = 0x02000000;
    const uint CreateBreakawayFromJob = 0x01000000, CreateNewProcessGroup = 0x00000200;
    const uint SrcCopy = 0x00CC0020;

    // Open until this process ends: a desktop without handles and threads goes away, and the game
    // attaches to it only while it starts.
    static IntPtr s_Desktop;

    // Starts the program on the named desktop (made if missing), or minimized without activation on
    // the user's (desktop null). Outside the caller's job if the job allows that, so the game
    // outlives the shell; no handles inherited, so it doesn't hold the caller's output pipe open.
    public static int Start(string desktop, string application, string commandLine, string directory)
    {
        STARTUPINFO startup = new STARTUPINFO();
        startup.cb = Marshal.SizeOf(typeof(STARTUPINFO));
        if (!string.IsNullOrEmpty(desktop))
        {
            if (s_Desktop == IntPtr.Zero)
                s_Desktop = CreateDesktop(desktop, IntPtr.Zero, IntPtr.Zero, 0, GenericAll, IntPtr.Zero);
            if (s_Desktop == IntPtr.Zero)
                throw new Exception("CreateDesktop failed, error " + Marshal.GetLastWin32Error());
            startup.lpDesktop = "WinSta0\\" + desktop;
        }
        else
        {
            startup.dwFlags = 1; // STARTF_USESHOWWINDOW
            startup.wShowWindow = 7; // SW_SHOWMINNOACTIVE
        }
        PROCESS_INFORMATION process;
        bool started = CreateProcess(application, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, false,
            CreateBreakawayFromJob | CreateNewProcessGroup, IntPtr.Zero, directory, ref startup, out process);
        if (!started)
            started = CreateProcess(application, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, false,
                CreateNewProcessGroup, IntPtr.Zero, directory, ref startup, out process);
        if (!started)
            throw new Exception("CreateProcess failed, error " + Marshal.GetLastWin32Error());
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return process.dwProcessId;
    }

    // The visible top-level windows of the process on the desktop, drawn by PrintWindow (works on a
    // desktop nobody sees) and placed as on the screen. BGRX, rows top down; null: no window.
    public static byte[] Capture(string desktop, int processId, out int width, out int height)
    {
        byte[] pixels = null;
        int w = 0, h = 0;
        Exception error = null;
        // A thread of its own: only a thread without windows may switch to the game's desktop.
        Thread thread = new Thread(delegate()
        {
            try { pixels = CaptureOnThisThread(desktop, processId, out w, out h); }
            catch (Exception e) { error = e; }
        });
        thread.IsBackground = true;
        thread.Start();
        if (!thread.Join(15000))
            throw new Exception("the game's windows don't answer (game busy?)");
        if (error != null)
            throw error;
        width = w;
        height = h;
        return pixels;
    }

    static byte[] CaptureOnThisThread(string desktopName, int processId, out int width, out int height)
    {
        width = height = 0;
        IntPtr desktop = OpenDesktop(desktopName, 0, false, MaximumAllowed);
        if (desktop == IntPtr.Zero)
            throw new Exception("desktop " + desktopName + " not found, error " + Marshal.GetLastWin32Error());
        try
        {
            SetThreadDesktop(desktop);
            List<IntPtr> windows = new List<IntPtr>();
            List<RECT> rects = new List<RECT>();
            EnumDesktopWindows(desktop, delegate(IntPtr window, IntPtr param)
            {
                uint owner;
                RECT rect;
                GetWindowThreadProcessId(window, out owner);
                if (owner == (uint)processId && IsWindowVisible(window) && !IsIconic(window)
                    && GetWindowRect(window, out rect) && rect.Right > rect.Left && rect.Bottom > rect.Top)
                {
                    windows.Add(window);
                    rects.Add(rect);
                }
                return true;
            }, IntPtr.Zero);
            if (windows.Count == 0)
                return null;

            int left = int.MaxValue, top = int.MaxValue, right = int.MinValue, bottom = int.MinValue;
            foreach (RECT r in rects)
            {
                left = Math.Min(left, r.Left);
                top = Math.Min(top, r.Top);
                right = Math.Max(right, r.Right);
                bottom = Math.Max(bottom, r.Bottom);
            }
            width = right - left;
            height = bottom - top;
            IntPtr canvasBits;
            IntPtr canvas = NewBitmap(width, height, out canvasBits);
            IntPtr canvasDc = CreateCompatibleDC(IntPtr.Zero);
            IntPtr canvasOld = SelectObject(canvasDc, canvas);
            IntPtr windowDc = CreateCompatibleDC(IntPtr.Zero);
            // Bottom window first (the list is in z-order, top first).
            for (int i = windows.Count - 1; i >= 0; i--)
            {
                RECT r = rects[i];
                int w = r.Right - r.Left, h = r.Bottom - r.Top;
                IntPtr bits;
                IntPtr bitmap = NewBitmap(w, h, out bits);
                IntPtr old = SelectObject(windowDc, bitmap);
                PrintWindow(windows[i], windowDc, 0);
                BitBlt(canvasDc, r.Left - left, r.Top - top, w, h, windowDc, 0, 0, SrcCopy);
                SelectObject(windowDc, old);
                DeleteObject(bitmap);
            }
            GdiFlush();
            byte[] pixels = new byte[width * height * 4];
            Marshal.Copy(canvasBits, pixels, 0, pixels.Length);
            SelectObject(canvasDc, canvasOld);
            DeleteObject(canvas);
            DeleteDC(canvasDc);
            DeleteDC(windowDc);
            return pixels;
        }
        finally
        {
            CloseDesktop(desktop);
        }
    }

    static IntPtr NewBitmap(int width, int height, out IntPtr bits)
    {
        BITMAPINFOHEADER header = new BITMAPINFOHEADER();
        header.biSize = Marshal.SizeOf(typeof(BITMAPINFOHEADER));
        header.biWidth = width;
        header.biHeight = -height; // rows top down
        header.biPlanes = 1;
        header.biBitCount = 32;
        return CreateDIBSection(IntPtr.Zero, ref header, 0, out bits, IntPtr.Zero, 0);
    }
}
'@

function Test-Port($port) {
    $client = New-Object System.Net.Sockets.TcpClient
    try { $client.Connect('127.0.0.1', $port); return $true } catch { return $false } finally { $client.Close() }
}

# The game started by start (pid file), if it still runs; never another one (Stefan's game).
function Get-TestGame {
    if (-not (Test-Path "$State\pid")) { return $null }
    $process = Get-Process -Id ([int](Get-Content "$State\pid")) -ErrorAction SilentlyContinue
    if ($process -and $process.Path -and $process.Path -like "$Game\*") { return $process }
    return $null
}

function Install($config) {
    if (-not $config) { $config = 'RelWithDebInfo' }
    Set-Location $Root
    New-Item -ItemType Directory -Force "$Game\bin", "$Game\VR" | Out-Null
    Copy-Item "$config\d3d9.dll" "$Game\bin\"
    if (Test-Path "$config\d3d9.pdb") { Copy-Item "$config\d3d9.pdb" "$Game\bin\" }
    Copy-Item "$config\headless\openvr_api.dll" "$Game\bin\openvr_api.dll"
    Copy-Item thirdparty\openvr\bin\win32\openvr_api.dll "$Game\bin\openvr_api_real.dll"
    Copy-Item L4D2VR\manifest.vrmanifest, L4D2VR\portal_reloaded_vr_capsule_main.png "$Game\VR\"
    Copy-Item L4D2VR\config.txt "$Game\VR\config.default.txt"
    Copy-Item -Recurse -Force L4D2VR\SteamVRActionManifest "$Game\VR\"
    if (-not (Test-Path "$Game\portal2_dlc3") -and (Test-Path "$Private\portal2_dlc3")) {
        Copy-Item -Recurse "$Private\portal2_dlc3" "$Game\"
    }
    "installed $config into $Game"
}

function Uninstall {
    Copy-Item "$Root\thirdparty\openvr\bin\win32\openvr_api.dll" "$Game\bin\openvr_api.dll"
    Remove-Item "$Game\bin\openvr_api_real.dll" -ErrorAction SilentlyContinue
    "plain openvr_api.dll in $Game\bin"
}

function Save-Files {
    New-Item -ItemType Directory -Force $Backup | Out-Null
    foreach ($item in $Keep) {
        if (Test-Path "$Game\$item") {
            $parent = Split-Path "$Backup\$item"
            New-Item -ItemType Directory -Force $parent | Out-Null
            Copy-Item -Recurse "$Game\$item" $parent
        }
    }
    New-Item -ItemType File "$Backup\complete" | Out-Null
}

function Restore-Files {
    if (-not (Test-Path $Backup)) { return }
    # Without the mark the backup broke off before the game started: nothing to put back.
    if (Test-Path "$Backup\complete") {
        foreach ($item in $Keep) {
            if (Test-Path "$Game\$item") { Remove-Item -Recurse -Force "$Game\$item" }
            if (Test-Path "$Backup\$item") { Copy-Item -Recurse "$Backup\$item" (Split-Path "$Game\$item") }
        }
        "put back: $($Keep -join ', ')"
    }
    Remove-Item -Recurse -Force $Backup
}

function Start-Game {
    if (Get-Process portal2 -ErrorAction SilentlyContinue) {
        throw 'portal2.exe is running (a test, or Stefan playing): only one instance is possible'
    }
    # Without Steam the game stops at a message box "Steam is not running".
    if (-not (Get-Process steam -ErrorAction SilentlyContinue)) { throw 'Steam must be running' }
    # No Steam Cloud from tests (Stefan). The game reads this value to know whether Cloud is on for
    # it (on Linux run.sh sets it to 0 in a prefix of its own); here it is Steam's, only read.
    $cloud = (Get-ItemProperty "HKCU:\Software\Valve\Steam\Apps\$AppId" -ErrorAction SilentlyContinue).Cloud
    if ($cloud -ne 0 -and -not $AllowSteamCloud) {
        throw "Steam Cloud may be on for the game (HKCU\Software\Valve\Steam\Apps\$AppId Cloud = '$cloud'). " +
            'Turn it off in Steam (game properties), or -AllowSteamCloud if Stefan agreed. See README.'
    }
    if (Test-Path "$Backup\complete") { throw "files of the last test not put back yet: run.ps1 stop" }
    Add-Type -TypeDefinition $Native

    New-Item -ItemType Directory -Force $State | Out-Null
    Remove-Item "$Game\openvr_headless.log", "$Game\portalreloaded\console.log" -ErrorAction SilentlyContinue
    # With it the game doesn't restart itself through Steam (the engine writes it, too).
    if (-not (Test-Path "$Game\steam_appid.txt")) { Set-Content -NoNewline "$Game\steam_appid.txt" "$AppId" }

    $env:L4D2VR_HEADLESS = '1'
    $env:L4D2VR_HEADLESS_PORT = "$Port"
    $env:SteamAppId = "$AppId"
    $env:SteamGameId = "$AppId"
    # As run.sh; engine_no_focus_sleep 0: the window may never have the focus on its desktop, and
    # without focus the engine sleeps every frame.
    $options = @('+r_hunkalloclightmaps', '0', '-novid', '-nosound', '-condebug', '-netconport', "$NetconPort",
        '+engine_no_focus_sleep', '0') + $Rest
    $line = (@("$Game\portal2.exe") + $options | ForEach-Object {
        if ($_ -eq '' -or $_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
    $desktop = if ($Visible) { $null } else { $DesktopName }
    Save-Files
    try { $gamePid = [HeadlessWindows]::Start($desktop, "$Game\portal2.exe", $line, $Game) }
    catch { Restore-Files; throw }
    Set-Content "$State\pid" $gamePid
    Set-Content "$State\desktop" $(if ($Visible) { 'Default' } else { $DesktopName })

    $deadline = (Get-Date).AddSeconds(120)
    while ((Get-Date) -lt $deadline) {
        if (Test-Port $Port) {
            "running: control 127.0.0.1:$Port, console 127.0.0.1:$NetconPort (tools/headless/ctl.py)"
            return
        }
        if (-not (Get-TestGame)) {
            Remove-Item "$State\pid"
            Restore-Files
            throw 'the game ended during start, see: run.ps1 log'
        }
        Start-Sleep 1
    }
    throw 'no control connection after 120 s, see: run.ps1 log, run.ps1 screen'
}

function Stop-Game {
    $process = Get-TestGame
    if ($process) {
        $process | Stop-Process -Force
        $process.WaitForExit(20000) | Out-Null
        if (-not $process.HasExited) { throw "portal2.exe ($($process.Id)) doesn't end; files not put back" }
        'stopped'
    }
    Remove-Item "$State\pid" -ErrorAction SilentlyContinue
    Restore-Files
}

function Show-Log {
    foreach ($file in "$Game\l4d2vr_debug.log", "$Game\openvr_headless.log", "$Game\portalreloaded\console.log") {
        "== $file"
        if (Test-Path $file) { Get-Content -Tail 40 $file }
    }
}

function Save-Screen($file) {
    if (-not $file) { $file = "$State\screen.png" }
    $file = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($file)
    $process = Get-TestGame
    if (-not $process) { throw 'no game started by run.ps1 start is running' }
    Add-Type -TypeDefinition $Native
    Add-Type -AssemblyName System.Drawing
    $width = 0
    $height = 0
    $pixels = [HeadlessWindows]::Capture((Get-Content "$State\desktop"), $process.Id, [ref]$width, [ref]$height)
    if (-not $pixels) { throw 'the game has no visible window' }
    $bitmap = New-Object System.Drawing.Bitmap $width, $height, ([System.Drawing.Imaging.PixelFormat]::Format32bppRgb)
    $data = $bitmap.LockBits((New-Object System.Drawing.Rectangle 0, 0, $width, $height),
        [System.Drawing.Imaging.ImageLockMode]::WriteOnly, $bitmap.PixelFormat)
    [System.Runtime.InteropServices.Marshal]::Copy($pixels, 0, $data.Scan0, $pixels.Length)
    $bitmap.UnlockBits($data)
    $bitmap.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    $file
}

switch ($Command) {
    'install' { Install $Rest[0] }
    'uninstall' { Uninstall }
    'start' { Start-Game }
    'stop' { Stop-Game }
    'log' { Show-Log }
    'screen' { Save-Screen $Rest[0] }
    default { Get-Content $PSCommandPath -TotalCount 18 | Select-Object -Skip 1; exit 1 }
}
