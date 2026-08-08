param(
    [string]$Executable = (Join-Path $PSScriptRoot '..\build\windows-debug\ohmymeme_native.exe'),
    [int]$TimeoutSeconds = 20,
    [switch]$ActiveSync
)

$ErrorActionPreference = 'Stop'
$exe = [IO.Path]::GetFullPath($Executable)
if (-not (Test-Path -LiteralPath $exe)) {
    throw "Executable not found: $exe"
}

$oldAppData = $env:APPDATA
$runRoot = Join-Path ([IO.Path]::GetTempPath()) ('OhMyMemeNativeShutdownSmoke-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
$env:APPDATA = $runRoot
$hiddenRoot = Join-Path ([IO.Path]::GetTempPath()) 'OhMyMemeNativeHiddenSmoke'
$listener = $null
$acceptedClient = $null

if ($ActiveSync) {
    Remove-Item -LiteralPath $hiddenRoot -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Path $hiddenRoot -Force | Out-Null
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    $port = ([Net.IPEndPoint]$listener.LocalEndpoint).Port
    $settings = @{
        sync_type = 'webdav'
        sync_auto_fetch_index = $false
        sync_auto_sync = $true
        webdav_url = "http://127.0.0.1:$port"
        webdav_user = ''
        webdav_password = ''
        webdav_path = '/'
        webdav_timeout = 30
    } | ConvertTo-Json
    [IO.File]::WriteAllText(
        (Join-Path $hiddenRoot 'config.json'),
        $settings,
        [Text.UTF8Encoding]::new($false)
    )
    $acceptTask = $listener.AcceptTcpClientAsync()
}

$process = Start-Process -FilePath $exe -ArgumentList '--hidden-smoke' -WindowStyle Hidden -PassThru
try {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $window = [IntPtr]::Zero
    while ((Get-Date) -lt $deadline -and $window -eq [IntPtr]::Zero) {
        Start-Sleep -Milliseconds 200
        $process.Refresh()
        if ($process.HasExited) {
            throw "Native process exited before creating a window with code $($process.ExitCode)."
        }
        $handle = $process.MainWindowHandle
        if ($null -ne $handle) {
            $window = [IntPtr]$handle
        }
    }
    if ($window -eq [IntPtr]::Zero) {
        throw 'Native hidden-smoke window was not created.'
    }

    if ($ActiveSync) {
        if (-not $acceptTask.Wait($TimeoutSeconds * 1000)) {
            throw 'Active sync did not enter the loopback WebDAV request.'
        }
        $acceptedClient = $acceptTask.Result
    }

    $stopwatch = [Diagnostics.Stopwatch]::StartNew()
    $shutdown = Start-Process -FilePath $exe -ArgumentList @(
        '--shutdown-for-update', ('"' + $exe + '"')
    ) -WindowStyle Hidden -PassThru
    $exitTimeoutSeconds = if ($ActiveSync) { 8 } else { $TimeoutSeconds }
    if (-not $process.WaitForExit($exitTimeoutSeconds * 1000)) {
        throw 'Native process did not exit after shutdown message.'
    }
    $stopwatch.Stop()
    if (-not $shutdown.WaitForExit($TimeoutSeconds * 1000)) {
        throw 'Shutdown helper did not exit.'
    }
    if ($shutdown.ExitCode -ne 0) {
        throw "Shutdown helper exited with code $($shutdown.ExitCode)."
    }
    if ($process.ExitCode -ne 0) {
        throw "Native process exited with code $($process.ExitCode)."
    }
    if (Get-Process -Id $process.Id -ErrorAction SilentlyContinue) {
        throw 'Native process remains after shutdown.'
    }
    if ($ActiveSync) {
        "SHUTDOWN_ACTIVE_SYNC_SMOKE=PASS elapsed_ms=$($stopwatch.ElapsedMilliseconds)"
    } else {
        'SHUTDOWN_SMOKE=PASS'
    }
}
finally {
    if ($process -and -not $process.HasExited) {
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
    }
    if ($shutdown -and -not $shutdown.HasExited) {
        Stop-Process -Id $shutdown.Id -Force -ErrorAction SilentlyContinue
    }
    if ($acceptedClient) {
        $acceptedClient.Dispose()
    }
    if ($listener) {
        $listener.Stop()
    }
    $env:APPDATA = $oldAppData
    Remove-Item -LiteralPath $runRoot -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $hiddenRoot -Recurse -Force -ErrorAction SilentlyContinue
}
