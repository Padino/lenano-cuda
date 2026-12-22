<#
.SYNOPSIS
    Lenano CUDA — Automated Live Benchmark & Tuning Suite (Full VRAM + 12 GB RTX 4070 Profile).

.DESCRIPTION
    Starts lenano-cuda-server.exe against the downloaded Mistral 5 Nano GGUF, verifies /health,
    /telemetry, /monitor, /v1/governor, math accuracy (37*43=1591), cold/warm/hot decode tok/s,
    prefill 4K tok/s, VRAM/RAM/Pagefile delta, and optionally tests strict 12 GB RTX 4070 VRAM
    budget simulation (--vram-budget-gb 12).
#>

param(
    [string]$Model = "",
    [int]$Context = 65536,
    [switch]$SimulateRtx4070,
    [double[]]$CpuShares = @(0.0, 0.20),
    [string]$Port = "8080"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$ServerExe = @(
    (Join-Path $Root "build\bin\lenano-cuda-server.exe"),
    (Join-Path $Root "build\bin\Release\lenano-cuda-server.exe")
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $ServerExe) { throw "lenano-cuda-server.exe not found. Build first." }

if (-not $Model) {
    $Model = Join-Path $Root "models\nemochonk-iq3_xxs\NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf"
}
if (-not (Test-Path $Model)) { throw "Model not found: $Model" }

$BaseUrl = "http://127.0.0.1:$Port"
$LogDir = Join-Path $Root "logs"
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null

function Run-Profile([string]$Label, [double]$VramCapGb, [double]$CpuShare) {
    Write-Host "`n================================================================" -ForegroundColor Cyan
    Write-Host "[BENCH] $Label (VramCapGb=$VramCapGb, CpuShare=$CpuShare, Ctx=$Context)" -ForegroundColor Cyan
    Write-Host "================================================================" -ForegroundColor Cyan

    $logOut = Join-Path $LogDir "bench-$Label.log"
    $argsList = @("--host", "127.0.0.1", "--port", $Port, "-m", $Model, "-c", "$Context",
                  "--gpu-governor", "off", "--moe-cache-cpu-share", "$CpuShare")
    if ($VramCapGb -gt 0) { $argsList += @("--vram-budget-gb", "$VramCapGb") }

    $env:LENANO_HOME = $Root
    $tStart = Get-Date
    $proc = Start-Process -FilePath $ServerExe -ArgumentList $argsList -WorkingDirectory $Root `
        -RedirectStandardOutput $logOut -RedirectStandardError ($logOut + ".err") -PassThru -NoNewWindow

    try {
        $ready = $false
        for ($i = 0; $i -lt 240; $i++) {
            if ($proc.HasExited) { throw "Server exited prematurely (code $($proc.ExitCode)). Check $logOut.err" }
            try {
                $h = Invoke-RestMethod -Uri "$BaseUrl/health" -TimeoutSec 2
                if ($h.status -eq "ready" -and $h.model.loaded -eq $true) { $ready = $true; break }
            } catch {}
            Start-Sleep -Milliseconds 500
        }
        if (-not $ready) { throw "Server did not become ready in 120s" }
        $loadSec = [math]::Round(((Get-Date) - $tStart).TotalSeconds, 2)
        Write-Host "  Ready in ${loadSec}s | GPU=$($h.gpu.model) | VRAM=$([math]::Round($h.memory.vram_used_bytes/1GB,2))/$([math]::Round($h.memory.vram_budget_bytes/1GB,2)) GiB"

        # 1. Verify Dashboard & Governor endpoints
        $dash = Invoke-WebRequest -Uri "$BaseUrl/monitor" -UseBasicParsing -TimeoutSec 5
        Write-Host "  Dashboard /monitor: HTTP $($dash.StatusCode) ($($dash.Content.Length) bytes)"
        $govResp = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/governor" -ContentType "application/json" -Body '{"mode":"auto"}'
        Write-Host "  Governor switch -> auto: ok=$($govResp.ok)"
        $null = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/governor" -ContentType "application/json" -Body '{"mode":"off"}'

        # 2. Accuracy & warm-up check
        $mathBody = @{
            model = $h.model.id
            messages = @(@{ role = "user"; content = "What is 37 * 43? Reply with the exact number only." })
            max_tokens = 64
            temperature = 0
        } | ConvertTo-Json -Depth 4
        $r1 = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/chat/completions" -ContentType "application/json" -Body $mathBody -TimeoutSec 180
        Write-Host "  Math check (37*43=1591): $($r1.choices[0].message.content.Trim()) | tg=$($r1.timings.predicted_per_second) tok/s"

        # 3. Warm Decode (128 tokens)
        $decBody = @{
            model = $h.model.id
            messages = @(@{ role = "user"; content = "Write a concise 120-word technical explanation of how NVIDIA CUDA pinned host memory accelerates PCIe 4.0 DMA transfers for Mixture-of-Experts LLM inference." })
            max_tokens = 128
            temperature = 0.2
        } | ConvertTo-Json -Depth 4
        $r2 = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/chat/completions" -ContentType "application/json" -Body $decBody -TimeoutSec 180
        $r3 = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/chat/completions" -ContentType "application/json" -Body $decBody -TimeoutSec 180
        Write-Host ("  Decode warm: {0:N2} tok/s | Decode hot: {1:N2} tok/s" -f $r2.timings.predicted_per_second, $r3.timings.predicted_per_second)

        # 4. Prefill ~4K tokens
        $chunk = "The quick technical systems benchmark evaluates CUDA paged attention, hybrid Gated DeltaProduct linear recurrence, and 512-expert Mixture-of-Experts caching across GDDR6X VRAM and DDR RAM. "
        $longPrompt = ($chunk * 115) + "`nSummarize the key hardware subsystem mentioned in one sentence."
        $pfBody = @{
            model = $h.model.id
            messages = @(@{ role = "user"; content = $longPrompt })
            max_tokens = 32
            temperature = 0
        } | ConvertTo-Json -Depth 4
        $r4 = Invoke-RestMethod -Method Post -Uri "$BaseUrl/v1/chat/completions" -ContentType "application/json" -Body $pfBody -TimeoutSec 300
        Write-Host ("  Prefill ({0} tok): {1:N1} tok/s | Decode after 4K: {2:N2} tok/s" -f $r4.timings.prompt_n, $r4.timings.prompt_per_second, $r4.timings.predicted_per_second)

        # 5. Telemetry snapshot
        $tel = Invoke-RestMethod -Uri "$BaseUrl/telemetry" -TimeoutSec 5
        Write-Host ("  Telemetry: VRAM={0:N2}/{1:N2} GiB | RAM={2:N2}/{3:N2} GiB | SwapDelta={4:N2} GiB | MoE Hit={5:P1} | GPU={6}% {7}C" -f `
            ($tel.memory_budget.vram_used_bytes/1GB), ($tel.memory_budget.vram_budget_bytes/1GB), `
            ($tel.memory_budget.host_used_ram_bytes/1GB), ($tel.memory_budget.host_total_ram_bytes/1GB), `
            ($tel.memory_budget.swap_delta_bytes/1GB), `
            ($tel.moe_cache.hit_rate_lifetime ?? 0), `
            $tel.gpu_governor.device_util_pct, $tel.gpu_governor.temp_c)
    } finally {
        if ($proc -and -not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            Start-Sleep -Seconds 2
        }
    }
}

foreach ($cs in $CpuShares) {
    Run-Profile -Label ("native_cs" + ($cs.ToString().Replace(".", ""))) -VramCapGb 0 -CpuShare $cs
}
if ($SimulateRtx4070) {
    Run-Profile -Label "rtx4070_12gb_sim" -VramCapGb 12 -CpuShare 0.20
}
