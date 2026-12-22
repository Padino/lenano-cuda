---
license: other
license_name: mistral-5-ecosystem-open-weight-license
license_link: LICENSE.md
base_model: OpenUncensored/NemoChonk-Nano-95B-A7B-Uncensored
base_model_relation: quantized
library_name: gguf
pipeline_tag: text-generation
language:
  - en
tags:
  - nemochonk
  - mistral-5-nano
  - gguf
  - llama.cpp
  - mxfp4
  - moe
  - uncensored
  - abliterated
  - 12gb-vram
  - 64gb-ram
---

# NemoChonk-Nano-95B-A7B-Uncensored · 12 GB GPU + 64 GB RAM edition · GGUF

The full 95B uncensored NemoChonk-Nano, all 512 experts kept, packaged and tuned for a **single 12 GB GPU and
64 GB of system RAM**:

- **34–37 tokens/s** generation;
- **~785 tokens/s** prompt reading at 100K tokens;
- a **128K context**;
- a normal desktop still usable beside it.

Every number below was measured on that hardware.

**Hardware tested:** RTX 5070 12 GB (Blackwell, PCIe 4.0 x16) · 64 GB DDR5 · Windows 11 · llama.cpp `80ca635e`
built with CUDA 13.0, `sm_120`, native FP4.

## What's in the file

