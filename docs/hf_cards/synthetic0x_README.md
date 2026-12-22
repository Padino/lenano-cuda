---
base_model:
  - mistralai/NemoChonk-Nano-95B-A7B-Preview
  - synthetic0x/NemoChonk-Nano-95B-A7B-Heretic
base_model_relation: quantized
pipeline_tag: image-text-to-text
license: other
license_name: mistral-5-ecosystem-open-weight-license
license_link: LICENSE.md
language:
- en
- fr
- de
- es
- pt
- it
- ja
- ko
- ru
- zh
- ar
- fa
- id
- ms
- ne
- pl
- ro
- sr
- sv
- tr
- uk
- vi
- hi
- bn
- bg
- hr
- cs
- da
- nl
- et
- fi
- el
- hu
- ga
- lv
- lt
- mt
- sk
- sl
- th
- he
- ta
- te
- kn
- ml
- mr
- gu
- ur
- or
tags:
- gguf
- quantized
- imatrix
- mistral
- mistral5
- nemochonk
- abliterated
- heretic
- mxfp4
---

# synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF

> *In memory of Philipp Emanuel Weidmann ([p-e-w](https://github.com/p-e-w)) — creator of [Heretic](https://github.com/p-e-w/heretic), DRY, and XTC.*
> *"In times like these, one should be proud to be labeled a heretic."*

**imatrix-calibrated GGUF quantizations with built-in MTP speculative decoding and Pixtral Vision (`mmproj`)** of [`synthetic0x/NemoChonk-Nano-95B-A7B-Heretic`](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic) (surgical subspace-protected refusal ablation of [`mistralai/NemoChonk-Nano-95B-A7B-Preview`](https://huggingface.co/mistralai/NemoChonk-Nano-95B-A7B-Preview), pinned rev `9cd610c3f4de49ebdaed5ca745acee74757713d6`).

- **Base Abliterated Checkpoint (MXFP4/MXFP8/BF16):** [`synthetic0x/NemoChonk-Nano-95B-A7B-Heretic`](https://huggingface.co/synthetic0x/NemoChonk-Nano-95B-A7B-Heretic)
- **Ablation Code & Release Gate Harness:** [`synthetic0x/heretic-mistral5`](https://github.com/synthetic0x/heretic-mistral5)
- **Full Quantization Benchmarks:** [`benchmarks.json`](benchmarks.json)
- **Checksums (all files):** [`SHA256SUMS.txt`](SHA256SUMS.txt)

*More benchmarks (downstream coding, long-context DSA boundary sweeps, and external judge evaluations across quantized tiers) are coming soon.*

## Quick Start (`llama.cpp` `0e66caddc+`)

Requires `llama.cpp` with NemoChonk (`#35028`) and built-in MTP (`#35052`) support. All quants include the 1-layer MTP draft head natively inside the GGUF — enable it directly with `--spec-type draft-mtp` (no separate `-md` draft file needed):

```bash
llama-server \
  -hf synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF:MXFP4_MOE \
  --spec-type draft-mtp \
  --temp 1.0 --top-p 1.0 --min-p 0.005 \
  -c 32768 -ngl 99
```

With Pixtral Vision (`mmproj`):

```bash
llama-server \
  -hf synthetic0x/NemoChonk-Nano-95B-A7B-Heretic-GGUF:IQ3_XXS \
  --mmproj mmproj-NemoChonk-Nano-95B-A7B-Heretic-BF16.gguf \
  --spec-type draft-mtp \
  --temp 1.0 --top-p 1.0 --min-p 0.005 \
  -c 32768 -ngl 99
```

## Quantization Benchmarks (`Heretic BF16-MXFP4 -> Quant`, WikiText-2 `20 × 512`)

![Quantization KLD vs Model Size](kld_vs_size.png)

![Top-1 Token Agreement vs Model Size](top1_vs_size.png)

![Quantization KLD vs GPU Decode Speed](kld_vs_speed.png)

### Methodology & Protection Policy

- **Native `MXFP4_MOE` ★:** copies all `512 × 29` routed MXFP4 experts (including the built-in MTP layer `blk.40`) **raw bit-for-bit** from the base checkpoint with zero double-quantization error while quantizing the trunk to `Q8_0`. Prefer `MXFP4_MOE` over `Q4_K_M` / `Q5_K_M` / `Q6_K` / `Q8_0` (smaller and avoids double-quantization loss on the native MXFP4 experts).
- **Low-bit imatrix tiers (`Q3_K_M` → `IQ1_S`):** calibrated with an in-house `imatrix` computed directly on our abliterated `BF16-MXFP4` GGUF (`100 × 512` chunks, `calibration_datav3.txt`), keeping:
  - 3-stream `wide_residual` logits & `3×3` mixing matrices (`hc_*`), norms, `A_log`, `dt_bias`, `conv1d`, and router biases at `F32`;
  - DSA sparse-attention indexer projections (`indexer.attn_q_b` / `indexer.attn_k` at native `BF16`, `indexer.proj` at native `F32`, ~32 MB total) to preserve `>2048`-token top-k retrieval (upstream `llama.cpp` currently guards these on Kimi-K31 / GLM5-Next, not NemoChonk);
  - latent MoE bottleneck projections (`routed_expert_down_proj` / `routed_expert_up_proj`) at `Q8_0`;
  - built-in MTP draft layer (`blk.40`) at native `MXFP4` experts + `BF16`/`F32` indexer + `Q8_0` trunk;
  - shared experts (`shexp`) at `Q4_K` on `IQ2_*` / `IQ1_S`.
- **Measured on:** `NVIDIA RTX PRO 6000 Blackwell Server Edition` (`llama.cpp` `0e66caddc`, `-ngl 99`). KLD and Same Top-1 % are isolated strictly against `Heretic BF16-MXFP4` via `llama-perplexity --kl-divergence` over `20 × 512` context chunks (`10,240` input tokens; **`5,100` scored next-token positions** across the second half of each chunk, `255` positions/chunk, reporting mean ± standard error); decode throughput (`tg128`) is measured via `llama-bench -p 512 -n 128 -r 3`.

| Quant / Artifact | Disk Size | PPL (ΔPPL) | Mean KLD vs Base | Same Top-1 | GPU `tg128` (tok/s) | Cat Condition |
|---|---:|---:|---:|---:|---:|---|
| `BF16-MXFP4` *(ref)* | 59.90 GB | `7.1005` (`+0.0000`) | `0.0000` | `100.00%` | `109.5` | Baseline French cat (BF16 trunk + native MXFP4 experts + MTP). |
| **`MXFP4_MOE`** ★ | 55.18 GB | `7.1037` (`+0.0032`) | `0.0413 ± 0.0013` | `91.80 ± 0.38%` | `143.7` | As God and the French intended. French cat is thriving. |
| `Q3_K_M` | 49.48 GB | `7.4212` (`+0.3207`) | `0.0874 ± 0.0026` | `86.71 ± 0.48%` | `168.4` | French cat is slightly tired. |
| `IQ3_XXS` | 38.76 GB | `8.1592` (`+1.0587`) | `0.1765 ± 0.0042` | `81.98 ± 0.54%` | `173.5` | French cat needs a vacation. |
| `IQ2_M` | 33.84 GB | `24.1016` (`+17.0011`) | `1.3092 ± 0.0194` | `52.20 ± 0.70%` | `174.5` | French cat was run over by a steamroller. Technically still a language model. |
| `IQ2_XXS` | 27.77 GB | `19.7029` (`+12.6025`) | `1.0650 ± 0.0189` | `58.26 ± 0.69%` | `184.5` | A second steamroller somehow improved his condition. |
| `IQ1_S` | 22.33 GB | `50.2837` (`+43.1832`) | `2.0754 ± 0.0271` | `43.77 ± 0.70%` | `192.3` | Compressed into a historical event. For archival purposes and individuals who believe in miracles. |
| `mmproj-BF16` | 3.38 GB | — | — | — | — | Pixtral vision encoder (untouched BF16). |
| `imatrix` | 0.57 GB | — | — | — | — | Calibration importance matrix (`100 × 512`, `calibration_datav3.txt`). |

*`Same Top-1` measures next-token agreement with the `BF16-MXFP4` reference checkpoint on WikiText-2, not downstream task accuracy.*

<sub>No French cats were harmed during quantization. Except for the last three.</sub>

## Hardware Requirements

If the model fits in your VRAM, congratulations. If it doesn't, it is now a CPU benchmark.

- **64 GB+ VRAM / Unified Memory:** **`MXFP4_MOE`** ★ (`55.18 GB` weights, split into two `<45 GiB` shards) — effectively lossless relative to the shipped MXFP4 experts (`ΔPPL = +0.0032`, `KLD = 0.0413`).
- **48 GB VRAM / `2×24 GB`:** **`IQ3_XXS`** (`38.76 GB` weights, `KLD = 0.1765`, leaves headroom for KV cache and vision) or **`Q3_K_M`** (`49.48 GB` weights, requires light offload on 48 GB GPUs or 64 GB unified memory).
- **32 GB VRAM (e.g. RTX 5090):** **`IQ2_XXS`** (`27.77 GB` weights; whether full GPU offload fits in 32 GB VRAM depends on context length, KV-cache precision, `mmproj` vision encoder, and runtime compute buffers; note `KLD = 1.0650`).
- **24 GB VRAM:** **`IQ1_S`** (`22.33 GB` weights; same VRAM headroom caveats apply; strictly experimental).

## Known Limitations

- **Short-context KLD scope:** WikiText-2 `20 × 512` KLD (`5,100` scored positions) does not cross the `2048`-token DSA sparse-attention threshold (`cache->get_n_kv() <= 2048`). All low-bit tiers explicitly preserve `indexer.attn_{q_b,k}` (`BF16`) and `indexer.proj` (`F32`); on our `~3.1k`-token needle check (`NEKO-7492-CHONK`), **`Q3_K_M`, `IQ3_XXS`, `IQ2_XXS`, and `IQ1_S` passed cleanly** (closed `[THINK]` and returned the exact code), while **`IQ2_M` was a partial pass** (located the code inside `[THINK]` but looped counting entries and hit the 256-token decode cap). Full long-context KLD sweeps across the `2048 → 32768` boundary are still pending.
- **Non-monotonic 2-bit behavior (`IQ2_M` vs `IQ2_XXS`):** Under standard `llama.cpp` mixtures re-quantizing native MXFP4 experts, `IQ2_XXS` (`27.77 GB`, `KLD 1.0650`, `Top-1 58.26%`) strictly dominates `IQ2_M` (`33.84 GB`, `KLD 1.3092`, `Top-1 52.20%`) on every measured metric. Prefer `IQ3_XXS` or `IQ2_XXS` over `IQ2_M`; a controlled factorial trunk-vs-expert ablation is underway.
- **Extreme compression:** `IQ1_S` (`PPL 50.28`, `KLD 2.0754`, `Top-1 43.77%`) exhibits severe distribution drift and is not recommended for production tasks.
- Despite extensive quantization, the model remains French.

## Reproducibility

- **Base model:** `synthetic0x/NemoChonk-Nano-95B-A7B-Heretic` (derived from `mistralai/NemoChonk-Nano-95B-A7B-Preview` rev `9cd610c3f4de49ebdaed5ca745acee74757713d6`).
- **Toolchain:** `ggml-org/llama.cpp` commit `0e66caddc718cfabf35b7c04c4097a8cfa26eb4e`, CUDA SM120 (`120a-real`).
- **Calibration & evaluation:** `calibration_datav3.txt` (`100 × 512` chunks) for `imatrix`; `wikitext-2-raw-v1` (`20 × 512` context chunks, `10,240` input tokens, `5,100` scored next-token positions) for paired KLD/PPL/Top-1; full raw metrics in [`benchmarks.json`](benchmarks.json).
- **File integrity:** Verify every downloaded artifact locally with:

```bash
sha256sum -c SHA256SUMS.txt
```

All results are reproducible, including the disappointing ones.

## Acknowledgements

- **Mistral AI** — for providing the cat.
- **NVIDIA** — for providing the oven.
- **Google** — for occasionally allowing us into the kitchen.

## Attribution & License

**Attribution notice:** 2026 - Mistral.

Derivative of [`mistralai/NemoChonk-Nano-95B-A7B-Preview`](https://huggingface.co/mistralai/NemoChonk-Nano-95B-A7B-Preview), distributed under the **Mistral 5 Ecosystem Open-Weight License** (modified MIT). See [`LICENSE.md`](LICENSE.md) for the full terms.
