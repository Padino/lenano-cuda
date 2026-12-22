<#
.SYNOPSIS
    Lenano CUDA — One-command automated installer for Windows 10/11 (NVIDIA CUDA).

.DESCRIPTION
    Works on a completely fresh Windows 10/11 PC (even without Visual Studio, CUDA Toolkit,
    Git, CMake, Ninja, Python, or .NET installed — zero UAC required!):
      1. If invoked directly via `irm https://raw.githubusercontent.com/Padino/lenano-cuda/main/install.ps1 | iex`,
         downloads and extracts the repository into `$InstallDir` (default: `$env:USERPROFILE\lenano-cuda`).
      2. Auto-detects GPU compute capability (SM 89 Ada / SM 86 Ampere / SM 120 Blackwell).
      3. Runs `scripts\bootstrap-toolchain.ps1` to auto-provision any missing tools:
         portable Git, CMake, Ninja, MSVC 14.42 + Windows 11 SDK, and NVIDIA CUDA Toolkit 12.8.1.
      4. Clones pinned llama.cpp (20dfac5) and applies the Lenano-CUDA engine patch.
      5. Compiles `lenano-cuda-server.exe` and native Windows Tray app `lenano-tray.exe`.
      6. Copies CUDA runtime DLLs alongside binaries for standalone execution.
      7. Downloads Mistral 5 Nano abliterated model (default: Xylolabs IQ3_XXS 3.41 bpw) with resume.
      8. Creates Desktop & Start Menu shortcuts and optionally launches Lenano CUDA Tray.
      9. If Mistral Vibe Desktop/CLI is installed, automatically connects `Mistral 5 Nano` (`lenano-cuda`) in `%USERPROFILE%\.vibe\config.toml`.

.EXAMPLE
    irm https://raw.githubusercontent.com/Padino/lenano-cuda/main/install.ps1 | iex
.EXAMPLE
    .\install.ps1 -Variant iq3_xxs -LaunchTray
.EXAMPLE
    .\install.ps1 -SkipModel -CudaArch 89
#>

param(
    [ValidateSet("iq3_xxs", "apex_mini", "heretic_iq3")]
    [string]$Variant = "iq3_xxs",
    [string]$CudaArch = "",
    [string]$InstallDir = "",
    [switch]$SkipModel,
    [switch]$SkipBuild,
    [switch]$SkipShortcuts,
    [switch]$SkipVibe,
    [switch]$LaunchTray
)

$ErrorActionPreference = "Stop"

function Write-Step($msg) {
    Write-Host "`n[Lenano-CUDA] $msg" -ForegroundColor Red
}

# Support direct one-liner execution (`irm .../install.ps1 | iex`) when repo is not cloned yet
$Root = $PSScriptRoot
if (-not $Root -or -not (Test-Path (Join-Path $Root "CMakeLists.txt"))) {
    $targetDir = if ($InstallDir) { $InstallDir } else { Join-Path $env:USERPROFILE "lenano-cuda" }
    Write-Step "Bootstrapping Lenano CUDA repository into $targetDir..."
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null
    $zipPath = Join-Path ([IO.Path]::GetTempPath()) "lenano-cuda-main.zip"
    & curl.exe -fL --retry 5 -o $zipPath "https://github.com/Padino/lenano-cuda/archive/refs/heads/main.zip"
    if ($LASTEXITCODE -ne 0) { throw "Failed to download Lenano CUDA repository archive." }
    $tmpExt = Join-Path ([IO.Path]::GetTempPath()) ("lenano-cuda-ext-" + [guid]::NewGuid())
    Expand-Archive -Path $zipPath -DestinationPath $tmpExt -Force
    $inner = Get-ChildItem $tmpExt -Directory | Select-Object -First 1
    Copy-Item -Path (Join-Path $inner.FullName "*") -Destination $targetDir -Recurse -Force
    Remove-Item -Recurse -Force $tmpExt, $zipPath -ErrorAction SilentlyContinue

    $forward = @{ Variant = $Variant }
    if ($CudaArch) { $forward["CudaArch"] = $CudaArch }
    if ($SkipModel) { $forward["SkipModel"] = $true }
    if ($SkipBuild) { $forward["SkipBuild"] = $true }
    if ($SkipShortcuts) { $forward["SkipShortcuts"] = $true }
    if ($SkipVibe) { $forward["SkipVibe"] = $true }
    if ($LaunchTray) { $forward["LaunchTray"] = $true }
    & (Join-Path $targetDir "install.ps1") @forward
    return
}

Write-Step "Starting full automated setup in $Root"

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

# 2. Auto-bootstrap ALL missing build tools (Git, CMake, Ninja, MSVC 14.42 + WinSDK, CUDA 12.8.1 — zero UAC!)
if (-not $SkipBuild) {
    Write-Step "Checking & downloading required build tools (Git, CMake, Ninja, MSVC, Windows SDK, CUDA)..."
    & (Join-Path $Root "scripts\bootstrap-toolchain.ps1") -Root $Root
}

# 3. Compile lenano-cuda-server.exe and lenano-tray.exe
if (-not $SkipBuild) {
    Write-Step "Building lenano-cuda-server.exe and lenano-tray.exe (SM $CudaArch)..."
    & (Join-Path $Root "scripts\build-windows.ps1")
}

# 4. Download abliterated Mistral 5 Nano model
if (-not $SkipModel) {
    Write-Step "Downloading Mistral 5 Nano ($Variant) with automatic resume..."
    & (Join-Path $Root "scripts\download-model.ps1") -Variant $Variant
}

# 5. Install Desktop & Start Menu shortcuts
if (-not $SkipShortcuts) {
    Write-Step "Creating Desktop & Start Menu shortcuts..."
    & (Join-Path $Root "scripts\install-tray-shortcut.ps1")
}

# 6. Auto-connect Mistral Vibe (Desktop / CLI) if installed
if (-not $SkipVibe) {
    Write-Step "Checking for Mistral Vibe installation..."
    & (Join-Path $Root "scripts\configure-vibe.ps1")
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
