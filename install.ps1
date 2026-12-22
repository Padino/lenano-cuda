<#
.SYNOPSIS
    Lenano CUDA — One-command automated installer for Windows 10/11 (NVIDIA CUDA).

.DESCRIPTION
    Prepares everything automatically with zero UAC required for CUDA:
      1. Detects GPU compute capability (SM 89 Ada / SM 86 Ampere / SM 120 Blackwell)
      2. Detects Visual Studio / MSVC + CMake + Ninja + Git
      3. Detects CUDA Toolkit or installs NVIDIA's official portable CUDA 12.8.1 (SHA-256 verified, no UAC)
      4. Clones pinned llama.cpp (20dfac5) and applies the Lenano-CUDA engine patch
      5. Compiles lenano-cuda-server.exe and native Windows Tray app lenano-tray.exe
      6. Copies CUDA runtime DLLs alongside binaries for portable execution
      7. Downloads Mistral 5 Nano abliterated model (default: Xylolabs IQ3_XXS 3.41 bpw) with resume & optional rate limit
      8. Creates Desktop & Start Menu shortcuts and optionally launches Lenano CUDA Tray

.EXAMPLE
    .\install.ps1
.EXAMPLE
    .\install.ps1 -Variant iq3_xxs -LimitRate 4500K -LaunchTray
.EXAMPLE
    .\install.ps1 -SkipModel -CudaArch 89
#>

param(
    [ValidateSet("iq3_xxs", "apex_mini", "heretic_iq3")]
    [string]$Variant = "iq3_xxs",
    [string]$LimitRate = "",
    [string]$CudaArch = "",
    [switch]$SkipModel,
    [switch]$SkipBuild,
    [switch]$SkipShortcuts,
    [switch]$LaunchTray
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$ToolchainDir = Join-Path $Root "toolchain"
$PortableCuda = Join-Path $ToolchainDir "cuda"

function Write-Step($msg) {
    Write-Host "`n[Lenano-CUDA] $msg" -ForegroundColor Red
}

Write-Step "Starting automated setup in $Root"

# 1. Detect GPU & compute capability via nvidia-smi
if (-not $CudaArch) {
    $nvSmi = Get-Command nvidia-smi -ErrorAction SilentlyContinue
    if ($nvSmi) {
        $cap = (& nvidia-smi --query-gpu=compute_cap --format=csv,noheader | Select-Object -First 1).Trim()
        $gpuName = (& nvidia-smi --query-gpu=name --format=csv,noheader | Select-Object -First 1).Trim()
        $vramMb = (& nvidia-smi --query-gpu=memory.total --format=csv,noheader,nounits | Select-Object -First 1).Trim()
        if ($cap -match '^(\d+)\.(\d+)$') {
            $CudaArch = "$($Matches[1])$($Matches[2])"
        }
        Write-Host "  Detected GPU: $gpuName ($vramMb MiB VRAM, SM $CudaArch)"
    }
    if (-not $CudaArch) { $CudaArch = "89" }
}
$env:LENANO_CUDA_ARCH = $CudaArch

# 2. Check CUDA Toolkit; install official portable CUDA 12.8.1 (zero UAC) if absent
function Find-CudaPath {
    $candidates = @()
    if ($env:CUDA_PATH) { $candidates += $env:CUDA_PATH }
    $candidates += $PortableCuda
    $progCuda = "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA"
    if (Test-Path $progCuda) {
        $candidates += (Get-ChildItem $progCuda -Directory | Sort-Object Name -Descending | ForEach-Object { $_.FullName })
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "bin\nvcc.exe")) -and (Test-Path (Join-Path $c "lib\x64\cublas.lib"))) {
            return $c
        }
    }
    return ""
}

