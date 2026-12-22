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
    $vsPath = & $vswhere -all -prerelease -latest -products * -property installationPath | Select-Object -First 1
}
if (-not $vsPath) { throw "Visual Studio / MSVC not found." }

$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$portableMsvc = Join-Path $Root "toolchain\msvc-14.42"
if (Test-Path -LiteralPath $portableMsvc) {
    $vcvars = Join-Path $portableMsvc "VC\Auxiliary\Build\vcvars64.bat"
}
if (-not (Test-Path -LiteralPath $vcvars -PathType Leaf)) {
    throw "MSVC environment script not found: $vcvars"
}
$vsCmake = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$vsNinja = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$vsGit   = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd\git.exe"

$git = if (Test-Path $vsGit) { $vsGit } elseif (Get-Command git -ErrorAction SilentlyContinue) { (Get-Command git).Source } else { throw "git.exe not found" }
$cmake = if (Test-Path $vsCmake) { $vsCmake } elseif (Get-Command cmake -ErrorAction SilentlyContinue) { (Get-Command cmake).Source } else { throw "cmake.exe not found" }
$ninja = if (Test-Path $vsNinja) { $vsNinja } elseif (Get-Command ninja -ErrorAction SilentlyContinue) { (Get-Command ninja).Source } else { "" }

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
Write-Host "[Lenano-CUDA] MSVC:  $vcvars"
Write-Host "[Lenano-CUDA] CUDA:  $cudaPath"
Write-Host "[Lenano-CUDA] CMake: $cmake"

# 1. Clone pinned llama.cpp if missing
if (-not (Test-Path (Join-Path $Upstream ".git"))) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Upstream) | Out-Null
    Write-Host "[Lenano-CUDA] Cloning llama.cpp ($PinCommit)..."
    & $git clone --filter=blob:none --no-checkout https://github.com/ggml-org/llama.cpp.git $Upstream
    if ($LASTEXITCODE) { throw "llama.cpp clone failed with exit code $LASTEXITCODE" }
    & $git -C $Upstream checkout --detach $PinCommit
    if ($LASTEXITCODE) { throw "llama.cpp checkout failed with exit code $LASTEXITCODE" }
} else {
    $cur = & $git -C $Upstream rev-parse HEAD
    if ($LASTEXITCODE) { throw "Unable to read the llama.cpp checkout" }
    if ($cur -ne $PinCommit) {
        Write-Host "[Lenano-CUDA] Resetting llama.cpp to $PinCommit..."
        & $git -C $Upstream fetch origin $PinCommit
        if ($LASTEXITCODE) { throw "llama.cpp fetch failed with exit code $LASTEXITCODE" }
        & $git -C $Upstream checkout -f --detach $PinCommit
        if ($LASTEXITCODE) { throw "llama.cpp checkout failed with exit code $LASTEXITCODE" }
    }
}

# 2. Apply Lenano-CUDA patch cleanly
if (-not (Test-Path -LiteralPath $Patch -PathType Leaf)) { throw "Missing llama.cpp patch: $Patch" }
& $git -C $Upstream reset --hard $PinCommit
if ($LASTEXITCODE) { throw "llama.cpp reset failed with exit code $LASTEXITCODE" }
& $git -C $Upstream clean -fd
if ($LASTEXITCODE) { throw "llama.cpp cleanup failed with exit code $LASTEXITCODE" }
Write-Host "[Lenano-CUDA] Applying patch $Patch..."
& $git -C $Upstream apply --whitespace=nowarn $Patch
if ($LASTEXITCODE) { throw "llama.cpp patch failed with exit code $LASTEXITCODE" }

# 3. Configure & build inside vcvars64 environment
$cudaArch = if ($env:LENANO_CUDA_ARCH) { $env:LENANO_CUDA_ARCH } else { "89" }
$genArgs = if ($ninja) {
    "-G Ninja `"-DCMAKE_MAKE_PROGRAM=$ninja`""
} else {
    ""
}

$cmd = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b %errorlevel%
set "CUDA_PATH=$cudaPath"
set "PATH=$cudaPath\bin;%PATH%"
"$cmake" -S "$Root" -B "$BuildDir" $genArgs ^
  -DCMAKE_BUILD_TYPE=Release ^
  "-DGIT_EXECUTABLE=$git" ^
  "-DCUDAToolkit_ROOT=$cudaPath" ^
  "-DCMAKE_CUDA_COMPILER=$nvcc" ^
  "-DCMAKE_CUDA_ARCHITECTURES=$cudaArch"
if errorlevel 1 exit /b %errorlevel%
"$cmake" --build "$BuildDir" --target lenano-cuda-server lenano-tray --config Release
"@

Write-Host "[Lenano-CUDA] Configuring & compiling (SM $cudaArch)..."
$cmdFile = Join-Path ([IO.Path]::GetTempPath()) "lenano-build-$([guid]::NewGuid()).cmd"
try {
    [IO.File]::WriteAllText($cmdFile, $cmd + "`r`n", [Text.Encoding]::Default)
    cmd.exe /d /c "call `"$cmdFile`""
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
} finally {
    Remove-Item -LiteralPath $cmdFile -ErrorAction SilentlyContinue
}

$binDir = Join-Path $BuildDir "bin"
if (-not $ninja) {
    $releaseDir = Join-Path $binDir "Release"
    if (Test-Path -LiteralPath $releaseDir -PathType Container) { $binDir = $releaseDir }
}
foreach ($dll in @("cudart64_12.dll", "cublas64_12.dll", "cublasLt64_12.dll")) {
    Copy-Item -LiteralPath (Join-Path $cudaPath "bin\$dll") -Destination $binDir -Force
}

Write-Host "[Lenano-CUDA] Build complete!"
Get-ChildItem -LiteralPath $binDir -Filter "*.exe" | Format-Table Name, Length, LastWriteTime
