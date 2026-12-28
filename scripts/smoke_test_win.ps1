<#
.SYNOPSIS
End-to-end Windows live smoke test for UrGLDrv on OldUnreal UT99 v469f (Win64 and Win32).

.DESCRIPTION
Runs real UnrealTournament.exe launches in an isolated sandbox and checks:
  1. DPI-aware real desktop screenshots cropped to the ACTUAL game window client rect are
     NOT blank (not solid white, not solid black, and pixel standard deviation >= 2.0), so
     desktop wallpaper/taskbars can never mask a blank game window.
  2. Internal URGL_DUMP_PATH P6 PPM frame dumps exist, have valid P6 headers + exact byte
     length, and contain non-blank pixels.
  3. Startup completes with responding=True and zero UrGLDrv / OpenGL errors, zero
     ChangeDisplaySettingsW failures, and zero "3D hardware initialization failed" retries.
  4. Covers stock RC7 Default.ini (1024x768 fullscreen mode snapping), windowed + UWindow
     menu (ESC), Recommended UrGLDrv.ini (4x MSAA + ToneMap=3 + Bloom + GTAO + SSR) on
     DM-Deck16][, and borderless fullscreen + verified Alt+Enter fullscreen/windowed toggle.

.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\smoke_test_win.ps1 `
    -SandboxRoot C:\Users\shino\ut99-rc7-test `
    -BuildRoot C:\Users\shino\urgl-build
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$SandboxRoot,
    [Parameter(Mandatory = $true)]
    [string]$BuildRoot,
    [string]$OutDir = "",
    [int]$WaitSeconds = 6,
    [double]$MaxInitSeconds = 4.0
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

Add-Type @"
using System;
using System.Runtime.InteropServices;

public static class UrglWin32 {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct POINT {
        public int X;
        public int Y;
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr value);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool SetProcessDPIAware();

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool GetClientRect(IntPtr hwnd, out RECT rect);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool ClientToScreen(IntPtr hwnd, ref POINT pt);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool IsWindowVisible(IntPtr hwnd);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int nIndex);

    public static string EnableDpiAwareness() {
        try {
            if (SetProcessDpiAwarenessContext(new IntPtr(-4))) {
                return "PerMonitorV2";
            }
        } catch (EntryPointNotFoundException) {
        }
        if (SetProcessDPIAware()) {
            return "SystemAware";
        }
        return "Failed";
    }

    public static bool GetClientScreenRect(IntPtr hwnd, out int x, out int y, out int w, out int h) {
        x = y = w = h = 0;
        if (hwnd == IntPtr.Zero || !IsWindowVisible(hwnd)) return false;
        RECT cr;
        if (GetClientRect(hwnd, out cr)) {
            int cw = cr.Right - cr.Left;
            int ch = cr.Bottom - cr.Top;
            if (cw > 0 && ch > 0) {
                POINT tl = new POINT { X = cr.Left, Y = cr.Top };
                if (ClientToScreen(hwnd, ref tl)) {
                    x = tl.X;
                    y = tl.Y;
                    w = cw;
                    h = ch;
                    return true;
                }
            }
        }
        return false;
    }
}
"@

$dpiMode = [UrglWin32]::EnableDpiAwareness()
if ($dpiMode -eq 'Failed') {
    throw "Failed to enable Windows DPI awareness; desktop screenshot coordinates would be unreliable."
}

