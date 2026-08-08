param(
    [int]$DatabaseRuns = 100,
    [int]$ImportRuns = 100,
    [int]$SyncRuns = 20
)

$ErrorActionPreference = "Stop"
$repository = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$releaseRoot = Join-Path $repository "build\windows-release"

function Invoke-TestRuns {
    param(
        [string]$Name,
        [string]$Executable,
        [int]$Count
    )

    $times = New-Object System.Collections.Generic.List[double]
    $failures = New-Object System.Collections.Generic.List[object]
    for ($index = 1; $index -le $Count; $index++) {
        $watch = [Diagnostics.Stopwatch]::StartNew()
        $process = Start-Process -FilePath $Executable -WindowStyle Hidden `
            -Wait -PassThru
        $watch.Stop()
        $times.Add($watch.Elapsed.TotalMilliseconds)
        if ($process.ExitCode -ne 0) {
            $failures.Add([pscustomobject]@{
                run = $index
                exit_code = $process.ExitCode
            })
        }
    }
    $ordered = @($times | ForEach-Object { [double]$_ } | Sort-Object)
    $p95Index = [int][Math]::Max(
        0,
        ([int][Math]::Ceiling($ordered.Count * 0.95)) - 1
    )
    $maxMs = [double]$ordered[$ordered.Count - 1]
    $p95Ms = [double]$ordered[$p95Index]
    [pscustomobject]@{
        name = $Name
        runs = $Count
        failures = $failures.Count
        max_ms = $maxMs
        p95_ms = $p95Ms
        failure_details = @($failures.ToArray())
    }
}

$cases = @(
    @{ name = "database_behavior"; file = "database_behavior_test.exe"; count = $DatabaseRuns },
    @{ name = "import_service"; file = "import_service_test.exe"; count = $ImportRuns },
    @{ name = "sync_service"; file = "sync_service_test.exe"; count = $SyncRuns }
)
$results = foreach ($case in $cases) {
    $path = Join-Path $releaseRoot $case.file
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Release test executable is missing: $path"
    }
    Invoke-TestRuns -Name $case.name -Executable $path -Count $case.count
}
$results | ConvertTo-Json -Depth 5
