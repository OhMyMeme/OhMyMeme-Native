param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [string]$Target = "",
    [string]$TestRegex = "",
    [ValidateRange(30, 7200)]
    [int]$TimeoutSeconds = 1800,
    [switch]$Fresh,
    [switch]$SkipBuild,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$repository = Split-Path -Parent $PSScriptRoot
$preset = if ($Configuration -eq "Release") {
    "windows-release"
} else {
    "windows-debug"
}
$vsRoot = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
$environmentScript = Join-Path $PSScriptRoot "capture_msvc_env.cmd"
$cmake = Join-Path $vsRoot (
    "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
)
$ctest = Join-Path $vsRoot (
    "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe"
)

if (-not ("OhMyMemeNativeErrorMode" -as [type])) {
    Add-Type -TypeDefinition @"
using System.Runtime.InteropServices;

public static class OhMyMemeNativeErrorMode
{
    [DllImport("kernel32.dll")]
    public static extern uint SetErrorMode(uint mode);
}
"@
}

# Prevents inherited crash/error reporting from opening interactive dialogs.
[void][OhMyMemeNativeErrorMode]::SetErrorMode(0x8003)

# Stops a timed-out child and all descendants without opening another window.
function Stop-BackgroundProcessTree {
    param([int]$ProcessId)

    $processes = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)
    $children = @{}
    foreach ($item in $processes) {
        $parent = [int]$item.ParentProcessId
        if (-not $children.ContainsKey($parent)) {
            $children[$parent] = New-Object System.Collections.Generic.List[int]
        }
        $children[$parent].Add([int]$item.ProcessId)
    }
    $ordered = New-Object System.Collections.Generic.List[int]
    function Add-Descendants {
        param([int]$ParentId)
        if (-not $children.ContainsKey($ParentId)) {
            return
        }
        foreach ($childId in $children[$ParentId]) {
            Add-Descendants $childId
            $ordered.Add($childId)
        }
    }
    Add-Descendants $ProcessId
    $ordered.Add($ProcessId)
    foreach ($id in $ordered) {
        Stop-Process -Id $id -Force -ErrorAction SilentlyContinue
    }
}

# Runs one child process without a console window or foreground activation.
function Invoke-BackgroundProcess {
    param(
        [string]$FilePath,
        [string]$Arguments,
        [System.Collections.IDictionary]$Environment = $null
    )

    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $FilePath
    $start.Arguments = $Arguments
    $start.WorkingDirectory = $repository
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [System.Diagnostics.ProcessWindowStyle]::Hidden
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    if ($null -ne $Environment) {
        foreach ($entry in $Environment.GetEnumerator()) {
            $start.EnvironmentVariables[$entry.Key] = [string]$entry.Value
        }
    }

    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $start
    if (-not $process.Start()) {
        throw "Failed to start $FilePath"
    }
    try {
        $process.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal
    } catch {
    }
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
        Stop-BackgroundProcessTree $process.Id
        $process.WaitForExit()
        throw "$FilePath timed out after $TimeoutSeconds seconds"
    }
    $stdout.Result | Write-Output
    $stderr.Result | Write-Output
    if ($process.ExitCode -ne 0) {
        throw "$FilePath exited with code $($process.ExitCode)"
    }
}

# Captures the x64 MSVC environment through a hidden cmd process.
function Get-MsvcEnvironment {
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $env:ComSpec
    $start.Arguments = "/d /c $environmentScript"
    $start.WorkingDirectory = $repository
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [System.Diagnostics.ProcessWindowStyle]::Hidden
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true

    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $start
    if (-not $process.Start()) {
        throw "Failed to load the MSVC environment"
    }
    $output = $process.StandardOutput.ReadToEnd()
    $errorOutput = $process.StandardError.ReadToEnd()
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        throw "vcvars64 failed: $errorOutput"
    }

    $result = @{}
    foreach ($line in ($output -split "`r?`n")) {
        if ($line -notmatch "^([^=]+)=(.*)$") {
            continue
        }
        $result[$matches[1]] = $matches[2]
    }
    return $result
}

$msvcEnvironment = Get-MsvcEnvironment
if ($Fresh) {
    $buildRoot = [IO.Path]::GetFullPath((Join-Path $repository "build"))
    $presetRoot = [IO.Path]::GetFullPath(
        (Join-Path $repository ("build\" + $preset))
    )
    if (-not $presetRoot.StartsWith($buildRoot + [IO.Path]::DirectorySeparatorChar,
                                    [StringComparison]::OrdinalIgnoreCase)) {
        throw "Fresh build path escaped the repository build directory."
    }
    if (Test-Path -LiteralPath $presetRoot) {
        Remove-Item -LiteralPath $presetRoot -Recurse -Force
    }
}
Invoke-BackgroundProcess $cmake "--preset $preset" $msvcEnvironment
if (-not $SkipBuild) {
    $arguments = "--build --preset $preset"
    if ($Target) {
        $arguments += " --target `"$Target`""
    }
    $arguments += " -- -j1"
    Invoke-BackgroundProcess $cmake $arguments $msvcEnvironment
}

if (-not $SkipTests) {
    $arguments = "--test-dir `"build\$preset`" --output-on-failure -j1"
    if ($TestRegex) {
        $arguments += " -R `"$TestRegex`""
    }
    Invoke-BackgroundProcess $ctest $arguments $msvcEnvironment
}
