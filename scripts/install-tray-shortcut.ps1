$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$TrayExe = @(
    (Join-Path $Root "build\bin\lenano-tray.exe"),
    (Join-Path $Root "build\bin\Release\lenano-tray.exe")
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if (-not $TrayExe) { throw "lenano-tray.exe not found. Run scripts\build-windows.ps1 first." }

$ws = New-Object -ComObject WScript.Shell
$desktop = [Environment]::GetFolderPath("Desktop")
$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"

foreach ($dir in @($desktop, $startMenu)) {
    $lnkPath = Join-Path $dir "Lenano CUDA.lnk"
    $sc = $ws.CreateShortcut($lnkPath)
    $sc.TargetPath = $TrayExe
    $sc.WorkingDirectory = $Root
    $sc.Description = "Lenano CUDA Tray — Mistral 5 Nano Engine"
    $sc.Save()
    Write-Host "[Lenano-CUDA] Created shortcut: $lnkPath"
}
