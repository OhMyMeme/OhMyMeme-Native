$ErrorActionPreference = "Stop"

$Version = "1.26.0"
$ExpectedSha256 = "2820B8CCA24B7C2817F28AA6EA8774A5C519295CAA7447B86D190C7079AABF0F"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$PackageDir = Join-Path $ProjectRoot ".deps\packages"
$PackagePath = Join-Path $PackageDir "microsoft.ml.onnxruntime.gpu.windows.$Version.nupkg"
$RuntimeRoot = Join-Path $ProjectRoot ".deps\onnxruntime-$Version"
$Url = "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.gpu.windows/$Version/microsoft.ml.onnxruntime.gpu.windows.$Version.nupkg"

$RequiredFiles = @(
    "include\onnxruntime_cxx_api.h",
    "include\onnxruntime_cxx_inline.h",
    "include\onnxruntime_c_api.h",
    "include\onnxruntime_env_config_keys.h",
    "include\onnxruntime_ep_c_api.h",
    "include\onnxruntime_ep_device_ep_metadata_keys.h",
    "include\onnxruntime_float16.h",
    "include\onnxruntime_lite_custom_op.h",
    "include\onnxruntime_run_options_config_keys.h",
    "include\onnxruntime_session_options_config_keys.h",
    "include\provider_options.h",
    "include\cpu_provider_factory.h",
    "lib\onnxruntime.lib",
    "lib\onnxruntime_providers_shared.lib",
    "bin\onnxruntime.dll",
    "bin\onnxruntime_providers_shared.dll",
    "bin\onnxruntime_providers_cuda.dll",
    "LICENSE",
    "ThirdPartyNotices.txt"
)

function Test-RuntimeComplete {
    foreach ($relativePath in $RequiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $RuntimeRoot $relativePath) -PathType Leaf)) {
            return $false
        }
    }
    return $true
}

New-Item -ItemType Directory -Force -Path $PackageDir | Out-Null

if (Test-Path -LiteralPath $PackagePath -PathType Leaf) {
    $actual = (Get-FileHash -LiteralPath $PackagePath -Algorithm SHA256).Hash
    if ($actual -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $PackagePath -Force
    }
}

if (-not (Test-Path -LiteralPath $PackagePath -PathType Leaf)) {
    $downloadPath = "$PackagePath.download"
    if (Test-Path -LiteralPath $downloadPath) {
        Remove-Item -LiteralPath $downloadPath -Force
    }
    & curl.exe -L --fail --max-time 600 $Url -o $downloadPath
    if ($LASTEXITCODE -ne 0) {
        throw "ONNX Runtime download failed with exit code $LASTEXITCODE"
    }
    $downloadHash = (Get-FileHash -LiteralPath $downloadPath -Algorithm SHA256).Hash
    if ($downloadHash -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $downloadPath -Force
        throw "ONNX Runtime hash mismatch: $downloadHash"
    }
    Move-Item -LiteralPath $downloadPath -Destination $PackagePath
}

$actual = (Get-FileHash -LiteralPath $PackagePath -Algorithm SHA256).Hash
if ($actual -ne $ExpectedSha256) {
    throw "ONNX Runtime hash mismatch: $actual"
}

if (-not (Test-RuntimeComplete)) {
    $stageRoot = Join-Path $ProjectRoot ".deps\onnxruntime-$Version.stage"
    $extractRoot = Join-Path $ProjectRoot ".deps\onnxruntime-$Version.extract"
    foreach ($path in @($stageRoot, $extractRoot)) {
        if (Test-Path -LiteralPath $path) {
            Remove-Item -LiteralPath $path -Recurse -Force
        }
        New-Item -ItemType Directory -Path $path | Out-Null
    }

    & tar.exe -xf $PackagePath -C $extractRoot
    if ($LASTEXITCODE -ne 0) {
        throw "ONNX Runtime extraction failed with exit code $LASTEXITCODE"
    }

    New-Item -ItemType Directory -Path (Join-Path $stageRoot "include") | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $stageRoot "lib") | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $stageRoot "bin") | Out-Null

    $includeRoot = Join-Path $extractRoot "buildTransitive\native\include"
    foreach ($name in @(
        "onnxruntime_cxx_api.h",
        "onnxruntime_cxx_inline.h",
        "onnxruntime_c_api.h",
        "onnxruntime_env_config_keys.h",
        "onnxruntime_ep_c_api.h",
        "onnxruntime_ep_device_ep_metadata_keys.h",
        "onnxruntime_float16.h",
        "onnxruntime_lite_custom_op.h",
        "onnxruntime_run_options_config_keys.h",
        "onnxruntime_session_options_config_keys.h",
        "provider_options.h",
        "cpu_provider_factory.h"
    )) {
        Copy-Item -LiteralPath (Join-Path $includeRoot $name) -Destination (Join-Path $stageRoot "include\$name")
    }

    $nativeRoot = Join-Path $extractRoot "runtimes\win-x64\native"
    Copy-Item -LiteralPath (Join-Path $nativeRoot "onnxruntime.lib") -Destination (Join-Path $stageRoot "lib\onnxruntime.lib")
    Copy-Item -LiteralPath (Join-Path $nativeRoot "onnxruntime_providers_shared.lib") -Destination (Join-Path $stageRoot "lib\onnxruntime_providers_shared.lib")
    Copy-Item -LiteralPath (Join-Path $nativeRoot "onnxruntime.dll") -Destination (Join-Path $stageRoot "bin\onnxruntime.dll")
    Copy-Item -LiteralPath (Join-Path $nativeRoot "onnxruntime_providers_shared.dll") -Destination (Join-Path $stageRoot "bin\onnxruntime_providers_shared.dll")
    Copy-Item -LiteralPath (Join-Path $nativeRoot "onnxruntime_providers_cuda.dll") -Destination (Join-Path $stageRoot "bin\onnxruntime_providers_cuda.dll")
    Copy-Item -LiteralPath (Join-Path $extractRoot "LICENSE") -Destination (Join-Path $stageRoot "LICENSE")
    Copy-Item -LiteralPath (Join-Path $extractRoot "ThirdPartyNotices.txt") -Destination (Join-Path $stageRoot "ThirdPartyNotices.txt")

    foreach ($relativePath in $RequiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $stageRoot $relativePath) -PathType Leaf)) {
            throw "ONNX Runtime staged file is missing: $relativePath"
        }
    }

    if (Test-Path -LiteralPath $RuntimeRoot) {
        Remove-Item -LiteralPath $RuntimeRoot -Recurse -Force
    }
    Move-Item -LiteralPath $stageRoot -Destination $RuntimeRoot
    Remove-Item -LiteralPath $extractRoot -Recurse -Force
}

Write-Output "ONNXRUNTIME_ROOT=$RuntimeRoot"
Write-Output "ONNXRUNTIME_VERSION=$Version"
Write-Output "ONNXRUNTIME_NUGET_SHA256=$actual"