if (-not $OutDir) {
    $OutDir = Join-Path $SandboxRoot 'smoke_win_results'
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
# Clear stale markers before running so an aborted run can never look like a prior PASS.
Remove-Item -Force (Join-Path $OutDir 'done.txt'), (Join-Path $OutDir 'summary.txt') -ErrorAction SilentlyContinue

function Capture-Screen([string]$path) {
    # Query live physical screen size via GetSystemMetrics instead of cached Screen.PrimaryScreen.Bounds
    # so resolutions stay accurate across ChangeDisplaySettingsW mode transitions.
    $sw = [UrglWin32]::GetSystemMetrics(0)
    $sh = [UrglWin32]::GetSystemMetrics(1)
    if ($sw -le 0 -or $sh -le 0) {
        $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $sw = $b.Width
        $sh = $b.Height
    }
    $bounds = New-Object System.Drawing.Rectangle(0, 0, $sw, $sh)
    $bmp = New-Object System.Drawing.Bitmap($bounds.Width, $bounds.Height)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
        $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $g.Dispose()
    }
    return [pscustomobject]@{
        Bitmap = $bmp
        Bounds = $bounds
    }
}

function Measure-BitmapRegion([System.Drawing.Bitmap]$bmp, [int]$rx, [int]$ry, [int]$rw, [int]$rh) {
    $sx = 64
    $sy = 36
    $sum = 0.0
    $sumSq = 0.0
    $n = 0
    for ($iy = 0; $iy -lt $sy; $iy++) {
        $py = $ry + [int](($iy + 0.5) * $rh / $sy)
        if ($py -lt $ry) { $py = $ry }
        if ($py -ge ($ry + $rh)) { $py = $ry + $rh - 1 }
        for ($ix = 0; $ix -lt $sx; $ix++) {
            $px = $rx + [int](($ix + 0.5) * $rw / $sx)
            if ($px -lt $rx) { $px = $rx }
            if ($px -ge ($rx + $rw)) { $px = $rx + $rw - 1 }
            $c = $bmp.GetPixel($px, $py)
            $luma = 0.2126 * $c.R + 0.7152 * $c.G + 0.0722 * $c.B
            $sum += $luma
            $sumSq += $luma * $luma
            $n++
        }
    }
    $mean = $sum / $n
    $var = [math]::Max(0.0, ($sumSq / $n) - ($mean * $mean))
    $std = [math]::Sqrt($var)
    return [pscustomobject]@{
        Width  = $rw
        Height = $rh
        Mean   = [math]::Round($mean, 2)
        Std    = [math]::Round($std, 2)
    }
}

