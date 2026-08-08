param(
    [string]$Installer = 'dist\OhMyMemeNative-stage1-smoke.exe',
    [string]$ProtectedExecutable = '',
    [switch]$KeepEvidence
)

$ErrorActionPreference = 'Stop'
$repository = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$buildRoot = Join-Path $repository 'build'
$installerPath = [IO.Path]::GetFullPath((Join-Path $repository $Installer))
$root = Join-Path $buildRoot ('installer-stage1-smoke-' + [guid]::NewGuid().ToString('N'))
$app = Join-Path $root 'app'
$roaming = Join-Path $root 'roaming'
$local = Join-Path $root 'local'
$temp = Join-Path $root 'temp'
$dataRoot = Join-Path $root 'selected-data'
$bootstrap = Join-Path $roaming 'OhMyMemeNative\data-root.txt'
$installLog1 = Join-Path $root 'install-1.log'
$installLog2 = Join-Path $root 'install-2.log'
$installerSource = Get-Content -LiteralPath (
    Join-Path $repository 'installer\OhMyMemeNative.iss') -Raw
$protectedExecutablePath = if ($ProtectedExecutable) {
    [IO.Path]::GetFullPath($ProtectedExecutable)
} elseif ($env:LOCALAPPDATA) {
    Join-Path $env:LOCALAPPDATA `
        'Programs\OhMyMemeNative\ohmymeme_native.exe'
} else {
    $null
}

function Get-ProtectedProcessIds {
    if (-not $protectedExecutablePath) {
        return @()
    }
    return @(
        Get-CimInstance Win32_Process -Filter "Name='ohmymeme_native.exe'" |
            Where-Object { $_.ExecutablePath -eq $protectedExecutablePath } |
            Select-Object -ExpandProperty ProcessId
    )
}

if ($installerSource -notmatch 'function IsDataRootAllowed' -or
    $installerSource -notmatch 'IsSameOrBelow' -or
    $installerSource -notmatch "ExpandConstant\('\{win\}'\)") {
    throw 'Installer data-root containment validation contract is missing.'
}
if ($installerSource -notmatch 'function EnsureDataRootWritable' -or
    $installerSource -notmatch 'SaveStringToFile\(ProbePath') {
    throw 'Installer data-root write probe contract is missing.'
}
if ($installerSource -notmatch 'PendingBootstrapPath' -or
    $installerSource -notmatch 'CurStep = ssPostInstall' -or
    $installerSource -notmatch
        'RenameFile\(PendingBootstrapPath, BootstrapPath\)') {
    throw 'Installer bootstrap post-install activation contract is missing.'
}

if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
    throw "Smoke installer not found: $installerPath"
}

New-Item -ItemType Directory -Path $root, $roaming, $local, $temp -Force |
    Out-Null
$protectedBefore = @(Get-ProtectedProcessIds)

function Invoke-SmokeInstaller {
    param(
        [string]$Log,
        [switch]$FirstInstall
    )
    $arguments = @(
        '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/SP-',
        ('/DIR="' + $app + '"'),
        ('/BOOTSTRAP="' + $bootstrap + '"'),
        ('/LOG="' + $Log + '"')
    )
    if ($FirstInstall) {
        $arguments += ('/DATAROOT="' + $dataRoot + '"')
    }
    $result = Start-Process -FilePath $installerPath -ArgumentList $arguments `
        -WindowStyle Hidden -PassThru -Wait
    if ($result.ExitCode -ne 0) {
        throw "Installer exited with code $($result.ExitCode)."
    }
}

function Start-SmokeApp {
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $app 'ohmymeme_native.exe'
    $start.Arguments = '--silent'
    $start.WorkingDirectory = $app
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $start.EnvironmentVariables['APPDATA'] = $roaming
    $start.EnvironmentVariables['LOCALAPPDATA'] = $local
    $start.EnvironmentVariables['TEMP'] = $temp
    $start.EnvironmentVariables['TMP'] = $temp
    return [Diagnostics.Process]::Start($start)
}

function Wait-AppReady {
    param([Diagnostics.Process]$Process)
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        Start-Sleep -Milliseconds 250
        $Process.Refresh()
        if ($Process.HasExited) {
            throw "Native exited before ready with code $($Process.ExitCode)."
        }
        $listeners = @(
            Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
                Where-Object OwningProcess -eq $Process.Id
        )
    } while ($listeners.Count -lt 1 -and [DateTime]::UtcNow -lt $deadline)
    if ($listeners.Count -lt 1) {
        throw 'Native loopback listener was not created.'
    }
}

$firstProcess = $null
$secondProcess = $null
try {
    Invoke-SmokeInstaller -Log $installLog1 -FirstInstall
    $nativeExe = Join-Path $app 'ohmymeme_native.exe'
    if (-not (Test-Path -LiteralPath $nativeExe -PathType Leaf)) {
        throw 'First install did not produce the Native executable.'
    }
    if (-not (Test-Path -LiteralPath $bootstrap -PathType Leaf)) {
        throw 'First install did not create the data-root bootstrap.'
    }
    $selected = (Get-Content -LiteralPath $bootstrap -Raw).Trim()
    if (-not [StringComparer]::OrdinalIgnoreCase.Equals($selected, $dataRoot)) {
        throw "Bootstrap contains '$selected', expected '$dataRoot'."
    }

    $firstProcess = Start-SmokeApp
    Wait-AppReady -Process $firstProcess
    Invoke-SmokeInstaller -Log $installLog2
    $firstProcess.Refresh()
    if (-not $firstProcess.HasExited) {
        throw 'Running Native process was not stopped by the upgrade installer.'
    }
    $selectedAfterUpgrade = (Get-Content -LiteralPath $bootstrap -Raw).Trim()
    if (-not [StringComparer]::OrdinalIgnoreCase.Equals(
            $selectedAfterUpgrade, $dataRoot)) {
        throw 'Upgrade changed the existing data-root bootstrap.'
    }

    $secondProcess = Start-SmokeApp
    Wait-AppReady -Process $secondProcess
    $database = Join-Path $dataRoot 'memes.db'
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (-not (Test-Path -LiteralPath $database -PathType Leaf) -and
        [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 250
    }
    if (-not (Test-Path -LiteralPath $database -PathType Leaf)) {
        throw 'Native did not create its database in the selected data root.'
    }

    $protectedAfter = @(Get-ProtectedProcessIds)
    if (Compare-Object $protectedBefore $protectedAfter) {
        throw 'Protected installed Native process identity changed during smoke.'
    }

    [pscustomobject]@{
        FirstInstall = 'PASS'
        RunningUpgradeShutdown = 'PASS'
        DataRootPreserved = 'PASS'
        SelectedDatabase = $database
        ProtectedProcessPreserved = 'PASS'
        EvidenceRoot = $root
    } | ConvertTo-Json
}
finally {
    foreach ($process in @($firstProcess, $secondProcess)) {
        if ($process -and -not $process.HasExited) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
        }
    }
    $uninstaller = Join-Path $app 'unins000.exe'
    if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
        Start-Process -FilePath $uninstaller -ArgumentList @(
            '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
        ) -WindowStyle Hidden -PassThru -Wait | Out-Null
    }
    if (-not $KeepEvidence) {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}
