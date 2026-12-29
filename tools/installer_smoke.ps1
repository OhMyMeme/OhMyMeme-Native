param(
    [string]$Installer = "",
    [switch]$AllowUnsigned
)

$ErrorActionPreference = "Stop"

function Get-ProcessTreeIds {
    param([int]$ProcessId)

    $processes = @(Get-CimInstance Win32_Process)
    $ids = New-Object "System.Collections.Generic.HashSet[int]"
    [void]$ids.Add($ProcessId)
    do {
        $added = 0
        foreach ($item in $processes) {
            if ($ids.Contains([int]$item.ParentProcessId) -and
                $ids.Add([int]$item.ProcessId)) {
                $added += 1
            }
        }
    } while ($added -gt 0)
    return @($ids)
}

function Stop-ProcessTree {
    param([int]$ProcessId)

    foreach ($id in (Get-ProcessTreeIds -ProcessId $ProcessId |
            Sort-Object -Descending)) {
        Stop-Process -Id $id -Force -ErrorAction SilentlyContinue
    }
}

$repository = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$version = (Get-Content -LiteralPath (Join-Path $repository "VERSION") -Raw).Trim()
if ([string]::IsNullOrWhiteSpace($Installer)) {
    $Installer = "dist\OhMyMemeNative-$version-setup.exe"
}
$buildRoot = [IO.Path]::GetFullPath((Join-Path $repository "build"))
$smokeRoot = [IO.Path]::GetFullPath((Join-Path $buildRoot (
            "installer-smoke-" + [guid]::NewGuid().ToString("N")
        )))
