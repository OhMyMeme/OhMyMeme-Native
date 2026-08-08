param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",

    [ValidateSet("1", "1.25", "1.5")]
    [string]$WebViewScaleFactor = "1"
)

$ErrorActionPreference = "Stop"

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class OhMyMemeNativeSmoke {
    public delegate bool EnumWindowsProc(IntPtr window, IntPtr parameter);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc callback, IntPtr parameter);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowText(IntPtr window, StringBuilder text, int count);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect rect);

    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr window, IntPtr deviceContext, uint flags);

    [DllImport("user32.dll")]
    public static extern IntPtr GetWindowDpiAwarenessContext(IntPtr window);

    [DllImport("user32.dll")]
    public static extern bool AreDpiAwarenessContextsEqual(IntPtr first, IntPtr second);

    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);

    [DllImport("user32.dll", EntryPoint = "GetClassLongPtrW")]
    public static extern IntPtr GetClassLongPtr(IntPtr window, int index);

    public static bool IsPerMonitorV2(IntPtr window) {
        return AreDpiAwarenessContextsEqual(
            GetWindowDpiAwarenessContext(window),
            new IntPtr(-4)
        );
    }

    public static IntPtr GetWindowIcon(IntPtr window, bool small) {
        IntPtr icon = SendMessage(
            window,
            0x007F,
            new IntPtr(small ? 0 : 1),
            IntPtr.Zero
        );
        if (icon != IntPtr.Zero) {
            return icon;
        }
        return GetClassLongPtr(window, small ? -34 : -14);
    }

    public struct Rect {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }
}
"@

function Get-AppWindows {
    param([int]$ProcessId)

    $found = New-Object System.Collections.Generic.List[object]
    [OhMyMemeNativeSmoke]::EnumWindows({
        param($window, $parameter)
        $windowProcessId = [uint32]0
        [OhMyMemeNativeSmoke]::GetWindowThreadProcessId(
            $window,
            [ref]$windowProcessId
        ) | Out-Null
        if ($windowProcessId -eq $ProcessId -and
            [OhMyMemeNativeSmoke]::IsWindowVisible($window)) {
            $title = New-Object System.Text.StringBuilder 256
            [OhMyMemeNativeSmoke]::GetWindowText(
                $window,
                $title,
                $title.Capacity
            ) | Out-Null
            $rect = New-Object OhMyMemeNativeSmoke+Rect
            [OhMyMemeNativeSmoke]::GetWindowRect($window, [ref]$rect) | Out-Null
            $found.Add([pscustomobject]@{
                Handle = $window
                Title = $title.ToString()
                Left = $rect.Left
                Top = $rect.Top
                Width = $rect.Right - $rect.Left
                Height = $rect.Bottom - $rect.Top
                DpiPerMonitorV2 = [OhMyMemeNativeSmoke]::IsPerMonitorV2($window)
                BigIcon = [OhMyMemeNativeSmoke]::GetWindowIcon($window, $false) -ne [IntPtr]::Zero
                SmallIcon = [OhMyMemeNativeSmoke]::GetWindowIcon($window, $true) -ne [IntPtr]::Zero
            })
        }
        return $true
    }, [IntPtr]::Zero) | Out-Null
    return $found.ToArray()
}

