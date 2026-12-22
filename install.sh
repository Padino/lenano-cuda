#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PIN="20dfac56581d693f902426bcc1bdf1e38a7283ac"
VARIANT="${LENANO_VARIANT:-iq3_xxs}"
LIMIT_RATE="${LENANO_LIMIT_RATE:-}"
CUDA_ARCH="${LENANO_CUDA_ARCH:-}"
SKIP_MODEL="${LENANO_SKIP_MODEL:-0}"

if [[ -z "$CUDA_ARCH" ]] && command -v nvidia-smi >/dev/null 2>&1; then
  CAP="$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -n1 | tr -d '[:space:]')"
  CUDA_ARCH="${CAP//./}"
fi
CUDA_ARCH="${CUDA_ARCH:-89}"

echo "[Lenano-CUDA] Root=$ROOT | SM=$CUDA_ARCH | Variant=$VARIANT"

UPSTREAM="$ROOT/third_party/llama.cpp"
if [[ ! -d "$UPSTREAM/.git" ]]; then
  mkdir -p "$(dirname "$UPSTREAM")"
  git clone --filter=blob:none --no-checkout https://github.com/ggml-org/llama.cpp.git "$UPSTREAM"
fi
git -C "$UPSTREAM" checkout -f "$PIN"
git -C "$UPSTREAM" reset --hard "$PIN"
git -C "$UPSTREAM" clean -fd
git -C "$UPSTREAM" apply --whitespace=nowarn "$ROOT/patches/llama/0001-lenano-cuda-engine.patch"

cmake -S "$ROOT" -B "$ROOT/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CUDA_ARCHITECTURES="$CUDA_ARCH"
cmake --build "$ROOT/build" --target lenano-cuda-server -j

if [[ "$SKIP_MODEL" != "1" ]]; then
  MODEL_DIR="$ROOT/models/nemochonk-$VARIANT"
  mkdir -p "$MODEL_DIR"
  case "$VARIANT" in
    iq3_xxs)
      URL="https://huggingface.co/Xylolabs/NemoChonk-Nano-95B-A7B-Preview-Uncensored-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf"
      FILE="NemoChonk-Nano-95B-A7B-Preview-Uncensored-IQ3_XXS.gguf"
      ;;
    apex_mini)
      URL="https://huggingface.co/mudler/NemoChonk-Nano-95B-A7B-Uncensored-APEX-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Uncensored-APEX-I-Mini.gguf"
      FILE="NemoChonk-Nano-95B-A7B-Uncensored-APEX-I-Mini.gguf"
      ;;
    heretic_iq3)
      URL="https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF/resolve/main/NemoChonk-Nano-95B-A7B-Heretic-IQ3_XXS.gguf"
      FILE="NemoChonk-Nano-95B-A7B-Heretic-IQ3_XXS.gguf"
      ;;
    *) echo "Unknown variant: $VARIANT" >&2; exit 1 ;;
  esac
  CURL_ARGS=(-L -C - --retry 20 --retry-delay 5)
  [[ -n "$LIMIT_RATE" ]] && CURL_ARGS+=(--limit-rate "$LIMIT_RATE")
  curl "${CURL_ARGS[@]}" -o "$MODEL_DIR/$FILE" "$URL"
fi

echo "[Lenano-CUDA] Ready! Start with:"
echo "  $ROOT/build/bin/lenano-cuda-server --host 127.0.0.1 --port 8080 -c 65536"