$cudaPath = Find-CudaPath
if (-not $SkipBuild -and -not $cudaPath) {
    Write-Step "CUDA Toolkit not found — downloading official portable NVIDIA CUDA 12.8.1 (no UAC)..."
    New-Item -ItemType Directory -Force -Path $PortableCuda | Out-Null
    $manifestUrl = "https://developer.download.nvidia.com/compute/cuda/redist/redistrib_12.8.1.json"
    $baseUrl = "https://developer.download.nvidia.com/compute/cuda/redist/"
    $manifest = Invoke-RestMethod -Uri $manifestUrl
    $pkgs = @("cuda_nvcc", "cuda_cudart", "libcublas", "cuda_cccl", "cuda_nvrtc", "cuda_crt")
    $tmpDir = Join-Path $ToolchainDir "tmp-cuda"
    New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null

    foreach ($pkg in $pkgs) {
        $entry = $manifest.$pkg."windows-x86_64"
        if (-not $entry) { continue }
        $rel = $entry.relative_path
        $sha = $entry.sha256.ToLower()
        $zipName = Split-Path -Leaf $rel
        $zipPath = Join-Path $tmpDir $zipName
        Write-Host "  Fetching $pkg ($zipName)..."
        $curlArgs = @("-fL", "-C", "-", "--retry", "5")
        if ($LimitRate) { $curlArgs += @("--limit-rate", $LimitRate) }
        $curlArgs += @("-o", $zipPath, ($baseUrl + $rel))
        & curl.exe @curlArgs
        if ($LASTEXITCODE -ne 0) { throw "Failed downloading $pkg" }

        $actualSha = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLower()
        if ($actualSha -ne $sha) { throw "SHA-256 mismatch for $zipName (got $actualSha, expected $sha)" }

        $extractTmp = Join-Path $tmpDir "ext-$pkg"
        if (Test-Path $extractTmp) { Remove-Item -Recurse -Force $extractTmp }
        Expand-Archive -Path $zipPath -DestinationPath $extractTmp -Force
        $inner = Get-ChildItem $extractTmp -Directory | Select-Object -First 1
        if ($inner) {
            Copy-Item -Path (Join-Path $inner.FullName "*") -Destination $PortableCuda -Recurse -Force
        }
        Remove-Item -Recurse -Force $extractTmp
        Remove-Item -Force $zipPath
    }
    Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue
    $cudaPath = $PortableCuda
    Write-Host "  Portable CUDA 12.8.1 ready at $cudaPath"
}

if ($cudaPath) {
    $env:CUDA_PATH = $cudaPath
}

# 3. Compile lenano-cuda-server.exe and lenano-tray.exe
if (-not $SkipBuild) {
    Write-Step "Building lenano-cuda-server.exe and lenano-tray.exe (SM $CudaArch)..."
    & (Join-Path $Root "scripts\build-windows.ps1")
}

# 4. Download abliterated Mistral 5 Nano model
if (-not $SkipModel) {
    Write-Step "Downloading Mistral 5 Nano ($Variant) with automatic resume..."
    $dlParams = @{ Variant = $Variant }
    if ($LimitRate) { $dlParams["LimitRate"] = $LimitRate }
    & (Join-Path $Root "scripts\download-model.ps1") @dlParams
}

# 5. Install Desktop & Start Menu shortcuts
if (-not $SkipShortcuts) {
    Write-Step "Creating Desktop & Start Menu shortcuts..."
    & (Join-Path $Root "scripts\install-tray-shortcut.ps1")
}

Write-Step "Installation complete!"
Write-Host "  Tray app:    $Root\build\bin\lenano-tray.exe"
Write-Host "  Server CLI:  $Root\scripts\start.ps1"
Write-Host "  Monitor UI:  http://127.0.0.1:8080/monitor"
Write-Host "  Chat UI:     http://127.0.0.1:8080/"
Write-Host "  OpenAI API:  http://127.0.0.1:8080/v1"

if ($LaunchTray) {
    $tray = Join-Path $Root "build\bin\lenano-tray.exe"
    if (Test-Path $tray) {
        Start-Process -FilePath $tray -WorkingDirectory $Root
        Write-Host "  Launched Lenano CUDA Tray."
    }
}
