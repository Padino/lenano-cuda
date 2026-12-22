param(
    [string]$Model = "",
    [int]$Context = 65536,
    [string]$Governor = "auto",
    [double]$VramBudgetGb = 0,
    [int]$MoeCacheMib = -1,
    [double]$CpuShare = 0.20,
    [string]$LoadMode = "auto",
    [string]$HostAddr = "127.0.0.1",
    [int]$Port = 8080,
    [string]$CorsOrigins = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BinCandidates = @(
    (Join-Path $Root "build\bin\lenano-cuda-server.exe"),
    (Join-Path $Root "build\bin\Release\lenano-cuda-server.exe")
)
$ServerExe = $BinCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $ServerExe) {
    throw "lenano-cuda-server.exe not found. Run scripts\build-windows.ps1 first."
}

$env:LENANO_HOME = $Root
if (-not $CorsOrigins -and $env:LENANO_CORS_ORIGINS) { $CorsOrigins = $env:LENANO_CORS_ORIGINS }
if ($env:LENANO_CTX_SIZE -and -not $PSBoundParameters.ContainsKey("Context")) { $Context = [int]$env:LENANO_CTX_SIZE }
if ($env:LENANO_GOVERNOR -and -not $PSBoundParameters.ContainsKey("Governor")) { $Governor = $env:LENANO_GOVERNOR }
if ($env:LENANO_VRAM_BUDGET_GB -and -not $PSBoundParameters.ContainsKey("VramBudgetGb")) { $VramBudgetGb = [double]$env:LENANO_VRAM_BUDGET_GB }
if ($env:LENANO_MOE_CACHE_MIB -and -not $PSBoundParameters.ContainsKey("MoeCacheMib")) { $MoeCacheMib = [int]$env:LENANO_MOE_CACHE_MIB }
if ($env:LENANO_CPU_SHARE -and -not $PSBoundParameters.ContainsKey("CpuShare")) { $CpuShare = [double]$env:LENANO_CPU_SHARE }

$argsList = @(
    "--host", $HostAddr,
    "--port", "$Port",
    "-c", "$Context",
    "--gpu-governor", $Governor,
    "--load-mode", $LoadMode,
    "--moe-cache-cpu-share", "$CpuShare"
)
if ($Model) { $argsList += @("-m", $Model) }
if ($VramBudgetGb -gt 0) { $argsList += @("--vram-budget-gb", "$VramBudgetGb") }
if ($MoeCacheMib -ge 0) { $argsList += @("--moe-cache-mib", "$MoeCacheMib") }
if ($CorsOrigins) { $argsList += @("--cors-origins", $CorsOrigins) }

& $ServerExe @argsList
