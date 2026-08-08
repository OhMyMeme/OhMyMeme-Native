param(
    [Parameter(Mandatory = $true)]
    [string]$WebView2Bootstrapper,
    [Parameter(Mandatory = $true)]
    [ValidatePattern("^[0-9A-Fa-f]{64}$")]
    [string]$WebView2Sha256,
    [Parameter(Mandatory = $true)]
    [string]$VcRedist,
    [Parameter(Mandatory = $true)]
    [ValidatePattern("^[0-9A-Fa-f]{64}$")]
    [string]$VcRedistSha256,
    [string]$CertificateThumbprint = "",
    [string]$TimestampUrl = "http://timestamp.digicert.com",
    [switch]$AllowUnsigned
)

$ErrorActionPreference = "Stop"
$repository = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$releaseRoot = Join-Path $repository "build\windows-release"
$prerequisiteRoot = Join-Path $repository "build\release-prerequisites"
$version = (Get-Content -LiteralPath (Join-Path $repository "VERSION") -Raw).Trim()
if ($version -notmatch '^(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$') {
    throw "VERSION is not a semantic version: $version"
}

function Assert-FileHash {
    param([string]$Path, [string]$Expected)

    $resolved = [IO.Path]::GetFullPath($Path)
    if (-not (Test-Path -LiteralPath $resolved -PathType Leaf)) {
        throw "Required release input is missing: $resolved"
    }
    $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $resolved).Hash
    if ($actual -ne $Expected.ToUpperInvariant()) {
        throw "SHA-256 mismatch for $resolved"
    }
    return $resolved
}

function Assert-MicrosoftSignature {
    param([string]$Path)

    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne "Valid" -or
        $signature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') {
        throw "Microsoft Authenticode signature is invalid: $Path"
    }
}

function Copy-PrerequisiteIfNeeded {
    param([string]$Source, [string]$Destination)

    $sourcePath = [IO.Path]::GetFullPath($Source)
    $destinationPath = [IO.Path]::GetFullPath($Destination)
    $comparison = if ($env:OS -eq 'Windows_NT') {
        [StringComparison]::OrdinalIgnoreCase
    } else {
        [StringComparison]::Ordinal
    }
    if ($sourcePath.Equals($destinationPath, $comparison)) {
        Write-Verbose "Prerequisite already uses canonical staging path: $sourcePath"
        return
    }
    Copy-Item -LiteralPath $sourcePath -Destination $destinationPath -Force
}

$webView2 = Assert-FileHash -Path $WebView2Bootstrapper `
    -Expected $WebView2Sha256
$vcRuntime = Assert-FileHash -Path $VcRedist -Expected $VcRedistSha256
Assert-MicrosoftSignature -Path $webView2
Assert-MicrosoftSignature -Path $vcRuntime

$requiredPayload = @(
    "ohmymeme_native.exe",
    "libcrypto-3-x64.dll",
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
    "resources\webui\index.html",
    "resources\webui\settings.html",
    "resources\licenses\WebView2-LICENSE.txt",
    "resources\licenses\WebView2-NOTICE.txt",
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
    "resources\licenses\zstd.txt"
)
$missing = @($requiredPayload | Where-Object {
        -not (Test-Path -LiteralPath (Join-Path $releaseRoot $_) -PathType Leaf)
    })
if ($missing.Count -gt 0) {
    throw "Release payload is incomplete: $($missing -join ', ')"
}
$expectedDlls = @($requiredPayload | Where-Object { $_ -like '*.dll' } |
        ForEach-Object { [IO.Path]::GetFileName($_) } | Sort-Object)
$actualDlls = @(Get-ChildItem -LiteralPath $releaseRoot -Filter '*.dll' -File |
        Select-Object -ExpandProperty Name | Sort-Object)
if (Compare-Object $expectedDlls $actualDlls) {
    throw "Release DLL set differs from the explicit payload manifest."
}

$generatedVersion = Join-Path $repository "build\generated\ProductVersion.iss"
if (-not (Test-Path -LiteralPath $generatedVersion -PathType Leaf) -or
    (Get-Content -LiteralPath $generatedVersion -Raw) -notmatch
        [regex]::Escape(('"' + $version + '"'))) {
    throw "CMake-generated installer version is missing or stale."
}

$signTool = Get-ChildItem `
    "C:\Program Files (x86)\Windows Kits\10\bin" `
    -Filter signtool.exe -Recurse -ErrorAction SilentlyContinue |
    Where-Object FullName -Match '\\x64\\signtool\.exe$' |
    Sort-Object FullName -Descending | Select-Object -First 1
$nativeExe = Join-Path $releaseRoot "ohmymeme_native.exe"
if (-not $AllowUnsigned) {
    if ([string]::IsNullOrWhiteSpace($CertificateThumbprint) -or -not $signTool) {
        throw "A code-signing certificate thumbprint and signtool are required."
    }
    & $signTool.FullName sign /sha1 $CertificateThumbprint /fd SHA256 `
        /tr $TimestampUrl /td SHA256 $nativeExe
    if ($LASTEXITCODE -ne 0) {
        throw "Signing the Native executable failed."
    }
} elseif ((Get-AuthenticodeSignature -LiteralPath $nativeExe).Status -eq "Valid") {
    Write-Verbose "The development executable is already signed."
}

New-Item -ItemType Directory -Path $prerequisiteRoot -Force | Out-Null
Copy-PrerequisiteIfNeeded -Source $webView2 -Destination (
    Join-Path $prerequisiteRoot "MicrosoftEdgeWebview2Setup.exe"
)
Copy-PrerequisiteIfNeeded -Source $vcRuntime -Destination (
    Join-Path $prerequisiteRoot "vc_redist.x64.exe"
)

$iscc = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if (-not (Test-Path -LiteralPath $iscc -PathType Leaf)) {
    throw "Inno Setup 6 compiler is missing."
}
& $iscc (Join-Path $repository "installer\OhMyMemeNative.iss")
if ($LASTEXITCODE -ne 0) {
    throw "Inno Setup compilation failed."
}

$installer = Join-Path $repository "dist\OhMyMemeNative-$version-setup.exe"
if (-not $AllowUnsigned) {
    & $signTool.FullName sign /sha1 $CertificateThumbprint /fd SHA256 `
        /tr $TimestampUrl /td SHA256 $installer
    if ($LASTEXITCODE -ne 0) {
        throw "Signing the Native installer failed."
    }
    $exeSignature = Get-AuthenticodeSignature -LiteralPath $nativeExe
    $installerSignature = Get-AuthenticodeSignature -LiteralPath $installer
    if ($exeSignature.Status -ne "Valid" -or
        $installerSignature.Status -ne "Valid" -or
        $exeSignature.SignerCertificate.Thumbprint -ne
            $installerSignature.SignerCertificate.Thumbprint) {
        throw "Release signatures are invalid or use different certificates."
    }
}

$installerItem = Get-Item -LiteralPath $installer
if ($installerItem.Length -gt 33888634) {
    throw "Installer exceeds the Python baseline size: $($installerItem.Length)"
}
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $installer).Hash.ToLowerInvariant()
$checksumPath = $installer + ".sha256"
[IO.File]::WriteAllText(
    $checksumPath,
    "$hash  $($installerItem.Name)`r`n",
    [Text.UTF8Encoding]::new($false)
)
[pscustomobject]@{
    version = $version
    installer = $installer
    size = $installerItem.Length
    sha256 = $hash
    checksum = $checksumPath
    signed = -not $AllowUnsigned
} | ConvertTo-Json
