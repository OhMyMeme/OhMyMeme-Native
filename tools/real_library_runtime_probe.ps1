param(
    [string]$SourceDataRoot = "$env:LOCALAPPDATA\OhMyMemeNative",
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateRange(90, 3600)]
    [int]$DurationSeconds = 300,
    [int]$SampleMilliseconds = 500,
    [string]$OutputPath = ""
)

$ErrorActionPreference = "Stop"
$repository = Split-Path -Parent $PSScriptRoot
$executable = Join-Path $repository (
    "build\windows-$($Configuration.ToLower())\ohmymeme_native.exe"
)
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
    throw "Native executable not found: $executable"
}

$source = [IO.Path]::GetFullPath($SourceDataRoot)
if (-not (Test-Path -LiteralPath $source -PathType Container)) {
    throw "Source data root not found: $source"
}
$reparsePoints = @(
    Get-ChildItem -LiteralPath $source -Recurse -Force -ErrorAction Stop |
        Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }
)
if ($reparsePoints.Count -ne 0) {
    throw "Source data root contains reparse points."
}

if (-not $OutputPath) {
    $OutputPath = Join-Path $repository (
        "build\windows-$($Configuration.ToLower())\artifacts\" +
        "real-library-runtime-$($Configuration.ToLower()).json"
    )
}
$resolvedOutput = [IO.Path]::GetFullPath($OutputPath)
$artifactRoot = Split-Path -Parent $resolvedOutput
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null

$runRoot = Join-Path $artifactRoot (
    "real-library-runtime-" + [guid]::NewGuid().ToString("N")
)
$roamingRoot = Join-Path $runRoot "Roaming"
$localRoot = Join-Path $runRoot "Local"
$tempRoot = Join-Path $runRoot "Temp"
$isolatedData = Join-Path $localRoot "OhMyMemeNative"
$isolatedSettings = Join-Path $roamingRoot "OhMyMemeNative"
New-Item -ItemType Directory -Path $roamingRoot, $localRoot, $tempRoot,
    $isolatedData, $isolatedSettings -Force | Out-Null

function Get-ProcessTreeIds {
    param([int]$RootId)
    $processes = @(Get-CimInstance Win32_Process)
    $ids = New-Object "System.Collections.Generic.List[int]"
    $ids.Add($RootId)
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
    return $ids.ToArray()
}

function Get-Sample {
    param([int[]]$Ids, [double]$ElapsedSeconds)
    $rows = @(
        Get-Process -Id $Ids -ErrorAction SilentlyContinue |
            Select-Object Id, ProcessName, WorkingSet64, PrivateMemorySize64,
                PagedMemorySize64, Handles, Threads
    )
    $workingSet = [int64]0
    $privateBytes = [int64]0
    $pagedBytes = [int64]0
    $handles = 0
    $threads = 0
    foreach ($row in $rows) {
        $workingSet += [int64]$row.WorkingSet64
        $privateBytes += [int64]$row.PrivateMemorySize64
        $pagedBytes += [int64]$row.PagedMemorySize64
        $handles += [int]$row.Handles
        $threads += @($row.Threads).Count
    }
    return [pscustomobject]@{
        TimestampUtc = [DateTime]::UtcNow.ToString("o")
        ElapsedSeconds = [Math]::Round($ElapsedSeconds, 3)
        ProcessCount = $rows.Count
        WorkingSetBytes = $workingSet
        PrivateBytes = $privateBytes
        PagedBytes = $pagedBytes
        HandleCount = $handles
        ThreadCount = $threads
    }
}

