param(
    [string]$Installer = "",
    [switch]$AllowUnsigned,
    [switch]$KeepEvidence
)

$ErrorActionPreference = "Stop"

function Get-ShortcutTarget {
    param([string]$Path)

    $shell = New-Object -ComObject WScript.Shell
    try {
        $shortcut = $shell.CreateShortcut($Path)
        return [pscustomobject]@{
            TargetPath = $shortcut.TargetPath
            WorkingDirectory = $shortcut.WorkingDirectory
            Arguments = $shortcut.Arguments
        }
    } finally {
        [void][Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
    }
}

function Start-HiddenInstaller {
    param(
        [string]$Path,
        [string]$InstallDirectory,
        [string]$LogPath
    )

    $arguments = @(
        "/VERYSILENT",
        "/SUPPRESSMSGBOXES",
        "/NORESTART",
        "/SP-",
        "/DIR=$InstallDirectory",
        "/TASKS=desktopicon",
        "/LOG=$LogPath"
    )
    $result = Start-Process -FilePath $Path -ArgumentList $arguments `
        -WindowStyle Hidden -PassThru -Wait
    if ($result.ExitCode -ne 0) {
        throw "Installer failed with exit code $($result.ExitCode)."
    }
    return $result.ExitCode
}

function Assert-Shortcut {
    param(
        [string]$Path,
        [string]$ExpectedTarget,
        [string]$Label
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$Label shortcut is missing: $Path"
    }
    $shortcut = Get-ShortcutTarget -Path $Path
    $target = [IO.Path]::GetFullPath($shortcut.TargetPath)
    if (-not [StringComparer]::OrdinalIgnoreCase.Equals($target, $ExpectedTarget)) {
        throw "$Label shortcut targets '$target', expected '$ExpectedTarget'."
    }
    return $shortcut
}

function Get-UninstallEntries {
    param([string]$AppId)

    $roots = @(
        "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall",
        "HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall",
        "HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall"
    )
    $entries = @()
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        foreach ($key in @(Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue)) {
            if ($key.PSChildName -notlike "*$AppId*") { continue }
            $item = Get-ItemProperty -LiteralPath $key.PSPath -ErrorAction SilentlyContinue
            if ($item) { $entries += $item }
        }
    }
    return $entries
}

function Get-CommandExecutable {
    param([string]$CommandLine)

    $value = $CommandLine.Trim()
    if ($value.StartsWith('"')) {
        $end = $value.IndexOf('"', 1)
        if ($end -gt 1) { return $value.Substring(1, $end - 1) }
    }
    return ($value -split '\s+', 2)[0]
}

function Invoke-SettingsMigrationProbe {
    param(
        [string]$Executable,
        [string]$ConfigPath,
        [string]$MachineId
    )

    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $Executable
    $start.Arguments = '--upgrade-probe "' + $ConfigPath + '" "' +
        $MachineId + '"'
    $start.WorkingDirectory = Split-Path -Parent $Executable
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $process = [Diagnostics.Process]::Start($start)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        throw "Settings migration probe failed with exit code " +
            "$($process.ExitCode): $($stderr.Result)"
    }
    return $stdout.Result.Trim()
}

$repository = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$version = (Get-Content -LiteralPath (Join-Path $repository "VERSION") -Raw).Trim()
if ([string]::IsNullOrWhiteSpace($Installer)) {
    $Installer = "dist\OhMyMemeNative-$version-setup.exe"
}
$installerPath = [IO.Path]::GetFullPath((Join-Path $repository $Installer))
$buildRoot = [IO.Path]::GetFullPath((Join-Path $repository "build"))
$smokeRoot = [IO.Path]::GetFullPath((Join-Path $buildRoot (
            "installer-upgrade-smoke-" + [guid]::NewGuid().ToString("N")
        )))
$appRoot = Join-Path $smokeRoot "app"
$nativeRoaming = Join-Path $smokeRoot "native-roaming"
$nativeLocal = Join-Path $smokeRoot "native-local"
$pythonRoaming = Join-Path $smokeRoot "python-roaming"
$pythonLocal = Join-Path $smokeRoot "python-local"
$programsRoot = [Environment]::GetFolderPath("Programs")
$desktopRoot = [Environment]::GetFolderPath("Desktop")
$groupRoot = Join-Path $programsRoot "OhMyMeme Native"
$groupShortcut = Join-Path $groupRoot "OhMyMeme Native.lnk"
$desktopShortcut = Join-Path $desktopRoot "OhMyMeme Native.lnk"
$desktopBackup = Join-Path $smokeRoot "desktop-shortcut.backup.lnk"
$groupBackup = Join-Path $smokeRoot "program-group-backup"
$installLog1 = Join-Path $smokeRoot "install-1.log"
$installLog2 = Join-Path $smokeRoot "install-2.log"
$uninstallLog = Join-Path $smokeRoot "uninstall.log"
$appId = "{B22C04BC-5301-45C1-9236-E509F3B92081}"
$uninstaller = Join-Path $appRoot "unins000.exe"
$settingsProbe = Join-Path $repository (
    "build\windows-release\settings_api_test.exe"
)
$legacyFixture = Join-Path $repository (
    "contracts\fixtures\python-oracle\legacy-config.json"
)

if (-not $smokeRoot.StartsWith(
        $buildRoot + [IO.Path]::DirectorySeparatorChar,
        [StringComparison]::OrdinalIgnoreCase
    )) {
    throw "Smoke root is outside the repository build directory."
}
if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
    throw "Installer does not exist: $installerPath"
}
if (-not (Test-Path -LiteralPath $settingsProbe -PathType Leaf) -or
    -not (Test-Path -LiteralPath $legacyFixture -PathType Leaf)) {
    throw "Release settings probe or legacy fixture is missing."
}
$installerItem = Get-Item -LiteralPath $installerPath
$maximumGpuInstallerBytes = 1610612736
if ($installerItem.Length -gt $maximumGpuInstallerBytes) {
    throw "GPU installer exceeds the 1.5 GiB release size limit."
}
if ([IO.Path]::GetFileName($installerPath) -ne
    "OhMyMemeNative-$version-setup.exe") {
    throw "Installer filename does not match VERSION."
}
$installerSignature = Get-AuthenticodeSignature -LiteralPath $installerPath
if (-not $AllowUnsigned -and $installerSignature.Status -ne "Valid") {
    throw "Installer Authenticode signature is not valid."
}

New-Item -ItemType Directory -Path $smokeRoot, $nativeRoaming, $nativeLocal,
    $pythonRoaming, $pythonLocal -Force | Out-Null
$nativeSentinel = Join-Path $nativeLocal "native-user-data.txt"
$pythonSentinel = Join-Path $pythonLocal "python-user-data.txt"
[IO.File]::WriteAllText($nativeSentinel, "native-data-preserved")
[IO.File]::WriteAllText($pythonSentinel, "python-data-preserved")
$pythonConfig = Join-Path $pythonRoaming "OhMyMeme\config.json"
New-Item -ItemType Directory -Path (Split-Path -Parent $pythonConfig) -Force | Out-Null
[IO.File]::WriteAllText($pythonConfig, '{"legacy":"untouched"}')
$desktopWasPresent = Test-Path -LiteralPath $desktopShortcut -PathType Leaf
if ($desktopWasPresent) {
    Copy-Item -LiteralPath $desktopShortcut -Destination $desktopBackup -Force
}
$groupWasPresent = Test-Path -LiteralPath $groupRoot -PathType Container
if ($groupWasPresent) {
    Copy-Item -LiteralPath $groupRoot -Destination $groupBackup -Recurse -Force
}

$firstEntries = @()
$secondEntries = @()
$firstShortcut = $null
$secondShortcut = $null
$uninstallExit = $null
$uninstallSucceeded = $false
try {
    Start-HiddenInstaller -Path $installerPath -InstallDirectory $appRoot `
        -LogPath $installLog1 | Out-Null
    if (-not (Test-Path -LiteralPath $uninstaller -PathType Leaf)) {
        throw "First install did not create an uninstaller."
    }
    $nativeExe = Join-Path $appRoot "ohmymeme_native.exe"
    $firstShortcut = Assert-Shortcut -Path $groupShortcut `
        -ExpectedTarget $nativeExe -Label "Start-menu"
    $firstDesktop = Assert-Shortcut -Path $desktopShortcut `
        -ExpectedTarget $nativeExe -Label "Desktop"
    $firstEntries = @(Get-UninstallEntries -AppId $appId)
    if ($firstEntries.Count -ne 1) {
        throw "Expected one uninstall entry after first install, found $($firstEntries.Count)."
    }

    $upgradeMarker = Join-Path $appRoot "upgrade-marker.txt"
    [IO.File]::WriteAllText($upgradeMarker, "must-survive-reinstall")
    $nativeConfig = Join-Path $nativeRoaming "OhMyMemeNative\config.json"
    New-Item -ItemType Directory -Path (Split-Path -Parent $nativeConfig) `
        -Force | Out-Null
    $earlyConfig = Get-Content -LiteralPath $legacyFixture -Raw -Encoding UTF8 |
        ConvertFrom-Json
    $earlyConfig.version = $version
    [IO.File]::WriteAllText(
        $nativeConfig,
        ($earlyConfig | ConvertTo-Json -Depth 8),
        (New-Object Text.UTF8Encoding($false))
    )
    Start-HiddenInstaller -Path $installerPath -InstallDirectory $appRoot `
        -LogPath $installLog2 | Out-Null
    if (-not (Test-Path -LiteralPath $upgradeMarker -PathType Leaf)) {
        throw "Reinstall removed an unknown user file from the install directory."
    }
    $secondShortcut = Assert-Shortcut -Path $groupShortcut `
        -ExpectedTarget $nativeExe -Label "Upgraded start-menu"
    $secondDesktop = Assert-Shortcut -Path $desktopShortcut `
        -ExpectedTarget $nativeExe -Label "Upgraded desktop"
    $secondEntries = @(Get-UninstallEntries -AppId $appId)
    if ($secondEntries.Count -ne 1) {
        throw "Reinstall created duplicate uninstall entries: $($secondEntries.Count)."
    }
    $migrationProbe = Invoke-SettingsMigrationProbe -Executable $settingsProbe `
        -ConfigPath $nativeConfig -MachineId "fixture-machine"
    $migrationResult = $migrationProbe | ConvertFrom-Json
    if (-not $migrationResult.ok -or -not $migrationResult.dpapi -or
        -not (Test-Path -LiteralPath ($nativeConfig + ".pre-dpapi.bak") `
            -PathType Leaf)) {
        throw "Same-version credential migration was not verified."
    }
    $registeredUninstaller = Get-CommandExecutable `
        -CommandLine ([string]$secondEntries[0].UninstallString)
    if (-not [StringComparer]::OrdinalIgnoreCase.Equals(
            [IO.Path]::GetFullPath($registeredUninstaller),
            [IO.Path]::GetFullPath($uninstaller)
        )) {
        throw "Upgrade changed the uninstall registration unexpectedly."
    }

    Remove-Item -LiteralPath $upgradeMarker -Force
    $uninstallProcess = Start-Process -FilePath $uninstaller -ArgumentList @(
        "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/LOG=$uninstallLog"
    ) -WindowStyle Hidden -PassThru -Wait
    $uninstallExit = $uninstallProcess.ExitCode
    if ($uninstallExit -ne 0) {
        throw "Uninstaller failed with exit code $uninstallExit."
    }
    $uninstallSucceeded = $true
    if (Test-Path -LiteralPath $appRoot) {
        throw "Install directory remains after uninstall."
    }
    if (Test-Path -LiteralPath $groupRoot) {
        throw "Start-menu shortcut group remains after uninstall."
    }
    if (Test-Path -LiteralPath $desktopShortcut) {
        throw "Desktop shortcut remains after uninstall."
    }
    if ((Get-UninstallEntries -AppId $appId).Count -ne 0) {
        throw "Uninstall registration remains after uninstall."
    }
    if (-not (Test-Path -LiteralPath $nativeSentinel -PathType Leaf) -or
        -not (Test-Path -LiteralPath $pythonSentinel -PathType Leaf) -or
        -not (Test-Path -LiteralPath $pythonConfig -PathType Leaf)) {
        throw "Native or Python user data was removed by uninstall."
    }
    if ((Get-Content -LiteralPath $pythonConfig -Raw) -ne '{"legacy":"untouched"}') {
        throw "Python-side configuration was modified."
    }

    [ordered]@{
        first_install = $true
        reinstall_upgrade = $true
        uninstall_exit = $uninstallExit
        first_uninstall_entries = $firstEntries.Count
        second_uninstall_entries = $secondEntries.Count
        shortcuts_verified = $true
        start_menu_target = $firstShortcut.TargetPath
        desktop_target = $firstDesktop.TargetPath
        upgrade_marker_preserved = $true
        same_version_credentials_migrated = $true
        migration_backup = $migrationResult.backup
        native_data_preserved = $true
        python_coexistence_preserved = $true
        install_directory_removed = $true
        shortcut_group_removed = $true
        evidence_root = $smokeRoot
    } | ConvertTo-Json -Depth 4
} finally {
    if (-not $uninstallSucceeded -and (Test-Path -LiteralPath $uninstaller -PathType Leaf)) {
        try {
            $cleanup = Start-Process -FilePath $uninstaller -ArgumentList @(
                "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"
            ) -WindowStyle Hidden -PassThru -Wait
        } catch { }
    }
    if (Test-Path -LiteralPath $desktopShortcut) {
        Remove-Item -LiteralPath $desktopShortcut -Force -ErrorAction SilentlyContinue
    }
    if ($desktopWasPresent -and (Test-Path -LiteralPath $desktopBackup -PathType Leaf)) {
        Copy-Item -LiteralPath $desktopBackup -Destination $desktopShortcut -Force
    }
    if (Test-Path -LiteralPath $groupRoot) {
        Remove-Item -LiteralPath $groupRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
    if ($groupWasPresent -and (Test-Path -LiteralPath $groupBackup -PathType Container)) {
        Copy-Item -LiteralPath $groupBackup -Destination $groupRoot -Recurse -Force
    }
    if (-not $KeepEvidence -and (Test-Path -LiteralPath $smokeRoot)) {
        Remove-Item -LiteralPath $smokeRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
