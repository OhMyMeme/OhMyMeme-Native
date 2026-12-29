$ErrorActionPreference = "Stop"

$Version = "0.15.2"
$ExpectedSha256 = "D2A9B26575B7CEF443736A5148562FC42F10562B811B83E25EA97E9C36518299"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$PackageDir = Join-Path $ProjectRoot ".deps\packages"
$PackagePath = Join-Path $PackageDir "onnxruntime-genai-$Version-win-x64-cuda.zip"
$RuntimeRoot = Join-Path $ProjectRoot ".deps\onnxruntime-genai-$Version"
$Url = "https://github.com/microsoft/onnxruntime-genai/releases/download/v$Version/onnxruntime-genai-$Version-win-x64-cuda.zip"

$RequiredFiles = @(
    "include\ort_genai.h",
    "include\ort_genai_c.h",
    "lib\onnxruntime-genai.lib",
    "bin\onnxruntime-genai.dll",
    "bin\onnxruntime-genai-cuda.dll",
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
    if ((Get-FileHash -LiteralPath $PackagePath -Algorithm SHA256).Hash -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $PackagePath -Force
    }
}
if (-not (Test-Path -LiteralPath $PackagePath -PathType Leaf)) {
    $downloadPath = "$PackagePath.download"
    Remove-Item -LiteralPath $downloadPath -Force -ErrorAction SilentlyContinue
    & curl.exe -L --fail --max-time 600 $Url -o $downloadPath
    if ($LASTEXITCODE -ne 0) {
        throw "ONNX Runtime GenAI download failed with exit code $LASTEXITCODE"
    }
    $downloadHash = (Get-FileHash -LiteralPath $downloadPath -Algorithm SHA256).Hash
    if ($downloadHash -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $downloadPath -Force
        throw "ONNX Runtime GenAI hash mismatch: $downloadHash"
    }
    Move-Item -LiteralPath $downloadPath -Destination $PackagePath
}

if (-not (Test-RuntimeComplete)) {
    $extractRoot = Join-Path $ProjectRoot ".deps\onnxruntime-genai-$Version.extract"
    $stageRoot = Join-Path $ProjectRoot ".deps\onnxruntime-genai-$Version.stage"
    Remove-Item -LiteralPath $extractRoot,$stageRoot -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Path $extractRoot,$stageRoot | Out-Null
    Expand-Archive -LiteralPath $PackagePath -DestinationPath $extractRoot
    $source = Join-Path $extractRoot "onnxruntime-genai-$Version-win-x64-cuda"
    New-Item -ItemType Directory -Path (Join-Path $stageRoot "include"),(Join-Path $stageRoot "lib"),(Join-Path $stageRoot "bin") | Out-Null
    Copy-Item -LiteralPath (Join-Path $source "include\ort_genai.h"),(Join-Path $source "include\ort_genai_c.h") -Destination (Join-Path $stageRoot "include")
    Copy-Item -LiteralPath (Join-Path $source "lib\onnxruntime-genai.lib") -Destination (Join-Path $stageRoot "lib")
    Copy-Item -LiteralPath (Join-Path $source "lib\onnxruntime-genai.dll") -Destination (Join-Path $stageRoot "bin")
    Copy-Item -LiteralPath (Join-Path $source "lib\onnxruntime-genai-cuda.dll") -Destination (Join-Path $stageRoot "bin")
    Copy-Item -LiteralPath (Join-Path $source "LICENSE"),(Join-Path $source "ThirdPartyNotices.txt") -Destination $stageRoot
    foreach ($relativePath in $RequiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $stageRoot $relativePath) -PathType Leaf)) {
            throw "ONNX Runtime GenAI staged file is missing: $relativePath"
        }
    }
    Remove-Item -LiteralPath $RuntimeRoot -Recurse -Force -ErrorAction SilentlyContinue
    Move-Item -LiteralPath $stageRoot -Destination $RuntimeRoot
    Remove-Item -LiteralPath $extractRoot -Recurse -Force
}

Write-Output "ONNXRUNTIME_GENAI_ROOT=$RuntimeRoot"
Write-Output "ONNXRUNTIME_GENAI_VERSION=$Version"
Write-Output "ONNXRUNTIME_GENAI_SHA256=$ExpectedSha256"
