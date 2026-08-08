$ErrorActionPreference = 'Stop'
$exe = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\build\windows-release\ohmymeme_native.exe'))
$root = Join-Path ([IO.Path]::GetTempPath()) ('OhMyMemeNativeHelperProbe-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root -Force | Out-Null
$oldAppData = $env:APPDATA
$oldLocalAppData = $env:LOCALAPPDATA
$env:APPDATA = $root
$env:LOCALAPPDATA = $root
$app = Start-Process -FilePath $exe -ArgumentList '--silent' -WindowStyle Hidden -PassThru
try {
    Start-Sleep -Seconds 5
    $args = '--shutdown-for-update "' + $exe + '"'
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $helper = Start-Process -FilePath $exe -ArgumentList $args -WindowStyle Hidden -PassThru -Wait
    $watch.Stop()
    $app.Refresh()
    [pscustomobject]@{
        HelperExit = $helper.ExitCode
        HelperElapsedMs = $watch.ElapsedMilliseconds
        TargetExited = $app.HasExited
        TargetExit = if ($app.HasExited) { $app.ExitCode } else { $null }
    } | ConvertTo-Json
}
finally {
    if (-not $app.HasExited) {
        Stop-Process -Id $app.Id -Force -ErrorAction SilentlyContinue
    }
    $env:APPDATA = $oldAppData
    $env:LOCALAPPDATA = $oldLocalAppData
    Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
}