function Measure-Ppm([string]$path) {
    if (-not (Test-Path $path)) {
        return [pscustomobject]@{ Valid = $false; Reason = 'missing_ppm_dump'; Mean = 0.0; Std = 0.0 }
    }
    $bytes = [System.IO.File]::ReadAllBytes($path)
    if ($bytes.Length -lt 16 -or $bytes[0] -ne 80 -or $bytes[1] -ne 54) {
        return [pscustomobject]@{ Valid = $false; Reason = 'invalid_ppm_magic'; Mean = 0.0; Std = 0.0 }
    }
    # Parse 4 ASCII tokens: P6 <width> <height> <maxval>, skipping whitespace and # comments.
    $idx = 0
    $tokens = New-Object System.Collections.Generic.List[string]
    while ($idx -lt $bytes.Length -and $tokens.Count -lt 4) {
        while ($idx -lt $bytes.Length) {
            $b = $bytes[$idx]
            if ($b -eq 35) {
                while ($idx -lt $bytes.Length -and $bytes[$idx] -ne 10) { $idx++ }
            } elseif ($b -eq 9 -or $b -eq 10 -or $b -eq 13 -or $b -eq 32) {
                $idx++
            } else {
                break
            }
        }
        $start = $idx
        while ($idx -lt $bytes.Length) {
            $b = $bytes[$idx]
            if ($b -eq 9 -or $b -eq 10 -or $b -eq 13 -or $b -eq 32 -or $b -eq 35) { break }
            $idx++
        }
        if ($idx -gt $start) {
            $tokens.Add([System.Text.Encoding]::ASCII.GetString($bytes, $start, $idx - $start))
        }
    }
    if ($tokens.Count -lt 4 -or $tokens[0] -ne 'P6' -or $idx -ge $bytes.Length) {
        return [pscustomobject]@{ Valid = $false; Reason = 'malformed_ppm_header'; Mean = 0.0; Std = 0.0 }
    }
    # Skip the single mandatory whitespace byte after maxval.
    $dataOffset = $idx + 1
    $w = [int]$tokens[1]
    $h = [int]$tokens[2]
    $maxv = [int]$tokens[3]
    $expectedLen = $dataOffset + ($w * $h * 3)
    if ($w -le 0 -or $h -le 0 -or $maxv -ne 255 -or $bytes.Length -ne $expectedLen) {
        return [pscustomobject]@{ Valid = $false; Reason = "invalid_ppm_size(${w}x${h},got=$($bytes.Length),want=$expectedLen)"; Mean = 0.0; Std = 0.0 }
    }
    $sx = 64
    $sy = 36
    $sum = 0.0
    $sumSq = 0.0
    $n = 0
    for ($iy = 0; $iy -lt $sy; $iy++) {
        $py = [int](($iy + 0.5) * $h / $sy)
        if ($py -ge $h) { $py = $h - 1 }
        for ($ix = 0; $ix -lt $sx; $ix++) {
            $px = [int](($ix + 0.5) * $w / $sx)
            if ($px -ge $w) { $px = $w - 1 }
            $off = $dataOffset + (($py * $w + $px) * 3)
            $luma = 0.2126 * $bytes[$off] + 0.7152 * $bytes[$off + 1] + 0.0722 * $bytes[$off + 2]
            $sum += $luma
            $sumSq += $luma * $luma
            $n++
        }
    }
    $mean = $sum / $n
    $std = [math]::Sqrt([math]::Max(0.0, ($sumSq / $n) - ($mean * $mean)))
    if ($std -lt 2.0) {
        return [pscustomobject]@{ Valid = $false; Reason = "blank_ppm_std($([math]::Round($std,2)))"; Mean = [math]::Round($mean, 2); Std = [math]::Round($std, 2) }
    }
    return [pscustomobject]@{ Valid = $true; Reason = 'ok'; Mean = [math]::Round($mean, 2); Std = [math]::Round($std, 2) }
}

