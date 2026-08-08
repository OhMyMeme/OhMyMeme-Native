param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("1", "1.25", "1.5")]
    [string]$WebViewScaleFactor = "1",
    [int]$DurationSeconds = 8,
    [int]$SampleMilliseconds = 250,
    [string]$OutputPath = ""
)

$ErrorActionPreference = "Stop"
$repository = Split-Path -Parent $PSScriptRoot
$executable = Join-Path $repository "build\windows-$($Configuration.ToLower())\ohmymeme_native.exe"
if (-not (Test-Path -LiteralPath $executable)) {
    throw "Native executable not found: $executable"
}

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
    param([int[]]$Ids)
    $rows = @(
        Get-Process -Id $Ids -ErrorAction SilentlyContinue |
            Select-Object Id, ProcessName, WorkingSet64, PagedMemorySize64,
                PrivateMemorySize64, VirtualMemorySize64, Handles, Threads
    )
    $threadCount = 0
    $handleCount = 0
    $workingSet = [int64]0
    $privateBytes = [int64]0
    $pagedBytes = [int64]0
    foreach ($row in $rows) {
        $threadCount += @($row.Threads).Count
        $handleCount += [int]$row.Handles
        $workingSet += [int64]$row.WorkingSet64
        $privateBytes += [int64]$row.PrivateMemorySize64
        $pagedBytes += [int64]$row.PagedMemorySize64
    }
    [pscustomobject]@{
        TimestampUtc = [DateTime]::UtcNow.ToString("o")
        ProcessCount = $rows.Count
        WorkingSetBytes = $workingSet
        PrivateBytes = $privateBytes
        PagedBytes = $pagedBytes
        HandleCount = $handleCount
        ThreadCount = $threadCount
    }
}

$oldAppData = $env:APPDATA
$oldWebViewArguments = $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS
$runRoot = Join-Path $env:TEMP ("OhMyMemeNativePerf-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
$env:APPDATA = $runRoot
$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS =
    "--force-device-scale-factor=$WebViewScaleFactor"
$process = $null
$samples = New-Object "System.Collections.Generic.List[object]"
try {
    $process = Start-Process -FilePath $executable -ArgumentList "--hidden-smoke" `
        -WindowStyle Hidden -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds($DurationSeconds)
    do {
        Start-Sleep -Milliseconds $SampleMilliseconds
        $ids = Get-ProcessTreeIds -RootId $process.Id
        $sample = Get-Sample -Ids $ids
        $samples.Add($sample)
    } while ([DateTime]::UtcNow -lt $deadline -and
             -not $process.HasExited)
    $sampleArray = $samples.ToArray()
    $peakWorkingSet = ($sampleArray | Measure-Object WorkingSetBytes -Maximum).Maximum
    $peakPrivateBytes = ($sampleArray | Measure-Object PrivateBytes -Maximum).Maximum
    $peakHandles = ($sampleArray | Measure-Object HandleCount -Maximum).Maximum
    $peakThreads = ($sampleArray | Measure-Object ThreadCount -Maximum).Maximum
    $report = [pscustomobject]@{
        Schema = 1
        Configuration = $Configuration
        WebViewScaleFactor = $WebViewScaleFactor
        DurationSeconds = $DurationSeconds
        SampleMilliseconds = $SampleMilliseconds
        RootProcessId = $process.Id
        Summary = [pscustomobject]@{
            PeakWorkingSetBytes = $peakWorkingSet
            PeakPrivateBytes = $peakPrivateBytes
            PeakHandleCount = $peakHandles
            PeakThreadCount = $peakThreads
            FinalWorkingSetBytes = $sampleArray[-1].WorkingSetBytes
            FinalPrivateBytes = $sampleArray[-1].PrivateBytes
            FinalHandleCount = $sampleArray[-1].HandleCount
            FinalThreadCount = $sampleArray[-1].ThreadCount
        }
        Samples = $sampleArray
    }
    $json = $report | ConvertTo-Json -Depth 5
    if ($OutputPath) {
        $resolvedOutput = [System.IO.Path]::GetFullPath($OutputPath)
        New-Item -ItemType Directory -Path (Split-Path -Parent $resolvedOutput) `
            -Force | Out-Null
        [System.IO.File]::WriteAllText(
            $resolvedOutput,
            $json,
            (New-Object System.Text.UTF8Encoding($false))
        )
    }
    $json
} finally {
    $env:APPDATA = $oldAppData
    $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = $oldWebViewArguments
    if ($process -and -not $process.HasExited) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Milliseconds 500
    Remove-Item -LiteralPath $runRoot -Recurse -Force -ErrorAction SilentlyContinue
}
