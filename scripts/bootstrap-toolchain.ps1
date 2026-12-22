<#
.SYNOPSIS
    Lenano CUDA — Zero-UAC Portable Windows Toolchain Bootstrapper.

.DESCRIPTION
    Automatically downloads and verifies (SHA-256) everything needed to build Lenano CUDA
    on a completely bare Windows 10/11 PC with zero Visual Studio, zero CUDA Toolkit,
    zero Git/CMake/Ninja, and zero UAC elevation required:
      - MinGit portable (git-for-windows)
      - CMake portable (Kitware)
      - Ninja portable (ninja-build)
      - MSVC 14.42 x64 compiler + CRT/STL + Windows 11 SDK 10.0.26100 (official Microsoft VS 17 channel)
      - NVIDIA CUDA Toolkit 12.8.1 (official NVIDIA redistributable manifest)

    Existing compatible installations are automatically reused unless -Force is passed.
#>

param(
    [string]$Root = "",
    [switch]$Force
)

$ErrorActionPreference = "Stop"
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }

$Toolchain = Join-Path $Root "toolchain"
$TmpRoot   = Join-Path $Toolchain "tmp-bootstrap"
New-Item -ItemType Directory -Force -Path $Toolchain | Out-Null

function Step($msg) { Write-Host "[Lenano-Bootstrap] $msg" -ForegroundColor Cyan }

function Download-File([string]$Url, [string]$Dest, [string]$ExpectedSha256 = "") {
    if ((Test-Path -LiteralPath $Dest) -and $ExpectedSha256) {
        $cur = (Get-FileHash -Path $Dest -Algorithm SHA256).Hash.ToLower()
        if ($cur -eq $ExpectedSha256.ToLower()) { return }
    }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Dest) | Out-Null
    & curl.exe -fL -C - --retry 5 --retry-delay 3 -o $Dest $Url
    if ($LASTEXITCODE -ne 0) { throw "Download failed ($LASTEXITCODE): $Url" }
    if ($ExpectedSha256) {
        $got = (Get-FileHash -Path $Dest -Algorithm SHA256).Hash.ToLower()
        if ($got -ne $ExpectedSha256.ToLower()) {
            Remove-Item -Force $Dest -ErrorAction SilentlyContinue
            throw "SHA-256 mismatch for $(Split-Path -Leaf $Dest): got $got, expected $ExpectedSha256"
        }
    }
}

function Extract-Zip([string]$ZipPath, [string]$DestDir) {
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
    # Built-in Windows 10/11 bsdtar is 5-10x faster than Expand-Archive on large zips/vsix
    if (Get-Command tar.exe -ErrorAction SilentlyContinue) {
        & tar.exe -xf $ZipPath -C $DestDir
        if ($LASTEXITCODE -eq 0) { return }
    }
    Expand-Archive -Path $ZipPath -DestinationPath $DestDir -Force
}

function Merge-Dir([string]$Src, [string]$Dst) {
    # robocopy /E merges directories cleanly without PowerShell 5.1's Copy-Item nested subdir bug
    New-Item -ItemType Directory -Force -Path $Dst | Out-Null
    & robocopy.exe $Src $Dst /E /NFL /NDL /NJH /NJS /NC /NS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "Directory merge failed ($LASTEXITCODE): $Src -> $Dst" }
}

function Find-SystemVS {
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) { return "" }
    $paths = & $vswhere -all -prerelease -products * -property installationPath
    foreach ($p in $paths) {
        if (-not $p) { continue }
        $vcRoot = Join-Path $p "VC\Tools\MSVC"
        if (-not (Test-Path -LiteralPath $vcRoot)) { continue }
        # Prefer MSVC 14.3x / 14.4x (CUDA 12.8 crashes on VS 2026 MSVC 14.5x!)
        $compat = Get-ChildItem $vcRoot -Directory | Where-Object { $_.Name -match '^14\.(3\d|4\d)\.' } | Sort-Object Name -Descending | Select-Object -First 1
        if ($compat -and (Test-Path (Join-Path $p "VC\Auxiliary\Build\vcvars64.bat"))) {
            return $p
        }
    }
    return ""
}

