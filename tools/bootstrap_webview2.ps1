$ErrorActionPreference = "Stop"

$Version = "1.0.4129.50"
$ExpectedSha256 = "D3934F482D484B89FB4825DF720C710664E1143A1E90F7B3A60794EF33F473D2"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$PackageDir = Join-Path $ProjectRoot ".deps\packages"
$PackagePath = Join-Path $PackageDir "microsoft.web.webview2.$Version.nupkg"
$SdkRoot = Join-Path $ProjectRoot ".deps\webview2-$Version"
$Url = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$Version/microsoft.web.webview2.$Version.nupkg"

New-Item -ItemType Directory -Force -Path $PackageDir | Out-Null

if (Test-Path -LiteralPath $PackagePath) {
    $actual = (Get-FileHash -LiteralPath $PackagePath -Algorithm SHA256).Hash
    if ($actual -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $PackagePath -Force
    }
}

if (-not (Test-Path -LiteralPath $PackagePath)) {
    & curl.exe -L --fail --max-time 180 $Url -o $PackagePath
    if ($LASTEXITCODE -ne 0) {
        throw "WebView2 SDK download failed with exit code $LASTEXITCODE"
    }
}

$actual = (Get-FileHash -LiteralPath $PackagePath -Algorithm SHA256).Hash
if ($actual -ne $ExpectedSha256) {
    throw "WebView2 SDK hash mismatch: $actual"
}

$header = Join-Path $SdkRoot "build\native\include\WebView2.h"
$library = Join-Path $SdkRoot "build\native\x64\WebView2LoaderStatic.lib"
if (-not (Test-Path -LiteralPath $header) -or
    -not (Test-Path -LiteralPath $library)) {
    if (Test-Path -LiteralPath $SdkRoot) {
        throw "Incomplete WebView2 SDK directory exists: $SdkRoot"
    }
    New-Item -ItemType Directory -Path $SdkRoot | Out-Null
    & tar.exe -xf $PackagePath -C $SdkRoot
    if ($LASTEXITCODE -ne 0) {
        throw "WebView2 SDK extraction failed with exit code $LASTEXITCODE"
    }
}

Write-Output "WEBVIEW2_SDK_ROOT=$SdkRoot"
Write-Output "WEBVIEW2_SDK_VERSION=$Version"
Write-Output "WEBVIEW2_SDK_SHA256=$actual"