function Save-WindowCapture {
    param(
        [object]$Window,
        [string]$Path
    )

    $bitmap = New-Object System.Drawing.Bitmap $Window.Width, $Window.Height
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try {
        $deviceContext = $graphics.GetHdc()
        try {
            $printed = [OhMyMemeNativeSmoke]::PrintWindow(
                $Window.Handle,
                $deviceContext,
                2
            )
        } finally {
            $graphics.ReleaseHdc($deviceContext)
        }
        $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
        $colors = New-Object "System.Collections.Generic.HashSet[int]"
        $bright = 0
        $samples = 0
        for ($y = 0; $y -lt $bitmap.Height; $y += 10) {
            for ($x = 0; $x -lt $bitmap.Width; $x += 10) {
                $color = $bitmap.GetPixel($x, $y)
                $colors.Add($color.ToArgb()) | Out-Null
                $samples += 1
                if (($color.R + $color.G + $color.B) -gt 600) {
                    $bright += 1
                }
            }
        }
        return [pscustomobject]@{
            Title = $Window.Title
            Bounds = "$($Window.Left),$($Window.Top),$($Window.Width)x$($Window.Height)"
            PrintWindow = $printed
            Colors = $colors.Count
            Bright = $bright
            Samples = $samples
            DpiPerMonitorV2 = $Window.DpiPerMonitorV2
            BigIcon = $Window.BigIcon
            SmallIcon = $Window.SmallIcon
            File = $Path
        }
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

function Stop-ProcessTree {
    param([int]$ProcessId)

    $processes = @(Get-CimInstance Win32_Process)
    $ids = New-Object "System.Collections.Generic.List[int]"
    $ids.Add($ProcessId)
    do {
        $added = 0
        foreach ($process in $processes) {
            if ($ids.Contains([int]$process.ParentProcessId) -and
                -not $ids.Contains([int]$process.ProcessId)) {
                $ids.Add([int]$process.ProcessId)
                $added += 1
            }
        }
    } while ($added -gt 0)
    foreach ($id in $ids.ToArray() | Sort-Object -Descending) {
        Stop-Process -Id $id -Force -ErrorAction SilentlyContinue
    }
}

$repository = Split-Path -Parent $PSScriptRoot
$preset = if ($Configuration -eq "Release") { "windows-release" } else { "windows-debug" }
$executable = Join-Path $repository "build\$preset\ohmymeme_native.exe"
$artifactRoot = Join-Path $repository "build\$preset\artifacts"
$smokeRoot = Join-Path $repository "build\hidden-smoke-appdata"
$runRoot = Join-Path $smokeRoot ([guid]::NewGuid().ToString("N"))
$runtimeRoot = Join-Path ([System.IO.Path]::GetTempPath()) "OhMyMemeNativeHiddenSmoke"
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
New-Item -ItemType Directory -Path $runRoot -Force | Out-Null

$oldAppData = $env:APPDATA
$oldWebViewArguments = $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS
$env:APPDATA = $runRoot
$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS =
    "--force-device-scale-factor=$WebViewScaleFactor"
$process = $null
try {
    $startParameters = @{
        FilePath = $executable
        ArgumentList = "--hidden-smoke"
        PassThru = $true
        WindowStyle = "Hidden"
    }
    $process = Start-Process @startParameters
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        Start-Sleep -Milliseconds 500
        $windows = @(Get-AppWindows -ProcessId $process.Id)
    } while ($windows.Count -lt 2 -and [DateTime]::UtcNow -lt $deadline)
    if ($windows.Count -lt 2) {
        throw "Expected two visible off-screen windows, found $($windows.Count)."
    }

    Start-Sleep -Seconds 4
    $captures = @()
    foreach ($window in ($windows | Sort-Object Width -Descending)) {
        $name = if ($window.Width -gt 600) {
            "main-window-hidden-smoke-$WebViewScaleFactor.png"
        } else {
            "settings-window-hidden-smoke-$WebViewScaleFactor.png"
        }
        $captures += Save-WindowCapture -Window $window `
            -Path (Join-Path $artifactRoot $name)
    }
    $listeners = @(
        Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
            Where-Object OwningProcess -eq $process.Id |
            Select-Object LocalAddress, LocalPort, OwningProcess
    )
    if (@($captures | Where-Object {
        -not $_.PrintWindow -or $_.Colors -lt 10
    }).Count -gt 0) {
        throw "A captured window was blank or PrintWindow failed."
    }
    if (@($windows | Where-Object {
        -not $_.DpiPerMonitorV2 -or -not $_.BigIcon -or -not $_.SmallIcon
    }).Count -gt 0) {
        throw "A window lacks PerMonitorV2 awareness or an application icon."
    }
    [pscustomobject]@{
        ProcessId = $process.Id
        WebViewScaleFactor = $WebViewScaleFactor
        Captures = $captures
        Listeners = $listeners
    } | ConvertTo-Json -Depth 5
} finally {
    $env:APPDATA = $oldAppData
    $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = $oldWebViewArguments
    if ($process -and -not $process.HasExited) {
        Stop-ProcessTree -ProcessId $process.Id
    }
    Start-Sleep -Milliseconds 500
    $remaining = if ($process) {
        @(Get-Process -Id $process.Id -ErrorAction SilentlyContinue).Count
    } else {
        0
    }
    $listenersAfter = if ($process) {
        @(
            Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
                Where-Object OwningProcess -eq $process.Id
        ).Count
    } else {
        0
    }
    Write-Output "CLEANUP_PROCESS_REMAINING=$remaining"
    Write-Output "CLEANUP_LISTENER_REMAINING=$listenersAfter"
    $resolvedSmokeRoot = [System.IO.Path]::GetFullPath($smokeRoot)
    $resolvedRunRoot = [System.IO.Path]::GetFullPath($runRoot)
    if ($resolvedRunRoot.StartsWith(
        $resolvedSmokeRoot + [System.IO.Path]::DirectorySeparatorChar,
        [System.StringComparison]::OrdinalIgnoreCase
    )) {
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force `
            -ErrorAction SilentlyContinue
    }
    $resolvedRuntimeRoot = [System.IO.Path]::GetFullPath($runtimeRoot)
    if ([System.IO.Path]::GetFileName($resolvedRuntimeRoot) -eq
        "OhMyMemeNativeHiddenSmoke") {
        Remove-Item -LiteralPath $resolvedRuntimeRoot -Recurse -Force `
            -ErrorAction SilentlyContinue
    }
}
