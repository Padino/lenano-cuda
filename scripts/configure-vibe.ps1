<#
.SYNOPSIS
    Connects Lenano CUDA (Mistral 5 Nano) to Mistral Vibe Desktop/CLI if installed.

.DESCRIPTION
    Detects whether Mistral Vibe (Desktop app or CLI) is installed on Windows.
    If found (or when -Force is specified), writes or cleanly updates
    `%USERPROFILE%\.vibe\config.toml` (backing up any existing config first) so
    `Mistral 5 Nano` points to `http://127.0.0.1:8080/v1` via provider `lenano-cuda`.
#>

param(
    [string]$ProviderName = "lenano-cuda",
    [string]$ModelId = "mistral-5-nano-iq3_xxs",
    [string]$ModelAlias = "Mistral 5 Nano",
    [string]$ApiBase = "http://127.0.0.1:8080/v1",
    [int]$ContextSize = 65536,
    [switch]$Force
)

$ErrorActionPreference = "Stop"

function Test-MistralVibeInstalled {
    $vibeDir = Join-Path $env:USERPROFILE ".vibe"
    if (Test-Path -LiteralPath $vibeDir) { return $true }

    $dirs = @(
        (Join-Path $env:LOCALAPPDATA "Programs\Mistral Vibe"),
        (Join-Path $env:LOCALAPPDATA "Mistral Vibe"),
        (Join-Path $env:LOCALAPPDATA "vibe"),
        (Join-Path $env:APPDATA "Mistral Vibe"),
        (Join-Path $env:APPDATA "vibe"),
        (Join-Path $env:ProgramFiles "Mistral Vibe")
    )
    foreach ($d in $dirs) {
        if ($d -and (Test-Path -LiteralPath $d)) { return $true }
    }

    foreach ($cmd in @("vibe.exe", "vibe-acp.exe", "vibe")) {
        if (Get-Command $cmd -ErrorAction SilentlyContinue) { return $true }
    }

    $startMenus = @(
        (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"),
        "C:\ProgramData\Microsoft\Windows\Start Menu\Programs"
    )
    foreach ($sm in $startMenus) {
        if (Test-Path -LiteralPath $sm) {
            $lnk = Get-ChildItem -LiteralPath $sm -Recurse -Filter "*Vibe*.lnk" -ErrorAction SilentlyContinue |
                   Where-Object { $_.Name -match 'Mistral' -or $_.FullName -match 'Mistral' } |
                   Select-Object -First 1
            if ($lnk) { return $true }
        }
    }

    $uninstKeys = @(
        "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*"
    )
    foreach ($k in $uninstKeys) {
        $hit = Get-ItemProperty -Path $k -ErrorAction SilentlyContinue |
               Where-Object { $_.DisplayName -match 'Mistral\s*Vibe' } |
               Select-Object -First 1
        if ($hit) { return $true }
    }

    return $false
}

if (-not $Force -and -not (Test-MistralVibeInstalled)) {
    Write-Host "[Lenano-CUDA] Mistral Vibe not detected; skipping automatic Vibe configuration."
    return
}

$compactThreshold = switch ($ContextSize) {
    262144 { 200000 }
    131072 { 104000 }
    default { [int]([math]::Floor($ContextSize * 0.8)) }
}

$vibeDir = Join-Path $env:USERPROFILE ".vibe"
$configPath = Join-Path $vibeDir "config.toml"
New-Item -ItemType Directory -Force -Path $vibeDir | Out-Null

$providerBlock = @"
[[providers]]
name = "$ProviderName"
api_base = "$ApiBase"
api_key_env_var = ""
"@

$modelBlock = @"
[[models]]
name = "$ModelId"
provider = "$ProviderName"
alias = "$ModelAlias"
auto_compact_threshold = $compactThreshold
thinking = "high"
"@

if (-not (Test-Path -LiteralPath $configPath)) {
    $content = @"
active_model = "$ModelAlias"
enable_model_catalog = false
enable_builtin_models = false
enable_telemetry = false

$providerBlock

$modelBlock
"@
    [IO.File]::WriteAllText($configPath, $content.TrimEnd() + "`n", [Text.UTF8Encoding]::new($false))
    Write-Host "[Lenano-CUDA] Created Mistral Vibe config: $configPath ($ProviderName -> $ModelAlias)"
    return
}

# Backup existing config before modifying
$ts = Get-Date -Format "yyyyMMdd-HHmmss"
$backupPath = "$configPath.bak.$ts"
Copy-Item -LiteralPath $configPath -Destination $backupPath -Force

$raw = Get-Content -LiteralPath $configPath -Raw
$lines = $raw -split "`r?`n"

# Parse top-level settings vs [[providers]] / [[models]] sections cleanly so other user entries are preserved
$top = New-Object System.Collections.Generic.List[string]
$sections = New-Object System.Collections.Generic.List[object]
$curHeader = $null
$curLines = New-Object System.Collections.Generic.List[string]

foreach ($line in $lines) {
    if ($line -match '^\s*\[\[(providers|models)\]\]\s*$') {
        if ($curHeader) {
            $sections.Add([pscustomobject]@{ Header = $curHeader; Body = ($curLines -join "`n") })
        }
        $curHeader = $line.Trim()
        $curLines = New-Object System.Collections.Generic.List[string]
        $curLines.Add($line.Trim())
    } elseif ($curHeader) {
        $curLines.Add($line)
    } else {
        $top.Add($line)
    }
}
if ($curHeader) {
    $sections.Add([pscustomobject]@{ Header = $curHeader; Body = ($curLines -join "`n") })
}

# Set/update active_model in top-level keys
$hasActive = $false
for ($i = 0; $i -lt $top.Count; $i++) {
    if ($top[$i] -match '^\s*active_model\s*=') {
        $top[$i] = "active_model = `"$ModelAlias`""
        $hasActive = $true
        break
    }
}
if (-not $hasActive) {
    $top.Insert(0, "active_model = `"$ModelAlias`"")
}

# Remove any previous lenano-cuda provider or matching model block so we replace cleanly without duplicates
$keptSections = New-Object System.Collections.Generic.List[string]
foreach ($sec in $sections) {
    $isOurProvider = ($sec.Header -eq "[[providers]]") -and ($sec.Body -match "(?m)^\s*name\s*=\s*`"$([regex]::Escape($ProviderName))`"")
    $isOurModel = ($sec.Header -eq "[[models]]") -and (
        ($sec.Body -match "(?m)^\s*provider\s*=\s*`"$([regex]::Escape($ProviderName))`"") -or
        ($sec.Body -match "(?m)^\s*alias\s*=\s*`"$([regex]::Escape($ModelAlias))`"")
    )
    if (-not $isOurProvider -and -not $isOurModel) {
        $keptSections.Add($sec.Body.TrimEnd())
    }
}
$keptSections.Add($providerBlock.TrimEnd())
$keptSections.Add($modelBlock.TrimEnd())

$topText = ($top -join "`n").TrimEnd()
$finalText = ($topText + "`n`n" + ($keptSections -join "`n`n")).Trim() + "`n"
[IO.File]::WriteAllText($configPath, $finalText, [Text.UTF8Encoding]::new($false))

Write-Host "[Lenano-CUDA] Connected Mistral Vibe -> $ModelAlias via provider '$ProviderName' ($ApiBase)"
Write-Host "  Config: $configPath (backup: $backupPath)"
