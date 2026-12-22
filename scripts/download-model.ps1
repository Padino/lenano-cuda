param(
    [ValidateSet("iq3_xxs", "apex_mini", "heretic_iq3")]
    [string]$Variant = "iq3_xxs",
    [string]$LimitRate = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$ModelsDir = Join-Path $Root "models\nemochonk-$Variant"
New-Item -ItemType Directory -Force -Path $ModelsDir | Out-Null

$Map = @{
    "iq3_xxs" = @{
        Url = "https://huggingface.co/Xylolabs/NemoChonk-Nano-95B-A7B-Preview-Uncensored-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf"
        File = "NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf"
    }
    "apex_mini" = @{
        Url = "https://huggingface.co/mudler/NemoChonk-Nano-95B-A7B-Uncensored-APEX-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Uncensored-APEX-I-Mini.gguf"
        File = "NemoChonk-Nano-95B-A7B-Uncensored-APEX-I-Mini.gguf"
    }
    "heretic_iq3" = @{
        Url = "https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Heretic-IQ3_XXS.gguf"
        File = "NemoChonk-Nano-95B-A7B-Heretic-IQ3_XXS.gguf"
    }
}

$Target = Join-Path $ModelsDir $Map[$Variant].File
Write-Host "[Lenano-CUDA] Downloading $($Map[$Variant].File) -> $Target"
$curlArgs = @("-L", "-C", "-", "--retry", "20", "--retry-delay", "5")
if ($LimitRate) { $curlArgs += @("--limit-rate", $LimitRate) }
$curlArgs += @("-o", $Target, $Map[$Variant].Url)
& curl.exe @curlArgs
if ($LASTEXITCODE -ne 0) { throw "Download failed with exit code $LASTEXITCODE" }
Write-Host "[Lenano-CUDA] Done: $Target"