function Get-Average {
    param([object[]]$Rows, [string]$Property)
    if ($Rows.Count -eq 0) {
        return 0
    }
    return [int64](($Rows | Measure-Object $Property -Average).Average)
}

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class NativeRuntimeProbeWindow {
    private delegate bool EnumWindowsProc(IntPtr window, IntPtr parameter);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr parameter);

    [DllImport("user32.dll")]
    private static extern bool EnumChildWindows(IntPtr parent, EnumWindowsProc callback, IntPtr parameter);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);

    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr window, int command);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter,
        int x, int y, int width, int height, uint flags);

    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr window, IntPtr deviceContext, uint flags);

    public static IntPtr[] TopLevelWindows(uint processId) {
        var result = new List<IntPtr>();
        EnumWindows((window, parameter) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner == processId) result.Add(window);
            return true;
        }, IntPtr.Zero);
        return result.ToArray();
    }

    public static IntPtr[] ChildWindows(IntPtr parent) {
        var result = new List<IntPtr>();
        EnumChildWindows(parent, (window, parameter) => {
            result.Add(window);
            return true;
        }, IntPtr.Zero);
        return result.ToArray();
    }
}
"@
Add-Type -AssemblyName System.Drawing

$sourceDb = Join-Path $source "memes.db"
$sourceManifest = Join-Path $source "meme-index.json"
$sourceDbHashBefore = if (Test-Path -LiteralPath $sourceDb) {
    (Get-FileHash -LiteralPath $sourceDb -Algorithm SHA256).Hash
} else { "" }
$sourceManifestHashBefore = if (Test-Path -LiteralPath $sourceManifest) {
    (Get-FileHash -LiteralPath $sourceManifest -Algorithm SHA256).Hash
} else { "" }

& robocopy $source $isolatedData /E /XD WebView2 /R:1 /W:1 /NFL /NDL /NJH /NJS /NP |
    Out-Null
if ($LASTEXITCODE -ge 8) {
    throw "Failed to create isolated data copy: robocopy exit $LASTEXITCODE"
}

[IO.File]::WriteAllText(
    (Join-Path $isolatedSettings "data-root.txt"),
    $isolatedData,
    (New-Object Text.UTF8Encoding($false))
)
$safeSettings = [ordered]@{
    sync_auto_sync = $false
    qqnt_auto_sync_enabled = $false
    wechat_auto_sync_enabled = $false
    auto_start = $false
    silent_start = $true
    hotkey = "Ctrl+Shift+Alt+F11"
    quick_collect_hotkey = "Ctrl+Shift+Alt+F12"
}
[IO.File]::WriteAllText(
    (Join-Path $isolatedSettings "config.json"),
    ($safeSettings | ConvertTo-Json),
    (New-Object Text.UTF8Encoding($false))
)

$sourceFiles = @(
    Get-ChildItem -LiteralPath $source -File -Recurse -Force |
        Where-Object { $_.FullName -notlike "$source\WebView2\*" }
)
$isolatedFiles = @(
    Get-ChildItem -LiteralPath $isolatedData -File -Recurse -Force
)
if ($sourceFiles.Count -ne $isolatedFiles.Count -or
    ($sourceFiles | Measure-Object Length -Sum).Sum -ne
        ($isolatedFiles | Measure-Object Length -Sum).Sum) {
    throw "Isolated data copy does not match the source file ledger."
}

$startInfo = New-Object Diagnostics.ProcessStartInfo
$startInfo.FileName = $executable
$startInfo.Arguments = ""
$startInfo.WorkingDirectory = Split-Path -Parent $executable
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $false
$startInfo.WindowStyle = [Diagnostics.ProcessWindowStyle]::Minimized
$startInfo.EnvironmentVariables["APPDATA"] = $roamingRoot
$startInfo.EnvironmentVariables["LOCALAPPDATA"] = $localRoot
$startInfo.EnvironmentVariables["TEMP"] = $tempRoot
$startInfo.EnvironmentVariables["TMP"] = $tempRoot