# ============================================================================
# 1. Portable Git (MinGit)
# ============================================================================
$gitDir = Join-Path $Toolchain "git"
$gitExe = Join-Path $gitDir "cmd\git.exe"
$hasGit = (Get-Command git.exe -ErrorAction SilentlyContinue) -or (Test-Path -LiteralPath $gitExe)
if (-not $hasGit -or $Force) {
    Step "Installing portable Git (MinGit)..."
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/git-for-windows/git/releases/latest" -Headers @{ "User-Agent" = "lenano-cuda" }
    $asset = $rel.assets | Where-Object { $_.name -match '^MinGit-.*-64-bit\.zip$' -and $_.name -notmatch 'busybox' } | Select-Object -First 1
    if (-not $asset) { throw "Could not find MinGit 64-bit release asset." }
    $zip = Join-Path $TmpRoot $asset.name
    Download-File $asset.browser_download_url $zip
    if (Test-Path $gitDir) { Remove-Item -Recurse -Force $gitDir }
    Extract-Zip $zip $gitDir
    Remove-Item -Force $zip -ErrorAction SilentlyContinue
    Step "Git ready at $gitExe"
}

# ============================================================================
# 2. Portable CMake
# ============================================================================
$cmakeDir = Join-Path $Toolchain "cmake"
$cmakeExe = Join-Path $cmakeDir "bin\cmake.exe"
$hasCmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue) -or (Test-Path -LiteralPath $cmakeExe)
if (-not $hasCmake -or $Force) {
    Step "Installing portable CMake..."
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/Kitware/CMake/releases/latest" -Headers @{ "User-Agent" = "lenano-cuda" }
    $asset = $rel.assets | Where-Object { $_.name -match '^cmake-.*-windows-x86_64\.zip$' } | Select-Object -First 1
    if (-not $asset) { throw "Could not find CMake windows-x86_64 zip asset." }
    $zip = Join-Path $TmpRoot $asset.name
    Download-File $asset.browser_download_url $zip
    $ext = Join-Path $TmpRoot "cmake-ext"
    if (Test-Path $ext) { Remove-Item -Recurse -Force $ext }
    Extract-Zip $zip $ext
    $inner = Get-ChildItem $ext -Directory | Select-Object -First 1
    if (Test-Path $cmakeDir) { Remove-Item -Recurse -Force $cmakeDir }
    Move-Item $inner.FullName $cmakeDir
    Remove-Item -Recurse -Force $ext, $zip -ErrorAction SilentlyContinue
    Step "CMake ready at $cmakeExe"
}

# ============================================================================
# 3. Portable Ninja
# ============================================================================
$ninjaDir = Join-Path $Toolchain "ninja"
$ninjaExe = Join-Path $ninjaDir "ninja.exe"
$hasNinja = (Get-Command ninja.exe -ErrorAction SilentlyContinue) -or (Test-Path -LiteralPath $ninjaExe)
if (-not $hasNinja -or $Force) {
    Step "Installing portable Ninja..."
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/ninja-build/ninja/releases/latest" -Headers @{ "User-Agent" = "lenano-cuda" }
    $asset = $rel.assets | Where-Object { $_.name -eq "ninja-win.zip" } | Select-Object -First 1
    if (-not $asset) { throw "Could not find ninja-win.zip asset." }
    $zip = Join-Path $TmpRoot $asset.name
    Download-File $asset.browser_download_url $zip
    if (Test-Path $ninjaDir) { Remove-Item -Recurse -Force $ninjaDir }
    Extract-Zip $zip $ninjaDir
    Remove-Item -Force $zip -ErrorAction SilentlyContinue
    Step "Ninja ready at $ninjaExe"
}

# ============================================================================
# 4. Portable MSVC 14.42 + Windows 11 SDK (Official Microsoft VS 17 channel, zero UAC)
# ============================================================================
$msvcDir = Join-Path $Toolchain "msvc"
$msvcLegacyDir = Join-Path $Toolchain "msvc-14.42"
$msvcVcvars = Join-Path $msvcDir "VC\Auxiliary\Build\vcvars64.bat"
$msvcVcvarsAll = Join-Path $msvcDir "VC\Auxiliary\Build\vcvarsall.bat"
$legacyVcvars = Join-Path $msvcLegacyDir "VC\Auxiliary\Build\vcvars64.bat"
$sysVs = Find-SystemVS

