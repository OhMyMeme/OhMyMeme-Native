param(
    [Parameter(Mandatory = $true)]
    [string]$Executable,
    [Parameter(Mandatory = $true)]
    [string]$Model,
    [Parameter(Mandatory = $true)]
    [string]$Vocab,
    [Parameter(Mandatory = $true)]
    [string]$Image,
    [ValidateRange(10, 600)]
    [int]$TimeoutSeconds = 180
)

$ErrorActionPreference = "Stop"
$expectedModelHash = "A2C2849329EAFB24100ACEC5A9421A39F8CB445296444C5C98855B69E5E7A751"
$expectedVocabHash = "45BBAC6B341C319ADC98A532532882E91A9CEFC0329AA57BAC9AE761C27B291C"

$executablePath = (Resolve-Path -LiteralPath $Executable).Path
$modelPath = (Resolve-Path -LiteralPath $Model).Path
$vocabPath = (Resolve-Path -LiteralPath $Vocab).Path
$imagePath = (Resolve-Path -LiteralPath $Image).Path
if ((Get-FileHash -LiteralPath $modelPath -Algorithm SHA256).Hash -ne $expectedModelHash) {
    throw "Model hash mismatch"
}
if ((Get-FileHash -LiteralPath $vocabPath -Algorithm SHA256).Hash -ne $expectedVocabHash) {
    throw "Vocab hash mismatch"
}

$stdout = Join-Path $env:TEMP "ohmymeme-ort-probe.stdout.txt"
$stderr = Join-Path $env:TEMP "ohmymeme-ort-probe.stderr.txt"
Remove-Item -LiteralPath $stdout, $stderr -Force -ErrorAction SilentlyContinue
$arguments = @(
    "--runtime-probe",
    ('"' + $modelPath + '"'),
    ('"' + $vocabPath + '"'),
    ('"' + $imagePath + '"')
) -join " "

$watch = [System.Diagnostics.Stopwatch]::StartNew()
$start = New-Object System.Diagnostics.ProcessStartInfo
$start.FileName = $executablePath
$start.Arguments = $arguments
$start.WorkingDirectory = Split-Path $executablePath
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.WindowStyle = [System.Diagnostics.ProcessWindowStyle]::Hidden
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$process = New-Object System.Diagnostics.Process
$process.StartInfo = $start
if (-not $process.Start()) {
    throw "Failed to start the ONNX Runtime probe"
}
$stdoutTask = $process.StandardOutput.ReadToEndAsync()
$stderrTask = $process.StandardError.ReadToEndAsync()
$peak = 0L
while (-not $process.HasExited -and $watch.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
    $process.Refresh()
    if ($process.WorkingSet64 -gt $peak) {
        $peak = $process.WorkingSet64
    }
    Start-Sleep -Milliseconds 100
}
if (-not $process.HasExited) {
    Stop-Process -Id $process.Id -Force
    throw "ONNX Runtime probe timed out after $TimeoutSeconds seconds"
}
$process.WaitForExit()
$process.Refresh()
$watch.Stop()
$exitCode = $process.ExitCode

$stdoutTask.Result | Write-Output
$stderrTask.Result | Write-Output
Write-Output "PROBE_EXIT=$exitCode"
Write-Output "PROBE_ELAPSED_MS=$([math]::Round($watch.Elapsed.TotalMilliseconds))"
Write-Output "PROBE_PEAK_WORKING_SET_BYTES=$peak"
if ($exitCode -ne 0) {
    exit $exitCode
}