$process = $null
$shutdownProcess = $null
$samples = New-Object "System.Collections.Generic.List[object]"
$interactionCount = 0
$mainWindow = [IntPtr]::Zero
$stopwatch = [Diagnostics.Stopwatch]::StartNew()
try {
    $process = [Diagnostics.Process]::Start($startInfo)
    $startupDeadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        Start-Sleep -Milliseconds 250
        $windows = @(
            [NativeRuntimeProbeWindow]::TopLevelWindows([uint32]$process.Id)
        )
        if ($windows.Count -gt 0) {
            $mainWindow = $windows[0]
        }
    } while ($mainWindow -eq [IntPtr]::Zero -and
             [DateTime]::UtcNow -lt $startupDeadline -and
             -not $process.HasExited)
    if ($process.HasExited) {
        throw "Isolated Native process exited with code $($process.ExitCode)."
    }
    if ($mainWindow -eq [IntPtr]::Zero) {
        throw "Isolated Native main window was not created."
    }

    [NativeRuntimeProbeWindow]::SetWindowPos(
        $mainWindow, [IntPtr]::Zero, 10000, 10000, 700, 500, 0x0010
    ) | Out-Null
    [NativeRuntimeProbeWindow]::ShowWindow($mainWindow, 9) | Out-Null
    Start-Sleep -Seconds 5

    $capturePath = [IO.Path]::ChangeExtension($resolvedOutput, ".png")
    $bitmap = New-Object Drawing.Bitmap 700, 500
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        $deviceContext = $graphics.GetHdc()
        try {
            $printed = [NativeRuntimeProbeWindow]::PrintWindow(
                $mainWindow, $deviceContext, 2
            )
        } finally {
            $graphics.ReleaseHdc($deviceContext)
        }
        $colors = New-Object "System.Collections.Generic.HashSet[int]"
        for ($y = 0; $y -lt $bitmap.Height; $y += 10) {
            for ($x = 0; $x -lt $bitmap.Width; $x += 10) {
                $colors.Add($bitmap.GetPixel($x, $y).ToArgb()) | Out-Null
            }
        }
        $bitmap.Save($capturePath, [Drawing.Imaging.ImageFormat]::Png)
        if (-not $printed -or $colors.Count -lt 10) {
            throw "Isolated Native page did not render nonblank content."
        }
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }

    $nextInteraction = 10.0
    while ($stopwatch.Elapsed.TotalSeconds -lt $DurationSeconds -and
           -not $process.HasExited) {
        Start-Sleep -Milliseconds $SampleMilliseconds
        $elapsed = $stopwatch.Elapsed.TotalSeconds
        if ($elapsed -ge $nextInteraction) {
            [NativeRuntimeProbeWindow]::PostMessage(
                $mainWindow, 0x0312, [IntPtr]1, [IntPtr]::Zero
            ) | Out-Null
            $isNowVisible = ($interactionCount % 2) -eq 1
            if ($isNowVisible) {
                Start-Sleep -Milliseconds 500
                foreach ($child in [NativeRuntimeProbeWindow]::ChildWindows($mainWindow)) {
                    for ($index = 0; $index -lt 20; $index += 1) {
                        $wheel = [IntPtr]([int64](-120) -shl 16)
                        [NativeRuntimeProbeWindow]::PostMessage(
                            $child, 0x020A, $wheel, [IntPtr]::Zero
                        ) | Out-Null
                    }
                }
            }
            $interactionCount += 1
            $nextInteraction += 10.0
        }
        $ids = Get-ProcessTreeIds -RootId $process.Id
        $samples.Add((Get-Sample -Ids $ids -ElapsedSeconds $elapsed))
    }
    if ($process.HasExited) {
        throw "Isolated Native process exited during the stability probe."
    }

    $shutdownProcess = Start-Process -FilePath $executable -ArgumentList @(
        "--shutdown-for-update", ('"' + $executable + '"')
    ) -WindowStyle Hidden -PassThru -Wait
    if ($shutdownProcess.ExitCode -ne 0) {
        throw "Shutdown helper exited with code $($shutdownProcess.ExitCode)."
    }
    if (-not $process.WaitForExit(20000)) {
        throw "Isolated Native process did not exit cleanly."
    }
    if ($process.ExitCode -ne 0) {
        throw "Isolated Native process exited with code $($process.ExitCode)."
    }
} finally {
    $stopwatch.Stop()
    if ($process -and -not $process.HasExited) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
}

