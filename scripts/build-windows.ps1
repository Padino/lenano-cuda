$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
$Upstream = Join-Path $Root "third_party\llama.cpp"
$Patch = Join-Path $Root "patches\llama\0001-lenano-cuda-engine.patch"
$BuildDir = Join-Path $Root "build"
$PinCommit = "20dfac56581d693f902426bcc1bdf1e38a7283ac"

# Locate Visual Studio, CMake, Ninja, Git, and CUDA
$vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = ""
if (Test-Path $vswhere) {
    $vsPath = (& $vswhere -all -prerelease -latest -products * -property installationPath | Select-Object -First 1).Trim()
}
if (-not $vsPath) { throw "Visual Studio / MSVC not found." }

$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$vsCmake = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$vsNinja = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$vsGit   = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd\git.exe"

$git = if (Get-Command git -ErrorAction SilentlyContinue) { (Get-Command git).Source } elseif (Test-Path $vsGit) { $vsGit } else { throw "git.exe not found" }
$cmake = if (Get-Command cmake -ErrorAction SilentlyContinue) { (Get-Command cmake).Source } elseif (Test-Path $vsCmake) { $vsCmake } else { throw "cmake.exe not found" }
$ninja = if (Get-Command ninja -ErrorAction SilentlyContinue) { (Get-Command ninja).Source } elseif (Test-Path $vsNinja) { $vsNinja } else { "" }

# Locate CUDA Toolkit (check portable F:\lenano-cuda\toolchain\cuda, env CUDA_PATH, and Program Files)
$cudaPath = $env:CUDA_PATH
$portableCuda = Join-Path $Root "toolchain\cuda"
if ((-not $cudaPath -or -not (Test-Path (Join-Path $cudaPath "bin\nvcc.exe"))) -and (Test-Path (Join-Path $portableCuda "bin\nvcc.exe"))) {
    $cudaPath = $portableCuda
}
if (-not $cudaPath -or -not (Test-Path (Join-Path $cudaPath "bin\nvcc.exe"))) {
    $cudaRoot = "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA"
    if (Test-Path $cudaRoot) {
        $latest = Get-ChildItem $cudaRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
        if ($latest) { $cudaPath = $latest.FullName }
    }
}
if (-not $cudaPath -or -not (Test-Path (Join-Path $cudaPath "bin\nvcc.exe"))) {
    throw "CUDA Toolkit (nvcc.exe) not found. Install CUDA Toolkit first."
}
$nvcc = Join-Path $cudaPath "bin\nvcc.exe"

Write-Host "[Lenano-CUDA] Root:  $Root"
Write-Host "[Lenano-CUDA] VS:    $vsPath"
Write-Host "[Lenano-CUDA] CUDA:  $cudaPath"
Write-Host "[Lenano-CUDA] CMake: $cmake"

# 1. Clone pinned llama.cpp if missing
if (-not (Test-Path (Join-Path $Upstream ".git"))) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Upstream) | Out-Null
    Write-Host "[Lenano-CUDA] Cloning llama.cpp ($PinCommit)..."
    & $git clone --filter=blob:none --no-checkout https://github.com/ggml-org/llama.cpp.git $Upstream
    & $git -C $Upstream checkout $PinCommit
} else {
    $cur = (& $git -C $Upstream rev-parse HEAD).Trim()
    if ($cur -ne $PinCommit) {
        Write-Host "[Lenano-CUDA] Resetting llama.cpp to $PinCommit..."
        & $git -C $Upstream fetch origin $PinCommit
        & $git -C $Upstream checkout -f $PinCommit
    }
}

# 2. Apply Lenano-CUDA patch cleanly
& $git -C $Upstream reset --hard $PinCommit
& $git -C $Upstream clean -fd
if (Test-Path $Patch) {
    Write-Host "[Lenano-CUDA] Applying patch $Patch..."
    & $git -C $Upstream apply --whitespace=nowarn $Patch
}

# 3. Configure & build inside vcvars64 environment
$cudaArch = if ($env:LENANO_CUDA_ARCH) { $env:LENANO_CUDA_ARCH } else { "89" }
$genArgs = if ($ninja) {
    "-G Ninja `"-DCMAKE_MAKE_PROGRAM=$ninja`""
} else {
    ""
}

$cmd = @"
call "$vcvars" && ^
set "CUDA_PATH=$cudaPath" && ^
set "PATH=$cudaPath\bin;%PATH%" && ^
"$cmake" -S "$Root" -B "$BuildDir" $genArgs ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_CUDA_COMPILER="$nvcc" ^
  -DCMAKE_CUDA_ARCHITECTURES="$cudaArch" && ^
"$cmake" --build "$BuildDir" --target lenano-cuda-server lenano-tray --config Release -j
"@

Write-Host "[Lenano-CUDA] Configuring & compiling (SM $cudaArch)..."
cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

Write-Host "[Lenano-CUDA] Build complete!"
Get-ChildItem (Join-Path $BuildDir "bin") -Filter "*.exe" -ErrorAction SilentlyContinue | Format-Table Name, Length, LastWriteTime