$appRoot = Join-Path $smokeRoot "app"
$roamingRoot = Join-Path $smokeRoot "roaming"
$localRoot = Join-Path $smokeRoot "local"
$tempRoot = Join-Path $smokeRoot "temp"
$installLog = Join-Path $smokeRoot "install.log"
$installerPath = [IO.Path]::GetFullPath((Join-Path $repository $Installer))
$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$runName = "OhMyMemeNative"
$existingRun = Get-ItemProperty -LiteralPath $runKey -Name $runName `
    -ErrorAction SilentlyContinue
$existingRunValue = if ($existingRun) { $existingRun.$runName } else { $null }

if (-not $smokeRoot.StartsWith(
        $buildRoot + [IO.Path]::DirectorySeparatorChar,
        [StringComparison]::OrdinalIgnoreCase
    )) {
    throw "Smoke root is outside the repository build directory."
}
if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
    throw "Installer does not exist: $installerPath"
}
if ([IO.Path]::GetFileName($installerPath) -ne
    "OhMyMemeNative-$version-setup.exe") {
    throw "Installer filename does not match VERSION."
}
$installerSignature = Get-AuthenticodeSignature -LiteralPath $installerPath
if (-not $AllowUnsigned -and $installerSignature.Status -ne "Valid") {
    throw "Installer Authenticode signature is not valid."
}

New-Item -ItemType Directory -Path $smokeRoot, $roamingRoot, $localRoot, $tempRoot |
    Out-Null
$roamingSentinel = Join-Path $roamingRoot "preserve-roaming.txt"
$localSentinel = Join-Path $localRoot "preserve-local.txt"
[IO.File]::WriteAllText($roamingSentinel, "preserve")
[IO.File]::WriteAllText($localSentinel, "preserve")

$process = $null
$installerProcess = $null
$uninstallProcess = $null
$runtimeEvidence = $null
$runValueRemoved = $false
try {
    try {
        $installerProcess = Start-Process -FilePath $installerPath -ArgumentList @(
            "/VERYSILENT",
            "/SUPPRESSMSGBOXES",
            "/NORESTART",
            "/SP-",
            "/DIR=$appRoot",
            "/LOG=$installLog"
        ) -WindowStyle Hidden -PassThru -Wait
        if ($installerProcess.ExitCode -ne 0) {
            throw "Installer failed with exit code $($installerProcess.ExitCode)."
        }

        $requiredFiles = @(
            "ohmymeme_native.exe",
            "libcrypto-3-x64.dll",
            "onnxruntime.dll",
            "onnxruntime_providers_shared.dll",
            "onnxruntime_providers_cuda.dll",
            "onnxruntime-genai.dll",
            "onnxruntime-genai-cuda.dll",
            "cudart64_12.dll",
            "cublas64_12.dll",
            "cublasLt64_12.dll",
            "cufft64_11.dll",
            "cudnn64_9.dll",
            "cudnn_adv64_9.dll",
            "cudnn_cnn64_9.dll",
            "cudnn_engines_precompiled64_9.dll",
            "cudnn_engines_runtime_compiled64_9.dll",
            "cudnn_graph64_9.dll",
            "cudnn_heuristic64_9.dll",
            "cudnn_ops64_9.dll",
            "libcurl.dll",
            "liblzma.dll",
            "libsharpyuv.dll",
            "libwebp.dll",
            "pugixml.dll",
            "sqlite3.dll",
            "z.dll",
            "bz2.dll",
            "zstd.dll",
            "LICENSE.txt",
            "THIRD_PARTY_NOTICES.md",
            "resources\adb-help.txt",
            "resources\licenses\WebView2-LICENSE.txt",
            "resources\licenses\WebView2-NOTICE.txt",
            "resources\licenses\ONNX-Runtime-LICENSE.txt",
            "resources\licenses\ONNX-Runtime-ThirdPartyNotices.txt",
            "resources\licenses\ONNX-Runtime-GenAI-LICENSE.txt",
            "resources\licenses\ONNX-Runtime-GenAI-ThirdPartyNotices.txt",
            "resources\licenses\NVIDIA-CUDA-Runtime.txt",
            "resources\licenses\NVIDIA-cuBLAS.txt",
            "resources\licenses\NVIDIA-cuFFT.txt",
            "resources\licenses\NVIDIA-cuDNN.txt",
            "resources\licenses\BGE-small-zh-v1.5.txt",
            "resources\licenses\OpenSSL.txt",
            "resources\licenses\SQLite.txt",
            "resources\licenses\libwebp.txt",
            "resources\licenses\liblzma.txt",
            "resources\licenses\curl.txt",
            "resources\licenses\pugixml.txt",
            "resources\licenses\minizip-ng.txt",
            "resources\licenses\nlohmann-json.txt",
            "resources\licenses\zlib.txt",
            "resources\licenses\bzip2.txt",
            "resources\licenses\zstd.txt",
            "resources\webui\index.html",
            "resources\webui\settings.html",
            "resources\models\runtime_text\model_int8.onnx",
            "resources\models\runtime_text\vocab.txt",
            "resources\models\model-assets.json",
            "resources\models\siglip2-network-labels.json"
        )
        $missingFiles = @($requiredFiles | Where-Object {
                -not (Test-Path -LiteralPath (Join-Path $appRoot $_) -PathType Leaf)
            })
        if ($missingFiles.Count -gt 0) {
            throw "Installed files are missing: $($missingFiles -join ', ')"
        }
        $emptyFiles = @($requiredFiles | Where-Object {
                (Get-Item -LiteralPath (Join-Path $appRoot $_)).Length -eq 0
            })
        if ($emptyFiles.Count -gt 0) {
            throw "Installed files are empty: $($emptyFiles -join ', ')"
        }
        $expectedDlls = @($requiredFiles | Where-Object { $_ -like '*.dll' } |
                ForEach-Object { [IO.Path]::GetFileName($_) } | Sort-Object)
        $actualDlls = @(Get-ChildItem -LiteralPath $appRoot -Filter '*.dll' -File |
                Select-Object -ExpandProperty Name | Sort-Object)
        if (Compare-Object $expectedDlls $actualDlls) {
            throw "Installed DLL set differs from the explicit payload manifest."
        }

        $nativeExe = Join-Path $appRoot "ohmymeme_native.exe"
        $versionInfo = (Get-Item -LiteralPath $nativeExe).VersionInfo
        if ($versionInfo.ProductVersion -ne $version -or
            $versionInfo.FileVersion -ne $version) {
            throw "Installed executable VERSIONINFO does not match VERSION."
        }
        $nativeSignature = Get-AuthenticodeSignature -LiteralPath $nativeExe
        if (-not $AllowUnsigned -and
            ($nativeSignature.Status -ne "Valid" -or
             $nativeSignature.SignerCertificate.Thumbprint -ne
                $installerSignature.SignerCertificate.Thumbprint)) {
            throw "Installed executable signature is invalid or uses another signer."
        }

        $webViewVersion = $null
        $webViewKey = "HKLM:\SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
        $webViewVersion = (Get-ItemProperty -LiteralPath $webViewKey `
                -Name pv -ErrorAction SilentlyContinue).pv
        if (-not $webViewVersion) {
            $webViewKey = "HKCU:\SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
            $webViewVersion = (Get-ItemProperty -LiteralPath $webViewKey `
                    -Name pv -ErrorAction SilentlyContinue).pv
        }
        if (-not $webViewVersion) {
            throw "WebView2 Runtime was not detected after installation."
        }
        foreach ($runtimeFile in @(
                "msvcp140.dll", "msvcp140_atomic_wait.dll",
                "vcruntime140.dll", "vcruntime140_1.dll"
            )) {
            if (-not (Test-Path -LiteralPath (Join-Path $env:SystemRoot (
                            "System32\" + $runtimeFile
                        )) -PathType Leaf)) {
                throw "Visual C++ Runtime is missing: $runtimeFile"
            }
        }

        New-ItemProperty -LiteralPath $runKey -Name $runName -PropertyType String `
            -Value ('"' + $nativeExe + '" --silent') -Force | Out-Null

        $startInfo = New-Object Diagnostics.ProcessStartInfo
        $startInfo.FileName = $nativeExe
        $startInfo.Arguments = "--hidden-smoke"
        $startInfo.WorkingDirectory = $appRoot
        $startInfo.UseShellExecute = $false
        $startInfo.CreateNoWindow = $true
        $startInfo.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
        $startInfo.EnvironmentVariables["APPDATA"] = $roamingRoot
        $startInfo.EnvironmentVariables["LOCALAPPDATA"] = $localRoot
        $startInfo.EnvironmentVariables["TEMP"] = $tempRoot
        $startInfo.EnvironmentVariables["TMP"] = $tempRoot
        $process = [Diagnostics.Process]::Start($startInfo)

        $deadline = [DateTime]::UtcNow.AddSeconds(20)
        do {
            Start-Sleep -Milliseconds 500
            $listeners = @(
                Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
                    Where-Object OwningProcess -eq $process.Id
            )
        } while ($listeners.Count -lt 1 -and [DateTime]::UtcNow -lt $deadline)

        if ($listeners.Count -ne 1) {
            throw "Expected one listener, found $($listeners.Count)."
        }
        if ($listeners[0].LocalAddress -ne "127.0.0.1") {
            throw "Listener is not loopback-only: $($listeners[0].LocalAddress)"
        }

        Start-Sleep -Seconds 3
        $installProfile = Join-Path $appRoot "ohmymeme_native.exe.WebView2"
        $smokeProfile = Join-Path $tempRoot (
            "OhMyMemeNativeHiddenSmoke\data\WebView2"
        )
        if (Test-Path -LiteralPath $installProfile) {
            throw "WebView2 profile leaked into the install directory."
        }
        if (-not (Test-Path -LiteralPath $smokeProfile -PathType Container)) {
            throw "WebView2 profile was not created under isolated TEMP."
        }

        $runtimeEvidence = [ordered]@{
            installer_exit = $installerProcess.ExitCode
            required_files = $requiredFiles.Count
            process_id = $process.Id
            process_tree_count = @(Get-ProcessTreeIds -ProcessId $process.Id).Count
            listener = "$($listeners[0].LocalAddress):$($listeners[0].LocalPort)"
            webview2_version = $webViewVersion
            install_profile_exists = Test-Path -LiteralPath $installProfile
            smoke_profile_exists = Test-Path -LiteralPath $smokeProfile
        }
    } finally {
        if ($process -and -not $process.HasExited) {
            Stop-ProcessTree -ProcessId $process.Id
            Start-Sleep -Milliseconds 800
        }
        $uninstaller = Join-Path $appRoot "unins000.exe"
        if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
            $uninstallProcess = Start-Process -FilePath $uninstaller -ArgumentList @(
                "/VERYSILENT",
                "/SUPPRESSMSGBOXES",
                "/NORESTART"
            ) -WindowStyle Hidden -PassThru -Wait
            Start-Sleep -Milliseconds 800
        }
    }

    if (-not $uninstallProcess) {
        throw "Uninstaller was not installed."
    }
    if ($uninstallProcess.ExitCode -ne 0) {
        throw "Uninstaller failed with exit code $($uninstallProcess.ExitCode)."
    }
    if (Test-Path -LiteralPath $appRoot) {
        throw "Install directory remains after uninstall."
    }
    $runValueRemoved = -not (Get-ItemProperty -LiteralPath $runKey `
        -Name $runName -ErrorAction SilentlyContinue)
    if (-not $runValueRemoved) {
        throw "Autostart registry value remains after uninstall."
    }
    if (-not (Test-Path -LiteralPath $roamingSentinel -PathType Leaf) -or
        -not (Test-Path -LiteralPath $localSentinel -PathType Leaf)) {
        throw "User data was removed by uninstall."
    }

    $remainingProcess = if ($process) {
        @(Get-Process -Id $process.Id -ErrorAction SilentlyContinue).Count
    } else { 0 }
    $remainingListener = if ($process) {
        @(Get-NetTCPConnection -State Listen -ErrorAction SilentlyContinue |
                Where-Object OwningProcess -eq $process.Id).Count
    } else { 0 }
    [ordered]@{
        runtime = $runtimeEvidence
        uninstall_exit = $uninstallProcess.ExitCode
        install_directory_exists = Test-Path -LiteralPath $appRoot
        autostart_removed = $runValueRemoved
        user_data_preserved = $true
        remaining_parent_process = $remainingProcess
        remaining_listener = $remainingListener
        evidence_root = $smokeRoot
    } | ConvertTo-Json -Depth 4
} finally {
    if ($existingRun) {
        New-ItemProperty -LiteralPath $runKey -Name $runName `
            -PropertyType String -Value $existingRunValue -Force | Out-Null
    } else {
        Remove-ItemProperty -LiteralPath $runKey -Name $runName `
            -ErrorAction SilentlyContinue
    }
}