Start-Sleep -Milliseconds 800
$sampleArray = $samples.ToArray()
if ($sampleArray.Count -eq 0) {
    throw "The runtime probe did not capture samples."
}
$steadyStart = @(
    $sampleArray | Where-Object {
        $_.ElapsedSeconds -ge 30 -and $_.ElapsedSeconds -lt 60
    }
)
$steadyEnd = @(
    $sampleArray | Where-Object {
        $_.ElapsedSeconds -ge ($DurationSeconds - 30)
    }
)
$startWorkingSet = Get-Average -Rows $steadyStart -Property "WorkingSetBytes"
$endWorkingSet = Get-Average -Rows $steadyEnd -Property "WorkingSetBytes"
$startPrivate = Get-Average -Rows $steadyStart -Property "PrivateBytes"
$endPrivate = Get-Average -Rows $steadyEnd -Property "PrivateBytes"
$workingSetGrowthPercent = if ($startWorkingSet -gt 0) {
    [Math]::Round((($endWorkingSet - $startWorkingSet) * 100.0) /
        $startWorkingSet, 3)
} else { 0 }
$privateGrowthPercent = if ($startPrivate -gt 0) {
    [Math]::Round((($endPrivate - $startPrivate) * 100.0) /
        $startPrivate, 3)
} else { 0 }

$sourceDbHashAfter = if (Test-Path -LiteralPath $sourceDb) {
    (Get-FileHash -LiteralPath $sourceDb -Algorithm SHA256).Hash
} else { "" }
$sourceManifestHashAfter = if (Test-Path -LiteralPath $sourceManifest) {
    (Get-FileHash -LiteralPath $sourceManifest -Algorithm SHA256).Hash
} else { "" }
$remainingProcesses = @(
    Get-CimInstance Win32_Process | Where-Object {
        $_.ExecutablePath -and
        $_.ExecutablePath.Equals(
            $executable, [StringComparison]::OrdinalIgnoreCase
        )
    }
)
$remainingListeners = if ($process) {
    @(
        Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
            Where-Object OwningProcess -eq $process.Id
    ).Count
} else { 0 }

$report = [ordered]@{
    Schema = 1
    Configuration = $Configuration
    DurationSeconds = $DurationSeconds
    SampleMilliseconds = $SampleMilliseconds
    InteractionCycles = $interactionCount
    NonblankCapture = $capturePath
    SourceDataRoot = $source
    IsolatedDataRoot = $isolatedData
    SourceFileCount = $sourceFiles.Count
    SourceBytes = [int64](($sourceFiles | Measure-Object Length -Sum).Sum)
    SourceDatabaseUnchanged = $sourceDbHashBefore -eq $sourceDbHashAfter
    SourceManifestUnchanged = $sourceManifestHashBefore -eq $sourceManifestHashAfter
    CleanShutdown = $process.ExitCode -eq 0
    RemainingNativeProcesses = $remainingProcesses.Count
    RemainingListeners = $remainingListeners
    Summary = [ordered]@{
        PeakWorkingSetBytes = [int64](
            ($sampleArray | Measure-Object WorkingSetBytes -Maximum).Maximum
        )
        PeakPrivateBytes = [int64](
            ($sampleArray | Measure-Object PrivateBytes -Maximum).Maximum
        )
        PeakHandleCount = [int](
            ($sampleArray | Measure-Object HandleCount -Maximum).Maximum
        )
        PeakThreadCount = [int](
            ($sampleArray | Measure-Object ThreadCount -Maximum).Maximum
        )
        SteadyStartWorkingSetBytes = $startWorkingSet
        SteadyEndWorkingSetBytes = $endWorkingSet
        WorkingSetGrowthPercent = $workingSetGrowthPercent
        SteadyStartPrivateBytes = $startPrivate
        SteadyEndPrivateBytes = $endPrivate
        PrivateBytesGrowthPercent = $privateGrowthPercent
        StartHandleCount = $steadyStart[0].HandleCount
        EndHandleCount = $steadyEnd[-1].HandleCount
        StartThreadCount = $steadyStart[0].ThreadCount
        EndThreadCount = $steadyEnd[-1].ThreadCount
    }
    Samples = $sampleArray
}
[IO.File]::WriteAllText(
    $resolvedOutput,
    ($report | ConvertTo-Json -Depth 6),
    (New-Object Text.UTF8Encoding($false))
)
$report | ConvertTo-Json -Depth 6
