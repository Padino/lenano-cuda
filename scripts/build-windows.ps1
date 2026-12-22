$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
$Upstream = Join-Path $Root "third_party\llama.cpp"
$Patch = Join-Path $Root "patches\llama\0001-lenano-cuda-engine.patch"
$BuildDir = Join-Path $Root "build"
$Toolchain = Join-Path $Root "toolchain"
$PinCommit = "20dfac56581d693f902426bcc1bdf1e38a7283ac"

# Locate Visual Studio (optional — portable toolchain\msvc works completely without Visual Studio!)
$vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = ""
if (Test-Path -LiteralPath $vswhere) {
    $vsPaths = & $vswhere -all -prerelease -products * -property installationPath
    foreach ($p in $vsPaths) {
        if (-not $p) { continue }
        $vcRoot = Join-Path $p "VC\Tools\MSVC"
        if (Test-Path -LiteralPath $vcRoot) {
            $compat = Get-ChildItem $vcRoot -Directory | Where-Object { $_.Name -match '^14\.(3\d|4\d)\.' } | Select-Object -First 1
            if ($compat -and (Test-Path (Join-Path $p "VC\Auxiliary\Build\vcvars64.bat"))) {
                $vsPath = $p
                break
            }
        }
    }
    if (-not $vsPath) {
        $vsPath = ($vsPaths | Select-Object -First 1)
    }
}

# Prefer portable MSVC (toolchain\msvc or toolchain\msvc-14.42), else compatible system Visual Studio
$vcvars = ""
foreach ($cand in @(
    (Join-Path $Toolchain "msvc\VC\Auxiliary\Build\vcvars64.bat"),
    (Join-Path $Toolchain "msvc-14.42\VC\Auxiliary\Build\vcvars64.bat"),
    $(if ($vsPath) { Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat" } else { "" })
)) {
    if ($cand -and (Test-Path -LiteralPath $cand -PathType Leaf)) {
        $vcvars = $cand
        break
    }
}
if (-not $vcvars) {
    throw "MSVC environment script not found. Run .\scripts\bootstrap-toolchain.ps1 or .\install.ps1 first."
}

function Find-Tool([string]$CmdName, [string[]]$ExtraPaths) {
    foreach ($p in $ExtraPaths) {
        if ($p -and (Test-Path -LiteralPath $p -PathType Leaf)) { return $p }
    }
    $c = Get-Command $CmdName -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    return ""
}

$vsCmake = if ($vsPath) { Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" } else { "" }
$vsNinja = if ($vsPath) { Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" } else { "" }
$vsGit   = if ($vsPath) { Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd\git.exe" } else { "" }

$git   = Find-Tool "git.exe"   @((Join-Path $Toolchain "git\cmd\git.exe"), $vsGit)
$cmake = Find-Tool "cmake.exe" @((Join-Path $Toolchain "cmake\bin\cmake.exe"), $vsCmake)
$ninja = Find-Tool "ninja.exe" @((Join-Path $Toolchain "ninja\ninja.exe"), $vsNinja)

if (-not $git)   { throw "git.exe not found. Run .\scripts\bootstrap-toolchain.ps1 first." }
if (-not $cmake) { throw "cmake.exe not found. Run .\scripts\bootstrap-toolchain.ps1 first." }

# Locate CUDA Toolkit (portable toolchain\cuda, env CUDA_PATH, or Program Files)
$cudaPath = $env:CUDA_PATH
$portableCuda = Join-Path $Toolchain "cuda"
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
    throw "CUDA Toolkit (nvcc.exe) not found. Run .\scripts\bootstrap-toolchain.ps1 first."
}
$nvcc = Join-Path $cudaPath "bin\nvcc.exe"

Write-Host "[Lenano-CUDA] Root:  $Root"
Write-Host "[Lenano-CUDA] MSVC:  $vcvars"
Write-Host "[Lenano-CUDA] CUDA:  $cudaPath"
Write-Host "[Lenano-CUDA] CMake: $cmake"
Write-Host "[Lenano-CUDA] Git:   $git"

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

# Clear stale CMake cache if a previous configure failed
$cacheFile = Join-Path $BuildDir "CMakeCache.txt"
if (Test-Path -LiteralPath $cacheFile) {
    $cacheRaw = Get-Content -LiteralPath $cacheFile -Raw -ErrorAction SilentlyContinue
    if ($cacheRaw -match 'NOTFOUND' -or ($cacheRaw -notmatch 'CMAKE_CUDA_COMPILER_ID:STRING=NVIDIA')) {
        Write-Host "[Lenano-CUDA] Clearing incomplete CMakeCache.txt..."
        Remove-Item -Force $cacheFile -ErrorAction SilentlyContinue
        Remove-Item -Recurse -Force (Join-Path $BuildDir "CMakeFiles") -ErrorAction SilentlyContinue
    }
}

# Ensure vcvarsall.bat exists next to portable vcvars64.bat (required by CUDA nvcc host-compiler detection)
$vcvarsAll = Join-Path (Split-Path -Parent $vcvars) "vcvarsall.bat"
if (-not (Test-Path -LiteralPath $vcvarsAll)) {
    [IO.File]::WriteAllText($vcvarsAll, "@echo off`r`ncall `"%~dp0vcvars64.bat`"`r`n", [Text.Encoding]::ASCII)
}

$cmd = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b %errorlevel%
set "VSLANG=1033"
set "VSCMD_VER=17.12.0"
set "Platform=x64"
set "VSCMD_ARG_TGT_ARCH=x64"
set "VSCMD_ARG_HOST_ARCH=x64"
set "NVCC_PREPEND_FLAGS=--use-local-env"
set "CUDA_PATH=$cudaPath"
set "PATH=$cudaPath\bin;%PATH%"
"$nvcc" --version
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

# Bundle MSVC x64 CRT + OpenMP runtime DLLs next to the binaries so they run even without VC++ Redistributable
$redistRoot = Join-Path $Toolchain "msvc\VC\Redist"
if (Test-Path -LiteralPath $redistRoot) {
    foreach ($rdll in @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "vcomp140.dll")) {
        $hit = Get-ChildItem $redistRoot -Recurse -Filter $rdll -ErrorAction SilentlyContinue |
               Where-Object { $_.DirectoryName -match '\\x64\\' -and $_.DirectoryName -notmatch 'onecore|spectre|debug' } |
               Select-Object -First 1
        if ($hit) {
            Copy-Item -LiteralPath $hit.FullName -Destination $binDir -Force
        }
    }
}

Write-Host "[Lenano-CUDA] Build complete!"
Get-ChildItem -LiteralPath $binDir -Filter "*.exe" | Format-Table Name, Length, LastWriteTime
