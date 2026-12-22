---
license: other
license_name: mistral-5-ecosystem-open-weight-license
license_link: https://huggingface.co/kitaniai/NemoChonk-Nano-95B-A7B-Abliterated/blob/main/LICENSE.md
base_model: kitaniai/NemoChonk-Nano-95B-A7B-Abliterated
base_model_relation: quantized
pipeline_tag: image-text-to-text
tags:
  - gguf
  - quantized
  - apex
  - moe
  - mixture-of-experts
  - abliterated
---

<!-- apex-banner-v2 -->
<div style="background-color: #f59e0b; color: white; padding: 20px; border-radius: 10px; text-align: center; margin: 20px 0;">
<h2 style="color: white; margin: 0 0 10px 0;">⚡ Each donation = another big MoE quantized</h2>
<p style="font-size: 18px; margin: 0 0 15px 0;">I host <b>30+ free APEX MoE quantizations</b> as independent research. My only local hardware is an <b>NVIDIA DGX Spark</b> (122 GB unified memory), enough for ~30-50B-class MoEs, but <b>bigger ones (200B+) require rented compute</b> on H100/H200/Blackwell, typically $20-100 per quant.<br>If APEX quants are useful to you, your support directly funds those bigger runs.</p>
<p style="font-size: 20px; margin: 0;">
<a href="https://www.patreon.com/cw/mudler" style="color: white; text-decoration: underline;">🎉 Patreon (Monthly)</a> &nbsp;|&nbsp;
<a href="https://www.buymeacoffee.com/mudler" style="color: white; text-decoration: underline;">☕ Buy Me a Coffee</a> &nbsp;|&nbsp;
<a href="https://github.com/sponsors/mudler" style="color: white; text-decoration: underline;">⭐ GitHub Sponsors</a>
</p>
</div>

# NemoChonk-Nano-95B-A7B-Abliterated APEX GGUF

APEX quantizations of [kitaniai/NemoChonk-Nano-95B-A7B-Abliterated](https://huggingface.co/kitaniai/NemoChonk-Nano-95B-A7B-Abliterated), a rank-6 abliteration of [mistralai/NemoChonk-Nano-95B-A7B-Preview](https://huggingface.co/mistralai/NemoChonk-Nano-95B-A7B-Preview) with its refusal behavior removed.

**Brought to you by the [LocalAI](https://github.com/mudler/LocalAI) team** | [APEX Project](https://github.com/localai-org/apex-quant)

**Unevaluated preview.** No benchmark run has been done on these files. Tier names are not quality rankings.

## Files

| File | Size | For |
|---|---|---|
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Quality.gguf | 52.88 GB | highest quality, imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-Quality.gguf | 52.88 GB | highest quality, no imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Balanced.gguf | 51.92 GB | general purpose, imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-Balanced.gguf | 51.92 GB | general purpose, no imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Compact.gguf | 46.21 GB | consumer GPUs, imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-Compact.gguf | 46.21 GB | consumer GPUs, no imatrix |
| NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Mini.gguf | 39.51 GB | smallest, imatrix only |
| mmproj.gguf | 3.38 GB | vision projector, pair with any tier |
| mtp.gguf | 2.69 GB | multi-token prediction draft head |

The `I-` files use an importance matrix built from diverse calibration data (chat, code, reasoning, tool-calling, agentic traces, Wikipedia). There is no plain Mini: llama.cpp does not quantize to IQ3_XXS without an importance matrix. Quality, Balanced and Compact also ship without the matrix.

## The model

NemoChonk-Nano-95B-A7B is a 95 B parameter (7 B active) Mixture-of-Experts model with 512 latent experts, 1M-token context, and text plus image input. The Abliterated variant removes the base model's refusal behavior with rank-6 weight orthogonalization: same weights, same speed, no lectures. The official checkpoint already stores the routed experts in 4-bit MXFP4.

## How APEX quantizes it

The official checkpoint already stores the routed experts in MXFP4, and they are most of the model. APEX assigns precision by tensor role and layer position. For this model:

- Quality and Balanced copy the MXFP4 experts bit for bit and quantize only the dense weights (Q8_0/Q6_K at Quality, Q6_K/Q5_K at Balanced).
- Compact re-quantizes some experts to Q4_K and Q3_K, adding error on top of the 4-bit source.
- Mini pushes further with Q4_K/Q3_K dense weights and IQ3_XXS experts.

## Usage

Needs a llama.cpp build with Mistral-family support that can read this checkpoint's `params.json` metadata (converted with `--mistral-format`).

```bash
# text
llama-server -m NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Quality.gguf --jinja -ngl 99 -c 32768

# with images
llama-server -m NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Quality.gguf --mmproj mmproj.gguf --jinja -ngl 99

# with the draft model
llama-server -m NemoChonk-Nano-95B-A7B-Abliterated-APEX-I-Quality.gguf -md mtp.gguf --spec-type draft-mtp --jinja -ngl 99
```

## License

[Mistral 5 Ecosystem Open-Weight License](https://huggingface.co/kitaniai/NemoChonk-Nano-95B-A7B-Abliterated/blob/main/LICENSE.md), the same as the base model. It is not Apache 2.0. Model-as-a-Service businesses and organizations with more than 1 billion US dollars of annual revenue need a separate agreement with Mistral.

## Credits

Base model by Mistral AI; abliteration by [Kitani](https://kitani.ai). Runtime and GGUF tooling by the llama.cpp contributors. Quantized by the LocalAI team. Sizes and quantization recipes are published in the [APEX repository](https://github.com/localai-org/apex-quant).