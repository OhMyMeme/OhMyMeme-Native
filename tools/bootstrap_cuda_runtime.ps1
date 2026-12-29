$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot
$PackageDir = Join-Path $ProjectRoot ".deps\packages"
$RuntimeRoot = Join-Path $ProjectRoot ".deps\cuda-runtime-12.8"
$Packages = @(
    @{ Name = "nvidia_cuda_runtime_cu12-12.8.90-py3-none-win_amd64.whl"; Sha256 = "C0C6027F01505BFED6C3B21EC546F69C687689AAD5F1A377554BC6CA4AA993A8"; Url = "https://files.pythonhosted.org/packages/30/a5/a515b7600ad361ea14bfa13fb4d6687abf500adc270f19e89849c0590492/nvidia_cuda_runtime_cu12-12.8.90-py3-none-win_amd64.whl" },
    @{ Name = "nvidia_cublas_cu12-12.8.5.5-py3-none-win_amd64.whl"; Sha256 = "1E272895B82946B4DB6F592D9080291FB60F78C9FE253A5C71BA5EBB74864C3E"; Url = "https://files.pythonhosted.org/packages/74/65/d9db5b0754559f6ed279c4a6cf1192dbf581f7d01e5d3d2882f577936049/nvidia_cublas_cu12-12.8.5.5-py3-none-win_amd64.whl" },
    @{ Name = "nvidia_cufft_cu12-11.3.3.83-py3-none-win_amd64.whl"; Sha256 = "7A64A98EF2A7C47F905AAF8931B69A3A43F27C55530C698BB2ED7C75C0B42CB7"; Url = "https://files.pythonhosted.org/packages/7d/ec/ce1629f1e478bb5ccd208986b5f9e0316a78538dd6ab1d0484f012f8e2a1/nvidia_cufft_cu12-11.3.3.83-py3-none-win_amd64.whl" },
    @{ Name = "nvidia_cudnn_cu12-9.8.0.87-py3-none-win_amd64.whl"; Sha256 = "B4B5CFDDC32AA4180F9D390EE99E9A9F55A89E7087329B41ABA4319327E22466"; Url = "https://files.pythonhosted.org/packages/39/6a/5e9910b2b2c9dcddee9aaef372b3db0f08b9f7eaf1d462f859461a79caf9/nvidia_cudnn_cu12-9.8.0.87-py3-none-win_amd64.whl" }
)
$RequiredDlls = @(
    "cudart64_12.dll", "cublas64_12.dll", "cublasLt64_12.dll",
    "cufft64_11.dll", "cudnn64_9.dll", "cudnn_adv64_9.dll",
    "cudnn_cnn64_9.dll", "cudnn_engines_precompiled64_9.dll",
    "cudnn_engines_runtime_compiled64_9.dll", "cudnn_graph64_9.dll",
    "cudnn_heuristic64_9.dll", "cudnn_ops64_9.dll"
)

New-Item -ItemType Directory -Force -Path $PackageDir | Out-Null
foreach ($package in $Packages) {
    $path = Join-Path $PackageDir $package.Name
    if (-not (Test-Path -LiteralPath $path) -or
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $package.Sha256) {
        & curl.exe -L --fail --max-time 1800 $package.Url -o $path
        if ($LASTEXITCODE -ne 0) { throw "CUDA runtime download failed: $($package.Name)" }
    }
    $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    if ($actual -ne $package.Sha256) { throw "CUDA runtime hash mismatch: $($package.Name)" }
}

$stage = "$RuntimeRoot.stage"
Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path (Join-Path $stage "bin"),(Join-Path $stage "licenses") | Out-Null
foreach ($package in $Packages) {
    $extract = Join-Path $stage ([IO.Path]::GetFileNameWithoutExtension($package.Name))
    New-Item -ItemType Directory -Force -Path $extract | Out-Null
    & tar.exe -xf (Join-Path $PackageDir $package.Name) -C $extract
    if ($LASTEXITCODE -ne 0) { throw "CUDA runtime extraction failed: $($package.Name)" }
    Get-ChildItem -LiteralPath $extract -Recurse -File -Filter *.dll | Where-Object Name -in $RequiredDlls | Copy-Item -Destination (Join-Path $stage "bin")
    Get-ChildItem -LiteralPath $extract -Recurse -File | Where-Object Name -Match '^License.*\.txt$' | Select-Object -First 1 | Copy-Item -Destination (Join-Path $stage "licenses\$($package.Name).License.txt")
    Remove-Item -LiteralPath $extract -Recurse -Force
}
foreach ($dll in $RequiredDlls) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage "bin\$dll"))) { throw "CUDA runtime DLL is missing: $dll" }
}
Remove-Item -LiteralPath $RuntimeRoot -Recurse -Force -ErrorAction SilentlyContinue
Move-Item -LiteralPath $stage -Destination $RuntimeRoot
Write-Output "CUDA_RUNTIME_ROOT=$RuntimeRoot"