| | |
|---|---|
| Base model | [mistralai/NemoChonk-Nano-95B-A7B-Preview](https://huggingface.co/mistralai/NemoChonk-Nano-95B-A7B-Preview): 95.2B total, ~6.7B active, 28 MoE layers × 512 routed experts (top-10) plus a shared expert, 1M native context |
| Uncensoring | [OpenUncensored](https://huggingface.co/OpenUncensored/NemoChonk-Nano-95B-A7B-Uncensored)'s published abliteration edit (directional ablation of 72 dense residual-writer tensors, blocks 8–35), applied unchanged |
| Experts | All 512 per layer. **Mistral's original MXFP4 bytes, never re-quantized** |
| Rest of the model | Q8_0 (attention, shared experts, router, embeddings and output); F32 norms and biases |
| `NemoChonk-Nano-95B-A7B-Uncensored-Q8_0-MXFP4.gguf` | 53.4 GB (trunk 4.9 GiB + experts 44.6 GiB) |

## Quick start (the tuned setup)

```bash
llama-server -m NemoChonk-Nano-95B-A7B-Uncensored-Q8_0-MXFP4.gguf \
  -ngl 99 --n-cpu-moe 36 --load-mode none \
  -c 131072 -np 3 --kv-unified --cache-ram 0 \
  -b 2048 -ub 2048 -t 16 -fa on --jinja \
  --chat-template-kwargs '{"reasoning_effort":"low"}'
```

| Flag | Why |
|---|---|
| `-ngl 99 --n-cpu-moe 36` | Trunk and KV cache on the GPU. Experts of blocks 0–35 stay in RAM, so the **last 2 expert layers sit on the GPU**. |
| `--load-mode none` | Loads the experts into **locked RAM** instead of memory-mapping them. This is the single biggest win (see the table below). |
| `-c 131072 -np 3 --kv-unified` | 128K context, shared by 3 conversation slots. Any one slot can use all of it. |
| `--cache-ram 0` | Turns off llama-server's default 8 GB host prompt cache, which a 64 GB machine can't spare. |
| `-t 16` | CPU threads for the experts. Match your physical cores. |

Loading takes about 3 minutes, because ~44 GB of experts are read and locked.

## Benchmarks

The benchmark prompts were:

| Prompt | Input | Output |
|---|---|---|
| chat | 70 tokens | 200 tokens |
| code-new | 55 tokens | 600 tokens |
| code-edit | 8,189 tokens of code | 600 tokens |
| long | 99,918 tokens of Go source with a hidden "needle" sentence in the middle | answer |

Results are tokens/s; generation speed comes first and prompt-reading speed is in brackets.

### Expert placement (the main tuning result)

| Setup | chat | code-new | code-edit (8K) | Notes |
|---|---|---|---|---|
| Experts memory-mapped (default), 0 on GPU | 25.1 (12) | 27.2 (5) | 33.9 (306) | Short prompts read very slowly |
| **Experts locked** (`--load-mode none`), 0 on GPU | 33.3 (67) | 34.4 (69) | 33.6 (834) | 2.7× faster prompt reading |
| Locked + 1 expert layer on GPU | 36.4 (74) | 36.7 (73) | 36.0 (854) | |
| Locked + 2 expert layers on GPU | 36.3 (74) | 36.6 (76) | 36.0 (873) | |
| Locked + 3 expert layers on GPU | 37.3 (76) | 37.1 (77) | 37.2 (891) | Fits at short context only |
| ⚠ Locked + 9–10 expert layers on GPU (overfull) | 3.9 | 3.9 | 3.9 (230) | **VRAM overflow: ~9× slower** |

Each expert layer moved to the GPU adds about 1–3%. The real danger is overfilling the card: Windows quietly
spills GPU memory into shared system memory, and generation collapses to ~4 tok/s with no error. **Keep about
0.5 GB of VRAM free.** Note that `--n-cpu-moe` counts all 40 blocks, not just the 28 MoE layers: 36 means the
last 2 expert layers, and 26 put 9–10 layers on the card.

### 128K context

| Setup | chat | code-edit | long (100K) | VRAM used / free |
|---|---|---|---|---|
| 128K, 0 expert layers on GPU | 35.7 | 35.3 (836) | 33.3 (757) | 8.0 / 3.9 GB |
| **128K, 2 expert layers on GPU (recommended)** | 36 | 36 | **34.4 (785)** | **11.3 / 0.6 GB** |

- A ~100K-token prompt is read in about 2 minutes 7 seconds.
- **Needle test passed:** a sentence planted in the middle of 100K tokens of code was found, and the last file in
  the prompt was summarized correctly.
- After the 100K request, VRAM sat at 11.34 GB used and 0.61 GB free.
- At 32K context with 0 expert layers on the GPU, VRAM use is 6.7 GB.

### Running beside a normal desktop

With the model loaded (128K, 2 layers on the GPU) and a normal day's apps open, including a browser, two
GPU-heavy browser windows, a Discord screen share and chat apps:

| | |
|---|---|
| RAM still available | 4.2–5.8 GB after load; 3.4 GB under full load |
| Paging | ~6 pages/s read in, 0 written out: no meaningful paging, no stutter |
| Committed memory | 76 of 84 GB (64 GB RAM + 21 GB page file) |
| RAM taken by the model | ~44 GB of locked experts + ~2 GB server |

Locked memory can't be paged out, so on 64 GB you have about **16–18 GB for Windows and your apps**. If you need
more room, see [Trimming](#trimming-tested-not-recommended).

### Speculative decoding (tested, not recommended here)

With the experts on the CPU, every drafter we tried made generation **slower**:

| Drafter | chat | code-new | code-edit | long (100K) | Accepted |
|---|---|---|---|---|---|
| None | 33–36 | 34–36 | 34–36 | 33–34 | n/a |
| N-gram (`--spec-type ngram-simple`) | 35.1 | 35.3 | 26.7 | n/a | 27% |
| MTP, 3 drafts | 23.7 | 23.2 | 25.8 | n/a | 43–54% |
| MTP, 1 draft, 128K | 31.1 | 31.2 | 32.9 | 29.8 | 70–79% |
| N-gram + MTP, 128K | 21.4 | 23.7 | 21.7 | 24.1 | 32–47% |

The drafted tokens still have to be checked against experts in system RAM, so the saving never pays off. MTP
should help on setups where the experts fit in VRAM, which is why the draft head is included. To use it:

```bash
--spec-type draft-mtp -md NemoChonk-Nano-95B-A7B-MTP-Q8_0.gguf -ngld 99
```

### Trimming (tested, not recommended)

We also tested removing rarely used experts to save RAM. We counted 112M expert selections from real coding,
conversation and multilingual sessions, ranked the experts, then measured the quality cost as KL divergence from
the full model. Lower is better, and 0 means identical.

| Experts kept | RAM saved | Code | Chat | Prose |
|---|---|---|---|---|
| 512 minus 362 language-specific experts (total) | ~1.2 GB | 0.015 | 0.027 | 0.025 |
| 512 minus 362 random experts (control) | ~1.2 GB | 0.024 | 0.054 | 0.037 |
| 416 per layer | ~8 GB | 0.026 | 0.042 | 0.064 |
| 400 per layer | ~10 GB | 0.031 | 0.046 | 0.073 |
| 384 per layer | ~11 GB | 0.034 | 0.049 | 0.086 |

Ranking by real use beats random by 1.5–2×, but every cut has a measurable cost, especially on general English.
**The full 512 fits on 64 GB**, so this release keeps them all.

### Compared with an SSD-offload engine

The same model on a Basalt fork (an engine that loads experts on demand) on this hardware reached 15–17 tok/s,
read prompts at ~86 tok/s, and topped out at 48K context. llama.cpp with locked experts is about 2× faster at
generation, ~9× faster at prompt reading, and reaches 128K.

## Reasoning effort and turning thinking off

- `reasoning_effort` accepts **low / high / max**, and the template's default is **high**. Set a server default
  with `--chat-template-kwargs '{"reasoning_effort":"low"}'`. A request's own `reasoning_effort` overrides it.
- ⚠ **`reasoning_effort: "none"` does not turn thinking off.** llama.cpp drops the unsupported value, and the
  template falls back to *high*, so it thinks more, not less.
- **To skip thinking,** for voice assistants or quick chat, send `"reasoning_budget_tokens": 0` on the request.
  Measured: "say hello" took 0.5 s instead of 4–6 s, and a two-sentence story took 1.9 s.
- Mistral recommends `temperature=1.0, top_p=1.0, min_p=0.005`.

## Quality

We ran no quality benchmarks of our own, because this build changes nothing beyond two steps whose effects are
known:

1. **The uncensoring edit.** OpenUncensored's card reports refusals going from 98/100 to 3/100, MMLU from 88.3% to
   86.7% (not statistically significant), and a KL drift of 0.031 on harmless prompts.
2. **The Q8_0 trunk.** The ~5 GB of non-expert weights go from BF16 to Q8_0, which is generally close to lossless.
   The experts, 90% of the model, are Mistral's exact bytes.

In our first day of use for security and network coding, Claude Code-style agent work, and voice conversation and role-play,
it has behaved like the original without the refusals.

## Provenance

- Source weights were checked byte-for-byte against `mistralai/NemoChonk-Nano-95B-A7B-Preview` at commit
  `9cd610c3`: all 58,400 tensors matched, and the shard SHA-256 hashes matched Mistral's.
- Edit file SHA-256: `56821ad30223c419e6848113ecb5fb33b60238b8815d6572c0f5f25cff9936db`. After applying it, the 42
  dense tensors were checked, and all 57,344 expert tensors were confirmed unchanged.
- The MTP head tensors come from the same Mistral commit. Six overlapping tensors were cross-checked against the
  main weights.
- Converted with llama.cpp `convert_hf_to_gguf.py --mistral-format --outtype q8_0` at `80ca635e`.
- The router biases are Mistral's originals. No experts are disabled.

## Intended use and responsibility

Safety refusals have been removed. The model will help with requests the original refuses, including offensive
security topics. It is meant for research, security work on systems you are authorized to test, fiction and
role-play, and private local use. You are responsible for how you use it, and for following the license and the
law. Like any model, it can be confidently wrong: check its output before relying on it.

## Credits and license

- **Model:** Mistral AI, pretrained jointly with NVIDIA.
- **Refusal removal:** OpenUncensored.
- **This repository:** the GGUF packaging, the 12 GB + 64 GB tuning, and the benchmarks.

License: the **Mistral 5 Ecosystem Open-Weight License**, the same as the base model (`LICENSE.md`, copied
unchanged from Mistral's repository). Under that license, model-as-a-service businesses and organizations with
more than $1B in annual revenue need a separate agreement with Mistral AI.