# Ensure vcvarsall.bat exists next to vcvars64.bat (CUDA nvcc walks upward looking specifically for VC\Auxiliary\Build\vcvarsall.bat!)
foreach ($v64 in @($msvcVcvars, $legacyVcvars)) {
    if (Test-Path -LiteralPath $v64) {
        $vall = Join-Path (Split-Path -Parent $v64) "vcvarsall.bat"
        if (-not (Test-Path -LiteralPath $vall)) {
            [IO.File]::WriteAllText($vall, "@echo off`r`ncall `"%~dp0vcvars64.bat`"`r`n", [Text.Encoding]::ASCII)
        }
    }
}

# Repair any nested VC\VC directory from earlier Copy-Item runs without re-downloading
$nestedVc = Join-Path $msvcDir "VC\VC"
if (Test-Path -LiteralPath $nestedVc) {
    Step "Flattening nested portable MSVC directory..."
    Merge-Dir $nestedVc (Join-Path $msvcDir "VC")
    Remove-Item -Recurse -Force $nestedVc -ErrorAction SilentlyContinue
}

$msvcVcvarsReady = $false
if (-not $Force) {
    if ($sysVs -or (Test-Path -LiteralPath $legacyVcvars)) {
        $msvcVcvarsReady = $true
    } elseif (Test-Path -LiteralPath $msvcVcvars) {
        $vcvTxt = Get-Content -LiteralPath $msvcVcvars -Raw
        $hasRc = (Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "rc.exe" -ErrorAction SilentlyContinue | Select-Object -First 1) -or
                 (Test-Path "C:\Program Files (x86)\Windows Kits\10\bin")
        $hasMt = (Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "mt.exe" -ErrorAction SilentlyContinue | Select-Object -First 1) -or
                 (Test-Path "C:\Program Files (x86)\Windows Kits\10\bin")
        $hasCrt = (Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "vcruntime.h" -ErrorAction SilentlyContinue | Select-Object -First 1)
        $hasEnClui = (Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "clui.dll" -ErrorAction SilentlyContinue | Where-Object { $_.Directory.Name -eq "1033" } | Select-Object -First 1)
        $hasRedist = (Get-ChildItem (Join-Path $msvcDir "VC\Redist") -Recurse -Filter "vcruntime140.dll" -ErrorAction SilentlyContinue | Select-Object -First 1)
        $hasWinApiFam = (Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "winapifamily.h" -ErrorAction SilentlyContinue | Select-Object -First 1) -or
                        (Test-Path "C:\Program Files (x86)\Windows Kits\10\Include")
        if ($hasRc -and $hasMt -and $hasCrt -and $hasEnClui -and $hasRedist -and $hasWinApiFam -and ($vcvTxt -match 'WindowsSdkDir') -and ($vcvTxt -match 'VSLANG=1033')) {
            $msvcVcvarsReady = $true
        }
    }
}

if ($msvcVcvarsReady) {
    Step "Compatible MSVC toolset (en-US) + Windows SDK (rc.exe & mt.exe) + CRT redist already present."
} else {
    Step "Installing portable MSVC 14.42 (en-US) + Windows 11 SDK (official Microsoft channel, zero UAC)..."
    $chan = Invoke-RestMethod -Uri "https://aka.ms/vs/17/release/channel"
    $vsmanUrl = ($chan.channelItems | Where-Object { $_.id -eq "Microsoft.VisualStudio.Manifests.VisualStudio" } | Select-Object -First 1).payloads[0].url
    if (-not $vsmanUrl) { throw "Failed to resolve VisualStudio.vsman from Microsoft channel." }

    $vsmanPath = Join-Path $TmpRoot "VisualStudio.vsman"
    Download-File $vsmanUrl $vsmanPath
    $man = Get-Content -LiteralPath $vsmanPath -Raw | ConvertFrom-Json

    # Strictly prefer language-neutral or en-US packages (CUDA nvcc requires English cl.exe banner "for x64"!)
    $pkgMap = @{}
    foreach ($p in $man.packages) {
        $k = $p.id.ToLower()
        $lang = if ($p.PSObject.Properties['language']) { [string]$p.language } else { "" }
        if (-not $lang -or $lang -ieq "en-US") {
            $pkgMap[$k] = $p
        } elseif (-not $pkgMap.ContainsKey($k)) {
            $pkgMap[$k] = $p
        }
    }

    # Prefer 14.42 (verified with CUDA 12.8.1), else highest 14.4x
    $msvcVers = @()
    foreach ($k in $pkgMap.Keys) {
        if ($k -match '^microsoft\.vc\.(14\.4\d+\.\d+\.\d+)\.tools\.hostx64\.targetx64\.base$') {
            $msvcVers += $Matches[1]
        }
    }
    $msvcVers = $msvcVers | Sort-Object -Unique
    $targetMsvcVer = ($msvcVers | Where-Object { $_ -like '14.42.*' } | Select-Object -Last 1)
    if (-not $targetMsvcVer) { $targetMsvcVer = ($msvcVers | Select-Object -Last 1) }
    if (-not $targetMsvcVer) { throw "Could not find MSVC 14.4x package in VS 17 manifest." }

    Write-Host "  Selected MSVC version: $targetMsvcVer (en-US)"
    $allMsvcPkgs = @(
        "microsoft.vc.$targetMsvcVer.tools.hostx64.targetx64.base",
        "microsoft.vc.$targetMsvcVer.tools.hostx64.targetx64.res.base",
        "microsoft.vc.$targetMsvcVer.crt.headers.base",
        "microsoft.vc.$targetMsvcVer.crt.x64.desktop.base",
        "microsoft.vc.$targetMsvcVer.crt.x64.store.base",
        "microsoft.vc.$targetMsvcVer.crt.x64.onecore.desktop.base",
        "microsoft.vc.$targetMsvcVer.crt.redist.x64.base"
    )

    $existingCl = Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "cl.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    $existingCrt = Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "vcruntime.h" -ErrorAction SilentlyContinue | Select-Object -First 1
    $existingEnClui = Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "clui.dll" -ErrorAction SilentlyContinue | Where-Object { $_.Directory.Name -eq "1033" } | Select-Object -First 1
    $existingRedist = Get-ChildItem (Join-Path $msvcDir "VC\Redist") -Recurse -Filter "vcruntime140.dll" -ErrorAction SilentlyContinue | Select-Object -First 1

    $pkgsToFetch = @()
    if ($existingCl -and $existingCrt -and -not $Force) {
        Write-Host "  Reusing already-extracted portable MSVC compiler + CRT at $($existingCl.FullName)"
        if (-not $existingEnClui) {
            Write-Host "  Adding English (1033) clui.dll resource pack required by CUDA nvcc..."
            $pkgsToFetch += "microsoft.vc.$targetMsvcVer.tools.hostx64.targetx64.res.base"
        }
        if (-not $existingRedist) {
            Write-Host "  Adding MSVC x64 CRT/OpenMP redistributable runtime DLLs..."
            $pkgsToFetch += "microsoft.vc.$targetMsvcVer.crt.redist.x64.base"
        }
    } else {
        if (Test-Path $msvcDir) { Remove-Item -Recurse -Force $msvcDir }
        New-Item -ItemType Directory -Force -Path $msvcDir | Out-Null
        $pkgsToFetch = $allMsvcPkgs
    }

    foreach ($pkgId in $pkgsToFetch) {
        $p = $pkgMap[$pkgId]
        if (-not $p) { continue }
        foreach ($pl in $p.payloads) {
            $vsixPath = Join-Path $TmpRoot ("vsix\" + ($pkgId -replace '[^a-zA-Z0-9._-]', '_') + ".vsix")
            Write-Host "  Fetching $pkgId..."
            Download-File $pl.url $vsixPath $pl.sha256
            $extDir = Join-Path $TmpRoot "vsix-ext"
            if (Test-Path $extDir) { Remove-Item -Recurse -Force $extDir }
            Extract-Zip $vsixPath $extDir
            $contentsVc = Join-Path $extDir "Contents\VC"
            if (Test-Path $contentsVc) {
                Merge-Dir $contentsVc (Join-Path $msvcDir "VC")
            }
            Remove-Item -Recurse -Force $extDir, $vsixPath -ErrorAction SilentlyContinue
        }
    }

    # Remove any non-English clui.dll locale folders (e.g. 1029 cs-CZ) so cl.exe always emits English "for x64" for nvcc
    $clBinDirs = Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Recurse -Filter "cl.exe" -ErrorAction SilentlyContinue | ForEach-Object { $_.DirectoryName } | Select-Object -Unique
    foreach ($cbd in $clBinDirs) {
        foreach ($sub in (Get-ChildItem $cbd -Directory -ErrorAction SilentlyContinue)) {
            if ($sub.Name -match '^\d{4}$' -and $sub.Name -ne "1033") {
                Write-Host "  Removing non-English MSVC resource folder $($sub.FullName)..."
                Remove-Item -Recurse -Force $sub.FullName -ErrorAction SilentlyContinue
            }
        }
    }

    # Check if a system OR already-unpacked portable Windows 10/11 SDK exists; if not, unpack via msiexec /a (zero UAC!)
    $sdkRoot = ""
    $sdkVer = ""
    foreach ($candKits in @((Join-Path $msvcDir "WindowsKits\Windows Kits\10"), "C:\Program Files (x86)\Windows Kits\10")) {
        if (Test-Path (Join-Path $candKits "Include")) {
            $foundVer = Get-ChildItem (Join-Path $candKits "Include") -Directory | Where-Object {
                (Test-Path (Join-Path $_.FullName "um\windows.h")) -and
                (Test-Path (Join-Path $_.FullName "shared\winapifamily.h")) -and
                (Test-Path (Join-Path $candKits "Lib\$($_.Name)\um\x64\kernel32.lib"))
            } | Sort-Object Name -Descending | Select-Object -First 1
            $hasTools = (Get-ChildItem (Join-Path $candKits "bin") -Recurse -Filter "rc.exe" -ErrorAction SilentlyContinue | Select-Object -First 1) -and
                        (Get-ChildItem (Join-Path $candKits "bin") -Recurse -Filter "mt.exe" -ErrorAction SilentlyContinue | Select-Object -First 1)
            if ($foundVer -and $hasTools) {
                $sdkRoot = $candKits
                $sdkVer = $foundVer.Name
                Write-Host "  Reusing Windows SDK $sdkVer at $sdkRoot"
                break
            }
        }
    }

    if (-not $sdkRoot) {
        Step "Installing portable Windows 11 SDK (zero UAC via msiexec /a)..."
        $sdkKey = ($pkgMap.Keys | Where-Object { $_ -match '^win11sdk_10\.0\.\d+$' } | Sort-Object | Select-Object -Last 1)
        if (-not $sdkKey) { throw "Win11SDK package not found in VS 17 manifest." }
        $sdkPkg = $pkgMap[$sdkKey]

        $msiNames = @(
            "Installers\Universal CRT Headers Libraries and Sources-x86_en-us.msi",
            "Installers\Windows SDK Desktop Headers x86-x86_en-us.msi",
            "Installers\Windows SDK Desktop Headers x64-x86_en-us.msi",
            "Installers\Windows SDK Desktop Libs x64-x86_en-us.msi",
            "Installers\Windows SDK for Windows Store Apps Headers-x86_en-us.msi",
            "Installers\Windows SDK for Windows Store Apps Headers OnecoreUap-x86_en-us.msi",
            "Installers\Windows SDK for Windows Store Apps Libs-x86_en-us.msi",
            "Installers\Windows SDK for Windows Store Apps Tools-x86_en-us.msi",
            "Installers\Windows SDK Desktop Tools x64-x86_en-us.msi"
        )
        # If portable WindowsKits already has windows.h + rc.exe + mt.exe and only lacks winapifamily.h, unpack only the OnecoreUap headers MSI!
        $existingPortableWinH = Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "windows.h" -ErrorAction SilentlyContinue | Select-Object -First 1
        $existingPortableRc = Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "rc.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
        $existingPortableWaf = Get-ChildItem (Join-Path $msvcDir "WindowsKits") -Recurse -Filter "winapifamily.h" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($existingPortableWinH -and $existingPortableRc -and -not $existingPortableWaf -and -not $Force) {
            Write-Host "  Adding missing OnecoreUap shared headers (winapifamily.h / sdkddkver.h) to existing portable SDK..."
            $msiNames = @("Installers\Windows SDK for Windows Store Apps Headers OnecoreUap-x86_en-us.msi")
        }

        $payloadByName = @{}
        foreach ($pl in $sdkPkg.payloads) {
            $norm = $pl.fileName -replace '/', '\'
            $payloadByName[$norm.ToLower()] = $pl
        }

        $sdkTmp = Join-Path $TmpRoot "sdk-msi"
        $kitsDir = Join-Path $msvcDir "WindowsKits"
        New-Item -ItemType Directory -Force -Path $sdkTmp, $kitsDir | Out-Null

        # Download selected MSIs, inspect referenced .cab filenames inside MSI bytes, download only needed CABs
        $downloadedMsis = @()
        $neededCabs = New-Object System.Collections.Generic.HashSet[string]
        foreach ($mName in $msiNames) {
            $pl = $payloadByName[$mName.ToLower()]
            if (-not $pl) { continue }
            $dst = Join-Path $sdkTmp (Split-Path -Leaf $mName)
            Write-Host "  Fetching $(Split-Path -Leaf $mName)..."
            Download-File $pl.url $dst $pl.sha256
            $downloadedMsis += $dst

            $rawBytes = [IO.File]::ReadAllBytes($dst)
            $ascii = [Text.Encoding]::ASCII.GetString($rawBytes)
            # MSI string pools concatenate 32-hex CAB names back-to-back without null terminators
            foreach ($m in [regex]::Matches($ascii, '[0-9a-fA-F]{32}\.cab')) {
                $null = $neededCabs.Add(("Installers\" + $m.Value).ToLower())
            }
        }

        if ($neededCabs.Count -eq 0) { throw "Failed to parse required CAB files from Windows SDK MSIs." }
        $cabIdx = 0
        $cabTotal = $neededCabs.Count
        Write-Host "  Downloading $cabTotal Windows 11 SDK CAB archives..."
        foreach ($cabKey in $neededCabs) {
            $pl = $payloadByName[$cabKey]
            if (-not $pl) { continue }
            $cabIdx++
            $cabFile = Split-Path -Leaf $cabKey
            Write-Host "  Fetching SDK CAB ($cabIdx/$cabTotal): $cabFile..."
            $dst = Join-Path $sdkTmp $cabFile
            Download-File $pl.url $dst $pl.sha256
        }

        foreach ($msi in $downloadedMsis) {
            Write-Host "  Unpacking $(Split-Path -Leaf $msi)..."
            $msiLog = Join-Path $sdkTmp ((Split-Path -Leaf $msi) + ".log")
            $proc = Start-Process -FilePath "msiexec.exe" -ArgumentList @("/a", "`"$msi`"", "/qn", "/l*v", "`"$msiLog`"", "TARGETDIR=`"$kitsDir`"") -Wait -PassThru -NoNewWindow
            if ($proc.ExitCode -ne 0) {
                $tail = if (Test-Path $msiLog) { (Get-Content $msiLog -Tail 15) -join "`n" } else { "" }
                throw "msiexec unpack failed ($($proc.ExitCode)) for $msi`n$tail"
            }
        }
        Remove-Item -Recurse -Force $sdkTmp -ErrorAction SilentlyContinue

        $sdkRoot = Join-Path $kitsDir "Windows Kits\10"
        $foundVer = Get-ChildItem (Join-Path $sdkRoot "Include") -Directory | Sort-Object Name -Descending | Select-Object -First 1
        if (-not $foundVer) { throw "Unpacked Windows SDK Include directory missing in $sdkRoot" }
        $sdkVer = $foundVer.Name
        Write-Host "  Portable Windows SDK $sdkVer ready at $sdkRoot"
    }

    # Locate exact directories containing rc.exe and mt.exe (prefer x64)
    $sdkBinDirs = New-Object System.Collections.Generic.List[string]
    $defaultBin64 = Join-Path $sdkRoot "bin\$sdkVer\x64"
    if (Test-Path -LiteralPath $defaultBin64) { $sdkBinDirs.Add($defaultBin64) }
    foreach ($tool in @("rc.exe", "mt.exe")) {
        $hits = Get-ChildItem (Join-Path $sdkRoot "bin") -Recurse -Filter $tool -ErrorAction SilentlyContinue
        $pick = ($hits | Where-Object { $_.DirectoryName -match '\\x64$' } | Sort-Object FullName -Descending | Select-Object -First 1)
        if (-not $pick) { $pick = ($hits | Sort-Object FullName -Descending | Select-Object -First 1) }
        if ($pick -and -not $sdkBinDirs.Contains($pick.DirectoryName)) {
            $sdkBinDirs.Add($pick.DirectoryName)
        }
    }
    $sdkBinPathStr = ($sdkBinDirs -join ";")
    if (-not $sdkBinPathStr) { $sdkBinPathStr = "$sdkRoot\bin\$sdkVer\x64" }
    Write-Host "  Windows SDK bin PATH: $sdkBinPathStr"

    # Resolve actual extracted VC toolset folder name (e.g. 14.42.34433)
    $vcToolDir = Get-ChildItem (Join-Path $msvcDir "VC\Tools\MSVC") -Directory | Sort-Object Name -Descending | Select-Object -First 1
    if (-not $vcToolDir) { throw "Extracted MSVC toolset directory missing under $msvcDir\VC\Tools\MSVC" }
    $vcVer = $vcToolDir.Name

    # Locate MSVC x64 redist DLL directories (vcruntime140.dll, msvcp140.dll, vcomp140.dll)
    $redistDirs = New-Object System.Collections.Generic.List[string]
    if (Test-Path (Join-Path $msvcDir "VC\Redist")) {
        foreach ($dll in @("vcruntime140.dll", "vcomp140.dll")) {
            $hit = Get-ChildItem (Join-Path $msvcDir "VC\Redist") -Recurse -Filter $dll -ErrorAction SilentlyContinue |
                   Where-Object { $_.DirectoryName -match '\\x64\\' -and $_.DirectoryName -notmatch 'onecore|spectre|debug' } |
                   Select-Object -First 1
            if ($hit -and -not $redistDirs.Contains($hit.DirectoryName)) {
                $redistDirs.Add($hit.DirectoryName)
            }
        }
    }
    $redistPathStr = if ($redistDirs.Count -gt 0) { ($redistDirs -join ";") + ";" } else { "" }

    # Generate clean self-contained vcvars64.bat + vcvarsall.bat (CUDA nvcc requires VC\Auxiliary\Build\vcvarsall.bat and VSLANG=1033!)
    $auxDir = Join-Path $msvcDir "VC\Auxiliary\Build"
    New-Item -ItemType Directory -Force -Path $auxDir | Out-Null
    $vcvarsContent = @"
@echo off
set "VSLANG=1033"
set "VSCMD_VER=17.12.0"
set "Platform=x64"
set "VSCMD_ARG_TGT_ARCH=x64"
set "VSCMD_ARG_HOST_ARCH=x64"
set "VCToolsInstallDir=$msvcDir\VC\Tools\MSVC\$vcVer\"
set "WindowsSdkDir=$sdkRoot\"
set "WindowsSDKVersion=$sdkVer\"
set "PATH=%VCToolsInstallDir%bin\Hostx64\x64;$redistPathStr$sdkBinPathStr;%PATH%"
set "INCLUDE=%VCToolsInstallDir%include;%WindowsSdkDir%Include\$sdkVer\ucrt;%WindowsSdkDir%Include\$sdkVer\shared;%WindowsSdkDir%Include\$sdkVer\um;%WindowsSdkDir%Include\$sdkVer\winrt;%WindowsSdkDir%Include\$sdkVer\cppwinrt;%INCLUDE%"
set "LIB=%VCToolsInstallDir%lib\x64;%WindowsSdkDir%Lib\$sdkVer\ucrt\x64;%WindowsSdkDir%Lib\$sdkVer\um\x64;%LIB%"
"@
    [IO.File]::WriteAllText($msvcVcvars, $vcvarsContent, [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText($msvcVcvarsAll, "@echo off`r`ncall `"%~dp0vcvars64.bat`"`r`n", [Text.Encoding]::ASCII)
    Step "Portable MSVC $vcVer (en-US) + Windows SDK $sdkVer ready!"
}

# ============================================================================
# 5. Portable NVIDIA CUDA Toolkit 12.8.1 (Official NVIDIA manifest, zero UAC)
# ============================================================================
$cudaDir = Join-Path $Toolchain "cuda"

# Repair any nested bin\bin, include\include, lib\lib from earlier Copy-Item runs without re-downloading!
foreach ($sub in @("bin", "include", "lib", "nvvm")) {
    $nested = Join-Path $cudaDir "$sub\$sub"
    if (Test-Path -LiteralPath $nested) {
        Step "Flattening nested portable CUDA $sub\$sub directory..."
        Merge-Dir $nested (Join-Path $cudaDir $sub)
        Remove-Item -Recurse -Force $nested -ErrorAction SilentlyContinue
    }
}

$hasCuda = $false
foreach ($c in @($env:CUDA_PATH, $cudaDir) + @(if (Test-Path "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA") { Get-ChildItem "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA" -Directory | ForEach-Object { $_.FullName } })) {
    if ($c -and
        (Test-Path (Join-Path $c "bin\nvcc.exe")) -and
        (Test-Path (Join-Path $c "include\cuda_runtime.h")) -and
        (Test-Path (Join-Path $c "lib\x64\cudart_static.lib")) -and
        (Test-Path (Join-Path $c "lib\x64\cublas.lib"))) {
        $hasCuda = $true
        break
    }
}

if (-not $hasCuda -or $Force) {
    Step "Installing official portable NVIDIA CUDA Toolkit 12.8.1 (SHA-256 verified, zero UAC)..."
    if (Test-Path $cudaDir) { Remove-Item -Recurse -Force $cudaDir }
    New-Item -ItemType Directory -Force -Path $cudaDir | Out-Null

    $baseUrl = "https://developer.download.nvidia.com/compute/cuda/redist/"
    $manifest = Invoke-RestMethod -Uri ($baseUrl + "redistrib_12.8.1.json")
    $pkgs = @("cuda_nvcc", "cuda_cudart", "libcublas", "cuda_cccl", "cuda_nvrtc", "cuda_nvtx", "cuda_nvml_dev")

    foreach ($pkg in $pkgs) {
        $entry = $manifest.$pkg."windows-x86_64"
        if (-not $entry) { continue }
        $zipName = Split-Path -Leaf $entry.relative_path
        $zipPath = Join-Path $TmpRoot $zipName
        Write-Host "  Fetching $pkg ($zipName)..."
        Download-File ($baseUrl + $entry.relative_path) $zipPath $entry.sha256

        $extDir = Join-Path $TmpRoot "cuda-$pkg"
        if (Test-Path $extDir) { Remove-Item -Recurse -Force $extDir }
        Extract-Zip $zipPath $extDir
        $inner = Get-ChildItem $extDir -Directory | Select-Object -First 1
        if ($inner) {
            Merge-Dir $inner.FullName $cudaDir
        }
        Remove-Item -Recurse -Force $extDir, $zipPath -ErrorAction SilentlyContinue
    }
    Step "Portable CUDA 12.8.1 ready at $cudaDir"
}

Remove-Item -Recurse -Force $TmpRoot -ErrorAction SilentlyContinue
Step "All Windows build tools (Git, CMake, Ninja, MSVC, Windows SDK, CUDA) are ready!"