function Focus-GameWindow($proc) {
    for ($attempt = 0; $attempt -lt 10; $attempt++) {
        $proc.Refresh()
        if ($proc.HasExited) { return $false }
        $h = $proc.MainWindowHandle
        if ($h -ne [IntPtr]::Zero) {
            [void][UrglWin32]::SetForegroundWindow($h)
            Start-Sleep -Milliseconds 150
            if ([UrglWin32]::GetForegroundWindow() -eq $h) { return $true }
        }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

function Install-Driver([string]$gameDir, [string]$dllPath, [string]$intPath) {
    $sys = Join-Path $gameDir 'System'
    if (-not (Test-Path $dllPath)) { throw "Missing DLL: $dllPath" }
    if (-not (Test-Path $intPath)) { throw "Missing INT: $intPath" }
    Copy-Item $dllPath (Join-Path $sys 'UrGLDrv.dll') -Force
    Copy-Item $intPath (Join-Path $sys 'UrGLDrv.int') -Force
}

$failures = New-Object System.Collections.Generic.List[string]
$results = New-Object System.Collections.Generic.List[string]

function Run-SmokeCase {
    param(
        [string]$Name,
        [string]$GameDir,
        [string]$Fullscreen,
        [int]$Fx,
        [int]$Fy,
        [string]$MapArg,
        [bool]$RecIni,
        [bool]$PressEsc,
        [bool]$Borderless,
        [bool]$ToggleAltEnter,
        [switch]$CheckCoronas
    )

    $sys = Join-Path $GameDir 'System'
    $ini = Join-Path $sys 'UnrealTournament.ini'
    Copy-Item (Join-Path $sys 'Default.ini') $ini -Force
    Copy-Item (Join-Path $sys 'DefUser.ini') (Join-Path $sys 'User.ini') -Force
    $enc = [System.Text.Encoding]::GetEncoding(1252)
    $txt = [System.IO.File]::ReadAllText($ini, $enc)
    $txt = [regex]::Replace($txt, '(?m)^FirstRun=.*$', 'FirstRun=469')
    $txt = [regex]::Replace($txt, '(?m)^GameRenderDevice=.*$', 'GameRenderDevice=UrGLDrv.UrGLRenderDevice')
    $txt = [regex]::Replace($txt, '(?m)^WindowedRenderDevice=.*$', 'WindowedRenderDevice=UrGLDrv.UrGLRenderDevice')
    $txt = [regex]::Replace($txt, '(?m)^RenderDevice=.*$', 'RenderDevice=UrGLDrv.UrGLRenderDevice')
    $txt = [regex]::Replace($txt, '(?m)^StartupFullscreen=.*$', "StartupFullscreen=$Fullscreen")
    if ($Fx -gt 0 -and $Fy -gt 0) {
        $txt = [regex]::Replace($txt, '(?m)^FullscreenViewportX=.*$', "FullscreenViewportX=$Fx")
        $txt = [regex]::Replace($txt, '(?m)^FullscreenViewportY=.*$', "FullscreenViewportY=$Fy")
    }
    if ($Borderless) {
        $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        $txt = [regex]::Replace($txt, '(?m)^WindowedViewportX=.*$', "WindowedViewportX=$($b.Width)")
        $txt = [regex]::Replace($txt, '(?m)^WindowedViewportY=.*$', "WindowedViewportY=$($b.Height)")
    }
    $coronas = 1
    if ($CheckCoronas) {
        $txt = [regex]::Replace($txt, '(?ims)^[ \t]*\[[ \t]*UrGLDrv\.UrGLRenderDevice[ \t]*\].*?(?=^[ \t]*\[|\z)', '')
        $txt += "`r`n[UrGLDrv.UrGLRenderDevice]`r`nCoronas=False`r`n"
        $coronas = 0
    }
    [System.IO.File]::WriteAllText($ini, $txt, $enc)

    Remove-Item -Force (Join-Path $sys 'UrGLDrv.ini') -ErrorAction SilentlyContinue
    Remove-Item -Force (Join-Path $sys 'Running.ini') -ErrorAction SilentlyContinue
    if ($RecIni) {
        @"
[UrGLDrv.UrGLRenderDevice]
MSAA=4
ToneMap=3
Bloom=True
BloomThreshold=0.8
BloomIntensity=0.5
SoftParticles=True
GTAO=True
SSR=True
Sharpen=0.25
SidecarPBR=True
MenuPreviewPBR=True
"@ | Set-Content -Path (Join-Path $sys 'UrGLDrv.ini') -Encoding ASCII
    } elseif ($CheckCoronas) {
        "[UrGLDrv.UrGLRenderDevice]`r`nCoronas=True" | Set-Content -Path (Join-Path $sys 'UrGLDrv.ini') -Encoding ASCII
    }

    $logPath = Join-Path $OutDir "$Name.log"
    $ppmPath = Join-Path $OutDir "$Name.ppm"
    $pngPath = Join-Path $OutDir "$Name.screen.png"
    Remove-Item -Force $logPath,$ppmPath,$pngPath -ErrorAction SilentlyContinue

    $env:URGL_GL_DEBUG = '1'
    $env:URGL_DUMP_FRAME = '90'
    $env:URGL_DUMP_PATH = $ppmPath

    $argParts = New-Object System.Collections.Generic.List[string]
    if ($MapArg) { $argParts.Add("`"$MapArg`"") }
    $argParts.Add('-nohomedir')
    $argParts.Add('-nosound')
    $argParts.Add('-forcelogflush')
    $argParts.Add("-log=`"$logPath`"")
    $argString = ($argParts -join ' ')

    $caseFails = New-Object System.Collections.Generic.List[string]
    $responding = $false
    $stats = [pscustomobject]@{ Width = 0; Height = 0; Mean = 0.0; Std = 0.0 }
    $p = $null
    try {
        $p = Start-Process -FilePath (Join-Path $sys 'UnrealTournament.exe') -ArgumentList $argString -WorkingDirectory $sys -PassThru
        # Windows PowerShell 5.1 needs the process handle cached before exit to read ExitCode.
        $null = $p.Handle
        Start-Sleep -Seconds $WaitSeconds

        if ($ToggleAltEnter -and -not $p.HasExited) {
            if (-not (Focus-GameWindow $p)) {
                $caseFails.Add('alt_enter_not_foreground')
            } else {
                [System.Windows.Forms.SendKeys]::SendWait('%{ENTER}')
                Start-Sleep -Seconds 2
                if (-not (Focus-GameWindow $p)) {
                    $caseFails.Add('alt_enter_second_not_foreground')
                } else {
                    [System.Windows.Forms.SendKeys]::SendWait('%{ENTER}')
                    Start-Sleep -Seconds 2
                }
            }
        }
        if ($PressEsc -and -not $p.HasExited) {
            if (-not (Focus-GameWindow $p)) {
                $caseFails.Add('esc_not_foreground')
            } else {
                [System.Windows.Forms.SendKeys]::SendWait('{ESC}')
                Start-Sleep -Seconds 2
            }
        }

        $p.Refresh()
        $responding = (-not $p.HasExited) -and $p.Responding

        # Bring game window to foreground before capture so occluding windows cannot mask a blank client.
        if ($responding -and -not (Focus-GameWindow $p)) {
            $caseFails.Add('capture_window_not_foreground')
        }
        # Measure strictly the visible game window client rect (never wallpaper/taskbar/titlebar).
        $wx = 0; $wy = 0; $ww = 0; $wh = 0
        $hasRect = $false
        if ($responding -and $p.MainWindowHandle -ne [IntPtr]::Zero) {
            $hasRect = [UrglWin32]::GetClientScreenRect($p.MainWindowHandle, [ref]$wx, [ref]$wy, [ref]$ww, [ref]$wh)
        }
        $cap = Capture-Screen $pngPath
        try {
            if (-not $hasRect -or $ww -lt 64 -or $wh -lt 64) {
                $caseFails.Add("missing_game_window_rect(${ww}x${wh})")
            } else {
                $b = $cap.Bounds
                $ix0 = [math]::Max(0, $wx - $b.X)
                $iy0 = [math]::Max(0, $wy - $b.Y)
                $ix1 = [math]::Min($b.Width, ($wx + $ww) - $b.X)
                $iy1 = [math]::Min($b.Height, ($wy + $wh) - $b.Y)
                $iw = $ix1 - $ix0
                $ih = $iy1 - $iy0
                if ($iw -lt 64 -or $ih -lt 64) {
                    $caseFails.Add("game_window_offscreen(${iw}x${ih})")
                } else {
                    $stats = Measure-BitmapRegion $cap.Bitmap $ix0 $iy0 $iw $ih
                }
            }
        } finally {
            $cap.Bitmap.Dispose()
        }
    } finally {
        if ($p -ne $null) {
            try {
                $p.Refresh()
                if ($p.HasExited) {
                    $caseFails.Add('exited_before_close')
                } elseif (-not $p.CloseMainWindow()) {
                    $caseFails.Add('close_request_failed')
                }
                if (-not $p.WaitForExit(5000)) {
                    $caseFails.Add('shutdown_timeout')
                } elseif ($p.ExitCode -ne 0) {
                    $caseFails.Add("exit_code($($p.ExitCode))")
                }
            } catch {
                $caseFails.Add("shutdown_error($($_.Exception.Message))")
            }
            if (-not $p.HasExited) {
                Stop-Process -InputObject $p -Force -ErrorAction SilentlyContinue
                if (-not $p.WaitForExit(5000)) {
                    throw "$Name failed to terminate after forced shutdown"
                }
            }
        }
        Remove-Item -Force (Join-Path $sys 'Running.ini') -ErrorAction SilentlyContinue
    }

    if (-not $responding) { $caseFails.Add("process_not_responding") }
    $ppmInfo = Measure-Ppm $ppmPath
    if (-not $ppmInfo.Valid) { $caseFails.Add($ppmInfo.Reason) }
    if ($stats.Width -ge 64 -and $stats.Height -ge 64) {
        if ($stats.Std -lt 2.0) { $caseFails.Add("blank_window_low_std($($stats.Std))") }
        if ($stats.Mean -gt 250.0 -and $stats.Std -lt 5.0) { $caseFails.Add("solid_white_window") }
        if ($stats.Mean -lt 3.0 -and $stats.Std -lt 5.0) { $caseFails.Add("solid_black_window") }
    }

    $initSec = -1.0
    if (Test-Path $logPath) {
        $logText = Get-Content -Path $logPath -Raw
        if ($logText -match 'Render device created in ([0-9.]+) seconds') {
            $initSec = [double]$Matches[1]
            if ($initSec -gt $MaxInitSeconds) {
                $caseFails.Add("slow_init(${initSec}s>${MaxInitSeconds}s)")
            }
        } else {
            $caseFails.Add("missing_render_device_created")
        }
        $setResMatches = [regex]::Matches($logText, 'UrGLDrv: SetRes [0-9]+x[0-9]+ (fullscreen|windowed)')
        if ($setResMatches.Count -lt 1) {
            $caseFails.Add("missing_setres_log")
        }
        if ($Fullscreen -eq 'True' -and $logText -notmatch 'UrGLDrv: SetRes [0-9]+x[0-9]+ fullscreen') {
            $caseFails.Add("missing_fullscreen_setres")
        }
        # Engine options come from UnrealTournament.ini and are on unless it says otherwise.
        if ($logText -notmatch "UrGLDrv: VolumetricLighting=1 ShinySurfaces=1 Coronas=$coronas HighDetailActors=1 DetailTextures=1") {
            $caseFails.Add("engine_options_mismatch")
        }
        if ($ToggleAltEnter) {
            # Verify the full windowed -> fullscreen -> windowed round-trip sequence.
            $modes = @()
            foreach ($m in $setResMatches) { $modes += $m.Groups[1].Value }
            if ($modes.Count -lt 3 -or $modes[0] -ne 'windowed' -or $modes[1] -ne 'fullscreen' -or $modes[2] -ne 'windowed') {
                $caseFails.Add("alt_enter_sequence_mismatch($($modes -join '>'))")
            }
        }
        $forbidden = @(
            'Critical:|Fatal error|General protection fault|Assertion failed|appError called',
            'Access violation|EXCEPTION_ACCESS_VIOLATION|Unhandled exception|Developer Backtrace:',
            'UrGLDrv: ApplyFullscreenMode failed',
            'ChangeDisplaySettingsW.*failed',
            'fullscreen display mode unavailable',
            '3D hardware initialization failed',
            'UrGLDrv: GL debug',
            'UrGLDrv: OpenGL error',
            'GL error',
            'UrGLDrv: SwapBuffers failed',
            'UrGLDrv: MakeCurrent failed',
            'UrGLDrv: Rebind .* failed',
            'UrGLDrv: ResizeViewport returned 0',
            'UrGLDrv: no usable .*pixel format',
            'UrGLDrv: rollback failed',
            'UrGLDrv: exception during',
            'UrGLDrv: shader .* failed'
        )
        foreach ($pat in $forbidden) {
            if ($logText -match $pat) {
                $caseFails.Add("log_matched($pat)")
            }
        }
    } else {
        $caseFails.Add("missing_log")
    }

    $status = if ($caseFails.Count -eq 0) { 'PASS' } else { 'FAIL' }
    $detail = if ($caseFails.Count -eq 0) { 'ok' } else { ($caseFails -join ',') }
    $line = "$status $Name dpi=$dpiMode init=${initSec}s win=$($stats.Width)x$($stats.Height) mean=$($stats.Mean) std=$($stats.Std) ppmMean=$($ppmInfo.Mean) ppmStd=$($ppmInfo.Std) detail=$detail"
    $results.Add($line)
    if ($caseFails.Count -gt 0) { $failures.Add($line) }
}

$intPath = Join-Path $BuildRoot 'System\ut99\UrGLDrv.int'
$win64Dir = Join-Path $SandboxRoot 'game_win64'
$win32Dir = Join-Path $SandboxRoot 'game_win32'

foreach ($dir in @($win64Dir, $win32Dir)) {
    $exe = Join-Path $dir 'System\UnrealTournament.exe'
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
        throw "Cannot run smoke cases. Missing game executable at $exe"
    }
}

Install-Driver $win64Dir (Join-Path $BuildRoot 'build_ut99_win64\UrGLDrv.dll') $intPath
Install-Driver $win32Dir (Join-Path $BuildRoot 'build_ut99_win32\UrGLDrv.dll') $intPath

# Win64 cases: stock Default.ini 1024x768 fullscreen snap, menu, Recommended INI on DM-Deck16][, borderless + Alt+Enter.
Run-SmokeCase -Name 'win64_default_1024_full' -GameDir $win64Dir -Fullscreen 'True'  -Fx 1024 -Fy 768  -MapArg '' -RecIni $false -PressEsc $false -Borderless $false -ToggleAltEnter $false
Run-SmokeCase -Name 'win64_windowed_menu'     -GameDir $win64Dir -Fullscreen 'False' -Fx 0    -Fy 0    -MapArg '' -RecIni $false -PressEsc $true  -Borderless $false -ToggleAltEnter $false -CheckCoronas
Run-SmokeCase -Name 'win64_rec_deck'          -GameDir $win64Dir -Fullscreen 'True'  -Fx 1920 -Fy 1200 -MapArg 'DM-Deck16][?spectatoronly=1' -RecIni $true -PressEsc $false -Borderless $false -ToggleAltEnter $false
Run-SmokeCase -Name 'win64_borderless_toggle' -GameDir $win64Dir -Fullscreen 'False' -Fx 1920 -Fy 1200 -MapArg '' -RecIni $false -PressEsc $true  -Borderless $true  -ToggleAltEnter $true

# Win32 cases: stock Default.ini 1024x768 fullscreen snap + Recommended INI on DM-Deck16][.
Run-SmokeCase -Name 'win32_default_1024_full' -GameDir $win32Dir -Fullscreen 'True'  -Fx 1024 -Fy 768  -MapArg '' -RecIni $false -PressEsc $false -Borderless $false -ToggleAltEnter $false
Run-SmokeCase -Name 'win32_rec_deck'          -GameDir $win32Dir -Fullscreen 'True'  -Fx 1920 -Fy 1200 -MapArg 'DM-Deck16][?spectatoronly=1' -RecIni $true -PressEsc $false -Borderless $false -ToggleAltEnter $false

if ($results.Count -eq 0) {
    "FAIL (no smoke cases ran)" | Set-Content -Path (Join-Path $OutDir 'done.txt') -Encoding ASCII
    throw "No smoke cases ran."
}
$results | Set-Content -Path (Join-Path $OutDir 'summary.txt') -Encoding UTF8
if ($failures.Count -gt 0) {
    "FAIL ($($failures.Count) case(s) failed)" | Set-Content -Path (Join-Path $OutDir 'done.txt') -Encoding ASCII
    exit 1
}
"PASS" | Set-Content -Path (Join-Path $OutDir 'done.txt') -Encoding ASCII
exit 0
